#pragma once
// How a flight lead's route edit is absorbed (hold, cruise speed, take-off, TOT), with no game calls (unit tested).
#include <cstdio>
#include <cstdlib>
#include <functional>

#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::route {

struct Limits { float stall_ias, max_ias_sl, mach_limit; };  // per type, m/s
enum class Absorb : uint8_t { Hold, Cruise, Takeoff, Tot };
struct Option {
    Absorb what = Absorb::Hold;
    bool allowed = false;
    std::string reason;
    float delta_s = 0;                 // the edited flight's TOT change, positive = later
    std::vector<int> moved_flights;    // flights whose start or route the option changes
    float new_mission_start_shift = 0; // < 0 = earlier
};

namespace detail {

inline float speed_of_sound(float alt_m) {
    const float h = std::clamp(alt_m, 0.0f, 11000.0f);
    return 340.294f * std::sqrt((288.15f - 0.0065f * h) / 288.15f);
}

/// <summary>Waypoint whose arrival is the flight's target: the objective, else the last waypoint; -1 for none.</summary>
inline int target_wp(const Flight& f, bool* is_tot) {
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].objective) { *is_tot = true; return static_cast<int>(i); }
    *is_tot = false;
    return f.wps.empty() ? -1 : static_cast<int>(f.wps.size() - 1);
}

inline float target_arrival(const Flight& f) {
    bool t;
    const int w = target_wp(f, &t);
    return w < 0 ? f.start : arrival(f, static_cast<size_t>(w));
}

inline int first_marshal(const Flight& f) {
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].cmd == Cmd::Marshal) return static_cast<int>(i);
    return -1;
}

/// <summary>First waypoint that differs between the two versions of a flight.</summary>
inline size_t first_edited(const Flight& a, const Flight& b) {
    const size_t n = (std::min)(a.wps.size(), b.wps.size());
    for (size_t i = 0; i < n; ++i) {
        const Waypoint& x = a.wps[i];
        const Waypoint& y = b.wps[i];
        if (x.x != y.x || x.z != y.z || x.alt != y.alt || x.speed_tas != y.speed_tas || x.loiter != y.loiter) return i;
    }
    return n == 0 ? 0 : n - (a.wps.size() == b.wps.size() ? 1 : 0);
}

/// <summary>Cruise legs of the edited flight: after the edited waypoint, up to the target, with a speed that is not set by the lead.</summary>
inline std::vector<size_t> cruise_legs(const Flight& before, const Flight& edited) {
    std::vector<size_t> legs;
    bool t;
    const int tw = target_wp(edited, &t);
    for (size_t i = first_edited(before, edited) + 1; tw >= 0 && i <= static_cast<size_t>(tw); ++i)
        if (!edited.wps[i].set_speed && edited.wps[i].speed_tas > 0) legs.push_back(i);
    return legs;
}

inline Flight scaled(const Flight& f, const std::vector<size_t>& legs, float k) {
    Flight r = f;
    for (size_t i : legs) {
        Waypoint& w = r.wps[i];
        w.speed_tas = tas_from_ias(ias_from_tas(w.speed_tas, w.alt) * k, w.alt);
    }
    return r;
}

/// <summary>The scale factor on the legs' IAS that brings the target arrival back to `want`; clamped to 0.5..2.0.</summary>
inline float solve_cruise(const Flight& f, const std::vector<size_t>& legs, float want) {
    float lo = 0.5f, hi = 2.0f;  // arrival falls as the factor rises
    for (int i = 0; i < 48; ++i) {
        const float mid = 0.5f * (lo + hi);
        if (target_arrival(scaled(f, legs, mid)) > want) lo = mid;
        else hi = mid;
    }
    return 0.5f * (lo + hi);
}

inline float delta_of(const Flight& before, const Flight& edited) { return target_arrival(edited) - target_arrival(before); }

inline float takeoff_shift(const Plan& edited, int flight, float delta, float old_min) {
    float m = 1e30f;
    for (size_t i = 0; i < edited.flights.size(); ++i) {
        const Flight& f = edited.flights[i];
        if (f.alignment != "friendly") continue;
        m = (std::min)(m, static_cast<int>(i) == flight ? f.start - delta : f.start);
    }
    return m < old_min ? m - old_min : 0.0f;
}

