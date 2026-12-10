// Draw Range. Hook B: the model pre-check lets far objects into the draw list (Far, Max). SetCamera learns the foreground
// far plane from the foreground pass camera. Hook A: EndScene draws the listed models beyond that plane in the background
// pass, and adds probe diagnostics. Fixed RVAs in GraphicsEngineDX10.dll. See lazy-sf2-recon: draw-range-recon-2.md §2.3, §3.
#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cmath>
#include <cstdint>

#include "config.h"
#include "hooks/draw_range_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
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
constexpr int kCamSizeSlot = 0x28;  // vtable byte offset: thiscall(float r) -> distance (not squared), RET 4
constexpr DWORD kModelDrawRva = 0x1da80;  // fastcall(model), no stack arguments
constexpr int kEngineCount = 0xc, kEngineArray = 0x18;
constexpr int kModelFlags = 0x4c, kModelPos = 0x1c;
constexpr float kBackgroundNear = 1000.0f;

using Precheck_t = int(__fastcall*)(void* model, void* edx, float d2);
using SetCamera_t = void(__fastcall*)(void* self, void* edx, void* cam);
using EndScene_t = void(__fastcall*)(void* engine);
using ModelDraw_t = void(__fastcall*)(void* model);
using SizeSlot_t = float(__thiscall*)(void* camera, float r);
Precheck_t o_Precheck = nullptr;
SetCamera_t o_SetCamera = nullptr;
EndScene_t o_EndScene = nullptr;

SRWLOCK g_install_lock = SRWLOCK_INIT;
HMODULE g_gfx = nullptr;     // image our (created) hooks belong to
std::atomic<float> g_fg_far{0.0f};  // far plane of the last foreground pass camera; 0 until one has run
int g_far_drawn = 0;  // models drawn far since the last probe line (render thread)
bool g_far_logged = false;
bool g_probe = false;  // probe diagnostics on
HMODULE g_bad_gfx = nullptr;  // image already found unusable (checked once)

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

