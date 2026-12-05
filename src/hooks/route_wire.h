#pragma once
// The route table's wire flights and a mission's text, with no game calls (unit tested): decoding the file, rebuilding
// each flight from the pristine mission, and applying the table's entries in the host's order.
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "hooks/route_plan.h"
#include "hooks/route_text.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::route {

static_assert(net::kRouteCmdDepart == static_cast<uint8_t>(Cmd::Depart) && net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Takeoff)) && net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Depart)) &&
              net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Approach)) && net::route_cmd_fixed(static_cast<uint8_t>(Cmd::LandLineup)) &&
              net::route_cmd_fixed(static_cast<uint8_t>(Cmd::LandTouchdown)) && !net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Waypoint)) &&
              !net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Marshal)) && !net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Initial)) &&
              !net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Objective)) && !net::route_cmd_fixed(static_cast<uint8_t>(Cmd::Other)),
              "net::route_cmd_fixed must match route::is_fixed");

/// <summary>A mission file's text: UTF-16LE with a byte-order mark, or 8-bit (each byte one character). False for a
/// big-endian or odd-length UTF-16 file.</summary>
inline bool decode_text(const std::vector<uint8_t>& bytes, std::wstring* out, bool* utf16) {
    out->clear();
    *utf16 = bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE;
    if (bytes.size() >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) return false;
    if (*utf16) {
        if (bytes.size() % 2) return false;
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) out->push_back(static_cast<wchar_t>(bytes[i] | bytes[i + 1] << 8));
    } else {
        for (const uint8_t b : bytes) out->push_back(static_cast<wchar_t>(b));
    }
    return true;
}

/// <summary>The bytes of text in the file's own encoding (8-bit: a character past 0xFF becomes '?').</summary>
inline std::vector<uint8_t> encode_text(const std::wstring& text, bool utf16) {
    std::vector<uint8_t> out;
    if (utf16) {
        out.reserve(2 + text.size() * 2);
        out.push_back(0xFF);
        out.push_back(0xFE);
        for (const wchar_t c : text) {
            out.push_back(static_cast<uint8_t>(c & 0xFF));
            out.push_back(static_cast<uint8_t>((c >> 8) & 0xFF));
        }
    } else {
        out.reserve(text.size());
        for (const wchar_t c : text) out.push_back(c < 0x100 ? static_cast<uint8_t>(c) : '?');
    }
    return out;
}

inline const char* command_of(Cmd c) {
    switch (c) {
    case Cmd::Takeoff: return "TAKEOFF";
    case Cmd::Depart: return "DEPART";
    case Cmd::Marshal: return "MARSHAL_POINT";
    case Cmd::Initial: return "INITIAL_POINT";
    case Cmd::Objective: return "OBJECTIVE_POINT";
    case Cmd::Approach: return "APPROACH";
    case Cmd::LandLineup: return "LAND_LINEUP";
    case Cmd::LandTouchdown: return "LAND_TOUCHDOWN";
    default: return "WAYPOINT";
    }
}

/// <summary>The wire state of a flight. A waypoint with no `src` that is not inserted takes its position among the
/// waypoints that are not inserted.</summary>
inline net::RouteFlight to_wire(const Flight& f, uint32_t flight_key) {
    net::RouteFlight w;
    w.section = static_cast<uint16_t>(f.section);
    w.flight_key = flight_key;
    w.start = f.start;
    w.tot_target = f.tot_target;
    uint8_t kept = 0;
    for (const Waypoint& p : f.wps) {
        net::RouteWaypoint o;
        o.cmd = static_cast<uint8_t>(p.cmd);
        o.x = p.x;
        o.z = p.z;
        o.alt = p.alt;
        o.speed = p.speed_tas;
        o.loiter = p.loiter;
        if (p.inserted) {
            o.src = 0;
            o.flags = net::kRouteWpInserted;
        } else {
            ++kept;
            o.src = p.src ? p.src : kept;
        }
        if (p.objective) o.flags |= net::kRouteWpObjective;
        if (p.set_speed) o.flags |= net::kRouteWpSetSpeed;
        if (p.set_alt) o.flags |= net::kRouteWpSetAlt;
        w.wps.push_back(o);
    }
    return w;
}

/// <summary>The flight a wire state stands for, rebuilt on the pristine flight `base`: the numbers and flags are the
/// wire's; a waypoint's command text, size and other keys come from base's waypoint `src` (1-based), a new one (src 0)
/// is a marshal point. False when `src` is not a waypoint of base.</summary>
inline bool from_wire(const net::RouteFlight& w, const Flight& base, Flight* out) {
    Flight f = base;
    f.start = w.start;
    f.tot_target = w.tot_target;
    f.set_tot = !std::isnan(w.tot_target);
    f.wps.clear();
    for (const net::RouteWaypoint& p : w.wps) {
        Waypoint o;
        const Waypoint* from = nullptr;
        if (p.src != 0) {
            if (p.src > base.wps.size()) return false;
            from = &base.wps[static_cast<size_t>(p.src) - 1];
        }
        o.cmd = static_cast<Cmd>(p.cmd);
        if (from && from->cmd == o.cmd) {
            o.command = from->command;
        } else if (from && o.cmd == Cmd::Other) {
            o.command = from->command;
        } else {
            o.command = command_of(o.cmd);
        }
        if (from) {
            o.size = from->size;
            o.extra = from->extra;
        }
        o.x = p.x;
        o.z = p.z;
        o.alt = p.alt;
        o.speed_tas = p.speed;
        o.loiter = p.loiter;
        o.objective = (p.flags & net::kRouteWpObjective) != 0;
        o.set_speed = (p.flags & net::kRouteWpSetSpeed) != 0;
        o.set_alt = (p.flags & net::kRouteWpSetAlt) != 0;
        o.inserted = (p.flags & net::kRouteWpInserted) != 0;
        o.src = p.src;
        f.wps.push_back(std::move(o));
    }
    *out = std::move(f);
    return true;
}

