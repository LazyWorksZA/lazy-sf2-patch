#pragma once
// The world walker: reads ground objects, vehicles, ships, flares and chaff (and tracer rounds) from the object
// manager's group table, for the Tacview recorder. Game thread only. Fixed RVAs, July 2013 build only.
// See lazy-sf2-recon: recon-notes §20.
#include <cstddef>
#include <cstdint>
#include <string>

#include "acmi/live_objects.h"
#include "acmi/tacview_core.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The most records one world_walk_run() can produce.</summary>
constexpr size_t kWorldWalkMaxRecords = 4096 + 256 + 256 + 128;

/// <summary>
/// A recording starts: checks the build stamps of ObjectManager and the class DLLs and forgets everything from the
/// last flight (object pointers are per flight). Allocates the per-slot state. False if the walker stays off.
/// </summary>
bool world_walk_start();
/// <summary>
/// Reads the classes that are due at game time t into out (at most cap records, see kWorldWalkMaxRecords). Returns the
/// record count; *series_mask names the series the records list completely (0: nothing was walked, write no frame).
/// Does no allocation, I/O or logging in the walk loops.
/// </summary>
size_t world_walk_run(double t, acmi::TacviewRec* out, size_t cap, uint8_t* series_mask);
/// <summary>
/// The frame built from these records could not be written (ring full): keeps its Destroyed markers for the next
/// frame that lists the ground series. Beyond a small fixed number they are dropped and counted.
/// </summary>
void world_walk_frame_dropped(const acmi::TacviewRec* recs, size_t n);
/// <summary>
/// Developer snapshot, game thread only: appends a text summary of the ObjectManager group table (per group: name,
/// count, capacity, slots in use, active) and each live object (group, slot, class, vtable, position and type name for
/// the ground, vehicle and ship classes) to out. Independent of a recording; checks the module builds itself.
/// </summary>
void world_walk_summary(std::string& out);
/// <summary>The recording ended: logs the summary once.</summary>
void world_walk_stop();

/// <summary>
/// The mission's player object id (MSN slot 37: group in the top byte, slot in the low 24 bits; 0xffffffff = none), for
/// LiveAircraft::is_player. The caller reads it; world_walk_start() resets it to none.
/// </summary>
void world_walk_set_player_id(uint32_t id);
/// <summary>
/// The WEAPON_IN_FLIGHT flag mask (OBJ slot 11 by name). Default is the stock 0x80000; world_walk_start() restores it.
/// </summary>
void world_walk_set_weapon_in_flight_mask(uint32_t mask);
/// <summary>
/// Game thread, during a tick: the live aircraft (at most min(cap, 256)). seq comes from ObjectIds (stable while the same
/// object stays in its slot, never reused in a flight), is_player from world_walk_set_player_id, created_ms is 0. The
/// name and type_name strings live in static storage, valid until the next call. Needs the AircraftObject and
/// ObjectManager builds (checked by world_walk_start). No allocation in the read loop.
/// </summary>
size_t world_walk_aircraft(acmi::LiveAircraft* out, size_t cap);
/// <summary>
/// As world_walk_aircraft, for missiles, bombs and rockets in flight (WEAPON_IN_FLIGHT set; pylon stores skipped).
/// parent_seq is the shooter's aircraft seq (same ids as world_walk_aircraft), 0 if none or not a live aircraft. Call
/// world_walk_aircraft first in the same sample so a shooter's id is the one it is listed under.
/// </summary>
size_t world_walk_weapons(acmi::LiveWeapon* out, size_t cap);
/// <summary>
/// Ends a sample of the two walks above: calls gone(id, ctx) once for each object id (aircraft or weapon) not seen
/// since the last call, so the recorder can remove it. If a walk could not read its group this sample, the call reports nothing and keeps every id, so the objects return under the same ids. Run both walks every sample, or the missed class is reported gone.
/// </summary>
void world_walk_end_sample(void (*gone)(uint64_t id, void* ctx), void* ctx);

}  // namespace LazyWorks::SF2Patch::hooks
