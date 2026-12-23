#pragma once
// The multiplayer group's life in the netcode DLL: what InitDLL starts and what ExitDLL ends (ticket 05, step 15c).
// winmm.dll never calls these: it runs the same code for the whole process.

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// Everything InitDLL does for multiplayer that is not a handler registration: reads the LAZYSF2_WORLD_* switches (world_install).
/// Safe a second time in the same image (a second visit before the deferred unmap); never DllMain or the loader lock.
/// </summary>
void mp_begin();

/// <summary>
/// The module-load handler of multiplayer: the hook installers of every multiplayer file, each of which checks its own module and
/// whether its hook is already there. Called for every game module of the netcode DLL's list, from the notification (under the
/// loader lock: no shell, no COM, nothing that waits) and from the scan in InitDLL.
/// </summary>
void mp_on_modules_loaded();

/// <summary>
/// Ends multiplayer completely, on the game thread, from ExitDLL, with the DLL's detours already passing through. In order: closes
/// an open session with joins (never under the loader lock; gives the pilot's own difficulty back; removes the trackers; drops the
/// session pin), closes open lobby screens and popups and gives their menu services back, clears the step and clock callbacks, waits
/// for the DLL's own workers, then frees the objects kept for the next session (host, client, world streams) and forgets the hook
/// markers that the removal of the hooks makes stale. Safe with no session and when called twice; multiplayer can start again in the
/// same image afterwards.
/// </summary>
void mp_end();

}  // namespace LazyWorks::SF2Patch::hooks
