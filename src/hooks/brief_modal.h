#pragma once
// The brief's edit modal: what the typed fields would do to the plan, with no game calls (unit tested).
// The modal screen is lobby_brief_screen.cpp. See board 21 for the fields and the preview lines.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hooks/brief_v2_state.h"
#include "hooks/lobby_brief.h"
#include "hooks/route_check.h"
#include "hooks/route_edit.h"

namespace LazyWorks::SF2Patch::brief {

/// <summary>The leg modal's fields as typed, for the row of point `wp` (board 21: "Waypoint 4 · leg to IP"). Speed and Use cruise
/// are for the leg LEAVING the point (stored on the next waypoint); Altitude and Hold are the point's own. An empty field leaves that
/// value as it is. `cruise_ias` (m/s, indicated) is the type's cruise speed, filled by the caller; `use_cruise` with a NaN one is
/// refused. The leg then flies at that speed at the next point's altitude and is no longer marked as set by hand.</summary>
struct LegFields {
    std::wstring speed, alt, hold;
    bool use_cruise = false;
    bool cascade_alt = false;
    float cruise_ias = std::numeric_limits<float>::quiet_NaN();
};

/// <summary>The flight modal's fields: take-off and TOT as a clock ("14:02:30" or "14:02"); a TOT of "-" or "none" clears the target.</summary>
struct FlightFields {
    std::wstring takeoff, tot;
};

/// <summary>`after` is the plan with the edit made (the plan unchanged when !valid). `lines` are the label and change
/// ("Arrive Tiran", "14:02:30 -> 14:03:22"), as the board's preview block; `red_note` is the first problem the edit adds to the flight.</summary>
struct Preview {
    bool valid = true;
    std::wstring error;
    route::Plan after;
    std::vector<std::wstring> lines;
    std::wstring red_note;
};

namespace detail {

inline std::string narrow(const std::wstring& s) {
    std::string out;
    for (const wchar_t c : s) out.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return out;
}

inline std::wstring trim(const std::wstring& s) {
    const size_t a = s.find_first_not_of(L" \t");
    if (a == std::wstring::npos) return L"";
    return s.substr(a, s.find_last_not_of(L" \t") - a + 1);
}

/// <summary>A run of digits as a whole number; nullopt when empty, not all digits, or over 7 digits.</summary>
inline std::optional<long> digits(std::wstring_view s) {
    if (s.empty() || s.size() > 7) return std::nullopt;
    long v = 0;
    for (const wchar_t c : s) {
        if (c < L'0' || c > L'9') return std::nullopt;
        v = v * 10 + (c - L'0');
    }
    return v;
}

inline Preview bad(const route::Plan& plan, const wchar_t* error) {
    Preview p;
    p.valid = false;
    p.error = error;
    p.after = plan;
    return p;
}

/// <summary>What the leg or flight row calls a point: "Waypoint 4" (its number), the target's area, else the command.</summary>
inline std::wstring point_label(const route::Flight& f, size_t i) {
    const route::Waypoint& w = f.wps[i];
    if (w.objective && !f.target_area.empty()) return wide(f.target_area);
    if (w.cmd == route::Cmd::Waypoint && !w.objective) return L"Waypoint " + std::to_wstring(i + 1);
    return wide(cmd_name(w));
}

inline bool same_issue(const route::Issue& a, const route::Issue& b) { return a.flight == b.flight && a.wp == b.wp && a.what == b.what; }

/// <summary>Whether the same problem got worse: later or earlier by more, faster, a higher hold deficit; a stall margin or hold
/// below 0 worsen downward.</summary>
inline bool worse(const route::Issue& now, const route::Issue& was) {
    const float eps = 0.001f * (std::max)(1.0f, std::fabs(was.value));
    switch (now.what) {
    case route::Problem::BelowStall:
    case route::Problem::NegativeHold: return now.value < was.value - eps;
    case route::Problem::OutsidePackage: return std::fabs(now.value) > std::fabs(was.value) + eps;
    default: return now.value > was.value + eps;
    }
}

/// <summary>The first problem the flight has in `after` that it did not have in `before` (or has more of), as its sentence.</summary>
inline std::wstring new_problem(const route::Plan& before, const route::Plan& after, int flight, int unit, int clock_origin, const route::CheckInput& chk) {
    const std::vector<route::Issue> was = route::check_plan(before, {flight}, chk);
    for (const route::Issue& i : route::check_plan(after, {flight}, chk)) {
        bool old = false;
        for (const route::Issue& w : was) old = old || (same_issue(w, i) && !worse(i, w));
        if (!old) return route::issue_text(after, i, unit, clock_origin);
    }
    return L"";
}

inline std::wstring change(const std::wstring& was, const std::wstring& now) { return was + L" \u2192 " + now; }

inline std::wstring percent(float p) { return std::to_wstring(std::lround(p * 100.0f)) + L"%"; }

}  // namespace detail

/// <summary>A typed clock "h:mm:ss" or "h:mm" as mission seconds. With a known `clock_origin` (the mission start, seconds of day) it is
/// a time of day (hours under 24), taken as the nearest time to the start; without one it is a mission time.</summary>
inline std::optional<float> parse_clock(std::wstring_view typed, int clock_origin) {
    const std::wstring s = detail::trim(std::wstring(typed));
    long part[3] = {0, 0, 0};
    int n = 0;
    size_t p = 0;
    while (true) {
        const size_t e = s.find(L':', p);
        const std::wstring_view piece = std::wstring_view(s).substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
        const std::optional<long> v = detail::digits(piece);
        if (!v || n >= 3 || (n > 0 && piece.size() != 2)) return std::nullopt;
        part[n++] = *v;
        if (e == std::wstring::npos) break;
        p = e + 1;
    }
    if (n < 2 || part[1] > 59 || part[2] > 59 || (clock_origin >= 0 && part[0] > 23)) return std::nullopt;
    const long secs = part[0] * 3600 + part[1] * 60 + part[2];
    if (clock_origin < 0) return static_cast<float>(secs);
    long t = secs - clock_origin;
    if (t < -43200) t += 86400;
    return static_cast<float>(t);
}

/// <summary>A typed hold "m:ss" or whole seconds ("1:40" and "100" are both 100 s); nothing for a negative or other text.</summary>
inline std::optional<float> parse_hold(std::wstring_view typed) {
    const std::wstring s = detail::trim(std::wstring(typed));
    const size_t c = s.find(L':');
    if (c == std::wstring::npos) {
        const std::optional<long> v = detail::digits(s);
        return v ? std::optional<float>(static_cast<float>(*v)) : std::nullopt;
    }
    const std::optional<long> m = detail::digits(std::wstring_view(s).substr(0, c));
    const std::optional<long> sec = detail::digits(std::wstring_view(s).substr(c + 1));
    if (!m || !sec || *sec > 59) return std::nullopt;
    return static_cast<float>(*m * 60 + *sec);
}

/// <summary>The flight as the agreed plan has it (for "Reset route"); an empty flight for a bad index.</summary>
inline route::Flight reset_flight(const route::Plan& agreed, int flight) {
    if (flight < 0 || static_cast<size_t>(flight) >= agreed.flights.size()) return route::Flight{};
    return agreed.flights[static_cast<size_t>(flight)];
}

/// <summary>What the leg modal's fields do to point `wp` and the leg leaving it.</summary>
inline Preview preview_leg(const route::Plan& plan, int flight, size_t wp, const LegFields& in, int unit, int clock_origin, const route::CheckInput& chk) {
    if (flight < 0 || static_cast<size_t>(flight) >= plan.flights.size() || wp >= plan.flights[static_cast<size_t>(flight)].wps.size())
        return detail::bad(plan, L"No such leg");
    const bool has_leg = wp + 1 < plan.flights[static_cast<size_t>(flight)].wps.size();
    const std::wstring speed = detail::trim(in.speed), alt = detail::trim(in.alt), hold = detail::trim(in.hold);
    std::optional<float> ias, metres, secs;
    if ((in.use_cruise || !speed.empty()) && !has_leg) return detail::bad(plan, L"No leg after the last point");
    if (in.use_cruise) {
        if (!std::isfinite(in.cruise_ias) || !(in.cruise_ias > 0)) return detail::bad(plan, L"Cruise speed unknown for this aircraft");
    } else if (!speed.empty()) {
        ias = route::parse_speed(detail::narrow(speed), unit);
        if (!ias) return detail::bad(plan, L"Speed: type a number");
    }
    if (!alt.empty()) {
        metres = parse_alt(detail::narrow(alt), unit);
        if (!metres) return detail::bad(plan, L"Altitude: type a number");
    }
    if (!hold.empty()) {
        secs = parse_hold(hold);
        if (!secs) return detail::bad(plan, L"Hold: type m:ss or seconds");
    }

    const route::Flight& was = plan.flights[static_cast<size_t>(flight)];
    route::Flight f = edit_leg(was, wp, std::nullopt, metres);
    if (metres && in.cascade_alt && route::is_nav(f.wps[wp])) route::set_alt_cascade(f, wp, *metres);
    if (ias) f = edit_leg(f, wp + 1, ias, std::nullopt);
    if (in.use_cruise) {
        f.wps[wp + 1].speed_tas = route::tas_from_ias(in.cruise_ias, f.wps[wp + 1].alt);
        f.wps[wp + 1].set_speed = false;
    }
    if (secs) route::set_hold(f, wp, *secs);

    Preview pv;
    pv.after = plan;
    pv.after.flights[static_cast<size_t>(flight)] = f;
    for (size_t i = wp; i < f.wps.size(); ++i)
        if (f.wps[i].alt != was.wps[i].alt)
            pv.lines.push_back(detail::point_label(f, i) + L" altitude: " +
                               detail::change(detail::wide(route::fmt_alt(was.wps[i].alt, unit)), detail::wide(route::fmt_alt(f.wps[i].alt, unit))));
    for (size_t i = wp + 1; i < f.wps.size(); ++i) {
        const float a = route::arrival(was, i), b = route::arrival(f, i);
        if (std::fabs(a - b) >= 0.5f)
            pv.lines.push_back(L"Arrive " + detail::point_label(f, i) + L": " + detail::change(clock_text(a, clock_origin), clock_text(b, clock_origin)));
    }
    if (chk.power && has_leg) {
        const route::Waypoint& a = was.wps[wp + 1];
        const route::Waypoint& b = f.wps[wp + 1];
        const float pa = a.speed_tas > 0 ? chk.power(flight, a.speed_tas, a.alt) : std::numeric_limits<float>::quiet_NaN();
        const float pb = b.speed_tas > 0 ? chk.power(flight, b.speed_tas, b.alt) : std::numeric_limits<float>::quiet_NaN();
        if (std::isfinite(pa) && std::isfinite(pb) && std::fabs(pa - pb) >= 0.005f)
            pv.lines.push_back(L"Power on this leg: " + detail::change(detail::percent(pa), detail::percent(pb) + L" mil"));
    }
    pv.red_note = detail::new_problem(plan, pv.after, flight, unit, clock_origin, chk);
    return pv;
}

/// <summary>What the flight modal's take-off and TOT fields do to a flight.</summary>
inline Preview preview_flight(const route::Plan& plan, int flight, const FlightFields& in, int clock_origin, const route::CheckInput& chk) {
    if (flight < 0 || static_cast<size_t>(flight) >= plan.flights.size()) return detail::bad(plan, L"No such flight");
    const std::wstring takeoff = detail::trim(in.takeoff), tot = detail::trim(in.tot);
    std::optional<float> start, target;
    bool clear = false;
    if (!takeoff.empty()) {
        start = parse_clock(takeoff, clock_origin);
        if (!start) return detail::bad(plan, L"Take-off: type a time such as 14:02:30");
    }
    if (tot == L"-" || tot == L"none" || tot == L"None") clear = true;
    else if (!tot.empty()) {
        target = parse_clock(tot, clock_origin);
        if (!target) return detail::bad(plan, L"TOT: type a time such as 14:02:30, or - for none");
    }

    const route::Flight& was = plan.flights[static_cast<size_t>(flight)];
    route::Flight f = was;
    if (start) route::set_takeoff(f, *start);
    if (clear) route::set_tot_target(f, std::numeric_limits<float>::quiet_NaN());
    else if (target) route::set_tot_target(f, *target);

    Preview pv;
    pv.after = plan;
    pv.after.flights[static_cast<size_t>(flight)] = f;
    if (f.start != was.start) pv.lines.push_back(L"Take-off: " + detail::change(clock_text(was.start, clock_origin), clock_text(f.start, clock_origin)));
    const std::optional<float> ta = route::tot(was), tb = route::tot(f);
    if (ta && tb && std::fabs(*ta - *tb) >= 0.5f)
        pv.lines.push_back(L"Time on target: " + detail::change(clock_text(*ta, clock_origin), clock_text(*tb, clock_origin)));
    if (!std::isnan(f.tot_target) && (std::isnan(was.tot_target) || was.tot_target != f.tot_target))
        pv.lines.push_back(L"TOT asked for: " + clock_text(f.tot_target, clock_origin));
    else if (std::isnan(f.tot_target) && !std::isnan(was.tot_target))
        pv.lines.push_back(L"TOT asked for: none");
    pv.red_note = detail::new_problem(plan, pv.after, flight, 0, clock_origin, chk);
    return pv;
}

/// <summary>A speed as the number the Speed field is filled with (the display unit's kt or km/h, no suffix).</summary>
inline std::wstring speed_number(float ias, int unit) { return std::to_wstring(std::lround(ias * (unit == 0 ? 1.94268f : 3.6f))); }

/// <summary>An altitude as the number the Altitude field is filled with (feet or metres, no suffix).</summary>
inline std::wstring alt_number(float metres, int unit) { return std::to_wstring(std::lround(unit == 0 ? metres * 3.28084f : metres)); }

/// <summary>A hold as m:ss (the minutes run past 59).</summary>
inline std::wstring hold_text(float seconds) {
    const long t = (std::max)(0L, std::lround(seconds));
    return std::to_wstring(t / 60) + L":" + (t % 60 < 10 ? L"0" : L"") + std::to_wstring(t % 60);
}

/// <summary>What a field says for the preview: empty when it still holds what it was filled with (so a rounded fill never changes the value).</summary>
inline std::wstring unless_unchanged(const std::wstring& typed, const std::wstring& filled) {
    const std::wstring t = detail::trim(typed);
    return t == detail::trim(filled) ? std::wstring() : t;
}

/// <summary>The change log text of a leg edit of point `wp` (its number is the index + 1, as the legs list shows it): each changed field
/// old -> new as the legs list formats it, "OYSTER Waypoint 3 speed 294 -> 180, alt 15,000 -> 20,000 (+2 after)". Speed is the leg
/// leaving the point; a cascade counts the later points whose altitude changed too.</summary>
inline std::string edit_summary_leg(const route::Flight& was, const route::Flight& now, size_t wp, int unit) {
    if (wp >= was.wps.size() || was.wps.size() != now.wps.size()) return fit_summary(now.name + " edited a waypoint");
    std::string s = now.name + " " + detail::narrow(detail::point_label(now, wp));
    std::vector<std::string> parts;
    auto one = [](const char* what, const std::wstring& a, const std::wstring& b) { return std::string(what) + " " + detail::narrow(a) + " -> " + detail::narrow(b); };
    if (wp + 1 < was.wps.size()) {
        const float a = was.wps[wp + 1].speed_tas, b = now.wps[wp + 1].speed_tas;
        const std::wstring sa = detail::speed_cell(was, wp, unit), sb = detail::speed_cell(now, wp, unit);
        if (a != b && sa != sb) parts.push_back(one("speed", sa, sb));
    }
    if (was.wps[wp].alt != now.wps[wp].alt) {
        std::string t = one("alt", detail::alt_cell(was.wps[wp].alt, unit), detail::alt_cell(now.wps[wp].alt, unit));
        size_t later = 0;
        for (size_t i = wp + 1; i < now.wps.size(); ++i) later += was.wps[i].alt != now.wps[i].alt;
        if (later > 0) t += " (+" + std::to_string(later) + " after)";
        parts.push_back(t);
    }
    if (was.wps[wp].loiter != now.wps[wp].loiter) {
        auto hold = [](float v) { return v > 0 ? hold_text(v) : std::wstring(L"none"); };
        parts.push_back(one("hold", hold(was.wps[wp].loiter), hold(now.wps[wp].loiter)));
    }
    if (parts.empty()) return fit_summary(s + " edited");
    for (size_t k = 0; k < parts.size(); ++k) s += (k ? ", " : " ") + parts[k];
    return fit_summary(s);
}

/// <summary>The change log text of a take-off or TOT edit: "OYSTER take-off 14:02:30 -> 14:05:00, TOT none -> 14:32:00".</summary>
inline std::string edit_summary_flight(const route::Flight& was, const route::Flight& now, int origin) {
    std::string s = now.name;
    bool any = false;
    auto add = [&](const std::string& t) { s += (any ? ", " : " ") + t; any = true; };
    if (was.start != now.start) add("take-off " + detail::narrow(clock_text(was.start, origin)) + " -> " + detail::narrow(clock_text(now.start, origin)));
    const bool wn = std::isnan(was.tot_target), nn = std::isnan(now.tot_target);
    if (wn != nn || (!wn && was.tot_target != now.tot_target))
        add("TOT " + (wn ? std::string("none") : detail::narrow(clock_text(was.tot_target, origin))) + " -> " +
            (nn ? std::string("none") : detail::narrow(clock_text(now.tot_target, origin))));
    return fit_summary(any ? s : s + " changed its times");
}

inline std::string edit_summary_reset(const std::string& callsign) { return fit_summary(callsign + " reset its route"); }

}  // namespace LazyWorks::SF2Patch::brief
