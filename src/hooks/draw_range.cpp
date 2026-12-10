// Draw Range, Hook B: the model pre-check lets far objects into the draw list (Far, Max), and the probe's EndScene
// diagnostics. Fixed RVAs in GraphicsEngineDX10.dll. See lazy-sf2-recon: draw-range-recon-2.md §2.3, §3.
#include <windows.h>

#include <MinHook.h>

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
constexpr DWORD kFlightStamp = 0x51d22073, kFlightSize = 0x34000;

constexpr DWORD kPrecheckRva = 0x1d2a0;   // thiscall(model, float d2) -> int, RET 4
constexpr DWORD kEndSceneRva = 0x10270;   // fastcall(engine), plain RET
constexpr DWORD kCameraGlobal = 0x78a2c;  // current camera pointer
constexpr DWORD kFogStart = 0x783c0, kFogEnd = 0x783c4;
constexpr DWORD kFgFar = 0x4f4, kBgFar = 0x4ec, kBgNear = 0x4f0;  // FlightEngine globals

constexpr int kModelRadius = 0x8c, kModelLodCount = 0x50;
constexpr int kCamNear = 0x20, kCamFar = 0x24, kCamFocal = 0xf0;
constexpr int kCamSizeSlot = 0x28;  // vtable byte offset: thiscall(float r) -> distance (not squared), RET 4
constexpr int kEngineCount = 0xc;
constexpr float kBackgroundNear = 1000.0f;

using Precheck_t = int(__fastcall*)(void* model, void* edx, float d2);
using EndScene_t = void(__fastcall*)(void* engine);
using SizeSlot_t = float(__thiscall*)(void* camera, float r);
Precheck_t o_Precheck = nullptr;
EndScene_t o_EndScene = nullptr;

SRWLOCK g_install_lock = SRWLOCK_INIT;
HMODULE g_gfx = nullptr;     // image our (created) hooks belong to
HMODULE g_flight = nullptr;
HMODULE g_bad_gfx = nullptr;  // image already found unusable (checked once)

template <typename T>
T read_at(const void* base, std::ptrdiff_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const BYTE*>(base) + offset);
}

