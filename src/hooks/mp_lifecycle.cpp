#include "hooks/mp_lifecycle.h"

#include "hooks/hooks.h"
#include "hooks/mod_screen.h"
#include "log.h"
#include "net/module_thread.h"

namespace LazyWorks::SF2Patch::hooks {

void mp_begin() { world_install(); }

void mp_on_modules_loaded() {
    lobby_flow_on_modules_loaded();    // MenuSystem.dll: the screen open and ini loader detours (and the SingleMission filter)
    loadout_on_modules_loaded();       // SingleMission.dll: the Loadout screen's exit
    remote_wheels_on_modules_loaded();  // AircraftObject.dll: remote jets see the ground
    aircraft_track_on_modules_loaded();  // hooks only while a lobby session is open
    weapon_track_on_modules_loaded();  // MissileObject.dll: same rule
    host_exit_on_modules_loaded();     // FlightEngine.dll: the lobby host's Esc asks twice while pilots fly
    host_difficulty_on_modules_loaded();  // FlightEngine.dll: a pilot's own difficulty comes back at the flight unload
    world_on_modules_loaded();         // developer world tooling and the shared world
}

void mp_end() {
    // The session first: its threads are joined (stop() joins them, never under the loader lock), the pilot's own difficulty is back,
    // the world session is over, the trackers are removed and the session's pin is dropped.
    net_session_close();
    host_difficulty_restore("exit");  // no session, but a swap may still be active
    // Whatever a lobby screen or popup still holds in the game.
    lobby_screens_end();
    mod_screen::end();
    // Nothing may call into this image from the sim any more.
    sim_clear_callbacks();
    handover_callbacks_cleared();
    // The only wait of ExitDLL, on the game thread: the mission-fetch leave takes up to 600 ms. Workers hold their own module reference, so
    // a slower one is no danger to the image; but then the objects it may still use are left for the next session instead of freed.
    if (module_thread::wait_idle(700)) {
        host_free_objects();
        client_free_objects();
        world_free_streams();
    } else {
        LOG("multiplayer: a worker is still running; its objects are kept");
    }
    // The removal of the hooks (ExitDLL's unload steps) makes the "installed" markers of these files lie.
    host_difficulty_forget_hooks();
    LOG("multiplayer: ended");
}

}  // namespace LazyWorks::SF2Patch::hooks
