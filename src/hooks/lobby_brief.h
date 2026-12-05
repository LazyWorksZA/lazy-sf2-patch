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

#include "hooks/brief_glyphs.h"
#include "hooks/lobby_picker.h"
#include "hooks/perf_card.h"
#include "hooks/route_absorb.h"
#include "hooks/route_plan.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::brief {

using ListRow = hooks::picker::ListRow;

inline constexpr const char* kDash = "\xE2\x80\x94";   // em dash, UTF-8
inline constexpr const wchar_t* kDashW = L"\u2014";

/// <summary>`s` cut to a box of `box_px` pixels at an average `char_px` pixels a character, the cut shown with the ellipsis.</summary>
inline std::wstring fit_text(const std::wstring& s, int box_px, int char_px) {
    if (char_px <= 0) return s;
    const size_t room = box_px > 0 ? static_cast<size_t>(box_px / char_px) : 0;
    if (s.size() <= room) return s;
    const std::wstring ell = kEllipsis;
    if (room <= ell.size()) return s.substr(0, room);
    return s.substr(0, room - ell.size()) + ell;
}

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

/// <summary>One tab of the overview: the flights of one objective that fly together. `kind` is "package" (a strike and the flights
/// timed to it), "CAP", "later wave" (the other flights over the area) or "flights" (an area with no strike).</summary>
struct Group {
    std::string area, kind;
    std::vector<int> flights;  // plan indexes, the strike first
};

/// <summary>Per objective (TargetArea, in file order): each package whose strike hits it, then the area's CAP flights, then its
/// other flights as a later wave.</summary>
inline std::vector<Group> groups(const route::Plan& plan) {
    std::vector<Group> out;
    const std::vector<std::vector<int>> pkgs = route::packages(plan);
    for (const std::string& area : areas(plan)) {
        std::vector<int> taken;
        bool any_package = false;
        for (const std::vector<int>& pkg : pkgs)
            if (plan.flights[static_cast<size_t>(pkg[0])].target_area == area) {
                out.push_back({area, "package", pkg});
                taken.insert(taken.end(), pkg.begin(), pkg.end());
                any_package = true;
            }
        std::vector<int> cap, other;
        for (size_t i = 0; i < plan.flights.size(); ++i) {
            const route::Flight& f = plan.flights[i];
            if (f.alignment != "friendly" || f.target_area != area || std::find(taken.begin(), taken.end(), static_cast<int>(i)) != taken.end()) continue;
            (acmi::to_lower_ascii(f.mission_type) == "cap" ? cap : other).push_back(static_cast<int>(i));
        }
        if (!other.empty()) out.push_back({area, any_package ? "later wave" : "flights", other});
        if (!cap.empty()) out.push_back({area, "CAP", cap});
    }
    return out;
}

/// <summary>"target · group (count)", as the board's tab reads.</summary>
inline std::wstring group_label(const Group& g) {
    return detail::wide(g.area) + L" \u00B7 " + detail::wide(g.kind) + L" (" + std::to_wstring(g.flights.size()) + L")";
}

/// <summary>The two lines above the flight list: what the group's timing rule is, and how to read the list.</summary>
inline std::vector<std::wstring> group_note(const Group& g) {
    std::wstring rule = g.kind == "package" ? L"Package: TOT within \u00B170 s of the strike"
                        : g.kind == "CAP"  ? L"CAP: covers the area, not timed to a strike"
                                           : L"Own timing: not part of a package";
    return {rule, L"Click a flight to show only its route"};
}

/// <summary>The group a flight is in, or -1.</summary>
inline int group_of(const std::vector<Group>& gs, int flight) {
    for (size_t i = 0; i < gs.size(); ++i)
        if (std::find(gs[i].flights.begin(), gs[i].flights.end(), flight) != gs[i].flights.end()) return static_cast<int>(i);
    return -1;
}

/// <summary>The lowest human seat of a flight (seat = flight * 4 + member) and that pilot's callsign; empty for an AI flight.</summary>
inline std::wstring lead_name(const std::vector<int>& seats, const std::vector<std::wstring>& names, int flight) {
    int best = -1;
    std::wstring who;
    for (size_t i = 0; i < seats.size(); ++i)
        if (seats[i] >= 0 && seats[i] / net::kSeatMembers == flight && (best < 0 || seats[i] < best)) {
            best = seats[i];
            who = i < names.size() ? names[i] : std::wstring();
        }
    return who;
}