// Reads the draw range inputs for one model. False on a null camera or model, or any fault.
bool read_inputs(void* model, float& r, float& size_cap2, float& focal_px, float& fg_far) {
    __try {
        const HMODULE gfx = g_gfx, flight = g_flight;
        if (!model || !gfx || !flight) return false;
        const short lods = read_at<short>(model, kModelLodCount);
        if (lods < 1 || lods > 7) return false;  // the stock pre-check refuses these models
        void* cam = read_at<void*>(gfx, kCameraGlobal);
        if (!cam) return false;
        r = read_at<float>(model, kModelRadius);
        const auto slot = read_at<SizeSlot_t>(*reinterpret_cast<void**>(cam), kCamSizeSlot);
        const float size_dist = slot(cam, r);
        size_cap2 = size_dist * size_dist;
        focal_px = read_at<float>(cam, kCamFocal);
        fg_far = read_at<float>(flight, kFgFar);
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

// Probe diagnostics.
struct CameraKind {
    bool seen = false;
    float cam_near = 0, cam_far = 0, fog_start = 0, fog_end = 0, fg_far = 0, bg_far = 0, bg_near = 0;
};
CameraKind g_kinds[2];  // 0 = background (near >= 1000), 1 = foreground (near < 1); render thread only
ULONGLONG g_avg_since = 0, g_kinds_since = 0;
double g_bg_ms = 0;
int g_bg_frames = 0;

bool sample_camera(CameraKind& k, float& cam_near, int& list_count, void* engine) {
    __try {
        const HMODULE gfx = g_gfx, flight = g_flight;
        void* cam = read_at<void*>(gfx, kCameraGlobal);
        if (!cam) return false;
        cam_near = read_at<float>(cam, kCamNear);
        list_count = engine ? read_at<int>(engine, kEngineCount) : 0;
        k.cam_near = cam_near;
        k.cam_far = read_at<float>(cam, kCamFar);
        k.fog_start = read_at<float>(gfx, kFogStart);
        k.fog_end = read_at<float>(gfx, kFogEnd);
        k.fg_far = read_at<float>(flight, kFgFar);
        k.bg_far = read_at<float>(flight, kBgFar);
        k.bg_near = read_at<float>(flight, kBgNear);
        k.seen = true;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void report_kinds(ULONGLONG now) {
    static const char* const names[2] = {"background", "foreground"};
    for (int i = 0; i < 2; ++i) {
        const CameraKind& k = g_kinds[i];
        if (!k.seen) continue;
        LOG("draw range probe: %s camera near %.3f far %.1f fog %.1f..%.1f; FlightEngine fg far %.1f bg far %.1f bg near %.1f",
            names[i], k.cam_near, k.cam_far, k.fog_start, k.fog_end, k.fg_far, k.bg_far, k.bg_near);
        g_kinds[i].seen = false;
    }
    g_kinds_since = now;
}

void __fastcall h_EndScene(void* engine) {
    CameraKind k;
    float cam_near = 0;
    int count = 0;
    const bool ok = sample_camera(k, cam_near, count, engine);
    const bool bg = ok && cam_near >= kBackgroundNear;
    if (ok && (bg || cam_near < 1.0f)) g_kinds[bg ? 0 : 1] = k;
    LARGE_INTEGER t0{}, t1{}, freq{};
    if (bg) QueryPerformanceCounter(&t0);
    o_EndScene(engine);
    const ULONGLONG now = GetTickCount64();
    if (bg) {
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&freq);
        g_bg_ms += 1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(freq.QuadPart);
        ++g_bg_frames;
        if (g_avg_since == 0) g_avg_since = now;
        if (now - g_avg_since >= 10000) {
            LOG("draw range probe: bg EndScene avg %.3f ms over %d frames, list %d", g_bg_ms / g_bg_frames, g_bg_frames, count);
            g_bg_ms = 0;
            g_bg_frames = 0;
            g_avg_since = now;
        }
    }
    if (g_kinds_since == 0) g_kinds_since = now;
    if (now - g_kinds_since >= 60000) report_kinds(now);
}

void remove_hooks(HMODULE gfx) {
    for (DWORD rva : {kPrecheckRva, kEndSceneRva}) {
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
    const bool probe = probe_output_dir() != nullptr;
    MH_STATUS s = MH_CreateHook(at_rva(gfx, kPrecheckRva), reinterpret_cast<void*>(&h_Precheck), reinterpret_cast<void**>(&o_Precheck));
    if (s == MH_OK && probe)
        s = MH_CreateHook(at_rva(gfx, kEndSceneRva), reinterpret_cast<void*>(&h_EndScene), reinterpret_cast<void**>(&o_EndScene));
    if (s == MH_OK) {
        MH_STATUS q = MH_QueueEnableHook(at_rva(gfx, kPrecheckRva));
        (void)q;  // reported by MH_ApplyQueued
        if (probe) q = MH_QueueEnableHook(at_rva(gfx, kEndSceneRva));
        s = MH_ApplyQueued();
    }
    LOG("draw range: pre-check hook at GraphicsEngineDX10.dll+0x1d2a0%s: %s", probe ? " and probe EndScene hook at +0x10270" : "",
        MH_StatusToString(s));
    if (s != MH_OK) remove_hooks(gfx);
    return s == MH_OK;
}

}  // namespace

// Module watch (maybe under the loader lock): reads no settings.
void draw_range_on_modules_loaded() {
    HMODULE gfx = GetModuleHandleW(L"GraphicsEngineDX10.dll");
    HMODULE flight = GetModuleHandleW(L"FlightEngine.dll");
    if (!gfx || !flight) return;
    AcquireSRWLockExclusive(&g_install_lock);
    do {
        if (gfx == g_bad_gfx) break;
        const bool build_ok = is_expected_build(gfx, kGfxStamp, kGfxSize, "GraphicsEngineDX10.dll") &&
                              is_expected_build(flight, kFlightStamp, kFlightSize, "FlightEngine.dll");
        // Hooked already: the entry still holds our jump. Else the image was freed and loaded again at the same base.
        const auto* entry = static_cast<const BYTE*>(at_rva(gfx, kPrecheckRva));
        const bool reloaded_here = gfx == g_gfx && build_ok && *entry != 0xE9;
        if (gfx == g_gfx && !reloaded_here) {
            g_flight = flight;  // FlightEngine may have been reloaded alone: the hooks read its globals through this
            break;
        }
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
        g_flight = flight;
    } while (false);
    ReleaseSRWLockExclusive(&g_install_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
