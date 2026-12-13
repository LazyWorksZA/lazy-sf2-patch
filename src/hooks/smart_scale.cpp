// Research: G. Serfoss, PhD dissertation, Arizona State University 2003 (DTIC ADA414893); why485, "Smart Scaling Demonstration" (itch.io).
// Aircraft Draw Range (Extended) and Smart Scaling: aircraft are drawn out to 40 km, and distant ones larger. The pre-check and LOD select decisions are hooked in
// draw_range.cpp and ask this file; aircraft past the foreground far plane are drawn from the background terrain pass.
// Fixed RVAs. See lazy-sf2-recon: recon-notes §23.
#include <windows.h>

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "config.h"
#include "hooks/draw_range_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/smart_scale.h"
#include "hooks/smart_scale_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kModelDrawRva = 0x1da80;  // GraphicsEngineDX10.dll, fastcall(model)
constexpr DWORD kMeshSubmitRva = 0x16af0;  // thiscall(renderer, mesh_rec, pos3, rot9, add_offset, a5, a6), RET 0x18
constexpr DWORD kCameraGlobal = 0x78a2c;
constexpr int kCamViewport = 0x08, kCamFov = 0x18;
constexpr int kModelPos = 0x1c, kModelLodCount = 0x50, kModelLod = 0x52, kMeshRadius = 0x28;
constexpr DWORD kAircraftTimestamp = 0x51d220bd, kAircraftImageSize = 0xc2000;
constexpr uint32_t kAirframeCaller = 0x450eb;  // the pre-check's return address in AircraftObject.dll

using ModelDraw_t = void(__fastcall*)(void* model);
using MeshSubmit_t = int(__fastcall*)(void* self, void* edx, void* mesh, float* pos, float* rot, int a4, int a5, int a6);
ModelDraw_t o_ModelDraw = nullptr;
MeshSubmit_t o_MeshSubmit = nullptr;

HMODULE g_gfx = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;  // the set and the far list: the pre-check can run on any game thread
smart::AircraftSet g_set;
smart::FarList g_far;

// Flight counters (game thread, except where noted).
std::atomic<bool> g_active{false};
unsigned g_far_peak = 0, g_second_peak = 0, g_second_draws = 0, g_exceptions = 0;  // aircraft in one pass, far draws in the busiest second
ULONGLONG g_second_start = 0;

// Scaling state. The frame is the one the pre-check last saw; the counters are game thread only.
std::atomic<unsigned> g_frame_now{0};
std::atomic<smart::Mode> g_scaled_mode{smart::Mode::Off};  // the mode of the last scaled draw
unsigned g_scaled_frame = 0, g_scaled_in_frame = 0, g_scaled_peak = 0, g_scaled_second = 0;
float g_scale_max = 1.0f, g_second_max = 1.0f, g_second_max_at = 0.0f, g_last_fov = 0.0f, g_last_w = 0.0f;
ULONGLONG g_scale_log_since = 0;

struct Current {
    const BYTE* model = nullptr;
    float s = 1.0f;
    float origin[3] = {0, 0, 0};
};
thread_local Current t_cur;

std::atomic<HMODULE> g_ao{nullptr};  // AircraftObject.dll when it is the expected build; looked up again at each flight end
std::atomic<ULONGLONG> g_ao_query{0};
std::atomic<bool> g_ao_bad{false};  // wrong build, logged once until the flight ends

/// <summary>Base of AircraftObject.dll when it is the expected build, else null. Looked up at most once a second until found.</summary>
const BYTE* aircraft_base() {
    HMODULE h = g_ao.load(std::memory_order_acquire);
    if (h) return reinterpret_cast<const BYTE*>(h);
    if (g_ao_bad.load(std::memory_order_relaxed)) return nullptr;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG last = g_ao_query.load(std::memory_order_relaxed);
    if (last != 0 && now - last < 1000) return nullptr;
    g_ao_query.store(now ? now : 1, std::memory_order_relaxed);
    h = GetModuleHandleW(L"AircraftObject.dll");
    if (!h) return nullptr;
    if (!is_expected_build(h, kAircraftTimestamp, kAircraftImageSize, "AircraftObject.dll")) {
        LOG("aircraft draw range: off (AircraftObject.dll is not the expected build)");
        g_ao_bad.store(true, std::memory_order_relaxed);
        return nullptr;
    }
    g_ao.store(h, std::memory_order_release);
    return reinterpret_cast<const BYTE*>(h);
}

