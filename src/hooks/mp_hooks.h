#pragma once
// The one door through which the multiplayer files, the trackers included (LAZYSF2_MP_SOURCES), make
// and remove hooks and guard their detours. They never call MinHook themselves: the netcode DLL implements this with its HookTable
// (mp_hooks_netdll.cpp).
// tools/test/test_mp_hooks.py checks that this stays so.
#include <windows.h>

#include "netdll/netdll_internal.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Whether a hook was made, and the library's own words for the log of a caller that logs it itself.</summary>
struct HookResult {
    bool ok;
    const char* status;
};

/// <summary>
/// Creates and enables a hook and logs "hook <what> at <target>: <status>". module is the file name of the image that holds the
/// target ("MenuSystem.dll") and base its base address now, so the owner can tell later whether that image is still the one.
/// </summary>
bool mp_hook_create(const wchar_t* module, const void* base, void* target, void* detour, void** original, const char* what);

/// <summary>Like mp_hook_create, but logs nothing: the caller reports the result.</summary>
HookResult mp_hook_create_quiet(const wchar_t* module, const void* base, void* target, void* detour, void** original);

/// <summary>
/// Removes a hook left by an earlier image at this base, or by an earlier call; no log, and no error if there is none.
/// base is the base the hook was made in (the module watch's record), which may differ from the module's base now.
/// </summary>
void mp_hook_remove(const wchar_t* module, const void* base, void* target);

/// <summary>The detour guard: a HookGuard on the DLL's counter, which its unload rule reads (entries and frames in flight) and ExitDLL closes.</summary>
using DetourGuard = netdll::CounterDetourGuard<netdll::g_counter>;

}  // namespace LazyWorks::SF2Patch::hooks
