// Draw Range: TerrainEngine (object rings, terrain object fade, tile skip), GraphicsEngineDX10 (model pre-check, SetCamera
// foreground far plane; EndScene only for the probe), SingleMission and Campaign (target-area gates). Fixed RVAs.
// See lazy-sf2-recon: draw-range-recon-2.md §2.3, §3.
#include <windows.h>
#include <intrin.h>

#include <MinHook.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "acmi/ini.h"
#include "config.h"
#include "hooks/draw_range_logic.h"
#include "hooks/game_files.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/smart_scale.h"
#include "hooks/terrain_export.h"
#include "hooks/tile_caps_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kGfxStamp = 0x51d9dbb5, kGfxSize = 0x8c000;

constexpr DWORD kPrecheckRva = 0x1d2a0;   // thiscall(model, float d2) -> int, RET 4
constexpr DWORD kSetCameraRva = 0x22f10;  // fastcall(self, edx, camera)
constexpr DWORD kEndSceneRva = 0x10270;   // fastcall(engine), plain RET
constexpr DWORD kCameraGlobal = 0x78a2c;  // current camera pointer
constexpr DWORD kFogStart = 0x783c0, kFogEnd = 0x783c4;

constexpr int kModelRadius = 0x8c, kModelLodCount = 0x50;
constexpr int kCamNear = 0x20, kCamFar = 0x24, kCamFocal = 0xf0;
constexpr int kCamViewport = 0x08;  // left, top, right, bottom (4 x 32 bits)
constexpr int kCamSizeSlot = 0x28;  // vtable byte offset: thiscall(float r) -> distance (not squared), RET 4
constexpr DWORD kRasterizerGlobal = 0x78a30;  // pointer global; the D3D10 device is *(rasterizer+8)
constexpr int kCamFrustumSlot = 0x5c;  // vtable byte offset: thiscall(cam, model+0x80, model+0x1c, model+0x28) -> int, RET 0xc; 0 = outside
constexpr DWORD kSetMaterialRva = 0x32fe0;  // thiscall(effect, material*), RET 4; 0 = unbind
constexpr DWORD kFadeMirror = 0x784ac;  // g_FadeDistance mirror: start, end, 1 / (end - start)
constexpr DWORD kSlotDrawRva = 0x1cec0;  // thiscall(model, const float pos[3]), RET 4: set position, draw now
constexpr DWORD kLodSelectRva = 0x1c8a0;  // fastcall(model) -> bool; model+0x52 = LOD, -1 culled
constexpr int kEngineCount = 0xc;
constexpr int kModelPos = 0x1c;
constexpr float kBackgroundNear = 1000.0f;

using Precheck_t = int(__fastcall*)(void* model, void* edx, float d2);
using SetCamera_t = void(__fastcall*)(void* self, void* edx, void* cam);
using EndScene_t = void(__fastcall*)(void* engine);
using FrustumSlot_t = int(__thiscall*)(void* camera, const void* a, const void* b, const void* c);
using SizeSlot_t = float(__thiscall*)(void* camera, float r);
using SlotDraw_t = void(__fastcall*)(void* model, void* edx, const float* pos);
using LodSelect_t = bool(__fastcall*)(void* model);
Precheck_t o_Precheck = nullptr;
SlotDraw_t o_SlotDraw = nullptr;
LodSelect_t o_LodSelect = nullptr;
using SetMaterial_t = void(__fastcall*)(void* self, void* edx, const unsigned* material);
SetMaterial_t o_SetMaterial = nullptr;
std::atomic<int> g_fade_materials{0};  // SetMaterial calls with material flag 0x2000 (probe window)
std::atomic<float> g_fade_end{0.0f};   // terrain object fade end (m) last written to the materials; 0 = stock, no tile skip
std::atomic<bool> g_fade_modified{false};  // a Far or Max fade end is in the materials
std::atomic<int> g_off_skipped{0}, g_off_total{0};  // off-screen far building draws skipped / seen (probe window)
bool g_offscreen_off = false;  // probe: LAZYSF2_PROBE_OFFSCREEN=0
std::atomic<int> g_tiles_skipped{0};   // per-tile draws skipped (probe window)
std::atomic<float> g_pool_reach{0.0f};  // the pool's last reach_used (m); 0 = no pool or no reach this frame
std::atomic<float> g_fg_focal{0.0f};    // focal length (px) of the last foreground camera
std::atomic<unsigned> g_frame{0};       // counts foreground cameras: one per frame
std::atomic<int> g_pool_wanted{0}, g_pool_drawn{0}, g_pool_deferred{0}, g_pool_evicted{0}, g_pool_built_window{0};  // probe
std::atomic<long long> g_pool_verts_window{0}, g_pool_cut_window{0}, g_pool_draw_frames{0};  // probe: vertex budget (window sums)
std::atomic<long long> g_pool_vertex_budget{draw_range::kPoolVertexBudget};  // LAZYSF2_PROBE_POOL_VERTS overrides it
SetCamera_t o_SetCamera = nullptr;
EndScene_t o_EndScene = nullptr;

SRWLOCK g_install_lock = SRWLOCK_INIT;
HMODULE g_gfx = nullptr;     // image our (created) hooks belong to
std::atomic<float> g_fg_far{0.0f};  // far plane of the last foreground pass camera; 0 until one has run
bool g_probe = false;  // probe diagnostics on
HMODULE g_bad_gfx = nullptr;  // image already found unusable (checked once)
// Probe counters since the last probe line (pre-check and area hooks may run on any game thread).
std::atomic<int> g_pc_calls{0}, g_pc_stock{0}, g_pc_extra{0}, g_areas_raised{0};
// Probe path counters (3 s window): who calls the pre-check for extra passes, and where far models drop out.
draw_range::CallerTable g_callers;
SRWLOCK g_callers_lock = SRWLOCK_INIT;
std::atomic<int> g_slot_far{0}, g_slot_near{0}, g_lod_cull_bg{0}, g_lod_cull_other{0};
std::atomic<int> g_slot_far_onscreen{0}, g_gpu_in_slot{0}, g_gpu_in_far_slot{0};
std::atomic<unsigned> g_window_seq{0};
draw_range::SampleGate g_sample_gate;
struct FarSample {
    bool valid = false;
    float dist = 0, radius = 0;
    int lods = 0, lod = 0;
} g_sample;
thread_local int t_in_slot = 0;  // 0 outside a slot draw, 1 inside, 2 inside for a model beyond the foreground far plane
void* g_dev_di = nullptr;
void* g_dev_draw = nullptr;
using DevDrawIndexed_t = void(__stdcall*)(void* dev, UINT index_count, UINT start_index, INT base_vertex);
using DevDraw_t = void(__stdcall*)(void* dev, UINT vertex_count, UINT start_vertex);
DevDrawIndexed_t o_DevDrawIndexed = nullptr;
DevDraw_t o_DevDraw = nullptr;
int g_last_list = 0;  // engine list count at the last background EndScene (render thread)

template <typename T>
T read_at(const void* base, std::ptrdiff_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const BYTE*>(base) + offset);
}

// Reads the draw range inputs for one model. False on a null camera or model, or any fault.
bool read_inputs(void* model, float& r, float& size_cap2, float& focal_px, float& fg_far) {
    __try {
        const HMODULE gfx = g_gfx;
        if (!model || !gfx) return false;
        const short lods = read_at<short>(model, kModelLodCount);
        if (lods < 1 || lods > 7) return false;  // the stock pre-check refuses these models
        void* cam = read_at<void*>(gfx, kCameraGlobal);
        if (!cam) return false;
        r = read_at<float>(model, kModelRadius);
        const auto slot = read_at<SizeSlot_t>(*reinterpret_cast<void**>(cam), kCamSizeSlot);
        const float size_dist = slot(cam, r);
        size_cap2 = size_dist * size_dist;
        focal_px = read_at<float>(cam, kCamFocal);
        fg_far = g_fg_far.load(std::memory_order_relaxed);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Probe: maps a code address to its module and RVA, with a small cache of module ranges.
struct ModRange {
    const BYTE* base = nullptr;
    size_t size = 0;
};
bool resolve_caller(const void* addr, const void*& base, unsigned& rva) {
    static ModRange cache[4];
    static int next = 0;
    const auto* a = static_cast<const BYTE*>(addr);
    for (const ModRange& m : cache)
        if (m.base && a >= m.base && a < m.base + m.size) {
            base = m.base;
            rva = static_cast<unsigned>(a - m.base);
            return true;
        }
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(addr), &h))
        return false;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(h);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(reinterpret_cast<const BYTE*>(h) + dos->e_lfanew);
        cache[next] = {reinterpret_cast<const BYTE*>(h), nt->OptionalHeader.SizeOfImage};
        next = (next + 1) % 4;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    base = h;
    rva = static_cast<unsigned>(a - reinterpret_cast<const BYTE*>(h));
    return true;
}

void note_extra_caller(const void* ret) {
    const void* base = nullptr;
    unsigned rva = 0;
    if (!resolve_caller(ret, base, rva)) return;
    AcquireSRWLockExclusive(&g_callers_lock);
    g_callers.add(base, rva);
    ReleaseSRWLockExclusive(&g_callers_lock);
}

int __fastcall h_Precheck(void* model, void* edx, float d2) {
    const void* const ret = _ReturnAddress();
    const int stock = o_Precheck(model, edx, d2);  // always first: it refreshes the model bounds
    const float fg_far_now = g_fg_far.load(std::memory_order_relaxed);
    const unsigned frame_now = g_frame.load(std::memory_order_relaxed);
    smart_note_precheck(model, ret, d2, fg_far_now, frame_now);
    if (smart_precheck_override(model, d2, fg_far_now, frame_now) == 1) return 1;
    const config::DrawRange mode = config::draw_range();
    if (g_probe) {
        g_pc_calls.fetch_add(1, std::memory_order_relaxed);
        if (stock != 0) g_pc_stock.fetch_add(1, std::memory_order_relaxed);
    }
    if (mode == config::DrawRange::Stock) return stock;
    float r = 0, size_cap2 = 0, focal_px = 0, fg_far = 0;
    if (!read_inputs(model, r, size_cap2, focal_px, fg_far)) return stock;
    const bool pass = draw_range::precheck(mode, stock != 0, d2, size_cap2, r, focal_px, fg_far);
    if (g_probe && pass && stock == 0) {
        g_pc_extra.fetch_add(1, std::memory_order_relaxed);
        note_extra_caller(ret);
    }
    return pass ? 1 : 0;
}

// Probe diagnostics (render thread only).
struct CameraKind {
    bool seen = false;
    float cam_near = 0, cam_far = 0, fog_start = 0, fog_end = 0;
};
CameraKind g_kinds[3];  // 0 = background, 1 = foreground, 2 = cockpit
ULONGLONG g_avg_since = 0, g_kinds_since = 0;
LONGLONG g_last_present = 0;
double g_frame_ms = 0;
int g_frames = 0;
int g_bg_passes = 0;
std::atomic<bool> g_window_reset{false};
constexpr ULONGLONG kWindowMs = 3000;

