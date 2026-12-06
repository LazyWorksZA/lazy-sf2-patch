#pragma once
// The hover text of the stock Planning Map's units and waypoints with no game calls (unit tested): the parts the
// strip joins with " · ", in the short form (labels only where the value does not speak for itself).
// See lazy-sf2-recon: the hover text note (PlanningMapScreen.str keys, slots 14 and 18 of SingleMission.dll).
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "hooks/lobby_brief.h"
#include "hooks/lobby_picker.h"
#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::tips {

/// <summary>The game's texts the tips use (empty until filled); labels carry their own trailing colon.</summary>
struct Strings {
    std::wstring unit_name, base, aircraft, strength, estimated, unidentified, unknown, mission_label, callsign, target_area,
        waypoint, command_label, altitude, speed, timing, loiter_time, knots, kmph, ft, m, friendly_air, enemy_air,
        friendly_naval, enemy_naval;
    std::wstring mission[27];  // MissionType.str, by the record's mission number
    std::wstring command[10];  // WaypointType.str, by the waypoint's type number
};

/// <summary>The stock English texts, for a game text that cannot be read.</summary>
inline Strings english() {
    Strings s;
    s.unit_name = L"Unit Name:";
    s.base = L"Home Base:";
    s.aircraft = L"Aircraft:";
    s.strength = L"Strength:";
    s.estimated = L"(estimated)";
    s.unidentified = L"Unidentified";
    s.unknown = L"Unknown";
    s.mission_label = L"Mission:";
    s.callsign = L"Callsign:";
    s.target_area = L"Target Area:";
    s.waypoint = L"Waypoint:";
    s.command_label = L"Command:";
    s.altitude = L"Altitude:";
    s.speed = L"Speed:";
    s.timing = L"Timing:";
    s.loiter_time = L"Loiter Time:";
    s.knots = L"knots";
    s.kmph = L"km/h";
    s.ft = L"ft";
    s.m = L"m";
    s.friendly_air = L"FRIENDLY AIR UNIT";
    s.enemy_air = L"ENEMY AIR UNIT";
    s.friendly_naval = L"Friendly Naval Unit";
    s.enemy_naval = L"Enemy Naval Unit";
    static const wchar_t* const kMission[27] = {
        L"Fighter Sweep", L"Combat Air Patrol", L"Intercept", L"Escort", L"Strike", L"Close Air Support", L"Air Defense Suppression",
        L"Armed Reconnaissance", L"Anti-Shipping", L"Anti-Sub", L"Forward Air Control", L"Reconnaissance", L"Transport", L"Air Assault",
        L"Transfer", L"Training", L"Scripted", L"Ballon Busting", L"Balloon Defense", L"Precision Strike", L"Special Attack",
        L"Naval Search", L"Naval Attack", L"Escort Jamming", L"Escort Decoy", L"Cruise Missile Attack", L"Airborne Early Warning"};
    static const wchar_t* const kCommand[10] = {L"Navigation Point", L"Initial Point",   L"Objective Point", L"Marshall Point", L"Taxi Point",
                                                L"Take-off Point",   L"Departure Point", L"Approach Point",  L"Line-up Point",  L"Touch-down Point"};
    for (size_t i = 0; i < 27; ++i) s.mission[i] = kMission[i];
    for (size_t i = 0; i < 10; ++i) s.command[i] = kCommand[i];
    return s;
}