/// <summary>True for the main view, false for the square mirror camera and when the camera cannot be read.</summary>
bool camera_is_main_view() {
    __try {
        const HMODULE gfx = g_gfx;
        const BYTE* cam = gfx ? *reinterpret_cast<BYTE* const*>(reinterpret_cast<const BYTE*>(gfx) + kCameraGlobal) : nullptr;
        if (!cam) return false;
        const int l = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport));
        const int t = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport + 4));
        const int r = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport + 8));
        const int b = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport + 12));
        return !smart::is_mirror_viewport(l, t, r, b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>LAZYSF2_PROBE_SMART_FORCE=<factor>: probe only, forces that factor on airframes past 1500 m. 0 when unset.</summary>
float forced_factor() {
    static const float f = [] {
        char buf[32] = {};
        if (!probe_output_dir() || GetEnvironmentVariableA("LAZYSF2_PROBE_SMART_FORCE", buf, sizeof(buf)) == 0) return 0.0f;
        const float v = static_cast<float>(std::atof(buf));
        if (!(v > 1.0f)) return 0.0f;
        LOG("smart scaling: probe forces factor %.2f past 1500 m", static_cast<double>(v));
        return v;
    }();
    return f;
}

/// <summary>The factor for a model: 1 for the mirror camera and on any read problem. Fills the distance, FOV and width it used.</summary>
float factor_for(const BYTE* model, smart::Mode mode, float& dist, float& fov, float& width) {
    __try {
        const HMODULE gfx = g_gfx;
        if (!gfx) return 1.0f;
        const BYTE* cam = *reinterpret_cast<BYTE* const*>(reinterpret_cast<const BYTE*>(gfx) + kCameraGlobal);
        if (!cam) return 1.0f;
        const float* p = reinterpret_cast<const float*>(model + kModelPos);
        dist = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        const int l = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport));
        const int t = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport + 4));
        const int r = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport + 8));
        const int b = draw_range::viewport_coord(*reinterpret_cast<const uint32_t*>(cam + kCamViewport + 12));
        if (smart::is_mirror_viewport(l, t, r, b)) return 1.0f;
        width = static_cast<float>(r - l);
        fov = *reinterpret_cast<const float*>(cam + kCamFov);
        return smart::scale_or_forced(forced_factor(), mode, dist, fov, width);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1.0f;
    }
}