// Reads the current camera. False on a null camera or a fault.
bool read_camera(float& cam_near, float& cam_far, float& fog_start, float& fog_end) {
    __try {
        const HMODULE gfx = g_gfx;
        if (!gfx) return false;
        void* cam = read_at<void*>(gfx, kCameraGlobal);
        if (!cam) return false;
        cam_near = read_at<float>(cam, kCamNear);
        cam_far = read_at<float>(cam, kCamFar);
        fog_start = read_at<float>(gfx, kFogStart);
        fog_end = read_at<float>(gfx, kFogEnd);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float read_fog(HMODULE gfx, DWORD rva) {
    __try {
        return read_at<float>(gfx, rva);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0.0f;
    }
}

int engine_list_count(void* engine) {
    __try {
        return engine ? read_at<int>(engine, kEngineCount) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

}  // namespace

static void reset_path_counters() {
    g_slot_far = g_slot_near = g_lod_cull_bg = g_lod_cull_other = 0;
    g_slot_far_onscreen = g_gpu_in_slot = g_gpu_in_far_slot = g_fade_materials = g_tiles_skipped = 0;
    g_off_skipped = g_off_total = 0;
    g_sample.valid = false;
    g_window_seq.fetch_add(1);
    AcquireSRWLockExclusive(&g_callers_lock);
    g_callers.clear();
    ReleaseSRWLockExclusive(&g_callers_lock);
}

// One "paths" probe line: slot draws and LOD culls per frame, and the top extra-pass callers (per frame).
static void log_paths(double frames) {
    draw_range::CallerTable::Entry top[6];
    AcquireSRWLockExclusive(&g_callers_lock);
    const int n = g_callers.top(6, top);
    ReleaseSRWLockExclusive(&g_callers_lock);
    char callers[6 * 64] = "";
    size_t len = 0;
    for (int i = 0; i < n && len < sizeof(callers) - 64; ++i) {
        wchar_t path[MAX_PATH] = L"?";
        GetModuleFileNameW(reinterpret_cast<HMODULE>(const_cast<void*>(top[i].module)), path, MAX_PATH);
        const wchar_t* name = wcsrchr(path, L'\\');
        name = name ? name + 1 : path;
        len += static_cast<size_t>(std::snprintf(callers + len, sizeof(callers) - len, "%s%ls+0x%x %.1f", i ? ", " : "", name, top[i].rva, top[i].count / frames));
    }
    LOG("draw range probe: paths slot draws beyond fg far %.1f, inside %.1f; LOD culls beyond fg far: background cam %.1f, other cam %.1f; extra-pass callers: %s",
        g_slot_far.load() / frames, g_slot_near.load() / frames, g_lod_cull_bg.load() / frames, g_lod_cull_other.load() / frames, n ? callers : "none");
    LOG("draw range probe: paths on-screen %.1f of %.1f far slot draws; gpu draws inside slot draws %.1f (far models %.1f)",
        g_slot_far_onscreen.load() / frames, g_slot_far.load() / frames, g_gpu_in_slot.load() / frames, g_gpu_in_far_slot.load() / frames);
    const double pool_frames = static_cast<double>(g_pool_draw_frames.load());
    float fade[3] = {0, 0, 0};
    __try {
        for (int i = 0; i < 3; ++i) fade[i] = read_at<float>(g_gfx, kFadeMirror + 4 * i);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LOG("draw range probe: paths g_FadeDistance mirror %.1f / %.1f / %.6f, materials with fade flag set %.1f per frame, foreground far %.1f, fade end %.1f m, tiles skipped %.1f per frame, pool wanted %d, built %d, drawn %d, deferred %d, evicted %d, reach %.0f m, pool verts drawn avg %.0f per frame, cut %.1f tiles",
        fade[0], fade[1], fade[2], g_fade_materials.load() / frames, g_fg_far.load(), g_fade_end.load(), g_tiles_skipped.load() / frames,
        g_pool_wanted.load(), g_pool_built_window.exchange(0), g_pool_drawn.load(), g_pool_deferred.load(), g_pool_evicted.load(),
        static_cast<double>(g_pool_reach.load()), pool_frames > 0.0 ? g_pool_verts_window.load() / pool_frames : 0.0,
        pool_frames > 0.0 ? g_pool_cut_window.load() / pool_frames : 0.0);
    g_pool_verts_window = g_pool_cut_window = g_pool_draw_frames = 0;
    const FarSample smp = g_sample;
    if (smp.valid) LOG("draw range probe: paths sample far on-screen model: distance %.0f, radius %.1f, LOD count %d, LOD index %d", smp.dist, smp.radius, smp.lods, smp.lod);
}

void draw_range_probe_reset_window() { g_window_reset.store(true); }

static LONGLONG g_present_enter = 0;
static double g_present_ms = 0;

// Probe: time spent in Sleep/Wait calls on the Present thread (the thread id is set at the first Present).
// Only that thread touches the accumulators, so they need no lock.
namespace {
std::atomic<DWORD> g_present_tid{0};
LONGLONG g_sleep_ticks = 0, g_wait_ticks = 0;
int g_sleep_calls = 0, g_wait_calls = 0;
draw_range::CallerTable g_sleep_callers;
using Sleep_t = VOID(WINAPI*)(DWORD);
using SleepEx_t = DWORD(WINAPI*)(DWORD, BOOL);
using Wait_t = DWORD(WINAPI*)(HANDLE, DWORD);
using WaitEx_t = DWORD(WINAPI*)(HANDLE, DWORD, BOOL);
Sleep_t o_Sleep = nullptr;
SleepEx_t o_SleepEx = nullptr;
Wait_t o_Wait = nullptr;
WaitEx_t o_WaitEx = nullptr;

inline bool on_present_thread() { return GetCurrentThreadId() == g_present_tid.load(std::memory_order_relaxed); }
inline LONGLONG qpc_now() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
void note_sleep(const void* ret, LONGLONG t0) {
    g_sleep_ticks += qpc_now() - t0;
    ++g_sleep_calls;
    const void* base = nullptr;
    unsigned rva = 0;
    if (resolve_caller(ret, base, rva)) g_sleep_callers.add(base, rva);
}

VOID WINAPI h_Sleep(DWORD ms) {
    if (!on_present_thread()) return o_Sleep(ms);
    const void* const ret = _ReturnAddress();
    const LONGLONG t0 = qpc_now();
    o_Sleep(ms);
    note_sleep(ret, t0);
}
DWORD WINAPI h_SleepEx(DWORD ms, BOOL alertable) {
    if (!on_present_thread()) return o_SleepEx(ms, alertable);
    const void* const ret = _ReturnAddress();
    const LONGLONG t0 = qpc_now();
    const DWORD r = o_SleepEx(ms, alertable);
    note_sleep(ret, t0);
    return r;
}
DWORD WINAPI h_Wait(HANDLE h, DWORD ms) {
    if (!on_present_thread()) return o_Wait(h, ms);
    const LONGLONG t0 = qpc_now();
    const DWORD r = o_Wait(h, ms);
    g_wait_ticks += qpc_now() - t0;
    ++g_wait_calls;
    return r;
}
DWORD WINAPI h_WaitEx(HANDLE h, DWORD ms, BOOL alertable) {
    if (!on_present_thread()) return o_WaitEx(h, ms, alertable);
    const LONGLONG t0 = qpc_now();
    const DWORD r = o_WaitEx(h, ms, alertable);
    g_wait_ticks += qpc_now() - t0;
    ++g_wait_calls;
    return r;
}

bool hook_k32(const char* name, void* detour, void** original) {
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    void* target = k ? reinterpret_cast<void*>(GetProcAddress(k, name)) : nullptr;
    if (!target) return false;
    MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s == MH_OK) s = MH_EnableHook(target);
    LOG("draw range probe: kernel32!%s hook: %s", name, MH_StatusToString(s));
    return s == MH_OK;
}

void install_sleep_probe() {
    static bool done = false;
    if (done) return;
    done = true;
    hook_k32("Sleep", reinterpret_cast<void*>(&h_Sleep), reinterpret_cast<void**>(&o_Sleep));
    hook_k32("SleepEx", reinterpret_cast<void*>(&h_SleepEx), reinterpret_cast<void**>(&o_SleepEx));
    hook_k32("WaitForSingleObject", reinterpret_cast<void*>(&h_Wait), reinterpret_cast<void**>(&o_Wait));
    hook_k32("WaitForSingleObjectEx", reinterpret_cast<void*>(&h_WaitEx), reinterpret_cast<void**>(&o_WaitEx));
}

void reset_sleep_counters() {
    g_sleep_ticks = g_wait_ticks = 0;
    g_sleep_calls = g_wait_calls = 0;
    g_sleep_callers.clear();
}
}  // namespace

void draw_range_present_enter() {
    if (!g_probe) return;
    if (g_present_tid.load(std::memory_order_relaxed) == 0) g_present_tid.store(GetCurrentThreadId());
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    g_present_enter = t.QuadPart;
}

void draw_range_present_leave() {
    if (!g_probe || g_present_enter == 0) return;
    LARGE_INTEGER t{}, freq{};
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&freq);
    g_present_ms += 1000.0 * static_cast<double>(t.QuadPart - g_present_enter) / static_cast<double>(freq.QuadPart);
    g_present_enter = 0;
}

static double tick_ms(LONGLONG ticks) {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    return 1000.0 * static_cast<double>(ticks) / static_cast<double>(freq.QuadPart);
}

static void log_sleep_caller() {
    draw_range::CallerTable::Entry top[1];
    if (g_sleep_callers.top(1, top) < 1) return;
    wchar_t path[MAX_PATH] = L"?";
    GetModuleFileNameW(reinterpret_cast<HMODULE>(const_cast<void*>(top[0].module)), path, MAX_PATH);
    const wchar_t* name = wcsrchr(path, L'\\');
    LOG("draw range probe: top Sleep caller on the Present thread: %ls+0x%x (%d calls)", name ? name + 1 : path, top[0].rva, top[0].count);
}

void draw_range_on_present() {
    if (!g_probe) return;
    LARGE_INTEGER t{}, freq{};
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&freq);
    const ULONGLONG now = GetTickCount64();
    if (g_window_reset.exchange(false)) {
        g_frame_ms = 0;
        g_present_ms = 0;
        reset_sleep_counters();
        g_frames = 0;
        g_bg_passes = 0;
        g_pc_calls = g_pc_stock = g_pc_extra = g_areas_raised = 0;
        reset_path_counters();
        g_last_present = 0;
        g_avg_since = now;
    }
    if (g_last_present != 0) {
        g_frame_ms += 1000.0 * static_cast<double>(t.QuadPart - g_last_present) / static_cast<double>(freq.QuadPart);
        ++g_frames;
    }
    g_last_present = t.QuadPart;
    if (g_avg_since == 0) g_avg_since = now;
    if (now - g_avg_since >= kWindowMs) {
        if (g_frames > 0) {
            const double ms = g_frame_ms / g_frames;
            const double f = g_frames;
            LOG("draw range probe: frame avg %.2f ms (%.1f fps), list %d, bg passes %.1f, pre-check %.1f, stock pass %.1f, extra pass %.1f, areas raised %.1f, work avg %.2f ms, sleep avg %.2f ms (%d calls), wait avg %.2f ms (%d calls), offscreen skipped %.1f of %.1f",
                ms, 1000.0 / ms, g_last_list, static_cast<double>(g_bg_passes) / f,
                g_pc_calls.load() / f, g_pc_stock.load() / f, g_pc_extra.load() / f, g_areas_raised.load() / f,
                ms - g_present_ms / f, tick_ms(g_sleep_ticks) / f, g_sleep_calls, tick_ms(g_wait_ticks) / f, g_wait_calls, g_off_skipped.load() / f, g_off_total.load() / f);
            log_sleep_caller();
            log_paths(f);
        }
        g_pc_calls = g_pc_stock = g_pc_extra = g_areas_raised = 0;
        reset_path_counters();
        g_frame_ms = 0;
        g_present_ms = 0;
        reset_sleep_counters();
        g_frames = 0;
        g_bg_passes = 0;
        g_avg_since = now;
    }
}

namespace {

void probe_frame(void* engine, float cam_near, float cam_far, float fog_start, float fog_end, bool foreground) {
    const bool bg = cam_near >= kBackgroundNear;
    const int kind = bg ? 0 : foreground ? 1 : cam_near < 0.05f ? 2 : -1;
    if (kind >= 0) g_kinds[kind] = {true, cam_near, cam_far, fog_start, fog_end};
    const ULONGLONG now = GetTickCount64();
    if (bg) {
        ++g_bg_passes;
        g_last_list = engine_list_count(engine);
    }
    if (g_kinds_since == 0) g_kinds_since = now;
    if (now - g_kinds_since >= 60000) {
        static const char* const names[3] = {"background", "foreground", "cockpit"};
        for (int i = 0; i < 3; ++i) {
            const CameraKind& k = g_kinds[i];
            if (!k.seen) continue;
            LOG("draw range probe: %s camera near %.3f far %.1f fog %.1f..%.1f; foreground far kept %.1f", names[i], k.cam_near,
                k.cam_far, k.fog_start, k.fog_end, g_fg_far.load());
            g_kinds[i].seen = false;
        }
        g_kinds_since = now;
    }
}

void __fastcall h_EndScene(void* engine) {
    float cam_near = 0, cam_far = 0, fog_start = 0, fog_end = 0;
    if (read_camera(cam_near, cam_far, fog_start, fog_end))
        probe_frame(engine, cam_near, cam_far, fog_start, fog_end, draw_range::is_foreground_camera(cam_near, cam_far));
    o_EndScene(engine);
}

bool model_beyond_fg(const float* pos) {
    __try {
        const float fg_far = g_fg_far.load(std::memory_order_relaxed);
        return draw_range::beyond_foreground(std::sqrt(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]), 0.0f, fg_far);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void note_gpu_draw() {
    if (t_in_slot == 0) return;
    g_gpu_in_slot.fetch_add(1, std::memory_order_relaxed);
    if (t_in_slot == 2) g_gpu_in_far_slot.fetch_add(1, std::memory_order_relaxed);
}
void __stdcall h_DevDrawIndexed(void* dev, UINT count, UINT start, INT base) {
    note_gpu_draw();
    o_DevDrawIndexed(dev, count, start, base);
}
void __stdcall h_DevDraw(void* dev, UINT count, UINT start) {
    note_gpu_draw();
    o_DevDraw(dev, count, start);
}

bool read_device_functions(HMODULE gfx, void*& draw_indexed, void*& draw) {
    __try {
        const BYTE* rast = read_at<const BYTE*>(gfx, kRasterizerGlobal);
        if (!rast) return false;
        void** dev = read_at<void**>(rast, 8);
        if (!dev) return false;
        void** vtable = *reinterpret_cast<void***>(dev);
        draw_indexed = vtable[8];
        draw = vtable[9];
        return draw_indexed && draw;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Probe: hooks the game device's DrawIndexed and Draw functions once (first slot draw). Another hook on the same
// function (Hud Clip) makes this fail: the log says so, and the gpu counters stay 0.
void ensure_device_hooks() {
    static std::atomic<bool> tried{false};
    if (tried.exchange(true)) return;
    void *di = nullptr, *dr = nullptr;
    const HMODULE gfx = g_gfx;
    if (!gfx || !read_device_functions(gfx, di, dr)) {
        LOG("draw range probe: no D3D10 device found; gpu draw counts are off");
        return;
    }
    MH_STATUS s = MH_CreateHook(di, reinterpret_cast<void*>(&h_DevDrawIndexed), reinterpret_cast<void**>(&o_DevDrawIndexed));
    if (s == MH_OK) s = MH_CreateHook(dr, reinterpret_cast<void*>(&h_DevDraw), reinterpret_cast<void**>(&o_DevDraw));
    if (s == MH_OK) s = MH_EnableHook(di);
    if (s == MH_OK) s = MH_EnableHook(dr);
    LOG("draw range probe: ID3D10Device::DrawIndexed %p / Draw %p hooked: %s", di, dr, MH_StatusToString(s));
    if (s != MH_OK) {
        MH_RemoveHook(di);
        MH_RemoveHook(dr);
        return;
    }
    g_dev_di = di;
    g_dev_draw = dr;
}

// The game's frustum test of the current camera for a model: true when inside. False on a fault.
bool model_on_screen(void* model) {
    __try {
        void* cam = read_at<void*>(g_gfx, kCameraGlobal);
        if (!cam) return false;
        const auto slot = read_at<FrustumSlot_t>(*reinterpret_cast<void**>(cam), kCamFrustumSlot);
        const BYTE* m = static_cast<const BYTE*>(model);
        return slot(cam, m + 0x80, m + kModelPos, m + 0x28) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Probe only: counts the immediate-draw model slot calls, split by distance from the camera, how many far ones are in
// the view, the GPU draws they make, and one far on-screen sample per window.
void __fastcall h_SlotDraw(void* model, void* edx, const float* pos) {
    ensure_device_hooks();
    const bool far_model = model_beyond_fg(pos);
    (far_model ? g_slot_far : g_slot_near).fetch_add(1, std::memory_order_relaxed);
    if (far_model && model_on_screen(model)) {
        g_slot_far_onscreen.fetch_add(1, std::memory_order_relaxed);
        if (g_sample_gate.take(g_window_seq.load(std::memory_order_relaxed))) {
            __try {
                g_sample = {true, std::sqrt(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]), read_at<float>(model, kModelRadius),
                            read_at<short>(model, kModelLodCount), read_at<short>(model, 0x52)};
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }
    t_in_slot = far_model ? 2 : 1;
    o_SlotDraw(model, edx, pos);
    t_in_slot = 0;
}

// Probe only: counts materials set with the distance fade flag (0x2000).
void __fastcall h_SetMaterial(void* self, void* edx, const unsigned* material) {
    __try {
        if (material && (*material & 0x2000u)) g_fade_materials.fetch_add(1, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    o_SetMaterial(self, edx, material);
}

// Aircraft Draw Range gives a culled aircraft its last LOD; the probe counts LOD selects that cull (LOD -1) a model beyond the foreground far plane, by camera kind.
bool __fastcall h_LodSelect(void* model) {
    bool r = o_LodSelect(model);
    if (smart_lod_override(model, g_frame.load(std::memory_order_relaxed))) r = true;
    if (!g_probe) return r;
    __try {
        if (read_at<short>(model, 0x52) == -1 && model_beyond_fg(reinterpret_cast<const float*>(static_cast<const BYTE*>(model) + kModelPos))) {
            float cam_near = 0, cam_far = 0, fs = 0, fe = 0;
            if (read_camera(cam_near, cam_far, fs, fe)) (cam_near >= kBackgroundNear ? g_lod_cull_bg : g_lod_cull_other).fetch_add(1, std::memory_order_relaxed);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return r;
}

// Reads near (cam+0x20) and far (cam+0x24) straight from the camera object, the same fields the current-camera reads
// use. False on a null camera or a fault.
bool read_camera_fields(void* cam, float& cam_near, float& cam_far) {
    __try {
        cam_near = read_at<float>(cam, kCamNear);
        cam_far = read_at<float>(cam, kCamFar);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void update_terrain_fade(float focal_px);  // defined after the terrain hooks

/// <summary>
/// False when the camera renders to a square target (the cockpit mirror, 1024x1024, drawn before the main view); true for the main view
/// and when the viewport cannot be read. See lazy-sf2-recon: recon-notes §23.2 and §23.11.
/// </summary>
bool camera_is_main_view(void* cam) {
    __try {
        const int l = draw_range::viewport_coord(read_at<uint32_t>(cam, kCamViewport));
        const int t = draw_range::viewport_coord(read_at<uint32_t>(cam, kCamViewport + 4));
        const int r = draw_range::viewport_coord(read_at<uint32_t>(cam, kCamViewport + 8));
        const int b = draw_range::viewport_coord(read_at<uint32_t>(cam, kCamViewport + 12));
        return draw_range::is_main_view(l, t, r, b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

bool read_focal(void* cam, float& focal_px) {
    __try {
        focal_px = read_at<float>(cam, kCamFocal);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Learns the foreground far plane, counts the frame and publishes the focal length when the game sets the main foreground camera (not the mirror's) (EndScene never runs with it current).
void __fastcall h_SetCamera(void* self, void* edx, void* cam) {
    float cam_near = 0, cam_far = 0;
    if (cam && read_camera_fields(cam, cam_near, cam_far) && draw_range::is_foreground_camera(cam_near, cam_far) && camera_is_main_view(cam)) {
        const float old = g_fg_far.exchange(cam_far);
        if (std::fabs(old - cam_far) > 1.0f) LOG("draw range: foreground far plane %.1f", cam_far);
        g_frame.fetch_add(1, std::memory_order_relaxed);
        float focal = 0;
        if (read_focal(cam, focal)) {
            g_fg_focal.store(focal, std::memory_order_relaxed);
            update_terrain_fade(focal);
        }
        if (g_probe) {
            const HMODULE gfx = g_gfx;
            g_kinds[1] = {true, cam_near, cam_far, gfx ? read_fog(gfx, kFogStart) : 0.0f, gfx ? read_fog(gfx, kFogEnd) : 0.0f};
        }
    }
    o_SetCamera(self, edx, cam);
}

// Hooks C1 (SingleMission) and C2 (Campaign): the target-area queue function raises each area's gate (area+0xe4) so the
// area passes out to the far plane. See lazy-sf2-recon: draw-range-recon-2.md §3.5.
using AreaQueue_t = void(__fastcall*)(void* self, void* edx, float split);
constexpr int kAreaCount = 0x690, kAreaArray = 0x694, kAreaStride = 0x118, kAreaGate = 0xe4;
constexpr BYTE kAreaPrologue[12] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x10, 0x53, 0x56, 0x8b, 0xf1, 0x8b, 0x0d};

struct AreaHook {
    const wchar_t* module;
    const char* name;
    DWORD stamp, size, rva, zoom2_rva, far2_rva;
    AreaQueue_t original;  // unused for the terrain fade entry (its trampoline is o_TerrainFade)
    HMODULE hooked;  // image our hook belongs to
    HMODULE bad;     // image already found unusable
    draw_range::AreaGateStore store;  // original gates while raised (area queue thread)
    bool dirty;                       // some gate is raised
};
AreaHook g_area_hooks[10] = {
    {L"SingleMission.dll", "SingleMission.dll", 0x51d220e5, 0xc1000, 0x39250, 0xa3578, 0xb7180, nullptr, nullptr, nullptr, {}, false},
    {L"Campaign.dll", "Campaign.dll", 0x51d22087, 0xec000, 0x56460, 0xc57c8, 0xe15e8, nullptr, nullptr, nullptr, {}, false},
    {L"TerrainEngine.dll", "TerrainEngine.dll", 0x51d21fa0, 0x46000, 0x40a0, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"TerrainEngine.dll", "TerrainEngine.dll", 0x51d21fa0, 0x46000, 0xeb40, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"TerrainEngine.dll", "TerrainEngine.dll", 0x51d21fa0, 0x46000, 0xc920, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"TerrainEngine.dll", "TerrainEngine.dll", 0x51d21fa0, 0x46000, 0xdf70, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"TerrainEngine.dll", "TerrainEngine.dll", 0x51d21fa0, 0x46000, 0xe6e0, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"TerrainEngine.dll", "TerrainEngine.dll", 0x51d21fa0, 0x46000, 0xe730, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"SingleMission.dll", "SingleMission.dll", 0x51d220e5, 0xc1000, 0x35520, 0, 0, nullptr, nullptr, nullptr, {}, false},
    {L"Campaign.dll", "Campaign.dll", 0x51d22087, 0xec000, 0x52730, 0, 0, nullptr, nullptr, nullptr, {}, false},
};
constexpr int kBgHook = 6, kTeardownHook = 7;

// Raises every area's gate (previous frame's zoom² and far² globals; skipped while either is still 0). Returns how many
// areas changed. SEH only: a fault leaves the areas as they are.
int raise_areas(void* self, HMODULE mod, AreaHook& h) {
    int raised = 0;
    __try {
        const float zoom2 = read_at<float>(mod, h.zoom2_rva), far2 = read_at<float>(mod, h.far2_rva);
        const int count = read_at<int>(self, kAreaCount);
        char* areas = read_at<char*>(self, kAreaArray);
        if (!areas || !(zoom2 > 0.0f) || !(far2 > 0.0f) || !h.store.bind(self, areas, count)) return 0;
        for (int i = 0; i < count; ++i) {
            float* gate = reinterpret_cast<float*>(areas + static_cast<size_t>(i) * kAreaStride + kAreaGate);
            const float want = draw_range::area_gate_floor(*gate, far2, zoom2);
            if (want > *gate) {
                h.store.remember(i, *gate);
                h.dirty = true;
                *gate = want;
                ++raised;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return raised;
}

// Stock again: writes the saved original gates back, once.
void restore_areas(void* self, AreaHook& h) {
    h.dirty = false;
    __try {
        const int count = read_at<int>(self, kAreaCount);
        char* areas = read_at<char*>(self, kAreaArray);
        if (areas && h.store.bind(self, areas, count)) {
            int n = 0;
            for (int i = 0; i < count; ++i)
                if (h.store.has(i)) {
                    *reinterpret_cast<float*>(areas + static_cast<size_t>(i) * kAreaStride + kAreaGate) = h.store.original(i);
                    ++n;
                }
            LOG("draw range: restored the gate of %d target areas in %s", n, h.name);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    h.store.clear();
}

// Probe only: TerrainEngine +0x40a0 (thiscall on terrain+0x720, RET 8; called only from +0x4cb0) sets the terrain material fade.
using TerrainFade_t = void(__fastcall*)(void* self, void* edx, void* obj, float fade);
TerrainFade_t o_TerrainFade = nullptr;
constexpr BYTE kTerrainFadePrologue[7] = {0x55, 0x8b, 0xec, 0x6a, 0xff, 0x64, 0xa1};
void __fastcall h_TerrainFade(void* self, void* edx, void* obj, float fade) {
    __try {
        const BYTE* terrain = static_cast<const BYTE*>(self) - 0x720;
        LOG("draw range probe: terrain fade %.1f m (rings %d, tile %.1f, +0x5c %d)", static_cast<double>(fade), read_at<int>(terrain, 0x7c4),
            read_at<double>(terrain, 0xf8), read_at<int>(terrain, 0x5c));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG("draw range probe: terrain fade %.1f m (terrain object unreadable)", static_cast<double>(fade));
    }
    o_TerrainFade(self, edx, obj, fade);
}

// TerrainEngine +0xeb40 (terrain create at flight start; thiscall(terrain, DWORD block[9], float), RET 8). Far and Max (or
// LAZYSF2_PROBE_RINGS=N) rewrite DetailMeshSize and the horizon first; the probe also logs the block and the result. Clamp (a)'s
// input (a float behind a GFX service call) is not read: calling the service from here is not safe to do blind.
// See lazy-sf2-recon: rings-recon.md findings 1, 4.
void free_pool();  // the tile pool, below
using TerrainCreate_t = int(__fastcall*)(void* self, void* edx, DWORD* block, float f);
TerrainCreate_t o_TerrainCreate = nullptr;
std::atomic<bool> g_fade_skip_logged{false};  // the ObjectsFade-off line is logged once per flight
std::atomic<int> g_live_rings{0}, g_live_fade_flag{0};  // after the last terrain create; for the foreground far range
std::atomic<double> g_live_tile{0.0};
constexpr BYTE kTerrainCreatePrologue[11] = {0x55, 0x8b, 0xec, 0x51, 0x53, 0x56, 0x57, 0x8b, 0xd9, 0x8b, 0x0d};
int __fastcall h_TerrainCreate(void* self, void* edx, DWORD* block, float f) {
    const config::DrawRange mode = config::draw_range();
    int probe_rings = 0;
    if (g_probe) {
        char env[16] = "";
        GetEnvironmentVariableA("LAZYSF2_PROBE_RINGS", env, sizeof(env));
        probe_rings = draw_range::parse_probe_rings(env);
    }
    __try {
        float horizon = 0;
        std::memcpy(&horizon, &block[0], 4);
        const int rings = draw_range::rings_to_apply(static_cast<int>(block[2]), draw_range::rings_for_mode(mode), probe_rings);
        if (rings != 0 && rings != static_cast<int>(block[2])) {
            horizon = draw_range::ring_override_horizon(horizon, rings);
            std::memcpy(&block[0], &horizon, 4);
            block[2] = static_cast<DWORD>(rings);
            LOG("draw range: terrain rings %d (horizon %.0f) for %s", rings, static_cast<double>(horizon),
                mode == config::DrawRange::Max ? "Max" : mode == config::DrawRange::Far ? "Far" : "the probe");
        }
        if (g_probe) {
        LOG("draw range probe: terrain config horizon %.1f, DetailMeshSize %d, dwords 0x%08lx 0x%08lx 0x%08lx 0x%08lx 0x%08lx 0x%08lx", static_cast<double>(horizon),
            static_cast<int>(block[2]), block[1], block[3], block[4], block[5], block[6], block[7]);
        LOG("draw range probe: terrain config last dword 0x%08lx (ObjectsFade)", block[8]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    free_pool();  // a pool left from the last flight
    const int r = o_TerrainCreate(self, edx, block, f);
    // A new terrain has stock materials: forget the fade end of the last one, and the live values until this create has succeeded.
    g_fade_end.store(0.0f, std::memory_order_relaxed);
    g_fade_modified.store(false);
    g_fade_skip_logged.store(false);
    if (r == 0) {
        g_live_rings.store(0, std::memory_order_relaxed);
        g_live_tile.store(0.0, std::memory_order_relaxed);
        g_live_fade_flag.store(0, std::memory_order_relaxed);
    }
    __try {
        const BYTE* t = static_cast<const BYTE*>(self);
        if (r != 0) {
            g_live_rings.store(read_at<int>(t, 0x7c4), std::memory_order_relaxed);
            g_live_tile.store(read_at<double>(t, 0xf8), std::memory_order_relaxed);
            g_live_fade_flag.store(read_at<int>(t, 0x5c), std::memory_order_relaxed);
        }
        if (g_probe)
        LOG("draw range probe: terrain created (result %d): +0x3c %.1f, +0x44 %d, R1 +0x7ac %d, rings +0x7c4 %d, +0x5c %d, tile %.1f; clamp (a) input not read",
            r, static_cast<double>(read_at<float>(t, 0x3c)), read_at<int>(t, 0x44), read_at<int>(t, 0x7ac), read_at<int>(t, 0x7c4),
            read_at<int>(t, 0x5c), read_at<double>(t, 0xf8));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return r;
}

// TerrainEngine +0xdf70 (the disc build at flight start; fastcall(terrain), void, called only from +0xeb40). In Far and Max (or with
// the probe's ring override) it writes the theatre's right-sized object tile caps to terrain +0x68/+0x6c/+0x70/+0x74 (solid v, solid i,
// alpha v, alpha i) before the game sizes its tile buffers, and sets the pool size for the tile pool. See lazy-sf2-recon: step2-recon.md §1.
using DiscBuild_t = void(__fastcall*)(void* terrain);
DiscBuild_t o_DiscBuild = nullptr;
constexpr BYTE kDiscBuildPrologue[9] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x30, 0x53, 0x8b, 0xd9};
constexpr int kTerrainCaps = 0x68;
int g_pool_slots = 0;            // game thread: tile pool slots beyond the disc; 0 = no pool
bool g_caps_right_sized = false;  // game thread: the caps written are from the theatre's .TOD files

// Reads (write false) or writes (write true) the four caps at terrain +0x68. SEH only: false on a fault.
bool access_caps(void* terrain, draw_range::TileCaps& caps, bool write) {
    __try {
        int* p = reinterpret_cast<int*>(static_cast<BYTE*>(terrain) + kTerrainCaps);
        if (write) {
            p[0] = caps.solid_v;
            p[1] = caps.solid_i;
            p[2] = caps.alpha_v;
            p[3] = caps.alpha_i;
        } else {
            caps = {p[0], p[1], p[2], p[3]};
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_live_rings(void* terrain, int& rings) {
    __try {
        rings = read_at<int>(terrain, 0x7c4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::wstring widen_utf8_name(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

/// <summary>
/// Sums the need of the theatre's .TOD files (one per [TextureNNN] Filename of the data ini). False, with the reason, when the data ini
/// or a present file is unreadable; a missing file counts as no objects for that texture.
/// </summary>
bool theatre_need(void* terrain, draw_range::TileCaps& need, int& files, const char*& reason) {
    std::wstring folder, data_ini;
    if (!theatre_data_ini(terrain, folder, data_ini)) {
        reason = "theatre names unreadable";
        return false;
    }
    std::vector<uint8_t> bytes;
    if (!read_game_file(folder + L"\\" + data_ini, bytes)) {
        reason = "data ini unreadable";
        return false;
    }
    const acmi::Ini ini = acmi::parse_ini(bytes.data(), bytes.size());
    need = {};
    files = 0;
    for (int k = 1; k < 1000; ++k) {
        char section[16];
        std::snprintf(section, sizeof(section), "Texture%03d", k);
        if (!ini.find(section)) break;
        const std::string* file = ini.get(section, "Filename");
        if (!file || file->empty()) continue;
        std::wstring name = widen_utf8_name(*file);
        const size_t dot = name.find_last_of(L'.');
        const size_t slash = name.find_last_of(L"\\/");
        if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) name.resize(dot);
        std::vector<uint8_t> tod;
        if (!read_game_file(folder + L"\\" + name + L".TOD", tod)) continue;
        draw_range::TileCaps one;
        if (!draw_range::tod_need(tod.data(), tod.size(), one)) {
            reason = "a .TOD file did not parse";
            return false;
        }
        draw_range::need_max(need, one);
        ++files;
    }
    if (files == 0) {
        reason = "no TOD files found";
        return false;
    }
    return true;
}

void __fastcall h_DiscBuild(void* terrain) {
    g_pool_slots = 0;
    g_caps_right_sized = false;
    int probe_rings = 0;
    if (g_probe) {
        char env[16] = "";
        GetEnvironmentVariableA("LAZYSF2_PROBE_RINGS", env, sizeof(env));
        probe_rings = draw_range::parse_probe_rings(env);
    }
    if (config::draw_range() != config::DrawRange::Stock || probe_rings > 0) {
        draw_range::TileCaps stock, caps, need;
        int rings = 0, files = 0;
        const char* reason = nullptr;
        if (!access_caps(terrain, stock, false) || !read_live_rings(terrain, rings)) {
            LOG("draw range: tile caps unknown (terrain unreadable), stock caps, pool 0 slots");
        } else {
            caps = stock;
            if (theatre_need(terrain, need, files, reason)) {
                caps = draw_range::caps_for_need(need, stock);
                g_caps_right_sized = true;
            }
            if (!access_caps(terrain, caps, true)) {
                g_caps_right_sized = false;
                reason = "caps not writable";
            } else {
                g_pool_slots = draw_range::pool_slots(draw_range::kPoolBudgetBytes, rings, draw_range::tile_bytes(caps));
                const double mb = 1.0 / (1024 * 1024);
                if (g_caps_right_sized)
                    LOG("draw range: tile caps %d/%d/%d/%d (stock %d/%d/%d/%d), %d TOD files, disc %.1f MB, pool %d slots (%.1f MB)", caps.solid_v,
                        caps.solid_i, caps.alpha_v, caps.alpha_i, stock.solid_v, stock.solid_i, stock.alpha_v, stock.alpha_i, files,
                        static_cast<double>(draw_range::tile_bytes(caps)) * draw_range::object_tiles(rings) * mb, g_pool_slots,
                        static_cast<double>(draw_range::tile_bytes(caps)) * g_pool_slots * mb);
            }
            if (!g_caps_right_sized) LOG("draw range: tile caps unknown (%s), stock caps, pool %d slots", reason ? reason : "unknown", g_pool_slots);
        }
    }
    if (g_probe) {
        char nopool[8] = "";
        GetEnvironmentVariableA("LAZYSF2_PROBE_NOPOOL", nopool, sizeof(nopool));
        if (nopool[0] == '1' && nopool[1] == '\0') {
            g_pool_slots = 0;
            LOG("draw range probe: tile pool off (LAZYSF2_PROBE_NOPOOL)");
        }
        char verts[24] = "";
        GetEnvironmentVariableA("LAZYSF2_PROBE_POOL_VERTS", verts, sizeof(verts));
        const long long vb = std::atoll(verts);
        if (vb > 0) {
            g_pool_vertex_budget.store(vb, std::memory_order_relaxed);
            LOG("draw range probe: pool vertex budget %lld per frame (LAZYSF2_PROBE_POOL_VERTS)", vb);
        }
    }
    o_DiscBuild(terrain);
}

// The tile pool: mesh pairs the mod owns, made at the first background pass of a flight and freed at terrain teardown. A pair is the
// game's 0x38-byte tile holder (solid mesh at +0x2c, alpha mesh at +0x30). See lazy-sf2-recon: poolb-recon.md §2.
constexpr DWORD kEngineGlobal = 0x3f62c, kCapGlobals = 0x3f634, kTileSizeGlobal = 0x3f644, kPairCreateRva = 0x8fc0;
constexpr int kPairBytes = 0x38, kPairSolidMesh = 0x2c, kPairAlphaMesh = 0x30, kEngineMeshFree = 0x50;
using PairCreate_t = void(__thiscall*)(void* pair, DWORD tile_size, int solid_v, int solid_i, int alpha_v, int alpha_i, int shadow);
using MeshFree_t = void(__thiscall*)(void* engine, void** mesh);
// Game thread only (the background pass and the terrain create and teardown run there), so no lock.
alignas(8) BYTE g_pool_mem[draw_range::kMaxPoolSlots * kPairBytes];
int g_pool_count = 0;
void* g_pool_terrain = nullptr;  // the terrain a pool was tried for this flight; null = none yet
draw_range::SlotTable g_pool_table;
draw_range::TileCaps g_pool_caps;  // the cap globals the pairs were made with
draw_range::TileRef g_pool_want[draw_range::kMaxPoolSlots];  // the last main-pass update's wanted tiles, nearest first
int g_pool_want_n = 0;
int g_pool_drawn_slots[draw_range::kMaxPoolSlots];  // the slots the last main pass drew, in draw order (the mirror's pass draws these)
int g_pool_drawn_n = 0;
bool g_pool_dead = false;          // a game call faulted: no more pool work this flight
bool g_pool_logged = false;        // the first-build line is logged once per flight
bool g_pool_have_frame = false;
unsigned g_pool_last_frame = 0;

/// <summary>Makes up to want zeroed pairs with the cap globals as they are right before each create. Returns how many were made; caps gets the last values.</summary>
int create_pairs(HMODULE te, int want, draw_range::TileCaps& caps) {
    int made = 0;
    __try {
        const auto create = reinterpret_cast<PairCreate_t>(at_rva(te, kPairCreateRva));
        for (; made < want; ++made) {
            BYTE* pair = g_pool_mem + static_cast<size_t>(made) * kPairBytes;
            std::memset(pair, 0, kPairBytes);
            const int* c = static_cast<const int*>(at_rva(te, kCapGlobals));
            caps = {c[0], c[1], c[2], c[3]};
            create(pair, read_at<DWORD>(te, kTileSizeGlobal), c[0], c[1], c[2], c[3], 0);
            if (!read_at<void*>(pair, kPairSolidMesh) || !read_at<void*>(pair, kPairAlphaMesh)) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return made;
}

/// <summary>Frees both meshes of each of count pairs through the engine's mesh free slot, and zeroes the pairs. False on a fault.</summary>
bool free_pairs(HMODULE te, int count) {
    __try {
        void* engine = read_at<void*>(te, kEngineGlobal);
        if (engine) {
            const auto release = read_at<MeshFree_t*>(engine, 0)[kEngineMeshFree / 4];
            for (int i = 0; i < count; ++i) {
                BYTE* pair = g_pool_mem + static_cast<size_t>(i) * kPairBytes;
                for (int off : {kPairSolidMesh, kPairAlphaMesh})
                    if (read_at<void*>(pair, off)) release(engine, reinterpret_cast<void**>(pair + off));
            }
        }
        std::memset(g_pool_mem, 0, static_cast<size_t>(count) * kPairBytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void free_pool() {
    const HMODULE te = g_area_hooks[kTeardownHook].hooked;
    const int count = g_pool_count;
    g_pool_count = 0;
    g_pool_slots = 0;
    g_pool_terrain = nullptr;
    g_pool_table.clear();
    g_pool_reach.store(0.0f, std::memory_order_relaxed);
    g_pool_dead = g_pool_logged = g_pool_have_frame = false;
    g_pool_want_n = g_pool_drawn_n = 0;
    if (count <= 0 || !te) return;
    if (free_pairs(te, count)) LOG("draw range: tile pool freed");
    else LOG("draw range: tile pool free faulted (%d pairs)", count);
}

// Pool tiles: terrain fields and game calls. All game calls sit in SEH helpers that hold no C++ objects. See lazy-sf2-recon: poolb-recon.md §1, §3-5.
constexpr DWORD kTerrainCamera = 0x3f630;  // TE global: the camera the terrain jobs test against (set at +0xe6e0 entry)
constexpr int kTerrainFieldW = 0xf0, kTerrainFieldH = 0xf2, kTerrainTile = 0xf8, kTerrainField = 0x10c, kTerrainHeights = 0x110;
constexpr int kTerrainRings = 0x7c4, kTerrainR1 = 0x7ac, kTerrainCamX = 0x900, kTerrainCamY = 0x908, kTerrainCamZ = 0x910;
constexpr int kMeshDataSlot = 0, kMeshDataVerts = 4;  // mesh vtable slot 0 gives the mesh data; its +4 is the used vertex count (short)
constexpr int kFieldRecord = 12, kCamSphereSlot = 0x60, kMeshPosDrawSlot = 0x2c, kPairFlags = 8;
constexpr float kTileSphereRatio = 0.7071f, kTileSphereMargin = 30.0f;
// thiscall(camera, float sphere[4], float position[3]) -> nonzero when visible, RET 8 (GFX +0x5340).
using CamSphere_t = int(__thiscall*)(void* camera, const float* sphere, const float* pos);
// thiscall(pair, texture record, double origin[3], tile index, float sphere[4]), RET 0x10 (TE +0x92d0).
using TileBuild_t = void(__thiscall*)(void* pair, const void* texture, const double* origin, unsigned index, const float* sphere);
// thiscall(mesh, float position[3]), RET 4 (GFX +0x12fe0): sets the position and draws now.
using MeshDrawAt_t = void(__thiscall*)(void* mesh, const float* pos);
constexpr DWORD kTileBuildRva = 0x92d0;
constexpr int kTerrainTypeCount = 0x728, kTerrainTypeArray = 0x72c, kTerrainTypeStride = 0x71e0;

struct PoolView {
    void* camera = nullptr;
    double cam_x = 0, cam_y = 0, cam_z = 0, tile = 0;
    int width = 0, height = 0, rings = 0, r1 = 0, tex_count = 0;
    const BYTE *tex_array = nullptr, *field = nullptr, *heights = nullptr;
    bool main_view = true;  // false in the cockpit mirror's pass
};

/// <summary>1 and the view filled, 0 when something is not ready or not sane, -1 on a fault.</summary>
int read_pool_view(HMODULE te, const BYTE* terrain, PoolView& v) {
    __try {
        v.camera = read_at<void*>(te, kTerrainCamera);
        v.main_view = !v.camera || camera_is_main_view(v.camera);
        v.cam_x = read_at<double>(terrain, kTerrainCamX);
        v.cam_y = read_at<double>(terrain, kTerrainCamY);
        v.cam_z = read_at<double>(terrain, kTerrainCamZ);
        v.tile = read_at<double>(terrain, kTerrainTile);
        v.width = read_at<short>(terrain, kTerrainFieldW);
        v.height = read_at<short>(terrain, kTerrainFieldH);
        v.rings = read_at<int>(terrain, kTerrainRings);
        v.r1 = read_at<int>(terrain, kTerrainR1);
        v.tex_count = read_at<int>(terrain, kTerrainTypeCount);
        v.tex_array = read_at<const BYTE*>(terrain, kTerrainTypeArray);
        v.field = read_at<const BYTE*>(terrain, kTerrainField);
        v.heights = read_at<const BYTE*>(terrain, kTerrainHeights);
        const bool ok = v.camera && v.tex_array && v.field && v.heights && v.width > 0 && v.height > 0 && v.rings >= 2 && v.r1 >= 2 &&
                        v.tex_count > 0 && v.tex_count <= 1024 && v.tile > 0.0 && std::isfinite(v.tile) && std::isfinite(v.cam_x) &&
                        std::isfinite(v.cam_y) && std::isfinite(v.cam_z);
        return ok ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

/// <summary>The tile's texture index and ground heights, or false when the tile is outside the field, the texture is unknown or a height is not finite.</summary>
bool tile_inputs(const PoolView& v, int tx, int ty, unsigned& index, unsigned& tex, float& lo, float& hi) {
    if (tx < 0 || ty < 0 || tx >= v.width || ty >= v.height) return false;
    index = static_cast<unsigned>(tx + v.width * ty);
    tex = read_at<unsigned short>(v.field, static_cast<std::ptrdiff_t>(index) * kFieldRecord);
    if (tex >= static_cast<unsigned>(v.tex_count)) return false;
    lo = read_at<float>(v.heights, static_cast<std::ptrdiff_t>(index) * 8);
    hi = read_at<float>(v.heights, static_cast<std::ptrdiff_t>(index) * 8 + 4);
    return std::isfinite(lo) && std::isfinite(hi);
}

void tile_sphere(const PoolView& v, float lo, float hi, float extra, float* sphere) {
    const float t = static_cast<float>(v.tile);
    sphere[0] = sphere[1] = t * 0.5f;
    sphere[2] = (lo + hi) * 0.5f;
    sphere[3] = t * kTileSphereRatio + std::fabs(hi - lo) * 0.5f + kTileSphereMargin + extra;
}

/// <summary>The game's camera sphere test on a tile: 1 visible, 0 not (or not a buildable tile), -1 on a fault.</summary>
int tile_visible(const PoolView& v, int tx, int ty) {
    __try {
        unsigned index = 0, tex = 0;
        float lo = 0, hi = 0;
        if (!tile_inputs(v, tx, ty, index, tex, lo, hi)) return 0;
        float sphere[4];
        tile_sphere(v, lo, hi, static_cast<float>(v.tile), sphere);
        const float pos[3] = {static_cast<float>(tx * v.tile - v.cam_x), static_cast<float>(ty * v.tile - v.cam_y), static_cast<float>(-v.cam_z)};
        const auto test = read_at<CamSphere_t>(*static_cast<void**>(v.camera), kCamSphereSlot);
        return test(v.camera, sphere, pos) != 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

/// <summary>Builds the tile into the pair: 1 built, 0 skipped (not buildable), -1 fault or cap globals no longer the pair's.</summary>
int build_tile(HMODULE te, const PoolView& v, BYTE* pair, int tx, int ty) {
    __try {
        const int* c = static_cast<const int*>(at_rva(te, kCapGlobals));
        if (c[0] != g_pool_caps.solid_v || c[1] != g_pool_caps.solid_i || c[2] != g_pool_caps.alpha_v || c[3] != g_pool_caps.alpha_i) return -1;
        unsigned index = 0, tex = 0;
        float lo = 0, hi = 0;
        if (!tile_inputs(v, tx, ty, index, tex, lo, hi)) return 0;
        float sphere[4];
        tile_sphere(v, lo, hi, 0.0f, sphere);
        const double origin[3] = {tx * v.tile, ty * v.tile, 0.0};
        const auto build = reinterpret_cast<TileBuild_t>(at_rva(te, kTileBuildRva));
        build(pair, v.tex_array + static_cast<size_t>(tex) * kTerrainTypeStride, origin, index, sphere);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

/// <summary>Draws the pair's meshes whose bit is set in pair +8 (1 solid, 2 alpha). False on a fault.</summary>
bool draw_pair(BYTE* pair, const float* pos) {
    __try {
        const unsigned flags = read_at<unsigned>(pair, kPairFlags);
        for (int k = 0; k < 2; ++k) {
            if (!(flags & (1u << k))) continue;
            void* mesh = read_at<void*>(pair, k == 0 ? kPairSolidMesh : kPairAlphaMesh);
            if (!mesh) continue;
            read_at<MeshDrawAt_t>(*static_cast<void**>(mesh), kMeshPosDrawSlot)(mesh, pos);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The vertices the pair's drawn meshes hold (solid if pair +8 bit 1, alpha if bit 2), or -1 on a fault. See lazy-sf2-recon: poolb-recon.md §1.</summary>
int pair_vertices(BYTE* pair) {
    __try {
        const unsigned flags = read_at<unsigned>(pair, kPairFlags);
        int total = 0;
        for (int k = 0; k < 2; ++k) {
            if (!(flags & (1u << k))) continue;
            void* mesh = read_at<void*>(pair, k == 0 ? kPairSolidMesh : kPairAlphaMesh);
            if (!mesh) continue;
            const BYTE* data = nullptr;
            read_at<void(__thiscall*)(void*, const BYTE**)>(*static_cast<void**>(mesh), kMeshDataSlot)(mesh, &data);
            if (!data) continue;
            const int n = read_at<short>(data, kMeshDataVerts);
            if (n > 0) total += n;
        }
        return total;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void kill_pool(const char* what) {
    if (g_pool_dead) return;
    g_pool_dead = true;
    g_pool_reach.store(0.0f, std::memory_order_relaxed);
    LOG("draw range: tile pool off for this flight (%s faulted)", what);
}

/// <summary>Once per frame: wanted tiles by the view and the pixel rule, slot assignment, and up to kBuildBudget builds.</summary>
void pool_update(HMODULE te, const PoolView& v, config::DrawRange mode, unsigned frame) {
    const float edge = draw_range::pixel_edge(mode, g_fg_focal.load(std::memory_order_relaxed));
    const float reach = (std::min)(edge, static_cast<float>(v.r1 - 1) * static_cast<float>(v.tile));
    if (!std::isfinite(reach) || !(reach > 0.0f)) {
        g_pool_reach.store(0.0f, std::memory_order_relaxed);
        g_pool_wanted.store(0, std::memory_order_relaxed);
        return;
    }
    static draw_range::TileRef wanted[draw_range::kMaxPoolSlots];
    int fault = 0;
    float used = reach;
    const int n = draw_range::select_tiles(v.cam_x, v.cam_y, static_cast<float>(v.tile), v.width, v.height, v.rings, reach, g_pool_count,
                                           [&](int tx, int ty) {
                                               const int r = tile_visible(v, tx, ty);
                                               if (r < 0) fault = 1;
                                               return r > 0;
                                           },
                                           wanted, &used);
    if (fault) return kill_pool("the camera test");
    int build[draw_range::kBuildBudget];
    const int nb = g_pool_table.assign(wanted, n, frame, build, draw_range::kBuildBudget);
    for (int i = 0; i < nb; ++i) {
        int tx = 0, ty = 0;
        if (!g_pool_table.tile_of(build[i], tx, ty)) continue;
        const int r = build_tile(te, v, g_pool_mem + static_cast<size_t>(build[i]) * kPairBytes, tx, ty);
        if (r < 0) return kill_pool("a tile build");
        if (r == 0) continue;
        g_pool_table.mark_built(build[i]);
        g_pool_built_window.fetch_add(1, std::memory_order_relaxed);
        if (!g_pool_logged) {
            g_pool_logged = true;
            LOG("draw range: pool tiles building (reach %.0f m, %d slots)", static_cast<double>(used), g_pool_count);
        }
    }
    std::copy(wanted, wanted + n, g_pool_want);
    g_pool_want_n = n;
    g_pool_reach.store(used, std::memory_order_relaxed);
    g_pool_wanted.store(n, std::memory_order_relaxed);
    g_pool_evicted.store(g_pool_table.evictions(), std::memory_order_relaxed);
}

/// <summary>
/// Main view: draws the built, wanted tiles nearest first, as many as the vertex budget allows (the pool reach then ends at the first
/// dropped tile). Mirror: draws the slots the last main pass drew.
/// </summary>
void pool_draw(const PoolView& v, bool main_view) {
    if (main_view) {
        int verts[draw_range::kMaxPoolSlots], slots[draw_range::kMaxPoolSlots], wanted_at[draw_range::kMaxPoolSlots];
        const long long budget = g_pool_vertex_budget.load(std::memory_order_relaxed);
        const bool need_verts = budget > 0 || g_probe;  // the vertex counts only feed the budget cut and the probe
        int m = 0;
        for (int i = 0; i < g_pool_want_n; ++i) {
            const int s = g_pool_table.planned_slot(i);
            if (s < 0) continue;
            const int vs = need_verts ? pair_vertices(g_pool_mem + static_cast<size_t>(s) * kPairBytes) : 0;
            if (vs < 0) return kill_pool("a tile vertex read");
            slots[m] = s;
            verts[m] = vs;
            wanted_at[m] = i;
            ++m;
        }
        const int keep = draw_range::budget_cut(verts, m, budget);
        if (keep < m) {
            const float cut_at = g_pool_want[wanted_at[keep]].nearest;
            const float reach = g_pool_reach.load(std::memory_order_relaxed);
            if (reach > 0.0f && cut_at < reach) g_pool_reach.store(cut_at, std::memory_order_relaxed);
        }
        long long sum = 0;
        for (int k = 0; k < keep; ++k) {
            g_pool_drawn_slots[k] = slots[k];
            sum += verts[k] > 0 ? verts[k] : 0;
        }
        g_pool_drawn_n = keep;
        g_pool_verts_window.fetch_add(sum, std::memory_order_relaxed);
        g_pool_cut_window.fetch_add(m - keep, std::memory_order_relaxed);
        g_pool_draw_frames.fetch_add(1, std::memory_order_relaxed);
    }
    for (int k = 0; k < g_pool_drawn_n; ++k) {
        const int s = g_pool_drawn_slots[k];
        int tx = 0, ty = 0;
        if (!g_pool_table.tile_of(s, tx, ty)) continue;
        const float pos[3] = {static_cast<float>(tx * v.tile - v.cam_x), static_cast<float>(ty * v.tile - v.cam_y), static_cast<float>(-v.cam_z)};
        if (!draw_pair(g_pool_mem + static_cast<size_t>(s) * kPairBytes, pos)) return kill_pool("a tile draw");
    }
    if (!main_view) return;  // the mirror's pass draws what the main view drew; the numbers are the main view's
    g_pool_drawn.store(g_pool_drawn_n, std::memory_order_relaxed);
    g_pool_deferred.store((std::max)(0, g_pool_wanted.load(std::memory_order_relaxed) - g_pool_drawn_n), std::memory_order_relaxed);
}

/// <summary>One background pass of the pool: the main view's pass selects and builds once per frame; the mirror's pass only draws.</summary>
void pool_pass(HMODULE te, const BYTE* terrain) {
    if (g_pool_count <= 0 || g_pool_dead) return;
    const config::DrawRange mode = config::draw_range();
    if (mode == config::DrawRange::Stock) {
        g_pool_reach.store(0.0f, std::memory_order_relaxed);
        return;
    }
    PoolView v;
    const int ready = read_pool_view(te, terrain, v);
    if (ready < 0) return kill_pool("the terrain read");
    if (ready == 0) return;
    if (!v.main_view) return pool_draw(v, false);
    const unsigned frame = g_frame.load(std::memory_order_relaxed);
    if (!g_pool_have_frame || frame != g_pool_last_frame) {
        g_pool_have_frame = true;
        g_pool_last_frame = frame;
        pool_update(te, v, mode, frame);
        if (g_pool_dead) return;
    }
    pool_draw(v, true);
}

/// <summary>After the game's background terrain draw: makes the pool once per terrain, then builds and draws its tiles.</summary>
using BgDraw_t = void(__fastcall*)(void* terrain);
BgDraw_t o_BgDraw = nullptr;
constexpr BYTE kBgDrawPrologue[5] = {0x56, 0x8b, 0xf1, 0x8b, 0x0d};  // stops before the absolute global address
void bg_pool(void* terrain) {
    // A pool that cannot be freed safely is worse than none: only with the teardown hook in place.
    const HMODULE te = g_area_hooks[kTeardownHook].hooked;
    if (g_pool_slots <= 0 || !terrain || !te || g_area_hooks[kBgHook].hooked != te) return;
    if (g_pool_terrain != terrain) {
        g_pool_terrain = terrain;
        draw_range::TileCaps caps;
        const int want = (std::min)(g_pool_slots, draw_range::kMaxPoolSlots);
        g_pool_count = create_pairs(te, want, caps);
        g_pool_caps = caps;
        g_pool_table.reset(g_pool_count);
        LOG("draw range: tile pool %d slots made (%.1f MB)%s", g_pool_count,
            static_cast<double>(draw_range::tile_bytes(caps)) * g_pool_count / (1024.0 * 1024.0), g_pool_count < want ? ", stopped early" : "");
        return;
    }
    pool_pass(te, static_cast<const BYTE*>(terrain));
}

void __fastcall h_BgDraw(void* terrain) {
    o_BgDraw(terrain);
    bg_pool(terrain);
    smart_background_draw(g_frame.load(std::memory_order_relaxed));
}

/// <summary>Terrain teardown (+0xe730, fastcall(terrain), void; called from +0x3fd0 and from the create at +0xeb40): frees the pool before the meshes go.</summary>
using Teardown_t = void(__fastcall*)(void* terrain);
Teardown_t o_Teardown = nullptr;
constexpr BYTE kTeardownPrologue[15] = {0x55, 0x8b, 0xec, 0x51, 0x53, 0x56, 0x8b, 0xd9, 0x57, 0x8d, 0xb3, 0xdc, 0x07, 0x00, 0x00};
void __fastcall h_Teardown(void* terrain) {
    smart_flight_end();
    free_pool();
    o_Teardown(terrain);
}

// Terrain object fade (TerrainEngine, foreground camera only). Constants: see lazy-sf2-recon: tileobj-recon.md findings 6, 7.
constexpr DWORD kTerrainGlobal = 0x3f628;  // pointer to the terrain object
constexpr int kSolidBlob = 0x4bf8, kAlphaBlob = 0x5eec, kBlobFlags = 0, kBlobFade = 0x34;
constexpr unsigned kBlobFadeFlag = 0x2000;
constexpr int kTileGridA = 0x14, kTileGridB = 0x18;  // tile node: camera-relative corner x, y

/// <summary>Writes the fade end into the solid and alpha material of every ground texture type that has the fade flag. -1 on a fault.</summary>
int write_terrain_fade(HMODULE te, float end) {
    int n = 0;
    __try {
        const BYTE* terrain = read_at<const BYTE*>(te, kTerrainGlobal);
        if (!terrain) return 0;
        const int count = read_at<int>(terrain, kTerrainTypeCount);
        BYTE* records = read_at<BYTE*>(terrain, kTerrainTypeArray);
        if (!records || count < 1 || count > 1024) return 0;
        for (int i = 0; i < count; ++i)
            for (int off : {kSolidBlob, kAlphaBlob}) {
                BYTE* blob = records + static_cast<size_t>(i) * kTerrainTypeStride + off;
                if (read_at<unsigned>(blob, kBlobFlags) & kBlobFadeFlag) {
                    *reinterpret_cast<float*>(blob + kBlobFade) = end;
                    ++n;
                }
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return n;
}

/// <summary>
/// Sets the terrain object fade end for the mode and the foreground focal length, when the flight started with ObjectsFade on.
/// Stock writes once, to undo a Far or Max write. Render thread.
/// </summary>
void update_terrain_fade(float focal_px) {
    const HMODULE te = g_area_hooks[3].hooked;
    const int rings = g_live_rings.load(std::memory_order_relaxed);
    if (!te || rings < 2) return;
    const config::DrawRange mode = config::draw_range();
    if (g_live_fade_flag.load(std::memory_order_relaxed) == 0) {
        if (mode != config::DrawRange::Stock && !g_fade_skip_logged.exchange(true)) LOG("draw range: ObjectsFade is off in this flight, terrain fade step skipped");
        return;
    }
    const float want = draw_range::fade_target(mode, focal_px, rings, static_cast<float>(g_live_tile.load(std::memory_order_relaxed)), g_pool_reach.load(std::memory_order_relaxed));
    if (!(want > 0.0f)) return;
    static config::DrawRange logged = config::DrawRange::Stock;
    if (mode == config::DrawRange::Stock) {
        if (!g_fade_modified.load()) return;
        g_fade_end.store(0.0f, std::memory_order_relaxed);
        if (write_terrain_fade(te, want) < 0) return;
        g_fade_modified.store(false);
    } else {
        if (!draw_range::fade_changed(g_fade_end.load(std::memory_order_relaxed), want)) return;
        if (write_terrain_fade(te, want) <= 0) return;
        g_fade_modified.store(true);
        g_fade_end.store(want, std::memory_order_relaxed);
    }
    if (mode != logged) {
        logged = mode;
        if (mode == config::DrawRange::Stock) LOG("draw range: terrain fade restored");
        else LOG("draw range: terrain fade follows the pixel rule (s %.0f m, %g px)", static_cast<double>(draw_range::kObjectRadius), static_cast<double>(draw_range::min_pixels(mode)));
    }
}

// TerrainEngine +0xc920 (per object tile per frame; thiscall(terrain, tile node), RET 4, void). May run on worker threads: reads
// only atomics and the node. A tile wholly past the published fade end is invisible, so it is not drawn.
using TileDraw_t = void(__fastcall*)(void* self, void* edx, void* node);
TileDraw_t o_TileDraw = nullptr;
constexpr BYTE kTileDrawPrologue[12] = {0x55, 0x8b, 0xec, 0x53, 0x56, 0x57, 0x8b, 0x7d, 0x08, 0x8b, 0x5f, 0x28};
void __fastcall h_TileDraw(void* self, void* edx, void* node) {
    const config::DrawRange mode = config::draw_range();
    const float end = g_fade_end.load(std::memory_order_relaxed);
    if (node && mode != config::DrawRange::Stock && end > 0.0f) {
        const float nearest = draw_range::tile_nearest_distance(read_at<float>(node, kTileGridA), read_at<float>(node, kTileGridB),
                                                                static_cast<float>(g_live_tile.load(std::memory_order_relaxed)));
        if (draw_range::tile_skip(mode, nearest, end)) {
            g_tiles_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    o_TileDraw(self, edx, node);
}

// The per-object background draw in SingleMission and Campaign: far buildings outside the camera's frustum are
// not drawn. See lazy-sf2-recon: recon-notes §50.14.
using ObjDraw_t = void(__fastcall*)(void* self, void* edx, const float* area_offset);
constexpr int kObjDrawSm = 8, kObjDrawCp = 9;
constexpr DWORD kObjAltitudeRva[2] = {0xb5df0, 0xe0258};
constexpr BYTE kObjDrawPrologue[16] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x0c, 0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x28, 0x85, 0xc0, 0x0f, 0x84};
ObjDraw_t g_obj_original[2] = {};

// Reads the object, runs the camera frustum test. False on a null type, model or camera, or any fault (draw as usual).
bool test_object_on_screen(void* self, const float* off, HMODULE mod, DWORD alt_rva, bool& ready, int& frustum) {
    __try {
        if (!read_at<void*>(self, 0x28)) return false;
        const BYTE* model = read_at<const BYTE*>(self, 0x5c);
        const HMODULE gfx = g_gfx;
        if (!model || !gfx) return false;
        void* cam = read_at<void*>(gfx, kCameraGlobal);
        if (!cam) return false;
        ready = (read_at<DWORD>(model, 0x4c) & 3) == 0;
        float pos[3] = {read_at<float>(self, 0x2c) + off[0], read_at<float>(self, 0x30) + off[1],
                        read_at<float>(self, 0x38) - static_cast<float>(read_at<double>(mod, alt_rva))};
        const auto slot = read_at<FrustumSlot_t>(*reinterpret_cast<void**>(cam), kCamFrustumSlot);
        frustum = slot(cam, model + 0x80, pos, model + 0x28);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <int N>
void __fastcall h_ObjDraw(void* self, void* edx, const float* area_offset) {
    const AreaHook& h = g_area_hooks[N == 0 ? kObjDrawSm : kObjDrawCp];
    if (g_probe) g_off_total.fetch_add(1, std::memory_order_relaxed);
    const config::DrawRange mode = config::draw_range();
    if (mode != config::DrawRange::Stock && h.hooked && area_offset) {
        bool ready = false;
        int frustum = 1;
        const bool ok = test_object_on_screen(self, area_offset, h.hooked, kObjAltitudeRva[N], ready, frustum);
        if (draw_range::skip_off_screen(mode, g_offscreen_off, ready, ok, frustum)) {
            if (g_probe) g_off_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    g_obj_original[N](self, edx, area_offset);
}

template <int N>
void __fastcall h_AreaQueue(void* self, void* edx, float split) {
    AreaHook& h = g_area_hooks[N];
    if (config::draw_range() != config::DrawRange::Stock && h.hooked) {
        const int n = raise_areas(self, h.hooked, h);
        if (n > 0) {
            if (g_probe) g_areas_raised.fetch_add(n, std::memory_order_relaxed);
            static bool logged = false;
            if (!logged) {
                logged = true;
                LOG("draw range: raised the gate of %d target areas in %s", n, h.name);
            }
        }
    }
    else if (h.dirty && config::draw_range() == config::DrawRange::Stock) restore_areas(self, h);
    h.original(self, edx, split);
}

bool module_still_loaded(HMODULE base, const wchar_t* name) {
    HMODULE h = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(base), &h) &&
           h == base && GetModuleHandleW(name) == base;
}

// Hooks one area queue function when its DLL is loaded (or loaded again). Caller holds g_install_lock.
void install_area_hook(AreaHook& h, void* detour, void** original, const BYTE* prologue, size_t prologue_len) {
    HMODULE mod = GetModuleHandleW(h.module);
    if (!mod || mod == h.bad) return;
    const bool build_ok = is_expected_build(mod, h.stamp, h.size, h.name);
    const auto* entry = static_cast<const BYTE*>(at_rva(mod, h.rva));
    if (mod == h.hooked && !(build_ok && *entry != 0xE9)) return;
    if (h.hooked) {
        if (build_ok && module_still_loaded(h.hooked, h.module)) MH_RemoveHook(at_rva(h.hooked, h.rva));
        else LOG("draw range: %s image gone; its area hook is dropped", h.name);
        h.hooked = nullptr;
    }
    MH_STATUS s = MH_ERROR_NOT_EXECUTABLE;
    if (build_ok && std::memcmp(entry, prologue, prologue_len) == 0) {
        MH_RemoveHook(at_rva(mod, h.rva));  // an entry left by an earlier image at this base (MH_ERROR_NOT_CREATED is expected)
        s = MH_CreateHook(at_rva(mod, h.rva), detour, original);
        if (s == MH_OK) s = MH_EnableHook(at_rva(mod, h.rva));
        if (s != MH_OK) MH_RemoveHook(at_rva(mod, h.rva));
    }
    LOG("draw range: hook at %s+0x%lx: %s", h.name, h.rva, MH_StatusToString(s));
    if (s == MH_OK) h.hooked = mod;
    else h.bad = mod;
}

void remove_hooks(HMODULE gfx) {
    if (g_dev_di) {
        MH_RemoveHook(g_dev_di);
        MH_RemoveHook(g_dev_draw);
        g_dev_di = g_dev_draw = nullptr;
    }
    smart_remove_gfx_hooks(gfx);
    for (DWORD rva : {kPrecheckRva, kSetCameraRva, kEndSceneRva, kSlotDrawRva, kLodSelectRva, kSetMaterialRva}) {
        MH_STATUS s = MH_RemoveHook(at_rva(gfx, rva));
        (void)s;  // MH_ERROR_NOT_CREATED is expected
    }
}

bool still_loaded(HMODULE base) {
    HMODULE h = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(base), &h) &&
           h == base && GetModuleHandleW(L"GraphicsEngineDX10.dll") == base;
}

// Creates and enables the hooks together. False (and nothing left behind) if any step fails.
bool install_hooks(HMODULE gfx) {
    remove_hooks(gfx);  // entries left by an earlier image at this base
    g_probe = probe_output_dir() != nullptr;
    if (g_probe) install_sleep_probe();
    MH_STATUS s = MH_CreateHook(at_rva(gfx, kPrecheckRva), reinterpret_cast<void*>(&h_Precheck), reinterpret_cast<void**>(&o_Precheck));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kSetCameraRva), reinterpret_cast<void*>(&h_SetCamera), reinterpret_cast<void**>(&o_SetCamera));
    if (s == MH_OK && g_probe)
        s = MH_CreateHook(at_rva(gfx, kEndSceneRva), reinterpret_cast<void*>(&h_EndScene), reinterpret_cast<void**>(&o_EndScene));
    if (s == MH_OK && g_probe)
        s = MH_CreateHook(at_rva(gfx, kSlotDrawRva), reinterpret_cast<void*>(&h_SlotDraw), reinterpret_cast<void**>(&o_SlotDraw));
    if (s == MH_OK && g_probe)
        s = MH_CreateHook(at_rva(gfx, kSetMaterialRva), reinterpret_cast<void*>(&h_SetMaterial), reinterpret_cast<void**>(&o_SetMaterial));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kLodSelectRva), reinterpret_cast<void*>(&h_LodSelect), reinterpret_cast<void**>(&o_LodSelect));
    if (s == MH_OK) s = static_cast<MH_STATUS>(smart_create_gfx_hooks(gfx));
    if (s == MH_OK) {
        if (g_probe) {
            MH_QueueEnableHook(at_rva(gfx, kEndSceneRva));
            MH_QueueEnableHook(at_rva(gfx, kSlotDrawRva));
            MH_QueueEnableHook(at_rva(gfx, kSetMaterialRva));
        }
        MH_QueueEnableHook(at_rva(gfx, kLodSelectRva));
        smart_queue_gfx_hooks(gfx);
        MH_STATUS q = MH_QueueEnableHook(at_rva(gfx, kPrecheckRva));
        (void)q;  // reported by MH_ApplyQueued
        q = MH_QueueEnableHook(at_rva(gfx, kSetCameraRva));
        s = MH_ApplyQueued();
    }
    LOG("draw range: pre-check and SetCamera hooks at GraphicsEngineDX10.dll+0x1d2a0/+0x22f10%s: %s",
        g_probe ? " (probe diagnostics on)" : "", MH_StatusToString(s));
    if (s != MH_OK) remove_hooks(gfx);
    return s == MH_OK;
}

}  // namespace

// Module watch (maybe under the loader lock): reads no settings.
void draw_range_on_modules_loaded() {
    AcquireSRWLockExclusive(&g_install_lock);
    install_area_hook(g_area_hooks[0], reinterpret_cast<void*>(&h_AreaQueue<0>), reinterpret_cast<void**>(&g_area_hooks[0].original), kAreaPrologue, sizeof(kAreaPrologue));
    install_area_hook(g_area_hooks[1], reinterpret_cast<void*>(&h_AreaQueue<1>), reinterpret_cast<void**>(&g_area_hooks[1].original), kAreaPrologue, sizeof(kAreaPrologue));
    install_area_hook(g_area_hooks[3], reinterpret_cast<void*>(&h_TerrainCreate), reinterpret_cast<void**>(&o_TerrainCreate), kTerrainCreatePrologue, sizeof(kTerrainCreatePrologue));
    install_area_hook(g_area_hooks[5], reinterpret_cast<void*>(&h_DiscBuild), reinterpret_cast<void**>(&o_DiscBuild), kDiscBuildPrologue, sizeof(kDiscBuildPrologue));
    install_area_hook(g_area_hooks[kTeardownHook], reinterpret_cast<void*>(&h_Teardown), reinterpret_cast<void**>(&o_Teardown), kTeardownPrologue, sizeof(kTeardownPrologue));
    install_area_hook(g_area_hooks[kBgHook], reinterpret_cast<void*>(&h_BgDraw), reinterpret_cast<void**>(&o_BgDraw), kBgDrawPrologue, sizeof(kBgDrawPrologue));
    install_area_hook(g_area_hooks[4], reinterpret_cast<void*>(&h_TileDraw), reinterpret_cast<void**>(&o_TileDraw), kTileDrawPrologue, sizeof(kTileDrawPrologue));
    install_area_hook(g_area_hooks[kObjDrawSm], reinterpret_cast<void*>(&h_ObjDraw<0>), reinterpret_cast<void**>(&g_obj_original[0]), kObjDrawPrologue, sizeof(kObjDrawPrologue));
    install_area_hook(g_area_hooks[kObjDrawCp], reinterpret_cast<void*>(&h_ObjDraw<1>), reinterpret_cast<void**>(&g_obj_original[1]), kObjDrawPrologue, sizeof(kObjDrawPrologue));
    if (probe_output_dir() != nullptr) {
        static bool env_read = false;
        if (!env_read) {
            env_read = true;
            char off[8] = "";
            GetEnvironmentVariableA("LAZYSF2_PROBE_OFFSCREEN", off, sizeof(off));
            if (off[0] == '0' && off[1] == '\0') {
                g_offscreen_off = true;
                LOG("draw range probe: off-screen skip off (LAZYSF2_PROBE_OFFSCREEN)");
            }
        }
        install_area_hook(g_area_hooks[2], reinterpret_cast<void*>(&h_TerrainFade), reinterpret_cast<void**>(&o_TerrainFade), kTerrainFadePrologue, sizeof(kTerrainFadePrologue));
    }
    ReleaseSRWLockExclusive(&g_install_lock);
    HMODULE gfx = GetModuleHandleW(L"GraphicsEngineDX10.dll");
    if (!gfx) return;
    AcquireSRWLockExclusive(&g_install_lock);
    do {
        if (gfx == g_bad_gfx) break;
        const bool build_ok = is_expected_build(gfx, kGfxStamp, kGfxSize, "GraphicsEngineDX10.dll");
        // Hooked already: the entry still holds our jump. Else the image was freed and loaded again at the same base.
        const auto* entry = static_cast<const BYTE*>(at_rva(gfx, kPrecheckRva));
        const bool reloaded_here = gfx == g_gfx && build_ok && *entry != 0xE9;
        if (gfx == g_gfx && !reloaded_here) break;
        if (g_gfx) {
            // MinHook restores the original bytes on removal: only while the old image is still this verified DLL.
            if (build_ok && still_loaded(g_gfx)) remove_hooks(g_gfx);
            else LOG("draw range: GraphicsEngineDX10.dll image gone; its hooks are dropped");
            g_gfx = nullptr;
        }
        if (!build_ok || !install_hooks(gfx)) {
            g_bad_gfx = gfx;
            LOG("draw range: unavailable (%s)", build_ok ? "hooks not created" : "module build not recognised");
            break;
        }
        g_gfx = gfx;
    } while (false);
    ReleaseSRWLockExclusive(&g_install_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