/// <summary>The game's texts through `text(file, key)` (null for an unknown key); what it cannot give stays as in `english()`.</summary>
template <class Fn>
Strings from_game(Fn text) {
    Strings s = english();
    auto get = [&](const wchar_t* file, const std::wstring& key, std::wstring& to) {
        if (const wchar_t* t = text(file, key.c_str()); t && *t) to = t;
    };
    auto pm = [&](const wchar_t* key, std::wstring& to) { get(L"PlanningMapScreen.str", key, to); };
    pm(L"TXT_MENU_UNIT_NAME", s.unit_name);
    pm(L"TXT_MENU_BASE", s.base);
    pm(L"TXT_MENU_AIRCRAFT", s.aircraft);
    pm(L"TXT_MENU_STRENGTH", s.strength);
    pm(L"TXT_MENU_ESTIMATED", s.estimated);
    pm(L"TXT_MENU_UNIDENTIFIED", s.unidentified);
    pm(L"TXT_MENU_UNKNOWN", s.unknown);
    pm(L"TXT_MENU_MISSION", s.mission_label);
    pm(L"TXT_MENU_CALLSIGN", s.callsign);
    pm(L"TXT_MENU_TARGET_AREA", s.target_area);
    pm(L"TXT_MENU_WAYPOINT", s.waypoint);
    pm(L"TXT_MENU_COMMAND", s.command_label);
    pm(L"TXT_MENU_ALTITUDE", s.altitude);
    pm(L"TXT_MENU_SPEED", s.speed);
    pm(L"TXT_MENU_TIMING", s.timing);
    pm(L"TXT_MENU_LOITER_TIME", s.loiter_time);
    pm(L"TXT_MENU_KNOTS", s.knots);
    pm(L"TXT_MENU_KMPH", s.kmph);
    pm(L"TXT_MENU_FT", s.ft);
    pm(L"TXT_MENU_M", s.m);
    pm(L"TXT_MENU_FRIENDLY_AIR", s.friendly_air);
    pm(L"TXT_MENU_ENEMY_AIR", s.enemy_air);
    pm(L"TXT_MENU_FRIENDLY_NAVAL", s.friendly_naval);
    pm(L"TXT_MENU_ENEMY_NAVAL", s.enemy_naval);
    for (size_t i = 0; i < 27; ++i) get(L"MissionType.str", L"TXT_MENU_MISSION_TYPE_" + std::to_wstring(i), s.mission[i]);
    for (size_t i = 0; i < 10; ++i) get(L"WaypointType.str", L"TXT_MENU_COMMAND_TYPE_" + std::to_wstring(i), s.command[i]);
    return s;
}

/// <summary>The stock mission number (0..14, the order of picker::task_text) of a MissionType, case-insensitive; -1 for any other.</summary>
inline int mission_index(const std::string& mission_type) {
    static const char* const kKeys[] = {"SWEEP", "CAP",       "INTERCEPT",   "ESCORT",      "STRIKE", "CAS",      "SEAD",    "ARMED_RECON",
                                        "ANTI_SHIP", "ANTI_SUB", "FAC", "RECON", "TRANSPORT", "AIR_ASSAULT", "TRANSFER"};
    std::string up;
    for (const char c : mission_type) up += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    for (int i = 0; i < 15; ++i)
        if (up == kKeys[i]) return i;
    return -1;
}

/// <summary>The stock waypoint type number of a route command; -1 for one the stock list lacks.</summary>
inline int command_index(route::Cmd c) {
    switch (c) {
    case route::Cmd::Takeoff: return 5;
    case route::Cmd::Depart: return 6;
    case route::Cmd::Waypoint: return 0;
    case route::Cmd::Marshal: return 3;
    case route::Cmd::Initial: return 1;
    case route::Cmd::Objective: return 2;
    case route::Cmd::Approach: return 7;
    case route::Cmd::LandLineup: return 8;
    case route::Cmd::LandTouchdown: return 9;
    default: return -1;
    }
}

namespace detail {

inline std::wstring bare(const std::wstring& label) {
    size_t n = label.size();
    while (n > 0 && (label[n - 1] == L':' || label[n - 1] == L' ')) --n;
    return label.substr(0, n);
}

inline std::wstring with(const std::wstring& label, const std::wstring& value) { return label + L" " + value; }

}  // namespace detail

