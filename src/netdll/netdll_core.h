#pragma once
// The netcode DLL's body: what InitDLL and ExitDLL do once the build is known to be the game's. Separate from the exports so that the test DLL
// runs exactly this code.
namespace LazyWorks::SF2Patch::netdll {

/// <summary>
/// InitDLL's work: the handlers, the module-load notification, the scan of the modules that are loaded already, the lobby archive.
/// system is the game's service registry (null in a test). multiplayer switches on the multiplayer group (enable_multiplayer); until
/// the switch of ticket 05 (step 15c-2) the exported InitDLL passes false. False: refused (a detour of an earlier visit is still running).
/// </summary>
bool core_init(void* system, bool multiplayer);

/// <summary>ExitDLL's work. With multiplayer on, ends it completely first (hooks/mp_lifecycle.h), then the unload rules of netdll_unload.h.</summary>
void core_exit();

/// <summary>LazySF2NetSessionLive's work: 1 if a multiplayer session is live (net_session_active), else 0. Any thread, also during ExitDLL.</summary>
int core_session_live();

/// <summary>The multiplayer group's side of core_init, in one place: its module handlers, the world switches, the lobby's menu code and popups.</summary>
void enable_multiplayer();
/// <summary>True between enable_multiplayer() and the next core_exit().</summary>
bool multiplayer_enabled();

}  // namespace LazyWorks::SF2Patch::netdll