struct FlightRow {
    int flight = -1;
    std::wstring name, detail;
};

/// <summary>One row per flight: callsign, and "type · task · lead PILOT" (or "AI").</summary>
inline std::vector<FlightRow> flight_rows(const route::Plan& plan, const std::vector<int>& flights, const std::vector<int>& seats,
                                          const std::vector<std::wstring>& names) {
    std::vector<FlightRow> rows;
    for (const int i : flights) {
        if (i < 0 || static_cast<size_t>(i) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(i)];
        const std::wstring lead = lead_name(seats, names, i);
        FlightRow r;
        r.flight = i;
        r.name = hooks::picker::fit(detail::wide(f.name), 12);
        r.detail = hooks::picker::fit(detail::wide(f.type) + L" \u00B7 " + detail::wide(hooks::picker::task_text(f.mission_type.c_str())) + L" \u00B7 " +
                                          (lead.empty() ? std::wstring(L"AI") : L"lead " + lead), 31);
        rows.push_back(std::move(r));
    }
    return rows;
}

/// <summary>"Task · Theatre · first take-off h:mm:ss" (the take-off is a time of day when `origin` is known).</summary>
inline std::wstring mission_line(const route::Plan& plan, const std::wstring& theatre, int origin) {
    const route::Flight* first = nullptr;
    const route::Flight* strike = nullptr;
    for (const route::Flight& f : plan.flights) {
        if (f.alignment != "friendly") continue;
        if (!first || f.start < first->start) first = &f;
        if (!strike && acmi::to_lower_ascii(f.mission_type) == "strike") strike = &f;
    }
    if (!first) return L"";
    const route::Flight& lead = strike ? *strike : *first;
    std::wstring s = detail::wide(hooks::picker::task_text(lead.mission_type.c_str()));
    if (!theatre.empty()) s += L" \u00B7 " + theatre;
    return s + L" \u00B7 first take-off " + clock_text(first->start, origin);
}

enum class Check { None, Good, Muted, Warn };

struct TimingRow {
    int flight = -1;
    std::wstring name, takeoff, cruise, hold, tot, check;
    Check kind = Check::None;
};

/// <summary>The cruise speed of a flight as its legs fly it: the marshal point's speed, else the first leg after the departure
/// that has one (indicated, in the display unit).</summary>
inline std::wstring cruise_text(const route::Flight& f, int unit) {
    const route::Waypoint* pick = nullptr;
    for (const route::Waypoint& w : f.wps)
        if (w.cmd == route::Cmd::Marshal && w.speed_tas > 0) {
            pick = &w;
            break;
        }
    for (size_t i = 2; !pick && i < f.wps.size(); ++i)
        if (f.wps[i].speed_tas > 0) pick = &f.wps[i];
    return pick ? detail::wide(route::fmt_speed(route::ias_from_tas(pick->speed_tas, pick->alt), unit)) : std::wstring(kDashW);
}

