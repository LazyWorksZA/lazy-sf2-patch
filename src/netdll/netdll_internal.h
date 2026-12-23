#pragma once
// The netcode DLL's own singletons, defined in netdll_state.cpp, for its other source files (the menu-code exports).
#include "netdll_modules.h"
#include "netdll_unload.h"

namespace LazyWorks::SF2Patch::netdll {
/// <summary>The DLL's one counter: the unloader, every export and (through hooks/mp_hooks.h) every multiplayer detour use it.</summary>
extern HookCounter g_counter;
HookCounter& counter();
/// <summary>The DLL's one hook table (MinHook behind it): the multiplayer hooks and the trial hook go through it.</summary>
HookTable& hook_table();
/// <summary>Lets go of the system winmm.dll that ENet's clock uses (after the ENet threads are joined; the next ENet call loads it again).</summary>
void release_enet_winmm();
Unloader& unloader();
}  // namespace LazyWorks::SF2Patch::netdll