/// <summary>Whether two TOT targets are equal, NaN (none) counting as equal to NaN.</summary>
inline bool same_tot(float a, float b) { return std::isnan(a) ? std::isnan(b) : a == b; }

/// <summary>Whether two states of a flight write the same lines.</summary>
inline bool same_route(const Flight& a, const Flight& b) {
    if (a.start != b.start || !same_tot(a.tot_target, b.tot_target) || a.wps.size() != b.wps.size()) return false;
    for (size_t i = 0; i < a.wps.size(); ++i) {
        const Waypoint &x = a.wps[i], &y = b.wps[i];
        if (x.command != y.command || x.x != y.x || x.z != y.z || x.alt != y.alt || x.speed_tas != y.speed_tas ||
            x.loiter != y.loiter || x.objective != y.objective || x.size != y.size || x.inserted != y.inserted ||
            x.extra != y.extra)
            return false;
    }
    return true;
}

/// <summary>True when a flight that `after` changes from `before` is no longer as `before` has it in `current`: the edit was
/// made on a plan that has since moved.</summary>
inline bool base_moved(const Plan& before, const Plan& after, const Plan& current) {
    for (size_t i = 0; i < after.flights.size(); ++i) {
        if (i < before.flights.size() && same_route(before.flights[i], after.flights[i])) continue;
        if (i >= before.flights.size() || i >= current.flights.size() || !same_route(before.flights[i], current.flights[i])) return true;
    }
    return false;
}

/// <summary>The pristine plan with every entry's `after` flights put on, in the order given (the host's). `touched[i]`
/// is set for each flight an entry changed; `skipped` counts the flights of the entries that this mission does not
/// hold (no such section, another flight under that key, a source waypoint that is not there).</summary>
inline Plan apply_entries(const Plan& pristine, const std::vector<net::RouteEdit>& entries, std::vector<bool>* touched,
                          size_t* skipped) {
    Plan p = pristine;
    touched->assign(p.flights.size(), false);
    *skipped = 0;
    for (const net::RouteEdit& e : entries)
        for (const net::RouteFlight& w : e.after) {
            size_t at = p.flights.size();
            for (size_t i = 0; i < p.flights.size() && at == p.flights.size(); ++i)
                if (p.flights[i].section == w.section) at = i;
            Flight f;
            if (at == p.flights.size() || w.flight_key != at || !from_wire(w, pristine.flights[at], &f)) {
                ++*skipped;
                continue;
            }
            p.flights[at] = std::move(f);
            (*touched)[at] = true;
        }
    return p;
}

/// <summary>The pristine plan as the host's line-up left it: only the entries of kind LineUp that no Undo took back. A flight
/// that a pilot edited keeps no trace of the edit here, but keeps its line-up.</summary>
inline Plan agreed_plan(const Plan& pristine, const std::vector<net::RouteEdit>& entries) {
    std::vector<net::RouteEdit> lineups;
    for (const net::RouteEdit& e : entries) {
        if (e.kind != net::RouteKind::LineUp) continue;
        bool undone = false;
        for (const net::RouteEdit& u : entries) undone |= u.kind == net::RouteKind::Undo && u.undoes == e.seq;
        if (!undone) lineups.push_back(e);
    }
    std::vector<bool> touched;
    size_t skipped = 0;
    return apply_entries(pristine, lineups, &touched, &skipped);
}

/// <summary>The flights of `plan` that differ from the pristine ones, for apply_flights.</summary>
inline std::vector<Flight> changed_flights(const Plan& pristine, const Plan& plan) {
    std::vector<Flight> out;
    for (size_t i = 0; i < plan.flights.size() && i < pristine.flights.size(); ++i)
        if (!same_route(pristine.flights[i], plan.flights[i])) out.push_back(plan.flights[i]);
    return out;
}

/// <summary>The packages a line-up may take now: each holds a flight with a seated human and none of its flights has a
/// table entry (`touched[i]`, by plan flight index), so no lead's or earlier line-up edit is overridden. `pilots` is the
/// seated flights inside them (what line_up wants), `flights` every flight of them (what may be changed).</summary>
struct LineupScope {
    std::vector<int> pilots, flights;
    size_t packages = 0;
};
inline LineupScope lineup_scope(const std::vector<std::vector<int>>& pkgs, const std::vector<int>& seated, const std::vector<bool>& touched) {
    LineupScope out;
    for (const std::vector<int>& pkg : pkgs) {
        bool has_pilot = false, edited = false;
        for (const int i : pkg) {
            if (std::find(seated.begin(), seated.end(), i) != seated.end()) has_pilot = true;
            if (i >= 0 && static_cast<size_t>(i) < touched.size() && touched[static_cast<size_t>(i)]) edited = true;
        }
        if (!has_pilot || edited) continue;
        ++out.packages;
        for (const int i : pkg) {
            out.flights.push_back(i);
            if (std::find(seated.begin(), seated.end(), i) != seated.end()) out.pilots.push_back(i);
        }
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::route