/// <summary>One row per flight of `flights` (plan indexes, the strike first): name, take-off, cruise, hold at the marshal point, TOT
/// and the check against the strike of its group. Cells that differ from `before` carry the arrow and the shift.</summary>
inline std::vector<TimingRow> timing_table(const route::Plan& plan, const std::vector<int>& flights, const route::Plan* before, int unit,
                                           int origin = -1) {
    const std::vector<std::vector<int>> pkgs = route::packages(plan);
    auto strike_of = [&](int i, bool* member) -> int {
        for (const auto& p : pkgs)
            if (std::find(p.begin(), p.end(), i) != p.end()) {
                *member = true;
                return p[0];
            }
        *member = false;
        return -1;
    };
    std::vector<TimingRow> rows;
    for (const int i : flights) {
        if (i < 0 || static_cast<size_t>(i) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(i)];
        const route::Flight* b = before && static_cast<size_t>(i) < before->flights.size() ? &before->flights[static_cast<size_t>(i)] : nullptr;
        TimingRow r;
        r.flight = i;
        r.name = hooks::picker::fit(detail::wide(f.name), 11);
        r.takeoff = clock_text(f.start, origin) + (b ? marker(f.start - b->start) : L"");
        r.cruise = cruise_text(f, unit);
        bool has = false, had = false;
        const float hold = detail::marshal_hold(f, &has);
        const float was = b ? detail::marshal_hold(*b, &had) : 0;
        r.hold = has ? detail::wide(span_text(hold)) + (b && had ? marker(hold - was) : L"") : std::wstring(kDashW);
        const std::optional<float> t = route::tot(f);
        const std::optional<float> tb = b ? route::tot(*b) : std::nullopt;
        r.tot = t ? clock_text(*t, origin) + (tb ? marker(*t - *tb) : L"") : std::wstring(kDashW);
        bool member = false;
        const int s = strike_of(i, &member);
        if (s == i && t) {
            r.check = L"Package time";
            r.kind = Check::Good;
        } else if (s >= 0 && t) {
            const std::optional<float> ts = route::tot(plan.flights[static_cast<size_t>(s)]);
            if (ts) {
                const float d = *t - *ts;
                const std::wstring with = L"With " + hooks::picker::fit(detail::wide(plan.flights[static_cast<size_t>(s)].name), 10);
                r.check = std::fabs(d) < 0.5f ? with : with + L" " + (d > 0 ? L"+" : L"-") + detail::wide(span_text(d));
                r.kind = Check::Good;
            }
        } else if (t && !flights.empty()) {  // a flight outside any package: how far from the group's strike
            int lead = -1;
            for (const int j : flights) {
                const route::Flight& g = plan.flights[static_cast<size_t>(j)];
                if (j != i && acmi::to_lower_ascii(g.mission_type) == "strike" && route::tot(g)) lead = j;
            }
            if (lead >= 0) {
                const float d = *t - *route::tot(plan.flights[static_cast<size_t>(lead)]);
                r.check = detail::wide(span_text(d)) + (d < 0 ? L" ahead of the strike" : L" behind the strike");
                r.kind = Check::Muted;
                if (b && tb && before && static_cast<size_t>(lead) < before->flights.size()) {
                    const std::optional<float> was_strike = route::tot(before->flights[static_cast<size_t>(lead)]);
                    if (was_strike && std::fabs((*tb - *was_strike) - d) >= 1.0f) {
                        r.check = L"now " + r.check + L" (was " + detail::wide(span_text(*tb - *was_strike)) + L")";
                        r.kind = Check::Warn;
                    }
                }
            }
        }
        rows.push_back(std::move(r));
    }
    return rows;
}

struct LegRow {
    int wp = 0;  // the leg's end point (its waypoint index)
    std::wstring leg, dist, speed, alt, time, profile;
    bool changed = false;
};

