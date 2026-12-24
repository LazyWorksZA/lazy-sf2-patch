// The player's own cockpit look (head yaw and pitch), read from ViewManager.dll's view manager object with no hook:
// its static instance (ViewManager.dll +0x35700, also kept in the global at +0x356e0 while the module is initialised)
// holds the current view at +0x20. Used by the multiplayer jet frames (world_sync.cpp). Game thread only: it is called
// from the simulation step callbacks, the thread that also runs the view update. See lazy-sf2-recon:
// kb/netcode-dll-seams.md R2.
#include <windows.h>

#include <cstdint>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/pilot_look_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace pl = pilot_look;

constexpr DWORD kVmgGlobalRva = 0x356e0;  // pointer to the view manager object, null outside InitDLL..ExitDLL
constexpr DWORD kVmgInstanceRva = 0x35700;
constexpr int kVmgCurrentView = 0x20;
constexpr int kViewDef = 0x0c;      // view definition*
constexpr int kViewObjectId = 0x1c;  // viewed object id
constexpr int kViewPitch = 0xd8;    // float rad, smoothed seat-relative (yaw follows at +0xdc, positive left)
constexpr int kViewYaw = 0xdc;
constexpr int kDefInsideView = 0x20;  // short
constexpr int kDefYawControl = 0x10;  // int, -1 = the view has no yaw control
constexpr int kDefFlags = 0x24;
constexpr uint32_t kFlagSnapView = 0x2;
constexpr size_t kPlayerObjectId = 0x08;  // aircraft object: its object id (the view's +0x1c names it)

template <typename T>
T field(const void* p, int offset) {
    return *reinterpret_cast<const T*>(static_cast<const BYTE*>(p) + offset);
}

HMODULE g_checked = nullptr;  // the ViewManager.dll image already judged (once, so a bad build logs once)
bool g_checked_ok = false;

/// <summary>The verified ViewManager.dll, or null.</summary>
HMODULE view_module() {
    HMODULE vm = GetModuleHandleW(L"ViewManager.dll");
    if (!vm) return nullptr;
    if (vm != g_checked) {
        g_checked = vm;
        g_checked_ok = is_expected_build(vm, pl::kViewTimestamp, pl::kViewImageSize, "ViewManager.dll");
    }
    return g_checked_ok ? vm : nullptr;
}

/// <summary>One read of the current view, every pointer under SEH. False when there is no usable look right now.</summary>
bool read_current(HMODULE vm, const void* player, float* yaw, float* pitch) {
    __try {
        const void* const* global = static_cast<const void* const*>(at_rva(vm, kVmgGlobalRva));
        const void* const vmg = *global;
        if (vmg != at_rva(vm, kVmgInstanceRva)) return false;
        const void* const view = field<const void*>(vmg, kVmgCurrentView);
        if (!view || !pl::view_vtable_ok(reinterpret_cast<uintptr_t>(vm), field<uintptr_t>(view, 0))) return false;
        const BYTE* const def = field<const BYTE*>(view, kViewDef);
        if (!def) return false;
        const bool applies = field<short>(def, kDefInsideView) != 0 && (field<uint32_t>(def, kDefFlags) & kFlagSnapView) == 0 &&
                             field<int>(def, kDefYawControl) != -1;
        const float y = field<float>(view, kViewYaw), p = field<float>(view, kViewPitch);
        if (!pl::look_accept(applies, field<uint32_t>(view, kViewObjectId), field<uint32_t>(player, static_cast<int>(kPlayerObjectId)), y, p))
            return false;
        *yaw = y;
        *pitch = p;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t g_epoch = 0xffffffffu;  // the flight (player epoch) the cache and the log line belong to
bool g_logged = false;
float g_yaw = 0, g_pitch = 0;
ULONGLONG g_at = 0;

}  // namespace

bool pilot_look_read(void* player, float* yaw, float* pitch) {
    if (g_epoch != sim_player_epoch()) {
        g_epoch = sim_player_epoch();
        g_logged = false;
        g_at = 0;
    }
    HMODULE vm = player ? view_module() : nullptr;
    float y = 0, p = 0;
    const ULONGLONG now = GetTickCount64();
    if (vm && read_current(vm, player, &y, &p)) {
        g_yaw = y;
        g_pitch = p;
        g_at = now;
        if (!g_logged) {
            g_logged = true;
            LOG("pilot head: first look read from the view manager this flight (yaw %.1f, pitch %.1f degrees)", y * 57.29578f,
                p * 57.29578f);
        }
    } else if (!pl::cache_usable(now, g_at)) {
        return false;
    }
    *yaw = g_yaw;
    *pitch = g_pitch;
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
