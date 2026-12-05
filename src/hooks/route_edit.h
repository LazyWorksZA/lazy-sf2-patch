#pragma once
// The brief's steerpoint and value edits on a flight, with no game calls (unit tested).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

#include "hooks/route_lineup.h"
#include "hooks/route_plan.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::route {

inline constexpr size_t kMaxWaypoints = 44;
static_assert(kMaxWaypoints == static_cast<size_t>(net::kRouteMaxWaypoints));

/// <summary>A plain waypoint or the marshal can be deleted; never the objective, the take-off, the departure or the landing points.</summary>
inline bool deletable(const Flight& f, size_t wp) {
    if (wp >= f.wps.size()) return false;
    const Waypoint& w = f.wps[wp];
    return !w.objective && (w.cmd == Cmd::Waypoint || w.cmd == Cmd::Marshal);
}

/// <summary>Inserts a plain waypoint after wp, splitting that leg: it takes the speed and altitude of the point after it.
/// Returns its index, or nullopt at the point cap or when wp is the last point.</summary>
inline std::optional<size_t> add_after(Flight& f, size_t wp, float x, float z) {
    if (f.wps.size() >= kMaxWaypoints || wp + 1 >= f.wps.size()) return std::nullopt;
    Waypoint w;
    w.cmd = Cmd::Waypoint;
    w.command = "WAYPOINT";
    w.x = x;
    w.z = z;
    w.alt = f.wps[wp + 1].alt;
    w.speed_tas = f.wps[wp + 1].speed_tas;
    w.inserted = true;
    f.wps.insert(f.wps.begin() + static_cast<std::ptrdiff_t>(wp + 1), w);
    return wp + 1;
}

/// <summary>Deletes a deletable point. The next point takes the deleted point's speed (the earlier leg's), and its altitude
/// too unless it is a fixed point (objective, initial, approach, landing). Deleting the marshal makes the next plain waypoint before the objective the marshal, with the old hold; with none left the hold is dropped.</summary>
inline bool remove_at(Flight& f, size_t wp) {
    if (!deletable(f, wp)) return false;
    const Waypoint gone = f.wps[wp];
    f.wps.erase(f.wps.begin() + static_cast<std::ptrdiff_t>(wp));
    if (wp < f.wps.size()) {
        Waypoint& next = f.wps[wp];
        if (next.speed_tas != gone.speed_tas) {
            next.speed_tas = gone.speed_tas;
            next.set_speed = true;
        }
        if ((next.cmd == Cmd::Waypoint || next.cmd == Cmd::Marshal) && next.alt != gone.alt) {
            next.alt = gone.alt;
            next.set_alt = true;
        }
    }
    if (gone.cmd == Cmd::Marshal) {
        const int m = detail::ensure_marshal(f);
        if (m >= 0) f.wps[static_cast<size_t>(m)].loiter = gone.loiter;
    }
    return true;
}

/// <summary>A free navigation point: a plain waypoint or the marshal.</summary>
inline bool is_nav(const Waypoint& w) { return w.cmd == Cmd::Waypoint || w.cmd == Cmd::Marshal; }

/// <summary>Sets the altitude at wp and at every following nav point up to the first point that is not one (IP, target,
/// approach, landing, depart). A wp that is not a nav point sets only itself. Speeds stay. Returns the points set.</summary>
inline size_t set_alt_cascade(Flight& f, size_t wp, float alt_m) {
    if (wp >= f.wps.size()) return 0;
    size_t n = 0;
    for (size_t i = wp; i < f.wps.size(); ++i) {
        if (i > wp && !is_nav(f.wps[i])) break;
        f.wps[i].alt = alt_m;
        f.wps[i].set_alt = true;
        ++n;
        if (!is_nav(f.wps[wp])) break;
    }
    return n;
}

/// <summary>Sets the hold at a point; negative values count as 0.</summary>
inline void set_hold(Flight& f, size_t wp, float seconds) {
    if (wp < f.wps.size()) f.wps[wp].loiter = (std::max)(0.0f, seconds);
}

inline void set_takeoff(Flight& f, float start) { f.start = start; }

/// <summary>Sets the TOT the lead asks for; NaN clears it.</summary>
inline void set_tot_target(Flight& f, float seconds) {
    f.tot_target = std::isnan(seconds) ? std::numeric_limits<float>::quiet_NaN() : seconds;
    f.set_tot = !std::isnan(seconds);
}

}  // namespace LazyWorks::SF2Patch::route
