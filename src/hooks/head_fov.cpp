// Head tracking cockpit FOV: writes the player's FOV range, default and follow speed into the cockpit view definition
// each flight load, and (with a head tracker driving the zoom) remaps the lean target for the dead zone and the player's
// maximum. Hooks ViewManager.dll at fixed RVAs. See lazy-sf2-recon: recon-notes §45.
#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cwchar>

#include "config.h"
#include "hooks/head_fov_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace hf = head_fov;

constexpr DWORD kViewTimestamp = 0x51d21fa0, kViewImageSize = 0x3b000;
constexpr DWORD kLoadRva = 0x27d0;  // view list load: thiscall(vmg, const wchar_t* name), once per flight load
constexpr DWORD kFovRva = 0x9b50;   // view FOV update: thiscall(view, float dt), last step of the view update

// View manager.
constexpr int kVmgCount = 0x3c;   // int: definitions loaded (not +0x38, a stale fill cursor)
constexpr int kVmgTable = 0x40;   // definition array
constexpr int kDefStride = 0x90;
// View definition.
constexpr int kDefName = 0x00;    // wchar_t* ViewClassName
constexpr int kDefRate = 0x50;    // float, FOV rate
constexpr int kDefFlags = 0x24;
constexpr int kDefFov = 0x6c, kDefMin = 0x70, kDefMax = 0x74;
constexpr uint32_t kFlagTrackerAbsolute = 0x2000000;
// View object.
constexpr int kViewDef = 0x0c;
constexpr int kTracker = 0xe4;      // int, non-zero when a head tracker exists
constexpr int kZoomFromTracker = 0xea;  // short, 1 = the tracker sets the target FOV
constexpr int kTargetFov = 0xb4;    // float

using Load_t = int(__fastcall*)(void* vmg, void* edx, const wchar_t* name);
using Fov_t = void(__fastcall*)(void* view, void* edx, float dt);
Load_t o_Load = nullptr;
Fov_t o_Fov = nullptr;

SRWLOCK g_install_lock = SRWLOCK_INIT;
HMODULE g_view_dll = nullptr;  // image our (created) hooks belong to
HMODULE g_bad_base = nullptr;  // image already found unusable (checked once)

// What the last flight load wrote. Both detours run on the game thread, so these are plain variables.
void* g_def = nullptr;  // the cockpit definition, null = stock
hf::Settings g_settings{};
hf::Definition g_written{};
float g_user_max_game = 0.0f;

template <typename T>
T& at(void* p, int offset) {
    return *reinterpret_cast<T*>(static_cast<BYTE*>(p) + offset);
}

