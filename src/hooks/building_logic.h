#pragma once
#include <cmath>
#include <cstdint>

#include "net/hit_logic.h"
#include "net/world_proto.h"
#include "hooks/world_logic.h"  // after the net headers, whose names it uses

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

/// <summary>The game's first test of an explosion against a target area: inside it, or nearer to its edge than the
/// blast. dx, dy: from the area's centre in metres; blast2: the blast radius squared.</summary>
inline bool blast_reaches_area(double dx, double dy, double radius, double blast2) {
    const double d2 = dx * dx + dy * dy;
    if (d2 < radius * radius) return true;
    const double gap = std::sqrt(d2) - radius;
    return blast2 > gap * gap;
}

/// <summary>The game's test of an explosion against a structure's box. rel: from the box's centre in metres; on each
/// axis a distance of 1 m or less outside the box counts as none.</summary>
inline bool blast_reaches_box(const double rel[3], const double half[3], double blast2) {
    double d2 = 0;
    for (int i = 0; i < 3; ++i) {
        const double out = std::fabs(rel[i]) - half[i];
        if (out > 1.0) d2 += out * out;
    }
    return blast2 > d2;
}

/// <summary>What a joined pilot's hit on a building may plausibly be.</summary>
struct BuildingLimits {
    double energy_max = 2.0e11;         // joules: 42 MJ per kg, four times at Weapon Effectiveness 0; the largest stock store (907 kg) is 152 GJ
    double shell_energy_max = 5.0e7;    // a cannon shell's blast
    double radius_max = 500.0;          // metres
    double range_max = 40000.0;         // from the pilot's jet to the hit: a bomb or rocket
    double guided_range_max = 200000.0;
    double gun_range_max = 5000.0;
    double world_max = 2.0e6;           // metres from the world's origin, on each axis
};

/// <summary>The host's verdict on a claim, once its shot is known. shooter_dist: metres from the pilot's jet to the hit.
/// A gun round gets a gun hit's energy limit. Gun rounds and cannon shells are rate limited; a bomb's or rocket's blasts
/// are limited by their launch (LaunchBook). The rate bucket is charged only for claims that pass the other checks.
/// </summary>
inline net::HitVerdict check_building_hit(const net::BuildingHitMsg& m, double shooter_dist, net::HitRate& rate,
                                          double now, const BuildingLimits& l = {}) {
    const net::HitLimits hit;  // a gun round's energy, and the claim rate
    const bool gun = !(m.weapon & net::kHitStoreBit);
    if (m.kind == 1 && !gun) return net::HitVerdict::BadSlot;
    if (m.kind == 0)
        for (const int32_t p : m.pos)
            if (!(std::fabs(p / 100.0) <= l.world_max)) return net::HitVerdict::BadPlace;
    const double energy_max = m.kind == 1 ? hit.energy_max : gun ? l.shell_energy_max : l.energy_max;
    if (!(net::hit_energy_from_wire(m.energy_100j) <= energy_max)) return net::HitVerdict::TooMuchEnergy;
    if (!(std::sqrt(m.radius2 / 1.0e4) <= l.radius_max)) return net::HitVerdict::TooWide;
    const double range = gun ? l.gun_range_max : m.launch_seq != 0 ? l.guided_range_max : l.range_max;
    if (!(shooter_dist <= range)) return net::HitVerdict::TooFar;
    if (gun && !rate.take(now, hit)) return net::HitVerdict::RateLimited;
    return net::HitVerdict::Ok;
}

}  // namespace LazyWorks::SF2Patch::hooks