/// <summary>The legs of a flight as the route editor's table reads them: "From → To", the distance with its change against
/// `before`, the indicated speed and altitude with their default/set tags, the time with an arrow when it moved, and the profile.</summary>
inline std::vector<LegRow> leg_table(const route::Flight& f, const route::Flight* before, int unit) {
    std::vector<LegRow> rows;
    const bool same = before && before->wps.size() == f.wps.size();
    auto dist_of = [](const route::Flight& g, size_t i) { return std::hypot(g.wps[i].x - g.wps[i - 1].x, g.wps[i].z - g.wps[i - 1].z); };
    const double per = unit == 0 ? 1852.0 : 1000.0;
    auto num = [&](double metres) { return static_cast<long>(std::lround(metres / per)); };
    for (size_t i = 1; i < f.wps.size(); ++i) {
        const route::Waypoint& a = f.wps[i - 1];
        const route::Waypoint& w = f.wps[i];
        LegRow r;
        r.wp = static_cast<int>(i);
        r.leg = detail::wide(detail::cmd_name(a)) + L" \u2192 " + detail::wide(detail::cmd_name(w));
        r.dist = detail::wide(detail::fmt("%ld", num(dist_of(f, i))) + (unit == 0 ? " nm" : " km"));
        if (same) {
            const long d = num(dist_of(f, i)) - num(dist_of(*before, i));
            if (d != 0) r.dist += (d > 0 ? L" +" : L" ") + std::to_wstring(d);
        }
        r.speed = w.speed_tas > 0 ? detail::wide(route::fmt_speed(route::ias_from_tas(w.speed_tas, w.alt), unit)) + (w.set_speed ? L"  set" : L"  default")
                                  : std::wstring(kDashW);
        r.alt = detail::wide(route::fmt_alt(w.alt, unit)) + (w.set_alt ? L"  set" : L"");
        r.time = detail::wide(span_text(route::leg_time(f, i)));
        if (same) {
            const float d = route::leg_time(f, i) - route::leg_time(*before, i);
            if (std::fabs(d) >= 0.5f) r.time += std::wstring(L" ") + (d > 0 ? kUp : kDown);
            r.changed = !detail::wp_same(f.wps[i], before->wps[i]) || !detail::wp_same(f.wps[i - 1], before->wps[i - 1]);
        }
        r.profile = i == 1 ? L"Climb" : w.alt >= 3000.0f ? L"Hi" : w.alt < 1000.0f ? L"Lo" : L"Mid";
        if (a.cmd == route::Cmd::Marshal) r.profile += L" \u00B7 hold " + detail::wide(span_text(a.loiter)) + L" at marshal";
        rows.push_back(std::move(r));
    }
    return rows;
}

struct CardRow {
    std::wstring label, value;
};

/// <summary>The performance card's five speed rows and the cruise power. A value that cannot be computed is a dash.</summary>
struct CardText {
    std::vector<CardRow> speeds;
    std::wstring power;       // "61% mil"
    float power_fraction = 0;  // 0..1 for the bar
    bool over = false;
};

inline CardText card_text(const perf::Card& c, int unit) {
    auto speed = [&](float v) { return std::isfinite(v) ? detail::wide(route::fmt_speed(v, unit)) : std::wstring(kDashW); };
    auto about = [&](float v) { return std::isfinite(v) ? L"~" + detail::wide(route::fmt_speed(v, unit)) : std::wstring(kDashW); };
    CardText t;
    t.speeds = {{L"Take-off", about(c.takeoff)}, {L"Climb", speed(c.climb)}, {L"Cruise", speed(c.cruise)}, {L"Approach", about(c.approach)}, {L"Stall", speed(c.stall)}};
    t.power = std::isfinite(c.cruise_power) ? detail::wide(detail::fmt("%ld%% mil", std::lround(c.cruise_power * 100.0f))) : std::wstring(kDashW);
    t.power_fraction = std::isfinite(c.cruise_power) ? c.cruise_power : 0.0f;
    t.over = c.over && std::isfinite(c.cruise_power);
    return t;
}

/// <summary>Breaks text at spaces into lines of at most `width` characters (a longer word is cut).</summary>
inline std::vector<std::wstring> wrap(const std::wstring& text, size_t width) {
    std::vector<std::wstring> lines;
    std::wstring line;
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find(L' ', p);
        if (e == std::wstring::npos) e = text.size();
        std::wstring word = text.substr(p, e - p);
        p = e + 1;
        if (word.empty()) continue;
        while (word.size() > width) {
            if (!line.empty()) lines.push_back(std::move(line)), line.clear();
            lines.push_back(word.substr(0, width));
            word.erase(0, width);
        }
        if (!line.empty() && line.size() + 1 + word.size() > width) lines.push_back(std::move(line)), line.clear();
        line += (line.empty() ? L"" : L" ") + word;
    }
    if (!line.empty()) lines.push_back(std::move(line));
    return lines;
}

/// <summary>A time difference as "m:ss", with "later" or "earlier" after it ("0:52 later").</summary>
inline std::wstring later_text(float delta) { return detail::wide(span_text(delta)) + (delta > 0 ? L" later" : L" earlier"); }