// The cockpit definition in the table, or null. A bad table (SEH) counts as none.
BYTE* find_cockpit_def(void* vmg) {
    __try {
        BYTE* table = at<BYTE*>(vmg, kVmgTable);
        const int count = at<int>(vmg, kVmgCount);
        if (!table || count <= 0 || count > 256) return nullptr;
        for (int i = 0; i < count; ++i) {
            BYTE* def = table + static_cast<size_t>(i) * kDefStride;
            const wchar_t* name = at<const wchar_t*>(def, kDefName);
            if (name && (at<uint32_t>(def, kDefFlags) & kFlagTrackerAbsolute) != 0 && _wcsicmp(name, L"CockpitViewClass") == 0)
                return def;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

bool write_definition(BYTE* def, const hf::Definition& d) {
    __try {
        at<float>(def, kDefFov) = d.fov;
        at<float>(def, kDefMin) = d.min;
        at<float>(def, kDefMax) = d.max;
        at<float>(def, kDefRate) = d.rate;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void apply_to_flight(void* vmg) {
    g_def = nullptr;
    BYTE* def = find_cockpit_def(vmg);
    if (!def) {
        LOG("head fov: no cockpit view definition found; cockpit view stock");
        return;
    }
    const auto s = config::head_fov();
    if (!s) {
        LOG("head fov: settings not set; cockpit view stock");
        return;
    }
    config::refresh_aspect_ratio();
    const double aspect = config::aspect_ratio();
    const hf::Definition d = hf::definition(*s, aspect);
    if (!write_definition(def, d)) {
        LOG("head fov: cockpit view definition not writable; cockpit view stock");
        return;
    }
    g_settings = *s;
    g_written = d;
    g_user_max_game = static_cast<float>(hf::screen_to_game(s->max_deg, aspect));
    g_def = def;
    LOG("head fov: cockpit view set: min %d default %d max %d (game %.1f/%.1f/%.1f, rate %.0f)", s->min_deg, s->default_deg,
        s->max_deg, d.min, d.fov, d.max, d.rate);
}

int __fastcall h_Load(void* vmg, void* edx, const wchar_t* name) {
    const int r = o_Load(vmg, edx, name);
    apply_to_flight(vmg);  // the table is rebuilt each load: redo it
    return r;
}

// Cockpit view with a tracker driving the zoom: remap the stock target (written this frame, before this call) for the
// dead zone and the player's maximum. The original's clamp and smoothing then still apply.
void remap_view_target(void* view) {
    __try {
        if (at<void*>(view, kViewDef) != g_def || at<int>(view, kTracker) == 0 || at<short>(view, kZoomFromTracker) != 1) return;
        float& target = at<float>(view, kTargetFov);
        target = hf::remap_target(target, g_written, g_user_max_game, g_settings.dead_zone);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall h_Fov(void* view, void* edx, float dt) {
    if (g_def && view) remap_view_target(view);
    o_Fov(view, edx, dt);
}

constexpr DWORD kRvas[] = {kLoadRva, kFovRva};

void remove_hooks(HMODULE base) {
    for (DWORD rva : kRvas) {
        MH_STATUS s = MH_RemoveHook(at_rva(base, rva));
        (void)s;  // MH_ERROR_NOT_CREATED is expected
    }
}

bool still_loaded(HMODULE base) {
    HMODULE h = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(base), &h) &&
           h == base && GetModuleHandleW(L"ViewManager.dll") == base;
}

// Creates and enables both hooks together. False (and nothing left behind) if any step fails.
bool install_hooks(HMODULE vm) {
    remove_hooks(vm);  // entries left by an earlier image at this base
    MH_STATUS s = MH_CreateHook(at_rva(vm, kLoadRva), reinterpret_cast<void*>(&h_Load), reinterpret_cast<void**>(&o_Load));
    if (s == MH_OK) s = MH_CreateHook(at_rva(vm, kFovRva), reinterpret_cast<void*>(&h_Fov), reinterpret_cast<void**>(&o_Fov));
    if (s == MH_OK) {
        for (DWORD rva : kRvas) {
            MH_STATUS q = MH_QueueEnableHook(at_rva(vm, rva));
            (void)q;  // reported by MH_ApplyQueued
        }
        s = MH_ApplyQueued();
    }
    LOG("head fov: hooks at ViewManager.dll+0x27d0/+0x9b50: %s", MH_StatusToString(s));
    if (s != MH_OK) remove_hooks(vm);
    return s == MH_OK;
}

}  // namespace

// Module watch (maybe under the loader lock): reads nothing from the settings.
void head_fov_on_modules_loaded() {
    HMODULE vm = GetModuleHandleW(L"ViewManager.dll");
    if (!vm) return;
    AcquireSRWLockExclusive(&g_install_lock);
    do {
        if (vm == g_bad_base) break;
        const bool build_ok = is_expected_build(vm, kViewTimestamp, kViewImageSize, "ViewManager.dll");
        // Hooked already: the entry still holds our jump. Else the image was freed and loaded again at the same base.
        const auto* entry = static_cast<const BYTE*>(at_rva(vm, kLoadRva));
        const bool reloaded_here = vm == g_view_dll && build_ok && *entry != 0xE9;
        if (vm == g_view_dll && !reloaded_here) break;
        if (g_view_dll) {
            // MinHook restores the original bytes on removal: only while the old image is still this verified DLL.
            if (build_ok && still_loaded(g_view_dll)) remove_hooks(g_view_dll);
            else LOG("head fov: ViewManager.dll image gone; its hooks are dropped");
            g_view_dll = nullptr;
            g_def = nullptr;
        }
        if (!build_ok || !install_hooks(vm)) {
            g_bad_base = vm;
            LOG("head fov: unavailable (%s)", build_ok ? "hooks not created" : "ViewManager.dll not recognised");
            break;
        }
        g_view_dll = vm;
    } while (false);
    ReleaseSRWLockExclusive(&g_install_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