/// <summary>The parts of an air unit's hover text: a friendly flight shows its name, mission, target, size with type and base;
/// an enemy one only what the stock map shows of it.</summary>
inline std::vector<std::wstring> flight_tip(const Strings& s, const route::Flight& f, bool friendly, const std::wstring& aircraft_name) {
    using detail::with;
    const std::wstring ac = aircraft_name.empty() ? hooks::picker::wide(f.type) : aircraft_name;
    const int mi = mission_index(f.mission_type);
    std::vector<std::wstring> out;
    if (friendly) {
        out.push_back(hooks::picker::wide(f.name));
        if (mi >= 0 && !s.mission[mi].empty()) out.push_back(s.mission[mi]);
        else out.push_back(hooks::picker::wide(hooks::picker::task_text(f.mission_type.c_str())));
        if (!f.target_area.empty()) out.push_back(with(s.target_area, hooks::picker::wide(f.target_area)));
        out.push_back(std::to_wstring(f.size) + L" " + ac);
        if (!f.base_area.empty()) out.push_back(with(s.base, hooks::picker::wide(f.base_area)));
        return out;
    }
    out.push_back(s.enemy_air);
    out.push_back(s.unidentified);
    if (!f.base_area.empty()) out.push_back(with(s.base, hooks::picker::wide(f.base_area)));
    const bool shown = mi >= 0 && mi <= 11 && f.size >= 5;
    if (shown) {
        out.push_back(ac);
        const int n = f.size <= 8 ? 5 : f.size <= 16 ? 10 : 20;
        out.push_back(with(s.strength, std::to_wstring(n) + L"+ " + s.estimated));
    } else {
        out.push_back(with(s.strength, s.unknown));
    }
    return out;
}

/// <summary>The parts joined for the hint strip with " | ".</summary>
inline std::wstring one_line(const std::vector<std::wstring>& lines) {
    std::wstring out;
    for (const std::wstring& l : lines) out += (out.empty() ? L"" : L" \u00B7 ") + l;
    return out;
}

inline std::vector<std::wstring> naval_tip(const Strings& s, bool friendly) { return {friendly ? s.friendly_naval : s.enemy_naval}; }

inline std::vector<std::wstring> target_tip(const Strings& s, const std::wstring& area) { return {detail::with(s.target_area, area)}; }

/// <summary>The parts of a waypoint's hover text; `arrive_text` is its arrival time as the strip words it (empty: no Timing part).</summary>
inline std::vector<std::wstring> waypoint_tip(const Strings& s, const route::Flight& f, size_t wp, bool metric, const std::wstring& arrive_text) {
    using detail::with;
    std::vector<std::wstring> out;
    if (wp >= f.wps.size()) return out;
    const route::Waypoint& w = f.wps[wp];
    out.push_back(with(detail::bare(s.waypoint), std::to_wstring(wp + 1)));
    const int ci = command_index(w.cmd);
    if (ci >= 0 && !s.command[ci].empty()) out.push_back(s.command[ci]);
    else if (!w.command.empty()) out.push_back(hooks::picker::wide(w.command));
    const double alt = w.alt;
    const long av = metric ? static_cast<long>(std::floor(alt / 100.0)) * 100 : static_cast<long>(std::floor(alt * 3.28084 / 100.0)) * 100;
    out.push_back(std::to_wstring(av) + L" " + (metric ? s.m : s.ft));
    if (w.speed_tas != 0) {
        const double v = w.speed_tas;
        const long sv = static_cast<long>(std::trunc((metric ? v * 3.6 : v * 1.94268) / 10.0)) * 10;
        out.push_back(std::to_wstring(sv) + L" " + (metric ? s.kmph : s.knots));
    }
    if (!arrive_text.empty()) out.push_back(with(s.timing, arrive_text));
    if (w.loiter > 0) out.push_back(with(s.loiter_time, hooks::picker::wide(brief::span_text(w.loiter))));
    return out;
}

}  // namespace LazyWorks::SF2Patch::tips