bool begin_current(const BYTE* model, float s) {
    __try {
        const float* p = reinterpret_cast<const float*>(model + kModelPos);
        t_cur.origin[0] = p[0];
        t_cur.origin[1] = p[1];
        t_cur.origin[2] = p[2];
        t_cur.model = model;
        t_cur.s = s;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void note_scaled(unsigned frame, float s, float dist, float fov, float width) {
    if (frame != g_scaled_frame) {
        g_scaled_frame = frame;
        g_scaled_in_frame = 0;
    }
    g_scaled_peak = (std::max)(g_scaled_peak, ++g_scaled_in_frame);
    ++g_scaled_second;
    g_scale_max = (std::max)(g_scale_max, s);
    if (s > g_second_max) {
        g_second_max = s;
        g_second_max_at = dist;
    }
    g_last_fov = fov;
    g_last_w = width;
    if (!probe_output_dir()) return;
    const ULONGLONG now = GetTickCount64();
    if (g_scale_log_since == 0) g_scale_log_since = now;
    if (now - g_scale_log_since < 1000) return;
    LOG("smart scaling: %u scaled draws per second, max scale %.2f at %.0f m, FOV %.1f deg, %.0f px", g_scaled_second, static_cast<double>(g_second_max),
        static_cast<double>(g_second_max_at), static_cast<double>(g_last_fov), static_cast<double>(g_last_w));
    g_scaled_second = 0;
    g_second_max = 1.0f;
    g_second_max_at = 0.0f;
    g_scale_log_since = now;
}

void __fastcall h_ModelDraw(void* model) {
    const smart::Mode mode = config::smart_scaling();
    if (mode == smart::Mode::Off) {
        o_ModelDraw(model);
        return;
    }
    const unsigned frame = g_frame_now.load(std::memory_order_relaxed);
    AcquireSRWLockShared(&g_lock);
    const bool aircraft = g_set.contains(model, frame);
    ReleaseSRWLockShared(&g_lock);
    if (!aircraft) {
        o_ModelDraw(model);
        return;
    }
    float dist = 0.0f, fov = 0.0f, width = 0.0f;
    const float s = factor_for(static_cast<const BYTE*>(model), mode, dist, fov, width);
    const Current saved = t_cur;
    if (s > 1.0f && begin_current(static_cast<const BYTE*>(model), s)) {
        note_scaled(frame, s, dist, fov, width);
        g_scaled_mode.store(mode, std::memory_order_relaxed);
        __try {
            o_ModelDraw(model);
        } __finally {
            t_cur = saved;
        }
    } else {
        o_ModelDraw(model);
    }
}

void restore_radius(float* radius, float value) {
    __try {
        *radius = value;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

int __fastcall h_MeshSubmit(void* self, void* edx, void* mesh, float* pos, float* rot, int a4, int a5, int a6) {
    const float s = t_cur.s;
    if (!t_cur.model || s <= 1.0f || !mesh || !pos || !rot) return o_MeshSubmit(self, edx, mesh, pos, rot, a4, a5, a6);
    // The renderer queues the pos and rot pointers and reads them at the frame's draw, so the scaled copies must outlive
    // the call: a ring far larger than one frame's scaled meshes (game thread only).
    static float ring[65536][12];
    static volatile LONG ring_next = 0;
    float* const slot = ring[static_cast<unsigned>(InterlockedIncrement(&ring_next)) & 0xffff];
    float* radius = nullptr;
    float old_radius = 0.0f;
    __try {
        smart::scale_about(t_cur.origin, pos, s, slot);
        smart::scale_rotation(rot, s, slot + 3);
        radius = reinterpret_cast<float*>(static_cast<BYTE*>(mesh) + kMeshRadius);
        old_radius = *radius;
        *radius = old_radius * s;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return o_MeshSubmit(self, edx, mesh, pos, rot, a4, a5, a6);
    }
    int r = 0;
    __try {
        r = o_MeshSubmit(self, edx, mesh, slot, slot + 3, a4, a5, a6);
    } __finally {
        restore_radius(radius, old_radius);
    }
    return r;
}

}  // namespace

void smart_note_precheck(const void* model, const void* ret, float d2, float fg_far, unsigned frame) {
    g_frame_now.store(frame, std::memory_order_relaxed);
    if (!config::aircraft_draw_range_extended() && config::smart_scaling() == smart::Mode::Off) return;
    const BYTE* ao = aircraft_base();
    if (!ao || reinterpret_cast<uintptr_t>(ret) - reinterpret_cast<uintptr_t>(ao) != kAirframeCaller) return;
    g_active.store(true, std::memory_order_relaxed);
    AcquireSRWLockExclusive(&g_lock);
    g_set.note(model, frame);
    if (config::aircraft_draw_range_extended() && smart::range_for(true, d2, fg_far) == smart::Range::Far) g_far.add(model, frame);
    ReleaseSRWLockExclusive(&g_lock);
}

int smart_precheck_override(const void* model, float d2, float fg_far, unsigned frame) {
    if (!config::aircraft_draw_range_extended()) return -1;
    const smart::Range r = smart::range_for(true, d2, fg_far);
    if (r != smart::Range::Foreground && r != smart::Range::Far) return -1;
    AcquireSRWLockShared(&g_lock);
    const bool aircraft = g_set.contains(model, frame);
    ReleaseSRWLockShared(&g_lock);
    return aircraft ? 1 : -1;
}

bool smart_lod_override(void* model, unsigned frame) {
    if (!config::aircraft_draw_range_extended()) return false;
    AcquireSRWLockShared(&g_lock);
    const bool aircraft = g_set.contains(model, frame);
    ReleaseSRWLockShared(&g_lock);
    if (!aircraft) return false;
    __try {
        BYTE* m = static_cast<BYTE*>(model);
        const short lods = *reinterpret_cast<const short*>(m + kModelLodCount);
        const float* p = reinterpret_cast<const float*>(m + kModelPos);
        const float d2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
        if (*reinterpret_cast<const short*>(m + kModelLod) != -1 || lods <= 0 || smart::range_for(true, d2, 0.0f) == smart::Range::Out) return false;
        *reinterpret_cast<short*>(m + kModelLod) = static_cast<short>(lods - 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void smart_background_draw(unsigned frame) {
    if (!config::aircraft_draw_range_extended()) {
        AcquireSRWLockExclusive(&g_lock);
        g_far.clear();
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    const HMODULE gfx = g_gfx;
    if (!gfx || !camera_is_main_view()) return;  // the mirror's pass keeps the list for the main view
    const void* models[64];
    size_t n = 0;
    AcquireSRWLockExclusive(&g_lock);
    for (size_t i = 0; i < g_far.size(); ++i)
        if (g_far.fresh(i, frame) && g_set.contains(g_far.at(i), frame)) models[n++] = g_far.at(i);
    g_far.clear();
    ReleaseSRWLockExclusive(&g_lock);
    if (n == 0) return;
    g_frame_now.store(frame, std::memory_order_relaxed);
    // Called through the address so the model draw hook (smart scaling) applies.
    const auto draw = reinterpret_cast<ModelDraw_t>(at_rva(gfx, kModelDrawRva));
    unsigned drawn = 0;
    for (size_t i = 0; i < n; ++i) {
        __try {
            draw(const_cast<void*>(models[i]));
            ++drawn;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ++g_exceptions;
        }
    }
    const ULONGLONG now = GetTickCount64();
    if (now - g_second_start >= 1000) {
        g_second_peak = (std::max)(g_second_peak, g_second_draws);
        g_second_draws = 0;
        g_second_start = now;
    }
    g_second_draws += drawn;
    g_far_peak = (std::max)(g_far_peak, static_cast<unsigned>(n));
}

void smart_flight_end() {
    g_second_peak = (std::max)(g_second_peak, g_second_draws);
    if (g_active.exchange(false) && config::aircraft_draw_range_extended())
        LOG("aircraft draw range: extended, %u aircraft, far draws peak %u per second, exceptions %u", g_far_peak, g_second_peak, g_exceptions);
    g_far_peak = g_second_peak = g_second_draws = g_exceptions = 0;
    g_second_start = 0;
    if (g_scaled_peak > 0) {
        static constexpr const char* kNames[] = {"Off", "On", "On, not up close"};
        LOG("smart scaling: %s, %u aircraft scaled, max scale %.2f", kNames[static_cast<int>(g_scaled_mode.load())], g_scaled_peak,
            static_cast<double>(g_scale_max));
    }
    g_scaled_frame = g_scaled_in_frame = g_scaled_peak = g_scaled_second = 0;
    g_scale_max = g_second_max = 1.0f;
    g_second_max_at = 0.0f;
    g_scale_log_since = 0;
    g_ao.store(nullptr, std::memory_order_release);
    g_ao_query.store(0, std::memory_order_relaxed);
    g_ao_bad.store(false, std::memory_order_relaxed);
    // Pointers noted in this flight must not outlive its models.
    AcquireSRWLockExclusive(&g_lock);
    g_far.clear();
    g_set.clear();
    ReleaseSRWLockExclusive(&g_lock);
}

int smart_create_gfx_hooks(HMODULE gfx) {
    MH_STATUS s = MH_CreateHook(at_rva(gfx, kModelDrawRva), reinterpret_cast<void*>(&h_ModelDraw), reinterpret_cast<void**>(&o_ModelDraw));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kMeshSubmitRva), reinterpret_cast<void*>(&h_MeshSubmit), reinterpret_cast<void**>(&o_MeshSubmit));
    if (s == MH_OK) g_gfx = gfx;
    LOG("smart scaling: hooks GraphicsEngineDX10.dll+0x%x/+0x%x created: %s", kModelDrawRva, kMeshSubmitRva, MH_StatusToString(s));
    return static_cast<int>(s);
}

void smart_queue_gfx_hooks(HMODULE gfx) {
    MH_QueueEnableHook(at_rva(gfx, kModelDrawRva));
    MH_QueueEnableHook(at_rva(gfx, kMeshSubmitRva));
}

void smart_remove_gfx_hooks(HMODULE gfx) {
    MH_RemoveHook(at_rva(gfx, kModelDrawRva));  // MH_ERROR_NOT_CREATED is expected
    MH_RemoveHook(at_rva(gfx, kMeshSubmitRva));
    g_gfx = nullptr;
}

}  // namespace LazyWorks::SF2Patch::hooks
