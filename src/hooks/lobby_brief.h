#pragma once
// The lobby brief screen's rows and texts with no game calls (unit tested): the timing table, the leg table, the
// performance card, the absorb prompt and the change log. The screen is lobby_brief_screen.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hooks/lobby_picker.h"
#include "hooks/perf_card.h"
#include "hooks/route_absorb.h"
#include "hooks/route_plan.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::brief {

using ListRow = hooks::picker::ListRow;

inline constexpr const char* kDash = "\xE2\x80\x94";   // em dash, UTF-8
inline constexpr const wchar_t* kUp = L"\u25B2";       // later
inline constexpr const wchar_t* kDown = L"\u25BC";     // earlier

namespace detail {

inline std::wstring wide(const std::string& s) { return hooks::picker::wide(s); }

inline std::string fmt(const char* f, long a, long b = 0, long c = 0) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

inline const char* cmd_name(const route::Waypoint& w) {
    if (w.objective) return "Target";
    switch (w.cmd) {
    case route::Cmd::Takeoff: return "Take-off";
    case route::Cmd::Depart: return "Depart";
    case route::Cmd::Waypoint: return "Waypoint";
    case route::Cmd::Marshal: return "Marshal";
    case route::Cmd::Initial: return "IP";
    case route::Cmd::Objective: return "Target";
    case route::Cmd::Approach: return "Approach";
    case route::Cmd::LandLineup: return "Line-up";
    case route::Cmd::LandTouchdown: return "Touchdown";
    default: return "Point";
    }
}

inline float marshal_hold(const route::Flight& f, bool* has) {
    for (const route::Waypoint& w : f.wps)
        if (w.cmd == route::Cmd::Marshal) {
            *has = true;
            return w.loiter;
        }
    *has = false;
    return 0;
}

inline bool wp_same(const route::Waypoint& a, const route::Waypoint& b) {
    return a.cmd == b.cmd && a.x == b.x && a.z == b.z && a.alt == b.alt && a.speed_tas == b.speed_tas && a.loiter == b.loiter &&
           a.set_speed == b.set_speed && a.set_alt == b.set_alt;
}

}  // namespace detail

