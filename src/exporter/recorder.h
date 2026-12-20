#pragma once
// The Tacview recorder inside the exporter DLL (recorder.cpp). Game thread only: the exporter's flight start, end and tick.
#include <cstdint>

namespace LazyWorks::SF2Patch::exporter {

/// <summary>
/// A flight starts (EXP SetActive 1). Reads Options.ini [OtherOptions] TacviewRecording; the recording itself starts at
/// the first tick. A recording still open from an earlier flight is closed first.
/// </summary>
/// <param name="weapon_in_flight_mask">The WEAPON_IN_FLIGHT flag mask (OBJ slot 11 by name).</param>
/// <returns>True if Tacview Recording is on for this flight.</returns>
bool recorder_flight_start(uint32_t weapon_in_flight_mask);
/// <summary>The flight ends (EXP SetActive 0): writes the final frame at game time t and closes. A no-op without a start.</summary>
void recorder_flight_end(double t);
/// <summary>
/// One EXP tick: walks the world every tick and writes frames at the recorder's own rate by game time t (seconds on the
/// mission clock). player_id is the mission's player object id, 0xffffffff for none.
/// </summary>
void recorder_tick(double t, uint32_t player_id);
/// <summary>Developer probe: the next tick sets the nearest watched structure to destroyed (see destroy_nearest).</summary>
void recorder_request_destroy_test();
/// <summary>The DLL unloads: closes the recording and stops the export and zip threads.</summary>
void recorder_shutdown();

}  // namespace LazyWorks::SF2Patch::exporter