/// <summary>The drag banner (board 16): the moved point, the flight's new arrival at its target, and what the drop does.</summary>
inline std::wstring drag_banner(const route::Flight& before, const route::Flight& moved, const std::string& point) {
    const float d = route::detail::delta_of(before, moved);
    const std::wstring target = moved.target_area.empty() ? std::wstring(L"the target") : detail::wide(moved.target_area);
    std::wstring s = L"Dragging the " + detail::wide(point) + L": " + detail::wide(moved.name);
    if (std::fabs(d) < 0.5f) return s + L" still reaches " + target + L" at the same time.";
    return s + L" now reaches " + target + L" " + later_text(d) + L". When you drop it, you pick what absorbs the " + detail::wide(span_text(d)) + L".";
}

/// <summary>What a moved waypoint is called in the banner and the prompt's header ("marshal point", "IP", "waypoint").</summary>
inline std::string point_name(const route::Waypoint& w) {
    switch (w.cmd) {
    case route::Cmd::Marshal: return "marshal point";
    case route::Cmd::Initial: return "IP";
    default: return "waypoint";
    }
}

/// <summary>The absorb prompt's text (board 17): the header, the sentence under it, and each of the four choices as a title with
/// its before and after values and an explanation of up to two lines.</summary>
struct AbsorbText {
    std::wstring header, sentence;
    struct Choice {
        std::wstring title;
        std::vector<std::wstring> lines;
        bool allowed = false;
    };
    std::vector<Choice> choices;
};

inline std::wstring signed_span(float s) { return (s < -0.5f ? L"-" : L"") + detail::wide(span_text(s)); }

inline std::wstring leg_name(const route::Flight& f, size_t i) {
    return i == 0 || i >= f.wps.size() ? std::wstring(L"route") : detail::wide(detail::cmd_name(f.wps[i - 1])) + L" \u2192 " + detail::wide(detail::cmd_name(f.wps[i]));
}