int __fastcall h_Precheck(void* model, void* edx, float d2) {
    const int stock = o_Precheck(model, edx, d2);  // always first: it refreshes the model bounds
    const config::DrawRange mode = config::draw_range();
    if (mode == config::DrawRange::Stock) return stock;
    float r = 0, size_cap2 = 0, focal_px = 0, fg_far = 0;
    if (!read_inputs(model, r, size_cap2, focal_px, fg_far)) return stock;
    return draw_range::precheck(mode, stock != 0, d2, size_cap2, r, focal_px, fg_far) ? 1 : 0;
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
void* g_last_engine = nullptr;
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

void draw_range_probe_reset_window() { g_window_reset.store(true); }

void draw_range_on_present() {
    if (!g_probe) return;
    LARGE_INTEGER t{}, freq{};
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&freq);
    const ULONGLONG now = GetTickCount64();
    if (g_window_reset.exchange(false)) {
        g_frame_ms = 0;
        g_frames = 0;
        g_bg_passes = 0;
        g_far_drawn = 0;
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
            LOG("draw range probe: frame avg %.2f ms (%.1f fps), list %d, far %.1f, bg passes %.1f", ms, 1000.0 / ms,
                engine_list_count(g_last_engine), static_cast<double>(g_far_drawn) / g_frames,
                static_cast<double>(g_bg_passes) / g_frames);
        }
        g_frame_ms = 0;
        g_frames = 0;
        g_bg_passes = 0;
        g_far_drawn = 0;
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
        g_last_engine = engine;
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

// Draws one listed model through the game's draw function when it lies beyond the foreground far plane. True if drawn.
// SEH only: a fault while reading or drawing skips the model (the draw may have partly run, but the game's own draw
// of an unlisted model would fail the same way).
bool draw_far_model(const void* const* list, int i, float fg_far) {
    __try {
        void* model = const_cast<void*>(list[i]);
        if (!model || !draw_range::far_drawable(read_at<unsigned>(model, kModelFlags))) return false;
        const float x = read_at<float>(model, kModelPos), y = read_at<float>(model, kModelPos + 4), z = read_at<float>(model, kModelPos + 8);
        const float d = std::sqrt(x * x + y * y + z * z);
        if (!draw_range::beyond_foreground(d, read_at<float>(model, kModelRadius), fg_far)) return false;
        reinterpret_cast<ModelDraw_t>(at_rva(g_gfx, kModelDrawRva))(model);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Draws the far models of the engine list. Returns how many. Render thread only: it is the only writer after the queue phase.
int draw_far_models(void* engine, float fg_far) {
    int drawn = 0;
    __try {
        const int count = read_at<int>(engine, kEngineCount);
        const auto* const* list = read_at<const void* const*>(engine, kEngineArray);
        if (!list || count <= 0 || count > 100000) return 0;
        for (int i = 0; i < count; ++i)
            if (draw_far_model(reinterpret_cast<const void* const*>(list), i, fg_far)) ++drawn;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return drawn;
}

void __fastcall h_EndScene(void* engine) {
    float cam_near = 0, cam_far = 0, fog_start = 0, fog_end = 0;
    const bool have_cam = (g_probe || config::draw_range() != config::DrawRange::Stock) && read_camera(cam_near, cam_far, fog_start, fog_end);
    if (have_cam) {
        const float fg_far = g_fg_far.load(std::memory_order_relaxed);
        if (config::draw_range() != config::DrawRange::Stock && engine && cam_near >= kBackgroundNear && fg_far > 0.0f && std::isfinite(fg_far)) {
            const int n = draw_far_models(engine, fg_far);
            g_far_drawn += n;
            if (n > 0 && !g_far_logged) {
                g_far_logged = true;
                LOG("draw range: drawing %d far models in the background pass", n);
            }
        }
        if (g_probe) probe_frame(engine, cam_near, cam_far, fog_start, fog_end, draw_range::is_foreground_camera(cam_near, cam_far));
    }
    o_EndScene(engine);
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

// Learns the foreground far plane when the game sets a foreground camera (EndScene never runs with it current).
void __fastcall h_SetCamera(void* self, void* edx, void* cam) {
    float cam_near = 0, cam_far = 0;
    if (cam && read_camera_fields(cam, cam_near, cam_far) && draw_range::is_foreground_camera(cam_near, cam_far)) {
        const float old = g_fg_far.exchange(cam_far);
        if (std::fabs(old - cam_far) > 1.0f) LOG("draw range: foreground far plane %.1f", cam_far);
        if (g_probe) {
            const HMODULE gfx = g_gfx;
            g_kinds[1] = {true, cam_near, cam_far, gfx ? read_fog(gfx, kFogStart) : 0.0f, gfx ? read_fog(gfx, kFogEnd) : 0.0f};
        }
    }
    o_SetCamera(self, edx, cam);
}

void remove_hooks(HMODULE gfx) {
    for (DWORD rva : {kPrecheckRva, kSetCameraRva, kEndSceneRva}) {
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
    MH_STATUS s = MH_CreateHook(at_rva(gfx, kPrecheckRva), reinterpret_cast<void*>(&h_Precheck), reinterpret_cast<void**>(&o_Precheck));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kSetCameraRva), reinterpret_cast<void*>(&h_SetCamera), reinterpret_cast<void**>(&o_SetCamera));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kEndSceneRva), reinterpret_cast<void*>(&h_EndScene), reinterpret_cast<void**>(&o_EndScene));
    if (s == MH_OK) {
        MH_STATUS q = MH_QueueEnableHook(at_rva(gfx, kPrecheckRva));
        (void)q;  // reported by MH_ApplyQueued
        q = MH_QueueEnableHook(at_rva(gfx, kSetCameraRva));
        q = MH_QueueEnableHook(at_rva(gfx, kEndSceneRva));
        s = MH_ApplyQueued();
    }
    LOG("draw range: pre-check, SetCamera and EndScene hooks at GraphicsEngineDX10.dll+0x1d2a0/+0x22f10/+0x10270%s: %s",
        g_probe ? " (probe diagnostics on)" : "", MH_StatusToString(s));
    if (s != MH_OK) remove_hooks(gfx);
    return s == MH_OK;
}

}  // namespace

// Module watch (maybe under the loader lock): reads no settings.
void draw_range_on_modules_loaded() {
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