inline std::vector<int> package_others(const Plan& plan, int flight) {
    for (const auto& pkg : packages(plan))
        if (std::find(pkg.begin(), pkg.end(), flight) != pkg.end()) {
            std::vector<int> out;
            for (int i : pkg)
                if (i != flight) out.push_back(i);
            return out;
        }
    return {};
}

}  // namespace detail

/// <summary>Earliest StartTime of the listed flights; all friendly flights when the list is empty.</summary>
inline float mission_start(const Plan& plan, const std::vector<int>& flights_with_pilots) {
    float m = 1e30f;
    if (flights_with_pilots.empty()) {
        for (const Flight& f : plan.flights)
            if (f.alignment == "friendly") m = (std::min)(m, f.start);
    } else {
        for (int i : flights_with_pilots)
            if (i >= 0 && static_cast<size_t>(i) < plan.flights.size()) m = (std::min)(m, plan.flights[static_cast<size_t>(i)].start);
    }
    return m > 1e29f ? 0.0f : m;
}

inline std::string fmt_speed(float mps, int display_unit) {
    char b[32];
    if (display_unit == 0) std::snprintf(b, sizeof(b), "%ld kt", std::lround(mps * 1.94268f));
    else std::snprintf(b, sizeof(b), "%ld km/h", std::lround(mps * 3.6f));
    return b;
}

inline std::string fmt_alt(float m, int display_unit) {
    char b[32];
    const float v = display_unit == 0 ? m * 3.28084f : m;
    std::snprintf(b, sizeof(b), "%ld %s", std::lround(v / 100.0f) * 100, display_unit == 0 ? "ft" : "m");
    return b;
}

/// <summary>A typed airspeed in the display unit, with an optional matching unit suffix, as IAS in m/s.</summary>
inline std::optional<float> parse_speed(std::string_view typed, int display_unit) {
    const std::string s(typed);
    const char* p = s.c_str();
    char* end = nullptr;
    const double v = std::strtod(p, &end);
    if (end == p || !(v > 0) || !std::isfinite(v)) return std::nullopt;
    std::string rest(end);
    rest.erase(0, rest.find_first_not_of(" \t"));
    rest.erase(rest.find_last_not_of(" \t") + 1 > rest.size() ? rest.size() : rest.find_last_not_of(" \t") + 1);
    for (char& c : rest) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool kt = display_unit == 0;
    if (!rest.empty() && rest != (kt ? "kt" : "km/h") && !(!kt && rest == "kmh")) return std::nullopt;
    return static_cast<float>(v / (kt ? 1.94268 : 3.6));
}

