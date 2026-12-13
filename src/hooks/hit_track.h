#pragma once
// Aircraft damage for the Tacview recorder: reads each live aircraft's damage a few times a second, diffs it against
// the last reading and fills hit records (TacviewRec::kHit). Game thread only. See lazy-sf2-recon: recon-notes §20.
#include <cstddef>
#include <cstdint>

#include "acmi/hit_events.h"
#include "acmi/tacview_core.h"

namespace LazyWorks::SF2Patch::hooks {

struct LiveAircraft;

/// <summary>
/// One aircraft's damage: parts (damaged, lost), engines, fuel tanks and fixed guns (dead), fire, pilot, last attacker.
/// SEH-guarded, no allocation, no logging. False if obj or ao is null or the object is not readable.
/// </summary>
bool read_damage_snap(const void* obj, uintptr_t ao, acmi::DamageSnap* out);

/// <summary>A recording starts: forgets the snapshots kept from the last one.</summary>
void hit_track_reset();
/// <summary>
/// Reads the damage of the live (active) aircraft in list into a fixed array (at most 256). Meant for the aircraft
/// table's lock: no allocation, I/O or logging.
/// </summary>
void hit_track_sample(const LiveAircraft* list, size_t n, uintptr_t ao);
/// <summary>
/// After the locks: diffs the last sample against the snapshots kept per aircraft, and fills hit records at game time t
/// (at most cap). Returns their count; 0 when no sample was taken since the last flush. Aircraft that were not in the
/// sample are forgotten.
/// </summary>
size_t hit_track_flush(double t, acmi::TacviewRec* out, size_t cap);

}  // namespace LazyWorks::SF2Patch::hooks