/// <param name="what">The header's words after the callsign ("marshal point moved", "speed changed").</param>
inline AbsorbText absorb_text(const route::Plan& before, const route::Plan& edited, int flight, const std::vector<route::Option>& opts, int unit,
                              const std::string& what, int origin = -1) {
    AbsorbText t;
    const size_t fi = static_cast<size_t>(flight);
    if (flight < 0 || fi >= before.flights.size() || fi >= edited.flights.size() || opts.size() != 4) return t;
    const route::Flight& b = before.flights[fi];
    const route::Flight& e = edited.flights[fi];
    const float delta = opts[0].delta_s;
    const std::wstring name = detail::wide(e.name);
    t.header = name + L": " + detail::wide(what);
    double len_b = 0, len_e = 0;
    for (size_t i = 1; i < b.wps.size(); ++i) len_b += std::hypot(b.wps[i].x - b.wps[i - 1].x, b.wps[i].z - b.wps[i - 1].z);
    for (size_t i = 1; i < e.wps.size(); ++i) len_e += std::hypot(e.wps[i].x - e.wps[i - 1].x, e.wps[i].z - e.wps[i - 1].z);
    const double per = unit == 0 ? 1852.0 : 1000.0;
    const long dl = static_cast<long>(std::lround((len_e - len_b) / per));
    const std::wstring target = e.target_area.empty() ? std::wstring(L"its target") : detail::wide(e.target_area);
    if (dl != 0) t.sentence = L"The new route is " + std::to_wstring(std::labs(dl)) + (unit == 0 ? L" nm " : L" km ") + (dl > 0 ? L"longer: " : L"shorter: ");
    if (std::fabs(delta) < 0.5f) t.sentence += name + L" reaches " + target + L" at the same time. Pick what absorbs it.";
    else t.sentence += name + L" reaches " + target + L" " + later_text(delta) + L" than planned. Pick what absorbs it.";

    const std::wstring d = detail::wide(span_text(delta));
    t.choices.resize(4);
    for (size_t k = 0; k < 4; ++k) {
        t.choices[k].allowed = opts[k].allowed;
        const route::Plan after = opts[k].allowed ? route::apply(before, edited, flight, opts[k].what) : edited;
        const route::Flight& a = after.flights[fi];
        std::wstring expl;
        switch (opts[k].what) {
        case route::Absorb::Hold: {
            const int m = route::detail::first_marshal(e);
            t.choices[k].title = L"Hold at the marshal point";
            if (m >= 0) t.choices[k].title += L" \u00B7 " + detail::wide(span_text(e.wps[static_cast<size_t>(m)].loiter)) + L" \u2192 " + signed_span(e.wps[static_cast<size_t>(m)].loiter - delta);
            expl = opts[k].allowed ? name + L" waits at the marshal point " + d + (delta > 0 ? L" less. Only " : L" longer. Only ") + name + L" changes."
                                   : L"Not possible: " + detail::wide(opts[k].reason) + L".";
            break;
        }
        case route::Absorb::Cruise: {
            t.choices[k].title = L"Cruise speed";
            const std::vector<size_t> legs = route::detail::cruise_legs(b, e);
            if (!legs.empty()) {
                const size_t l = legs.front();
                t.choices[k].title += L" \u00B7 " + leg_name(e, l) + L" " + detail::wide(route::fmt_speed(route::ias_from_tas(e.wps[l].speed_tas, e.wps[l].alt), unit));
                if (opts[k].allowed) t.choices[k].title += L" \u2192 " + detail::wide(route::fmt_speed(route::ias_from_tas(a.wps[l].speed_tas, a.wps[l].alt), unit));
                if (legs.size() > 1) t.choices[k].title += L" (+" + std::to_wstring(legs.size() - 1) + L" more)";
            }
            expl = opts[k].allowed ? L"Only the default-speed legs after the change, up to the target. Legs set by hand keep their speed. Only " + name + L" changes."
                                   : L"Not possible: " + detail::wide(opts[k].reason) + L".";
            break;
        }
        case route::Absorb::Takeoff: {
            t.choices[k].title = L"Take-off \u00B7 " + clock_text(e.start, origin) + L" \u2192 " + clock_text(a.start, origin);
            expl = name + L" takes off " + d + (delta > 0 ? L" earlier." : L" later.");
            if (opts[k].new_mission_start_shift < -0.5f)
                expl = name + L" has the lobby's first take-off. Mission start moves " + detail::wide(span_text(opts[k].new_mission_start_shift)) +
                       L" earlier: every other flight waits " + detail::wide(span_text(opts[k].new_mission_start_shift)) + L" longer. Announced to the whole lobby; the host can change it back.";
            break;
        }
        case route::Absorb::Tot: {
            const std::optional<float> was = route::tot(b), now = route::tot(a);
            t.choices[k].title = L"TOT";
            if (was && now) t.choices[k].title += L" \u00B7 " + clock_text(*was, origin) + L" \u2192 " + clock_text(*now, origin);
            if (opts[k].moved_flights.empty()) expl = L"Only " + name + L"'s time on target moves.";
            else {
                std::wstring names;
                for (const int j : opts[k].moved_flights) names += (names.empty() ? L"" : L", ") + detail::wide(before.flights[static_cast<size_t>(j)].name);
                expl = L"The package follows, keeping its offsets: " + names + L" move " + d + L" too, by taking off " + d + (delta > 0 ? L" later." : L" earlier.") +
                       L" Announced to the whole lobby.";
            }
            break;
        }
        }
        std::vector<std::wstring> lines = wrap(expl, 98);
        if (lines.size() > 2) {
            lines.resize(2);
            lines[1] = hooks::picker::fit(lines[1] + L"...", 98);
        }
        t.choices[k].lines = std::move(lines);
    }
    return t;
}

/// <summary>The scroll offset that shows `row` in a window of `rows` rows, moving as little as it must.</summary>
inline int scroll_into_view(int scroll, int row, int rows) {
    if (row < scroll) return row < 0 ? 0 : row;
    if (row >= scroll + rows) return row - rows + 1;
    return scroll;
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

/// <summary>The shown flights whose waypoints this pilot may drag: those can_edit allows, none once the plan is frozen.</summary>
inline std::vector<int> editable_flights(bool host, int your_seat, const std::vector<int>& human_seats, const std::vector<int>& shown, bool frozen) {
    std::vector<int> out;
    if (frozen) return out;
    for (const int f : shown)
        if (can_edit(host, your_seat, human_seats, f)) out.push_back(f);
    return out;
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