/// <summary>`edited` is the plan right after the lead's change, before anything absorbs it.</summary>
inline std::vector<Option> options(const Plan& before, const Plan& edited, int flight,
                                   const std::function<Limits(const std::string& type)>& limits, int display_unit = 0) {
    std::vector<Option> out(4);
    out[0].what = Absorb::Hold;
    out[1].what = Absorb::Cruise;
    out[2].what = Absorb::Takeoff;
    out[3].what = Absorb::Tot;
    const size_t fi = static_cast<size_t>(flight);
    if (flight < 0 || fi >= before.flights.size() || fi >= edited.flights.size()) {
        for (Option& o : out) o.reason = "No such flight";
        return out;
    }
    const Flight& b = before.flights[fi];
    const Flight& e = edited.flights[fi];
    const float delta = detail::delta_of(b, e);
    for (Option& o : out) o.delta_s = delta;

    Option& hold = out[0];
    const int m = detail::first_marshal(e);
    if (m < 0) hold.reason = "No marshal point";
    else if (e.wps[static_cast<size_t>(m)].loiter - delta < -0.001f) hold.reason = "Hold can't go below 0:00";
    else hold.allowed = true;
    if (hold.allowed) hold.moved_flights = {flight};

    Option& cr = out[1];
    const std::vector<size_t> legs = detail::cruise_legs(b, e);
    if (legs.empty()) cr.reason = "No free leg to change";
    else {
        const float k = detail::solve_cruise(e, legs, detail::target_arrival(b));
        const Flight r = detail::scaled(e, legs, k);
        const Limits lm = limits ? limits(e.type) : Limits{0, 1e9f, 1e9f};
        cr.allowed = true;
        for (size_t i : legs) {
            const Waypoint& w = r.wps[i];
            const float ias = ias_from_tas(w.speed_tas, w.alt);
            const float mach = w.speed_tas / detail::speed_of_sound(w.alt);
            char buf[96];
            if (ias > lm.max_ias_sl) {
                std::snprintf(buf, sizeof(buf), "Over the maximum speed (%s)", fmt_speed(ias, display_unit).c_str());
                cr.reason = buf;
                cr.allowed = false;
            } else if (ias < lm.stall_ias) {
                std::snprintf(buf, sizeof(buf), "Below the stall speed (%s)", fmt_speed(ias, display_unit).c_str());
                cr.reason = buf;
                cr.allowed = false;
            } else if (mach >= lm.mach_limit) {
                std::snprintf(buf, sizeof(buf), "Over the Mach limit (Mach %.2f)", mach);
                cr.reason = buf;
                cr.allowed = false;
            }
            if (!cr.allowed) break;
        }
        if (cr.allowed && std::fabs(detail::target_arrival(r) - detail::target_arrival(b)) > 0.5f) {
            cr.allowed = false;
            cr.reason = "Can't reach the target time";
        }
        if (cr.allowed) cr.moved_flights = {flight};
    }

    Option& to = out[2];
    to.allowed = true;
    to.moved_flights = {flight};
    to.new_mission_start_shift = detail::takeoff_shift(edited, flight, delta, mission_start(before, {}));
    if (to.new_mission_start_shift != 0)
        for (size_t i = 0; i < edited.flights.size(); ++i)
            if (static_cast<int>(i) != flight) to.moved_flights.push_back(static_cast<int>(i));

    Option& tot_opt = out[3];
    bool has_tot;
    detail::target_wp(e, &has_tot);
    if (!has_tot) tot_opt.reason = "No target point";
    else {
        tot_opt.allowed = true;
        tot_opt.moved_flights = detail::package_others(before, flight);
    }
    return out;
}

/// <summary>
/// The edited plan with the chosen option applied. Take-off before the mission start re-origins the clock: every flight
/// (the edited one too) shifts later by the amount, so the mission start value stays and the gaps between flights are kept.
/// </summary>
inline Plan apply(const Plan& before, const Plan& edited, int flight, Absorb what) {
    Plan p = edited;
    const size_t fi = static_cast<size_t>(flight);
    if (flight < 0 || fi >= before.flights.size() || fi >= edited.flights.size()) return p;
    const Flight& b = before.flights[fi];
    Flight& f = p.flights[fi];
    const float delta = detail::delta_of(b, edited.flights[fi]);
    switch (what) {
    case Absorb::Hold: {
        const int m = detail::first_marshal(f);
        if (m >= 0) f.wps[static_cast<size_t>(m)].loiter = (std::max)(0.0f, f.wps[static_cast<size_t>(m)].loiter - delta);
        break;
    }
    case Absorb::Cruise: {
        const std::vector<size_t> legs = detail::cruise_legs(b, edited.flights[fi]);
        if (!legs.empty()) f = detail::scaled(f, legs, detail::solve_cruise(f, legs, detail::target_arrival(b)));
        break;
    }
    case Absorb::Takeoff: {
        const float shift = detail::takeoff_shift(edited, flight, delta, mission_start(before, {}));
        f.start -= delta;
        if (shift != 0)
            for (Flight& g : p.flights) g.start -= shift;
        break;
    }
    case Absorb::Tot:
        for (int i : detail::package_others(before, flight)) p.flights[static_cast<size_t>(i)].start += delta;
        break;
    }
    return p;
}

}  // namespace LazyWorks::SF2Patch::route