/// <summary>h:mm:ss: the time of day when `origin` (the mission's start, seconds of day) is known, wrapping at 24 h; else the
/// mission time (a leading minus below 0).</summary>
inline std::wstring clock_text(float seconds, int origin = -1) {
    long t = std::lround(seconds);
    if (origin >= 0) t = ((t + origin) % 86400 + 86400) % 86400;
    const bool neg = t < 0;
    if (neg) t = -t;
    return detail::wide((neg ? "-" : "") + detail::fmt("%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60));
}

/// <summary>A length of time as m:ss (the minutes run past 59).</summary>
inline std::string span_text(float seconds) {
    long t = std::labs(std::lround(seconds));
    return detail::fmt("%ld:%02ld", t / 60, t % 60);
}

/// <summary>an up or down arrow and the shift ("+1:49", "-0:30") for a shift of 0.5 s or more, else nothing.</summary>
inline std::wstring marker(float shift) {
    if (std::fabs(shift) < 0.5f) return L"";
    return std::wstring(L" ") + (shift > 0 ? kUp : kDown) + (shift > 0 ? L" +" : L" -") + detail::wide(span_text(shift));
}

/// <summary>The distinct TargetAreas of the friendly flights, in file order (flights without one are not listed).</summary>
inline std::vector<std::string> areas(const route::Plan& plan) {
    std::vector<std::string> out;
    for (const route::Flight& f : plan.flights)
        if (f.alignment == "friendly" && !f.target_area.empty() && std::find(out.begin(), out.end(), f.target_area) == out.end())
            out.push_back(f.target_area);
    return out;
}

/// <summary>The friendly flights (indexes) at an area: each package whose strike hits it first, then the other flights at that
/// area, in file order.</summary>
inline std::vector<int> area_flights(const route::Plan& plan, const std::string& area) {
    std::vector<int> out;
    for (const std::vector<int>& pkg : route::packages(plan))
        if (plan.flights[static_cast<size_t>(pkg[0])].target_area == area) out.insert(out.end(), pkg.begin(), pkg.end());
    for (size_t i = 0; i < plan.flights.size(); ++i) {
        const route::Flight& f = plan.flights[i];
        if (f.alignment == "friendly" && f.target_area == area && std::find(out.begin(), out.end(), static_cast<int>(i)) == out.end())
            out.push_back(static_cast<int>(i));
    }
    return out;
}

/// <summary>Whether two plans have the same start times and routes (what a pending change was made against).</summary>
inline bool same_plan(const route::Plan& a, const route::Plan& b) {
    if (a.flights.size() != b.flights.size()) return false;
    for (size_t i = 0; i < a.flights.size(); ++i) {
        const route::Flight& x = a.flights[i];
        const route::Flight& y = b.flights[i];
        if (x.start != y.start || x.wps.size() != y.wps.size()) return false;
        for (size_t j = 0; j < x.wps.size(); ++j)
            if (!detail::wp_same(x.wps[j], y.wps[j])) return false;
    }
    return true;
}

/// <summary>
/// One row per flight of `flights` (plan indexes, the package first): name, take-off, hold at the marshal point, TOT and
/// the check against the strike of its package (the first listed flight when it is in none). Cells that differ from
/// `before` carry the arrow and the shift. `row.flight` is the plan index.
/// </summary>
inline std::vector<ListRow> timing_rows(const route::Plan& plan, const std::vector<int>& flights, const route::Plan* before, int /*unit*/,
                                    int origin = -1) {
    const std::vector<std::vector<int>> pkgs = route::packages(plan);
    auto strike_of = [&](int i, bool* member) -> int {
        for (const auto& p : pkgs)
            if (std::find(p.begin(), p.end(), i) != p.end()) {
                *member = true;
                return p[0];
            }
        *member = false;
        if (flights.empty()) return -1;
        const route::Flight& f = plan.flights[static_cast<size_t>(flights[0])];
        return acmi::to_lower_ascii(f.mission_type) == "strike" ? flights[0] : -1;
    };
    std::vector<ListRow> rows;
    for (const int i : flights) {
        if (i < 0 || static_cast<size_t>(i) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(i)];
        const route::Flight* b = before && static_cast<size_t>(i) < before->flights.size() ? &before->flights[static_cast<size_t>(i)] : nullptr;
        ListRow r;
        r.flight = i;
        r.cell[0] = detail::wide(f.name);
        r.cell[1] = clock_text(f.start, origin) + (b ? marker(f.start - b->start) : L"");
        bool has = false, had = false;
        const float hold = detail::marshal_hold(f, &has);
        const float was = b ? detail::marshal_hold(*b, &had) : 0;
        r.cell[2] = has ? detail::wide(span_text(hold)) + (b && had ? marker(hold - was) : L"") : detail::wide(kDash);
        const std::optional<float> t = route::tot(f);
        const std::optional<float> tb = b ? route::tot(*b) : std::nullopt;
        r.cell[3] = t ? clock_text(*t, origin) + (tb ? marker(*t - *tb) : L"") : detail::wide(kDash);
        bool member = false;
        const int s = strike_of(i, &member);
        const std::optional<float> ts = s >= 0 ? route::tot(plan.flights[static_cast<size_t>(s)]) : std::nullopt;
        if (s >= 0 && s != i && t && ts) {
            const float d = *t - *ts;
            if (member && std::fabs(d) <= 70.0f) r.cell[4] = L"in the package";
            else if (std::fabs(d) < 0.5f) r.cell[4] = L"with the strike";
            else r.cell[4] = L"now " + detail::wide(span_text(d)) + (d < 0 ? L" ahead of the strike" : L" behind the strike");
        }
        rows.push_back(std::move(r));
    }
    return rows;
}

/// <summary>One row per waypoint: number and name, indicated speed, altitude, "default" or "set", and "changed" when the leg
/// differs from `before`. `row.flight` is the waypoint index.</summary>
inline std::vector<ListRow> leg_rows(const route::Flight& f, const route::Flight* before, int unit) {
    std::vector<ListRow> rows;
    for (size_t i = 0; i < f.wps.size(); ++i) {
        const route::Waypoint& w = f.wps[i];
        ListRow r;
        r.flight = static_cast<int>(i);
        r.cell[0] = detail::wide(std::to_string(i + 1) + " " + detail::cmd_name(w));
        r.cell[1] = w.speed_tas > 0 ? detail::wide(route::fmt_speed(route::ias_from_tas(w.speed_tas, w.alt), unit)) : detail::wide(kDash);
        r.cell[2] = detail::wide(route::fmt_alt(w.alt, unit));
        r.cell[3] = w.set_speed || w.set_alt ? L"set" : L"default";
        if (before && i < before->wps.size() && !detail::wp_same(w, before->wps[i])) r.cell[4] = L"changed";
        rows.push_back(std::move(r));
    }
    return rows;
}

/// <summary>The performance card's six lines. A value that cannot be computed is a dash.</summary>
inline std::vector<std::string> card_lines(const perf::Card& c, int unit) {
    auto speed = [&](float v) { return std::isfinite(v) ? route::fmt_speed(v, unit) : std::string(kDash); };
    auto about = [&](float v) { return std::isfinite(v) ? "~" + route::fmt_speed(v, unit) : std::string(kDash); };
    std::string power = kDash;
    if (std::isfinite(c.cruise_power)) power = detail::fmt("%ld%% mil", std::lround(c.cruise_power * 100.0f));
    return {"Take-off " + about(c.takeoff), "Climb " + speed(c.climb), "Cruise " + speed(c.cruise),
            "Approach " + about(c.approach), "Stall " + speed(c.stall), "Cruise power " + power};
}

/// <summary>The absorb prompt's reason lines, in the options' order: what the choice does, or why it is refused.</summary>
inline std::vector<std::string> option_lines(const std::vector<route::Option>& opts) {
    std::vector<std::string> out;
    for (const route::Option& o : opts) {
        if (!o.allowed) {
            out.push_back(o.reason);
            continue;
        }
        const bool later = o.delta_s > 0;
        const std::string d = span_text(o.delta_s);
        switch (o.what) {
        case route::Absorb::Hold: out.push_back("Hold " + std::string(later ? "shortens" : "lengthens") + " by " + d); break;
        case route::Absorb::Cruise: out.push_back(later ? "The free legs speed up" : "The free legs slow down"); break;
        case route::Absorb::Takeoff: out.push_back("Take-off " + d + (later ? " earlier" : " later")); break;
        case route::Absorb::Tot:
            out.push_back("TOT " + d + (later ? " later" : " earlier") +
                          (o.moved_flights.empty() ? std::string() : "; " + std::to_string(o.moved_flights.size()) + " follow"));
            break;
        }
    }
    return out;
}

/// <summary>The line the prompt shows when a take-off before the mission start would make every other flight wait.</summary>
inline std::string prompt_warning(const std::vector<route::Option>& opts) {
    for (const route::Option& o : opts)
        if (o.what == route::Absorb::Takeoff && o.allowed && o.new_mission_start_shift < -0.5f)
            return "Every other flight waits " + span_text(o.new_mission_start_shift) + " longer";
    return {};
}

/// <summary>Whether this pilot may change a flight's route: the host, or the lead (the lowest human seat) of that flight.
/// Seats are flight * 4 + member.</summary>
inline bool can_edit(bool host, int your_seat, const std::vector<int>& human_seats, int flight) {
    if (host) return true;
    constexpr int kMembers = net::kSeatMembers;
    if (your_seat < 0 || your_seat / kMembers != flight) return false;
    for (const int s : human_seats)
        if (s >= 0 && s / kMembers == flight && s < your_seat) return false;
    return true;
}

/// <summary>A typed altitude in the display unit (ft or m, with an optional matching suffix), in metres.</summary>
inline std::optional<float> parse_alt(std::string_view typed, int unit) {
    const std::string s(typed);
    const char* p = s.c_str();
    char* end = nullptr;
    const double v = std::strtod(p, &end);
    if (end == p || !(v > 0) || !std::isfinite(v)) return std::nullopt;
    std::string rest(end);
    rest.erase(0, rest.find_first_not_of(" \t"));
    const size_t last = rest.find_last_not_of(" \t");
    rest.erase(last == std::string::npos ? 0 : last + 1);
    for (char& c : rest) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool ft = unit == 0;
    if (!rest.empty() && rest != (ft ? "ft" : "m")) return std::nullopt;
    const double m = ft ? v * 0.3048 : v;
    if (m > 30000.0) return std::nullopt;
    return static_cast<float>(m);
}

/// <summary>The flight with one waypoint's typed speed (indicated, m/s) and altitude (m) put in, each marked as set by hand.
/// A new altitude alone keeps the true airspeed, so the timing does not move.</summary>
inline route::Flight edit_leg(const route::Flight& f, size_t wp, std::optional<float> ias, std::optional<float> alt) {
    route::Flight r = f;
    if (wp >= r.wps.size()) return r;
    route::Waypoint& w = r.wps[wp];
    if (alt) {
        w.alt = *alt;
        w.set_alt = true;
    }
    if (ias) {
        w.speed_tas = route::tas_from_ias(*ias, w.alt);
        w.set_speed = true;
    }
    return r;
}

/// <summary>The change's one-line summary for the table and the log, without what absorbs it: the flight and the first
/// changed leg (printable ASCII).</summary>
inline std::string leg_summary(const route::Flight& before, const route::Flight& after, int unit) {
    std::string s = after.name;
    size_t at = after.wps.size();
    for (size_t i = 0; i < after.wps.size() && i < before.wps.size(); ++i)
        if (!detail::wp_same(after.wps[i], before.wps[i])) {
            at = i;
            break;
        }
    if (at >= after.wps.size() || at >= before.wps.size()) s += " route change";
    else {
        const route::Waypoint& a = after.wps[at];
        const route::Waypoint& b = before.wps[at];
        s += " leg " + std::to_string(at + 1) + ":";
        if (a.x != b.x || a.z != b.z) s += " moved";
        if (a.speed_tas != b.speed_tas) s += " " + route::fmt_speed(route::ias_from_tas(a.speed_tas, a.alt), unit);
        if (a.alt != b.alt) s += " " + route::fmt_alt(a.alt, unit);
        if (a.loiter != b.loiter) s += " hold " + span_text(a.loiter);
    }
    return s;
}

/// <summary>leg_summary and what absorbs the time change (at most 80 characters, which the table allows).</summary>
inline std::string change_summary(const route::Flight& before, const route::Flight& after, route::Absorb what, int unit) {
    static const char* const kWho[] = {"hold", "cruise", "take-off", "TOT"};
    std::string s = leg_summary(before, after, unit) + "; " + kWho[static_cast<int>(what)] + " absorbs";
    for (char& c : s)
        if (c < 0x20 || c >= 0x7f) c = '?';
    if (s.size() > net::kRouteMaxSummary) s.resize(net::kRouteMaxSummary);
    return s;
}

/// <summary>The change log, newest first: number, author, kind, summary. `row.flight` is the entry's place in `edits`.</summary>
inline std::vector<ListRow> log_rows(const std::vector<net::RouteEdit>& edits) {
    std::vector<ListRow> rows;
    for (size_t k = edits.size(); k-- > 0;) {
        const net::RouteEdit& e = edits[k];
        ListRow r;
        r.flight = static_cast<int>(k);
        r.cell[0] = L"#" + std::to_wstring(e.seq);
        r.cell[1] = detail::wide(e.author.empty() ? std::string("host") : e.author);
        r.cell[2] = e.kind == net::RouteKind::Undo ? L"Undo" : e.kind == net::RouteKind::LineUp ? L"Line-up" : L"Edit";
        r.cell[3] = hooks::picker::fit(detail::wide(e.summary), 42);
        rows.push_back(std::move(r));
    }
    return rows;
}

/// <summary>The newest edit's author and summary, which every pilot sees; empty without edits.</summary>
inline std::wstring banner_text(const std::vector<net::RouteEdit>& edits) {
    if (edits.empty()) return L"";
    const net::RouteEdit& e = edits.back();
    return detail::wide(e.author.empty() ? std::string("host") : e.author) + L": " + detail::wide(e.summary);
}

}  // namespace LazyWorks::SF2Patch::brief
