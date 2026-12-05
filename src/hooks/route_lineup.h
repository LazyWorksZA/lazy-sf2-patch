#pragma once
// After the host generates a lobby mission: space each package's take-offs by their TOT offsets and give each flight a
// marshal hold, so every flight keeps its TOT. No game calls (unit tested).
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::route {

namespace detail {

constexpr size_t kMaxWaypoints = 44;

/// <summary>Index of the first Objective=TRUE waypoint, or the waypoint count when there is none.</summary>
inline size_t target_index(const Flight& f) {
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].objective) return i;
    return f.wps.size();
}

/// <summary>
/// Index of the flight's marshal (a Marshal before the TOT waypoint, else one inserted after DEPART, else, at the waypoint
/// limit, the first plain nav point between DEPART and the TOT waypoint converted); -1 when none can be made.
/// </summary>
inline int ensure_marshal(Flight& f) {
    const size_t tgt = target_index(f);
    for (size_t i = 0; i < tgt; ++i)
        if (f.wps[i].cmd == Cmd::Marshal) return static_cast<int>(i);
    size_t dep = 0;
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].cmd == Cmd::Depart) { dep = i; break; }
    if (dep + 1 >= f.wps.size()) return -1;
    const size_t next = dep + 1;
    if (f.wps.size() >= kMaxWaypoints) {
        for (size_t i = next; i < tgt; ++i)
            if (f.wps[i].cmd == Cmd::Waypoint && !f.wps[i].objective) {
                f.wps[i].cmd = Cmd::Marshal;
                f.wps[i].command = "MARSHAL_POINT";
                return static_cast<int>(i);
            }
        return -1;
    }
    Waypoint m;
    m.cmd = Cmd::Marshal;
    m.command = "MARSHAL_POINT";
    m.x = 0.5f * (f.wps[dep].x + f.wps[next].x);
    m.z = 0.5f * (f.wps[dep].z + f.wps[next].z);
    m.alt = f.wps[next].alt;
    m.speed_tas = f.wps[next].speed_tas;
    m.inserted = true;
    f.wps.insert(f.wps.begin() + static_cast<std::ptrdiff_t>(next), std::move(m));
    return static_cast<int>(next);
}

/// <summary>Seconds from take-off to the TOT with the marshal's hold at 0.</summary>
inline float route_time(Flight f, int marshal) {
    f.start = 0;
    if (marshal >= 0) f.wps[static_cast<size_t>(marshal)].loiter = 0;
    return tot(f).value_or(0.0f);
}

}  // namespace detail

/// <summary>
/// For each package that holds a flight with pilots: the longest route is the reference and holds 0; every flight's start is
/// the reference's plus its TOT offset, and its marshal hold is the route difference, so no TOT changes. If that puts a start
/// below 0 (or below the earliest start the mission already had) the whole plan shifts later by the shortfall. Flights outside the packages are not touched.
/// </summary>
inline Plan line_up(const Plan& plan, const std::vector<int>& flights_with_pilots) {
    Plan out = plan;
    for (const std::vector<int>& pkg : packages(plan)) {
        bool has_pilot = false;
        for (int i : pkg)
            if (std::find(flights_with_pilots.begin(), flights_with_pilots.end(), i) != flights_with_pilots.end()) has_pilot = true;
        if (!has_pilot) continue;

        struct Item { int flight; int marshal; float route; float tot; };
        std::vector<Item> items;
        for (int i : pkg) {
            Flight& f = out.flights[static_cast<size_t>(i)];
            const std::optional<float> t = tot(plan.flights[static_cast<size_t>(i)]);
            if (!t) continue;
            const int m = detail::ensure_marshal(f);
            items.push_back({i, m, detail::route_time(f, m), *t});
        }
        if (items.empty()) continue;
        const Item& ref = *std::max_element(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.route < b.route; });
        const float start_ref = ref.tot - ref.route;
        for (const Item& it : items) {
            Flight& f = out.flights[static_cast<size_t>(it.flight)];
            if (it.marshal < 0 && std::fabs(ref.route - it.route) > 0.5f) continue;  // no place for a hold: leave it as it is
            f.start = start_ref + (it.tot - ref.tot);
            if (it.marshal >= 0) f.wps[static_cast<size_t>(it.marshal)].loiter = ref.route - it.route;
        }
    }
    // The earliest start may not drop below 0, nor below what the mission already had: the generator itself starts flights
    // before the mission clock (a negative StartTime), and those stay as they are.
    float lowest = (std::numeric_limits<float>::max)(), limit = 0;
    for (const Flight& f : out.flights) lowest = (std::min)(lowest, f.start);
    for (const Flight& f : plan.flights) limit = (std::min)(limit, f.start);
    if (lowest < limit)
        for (Flight& f : out.flights) f.start += limit - lowest;
    return out;
}

}  // namespace LazyWorks::SF2Patch::route
