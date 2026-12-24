#pragma once
// After the host generates a lobby mission: space each package's take-offs by their TOT offsets and give each flight a
// marshal hold, so the flights keep their TOTs relative to each other. No game calls (unit tested).
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::route {

namespace detail {

/// <summary>Index of the first Objective=TRUE waypoint, or the waypoint count when there is none.</summary>
inline size_t target_index(const Flight& f) {
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].objective) return i;
    return f.wps.size();
}

/// <summary>
/// Index of the flight's marshal: a Marshal before the TOT waypoint, else the first plain navigation point between DEPART and the
/// TOT waypoint, converted in place (the package confirms its join-up there, so it is never a new point); -1 when there is none.
/// </summary>
inline int ensure_marshal(Flight& f) {
    const size_t tgt = target_index(f);
    for (size_t i = 0; i < tgt; ++i)
        if (f.wps[i].cmd == Cmd::Marshal) return static_cast<int>(i);
    size_t dep = 0;
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].cmd == Cmd::Depart) { dep = i; break; }
    for (size_t i = dep + 1; i < tgt && i < f.wps.size(); ++i)
        if (f.wps[i].cmd == Cmd::Waypoint && !f.wps[i].objective) {
            f.wps[i].cmd = Cmd::Marshal;
            f.wps[i].command = "MARSHAL_POINT";
            return static_cast<int>(i);
        }
    return -1;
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
/// the reference's plus its TOT offset, and its marshal hold is the route difference, so no TOT changes. If a flight of such a
/// package then starts below 0 (the game would put it in the air) the whole plan shifts later by the shortfall, TOTs included.
/// Flights outside the packages change only by that shift.
/// </summary>
inline Plan line_up(const Plan& plan, const std::vector<int>& flights_with_pilots) {
    Plan out = plan;
    float lowest = 0;  // the earliest start in the packages with a pilot, when below 0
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
        for (int i : pkg) lowest = (std::min)(lowest, out.flights[static_cast<size_t>(i)].start);
    }
    // The generator starts some flights before the mission clock (a negative StartTime). Such a flight outside the packages
    // does not count; one inside would pull the pilots' take-offs below 0 with it. See lazy-sf2-recon: recon-notes 24.1.
    if (lowest < 0)
        for (Flight& f : out.flights) f.start -= lowest;
    return out;
}

}  // namespace LazyWorks::SF2Patch::route
