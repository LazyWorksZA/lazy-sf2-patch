#pragma once
#include <cstdint>

#include "hooks/world_logic.h"

// How a structure or base object shows the damage the host streams. No game access: see world_sync.cpp.

namespace LazyWorks::SF2Patch::hooks {

enum class PlacedShow { Nothing, Refresh, DestroyObject, DestroyBuilding };

/// <summary>The game's id of a structure: its target area and its place in the area's list.</summary>
inline uint32_t placed_id(uint16_t area, uint16_t index) { return 0x40000000u | static_cast<uint32_t>(index) << 16 | area; }

/// <returns>False, writing nothing, if id is not a structure's.</returns>
inline bool placed_id_split(uint32_t id, uint16_t* area, uint16_t* index) {
    if (!(id & 0x40000000u)) return false;
    *area = static_cast<uint16_t>(id);
    *index = static_cast<uint16_t>(id >> 16 & 0x3fff);
    return true;
}

/// <param name="now">The record's damage here, 0..100.</param>
/// <param name="value">The host's damage, which always wins.</param>
/// <param name="live">The record has a live object (a base's gun, SAM, radar or parked aircraft).</param>
/// <param name="snapshot">State from before we joined: shown without an explosion.</param>
inline PlacedShow placed_show(int now, int value, bool live, bool snapshot) {
    if (now == value) return PlacedShow::Nothing;
    if (value < 100) return PlacedShow::Refresh;
    if (live) return PlacedShow::DestroyObject;
    return snapshot ? PlacedShow::Refresh : PlacedShow::DestroyBuilding;
}

/// <summary>What placed_apply did, for the log.</summary>
enum class PlacedShown { Nothing, Refreshed, Destroyed, ObjectDestroyed, Written, NotShown };

/// <summary>Makes the calls for show, in order. A record keeps a pointer to its live object, and the game never clears it
/// once the damage is 100, so it is cleared before 100 is written, and neither happens unless the object was destroyed.</summary>
/// <param name="s">bool write_damage(int), refresh(), destroy_building(), destroy_object(), clear_object().</param>
template <class Structure>
PlacedShown placed_apply(PlacedShow show, int value, bool live, Structure& s) {
    if (show == PlacedShow::Nothing) return PlacedShown::Nothing;
    if (show == PlacedShow::Refresh) {
        if (!s.write_damage(value)) return PlacedShown::NotShown;
        if (live || value == 0) return PlacedShown::Written;  // a live object is its own look
        return s.refresh() ? PlacedShown::Refreshed : PlacedShown::NotShown;
    }
    if (show == PlacedShow::DestroyBuilding) {
        if (s.destroy_building()) return PlacedShown::Destroyed;
        s.write_damage(value);
        return PlacedShown::NotShown;
    }
    if (!s.destroy_object() || !s.clear_object()) return PlacedShown::NotShown;
    s.write_damage(100);
    return PlacedShown::ObjectDestroyed;
}

/// <returns>True if the nth NOT shown line of a flight is logged.</returns>
inline bool placed_log_due(uint32_t n) { return n <= 20 || log_milestone(n); }

}  // namespace LazyWorks::SF2Patch::hooks
