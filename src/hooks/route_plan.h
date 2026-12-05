#pragma once
// A mission's flight routes with no game calls (unit tested): parsed from the .msn text, and the timing the lobby brief
// is built on. Speeds in the file are true airspeed in m/s, positions are x,z,alt in metres.
// See lazy-sf2-recon: recon-notes (waypoint commands, LoiterTime, waypoint speeds).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "acmi/ini.h"

namespace LazyWorks::SF2Patch::route {

enum class Cmd : uint8_t { Takeoff, Depart, Waypoint, Marshal, Initial, Objective, Approach, LandLineup, LandTouchdown, Other };

/// <summary>Take-off, Depart, Approach, Line-up and Touchdown: points the briefing never edits, moves, adds after or deletes.</summary>
inline constexpr bool is_fixed(Cmd c) { return c == Cmd::Takeoff || c == Cmd::Depart || c == Cmd::Approach || c == Cmd::LandLineup || c == Cmd::LandTouchdown; }

struct Waypoint {
    Cmd cmd = Cmd::Other;
    std::string command;  // as written, for the writer
    float x = 0, z = 0, alt = 0, speed_tas = 0, loiter = 0;
    bool objective = false;
    bool set_speed = false, set_alt = false, inserted = false;  // lobby-session flags, never set by parse_plan
    float size = 0;                                             // Waypoint[NN].Size, 0 when absent
    std::vector<std::pair<std::string, std::string>> extra;     // other Waypoint[NN] keys (original spelling), in file order, without the prefix
    uint8_t src = 0;  // 1-based position in the parsed mission file's flight (the wire's `src`); 0 for a waypoint the lobby inserted
};

struct Flight {
    int section = 0;  // the NNN of [AircraftMissionNNN]
    std::string name, type, alignment, mission_type, target_area, base_area;
    int size = 1;
    float start = 0;
    std::vector<Waypoint> wps;
    float tot_target = std::numeric_limits<float>::quiet_NaN();  // lobby-session: the TOT the lead asked for, NaN when none
    bool set_tot = false;
};

struct Plan {
    std::vector<Flight> flights;
};

inline Cmd cmd_of(const std::string& upper) {
    static const std::pair<const char*, Cmd> kCmds[] = {
        {"TAKEOFF", Cmd::Takeoff},       {"DEPART", Cmd::Depart},           {"WAYPOINT", Cmd::Waypoint},
        {"MARSHAL_POINT", Cmd::Marshal}, {"INITIAL_POINT", Cmd::Initial},   {"OBJECTIVE_POINT", Cmd::Objective},
        {"APPROACH", Cmd::Approach},     {"LAND_LINEUP", Cmd::LandLineup},  {"LAND_TOUCHDOWN", Cmd::LandTouchdown}};
    for (const auto& c : kCmds)
        if (upper == c.first) return c.second;
    return Cmd::Other;
}

/// <summary>The key text of every key line, per section, as written, using the ini reader's own line rules so it aligns with IniSection::items.</summary>
inline std::vector<std::vector<std::string>> original_keys(std::wstring_view text) {
    std::vector<std::vector<std::string>> out;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t eol = text.find(L'\n', pos);
        if (eol == std::wstring_view::npos) eol = text.size();
        std::wstring_view line = text.substr(pos, eol - pos);
        pos = eol + 1;
        size_t cut = line.find(L';');
        if (cut != std::wstring_view::npos) line = line.substr(0, cut);
        cut = line.find(L"//");
        if (cut != std::wstring_view::npos) line = line.substr(0, cut);
        auto blank = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
        while (!line.empty() && blank(line.front())) line.remove_prefix(1);
        while (!line.empty() && blank(line.back())) line.remove_suffix(1);
        if (line.empty()) continue;
        if (line.front() == L'[') {
            if (line.find(L']') != std::wstring_view::npos) out.emplace_back();
            continue;
        }
        const size_t eq = line.find(L'=');
        if (eq == std::wstring_view::npos || out.empty()) continue;
        std::wstring_view k = line.substr(0, eq);
        while (!k.empty() && blank(k.back())) k.remove_suffix(1);
        std::string key;
        for (wchar_t c : k) key.push_back(c < 0x80 ? static_cast<char>(c) : '?');
        out.back().push_back(std::move(key));
    }
    return out;
}

/// <summary>Every [AircraftMissionNNN], both sides, in file order. Waypoints are ordered by their NN.</summary>
inline Plan parse_plan(std::wstring_view msn_text) {
    std::wstring buf;
    buf.reserve(msn_text.size() + 1);
    buf.push_back(0xFEFF);  // the ini reader takes UTF-16LE with a byte-order mark
    buf.append(msn_text);
    const acmi::Ini ini = acmi::parse_ini(reinterpret_cast<const uint8_t*>(buf.data()), buf.size() * sizeof(wchar_t));
    const std::vector<std::vector<std::string>> raw_keys = original_keys(msn_text);
    Plan plan;
    for (size_t si = 0; si < ini.sections.size(); ++si) {
        const acmi::IniSection& s = ini.sections[si];
        const std::vector<std::string>* raw = si < raw_keys.size() && raw_keys[si].size() == s.items.size() ? &raw_keys[si] : nullptr;
        if (s.name.rfind("aircraftmission", 0) != 0) continue;
        Flight f;
        f.section = std::atoi(s.name.c_str() + 15);
        bool have_name = false, have_size = false, have_start = false;
        std::vector<std::pair<int, Waypoint>> wps;
        auto wp_of = [&](int n) -> Waypoint& {
            for (auto& p : wps)
                if (p.first == n) return p.second;
            wps.emplace_back(n, Waypoint{});
            return wps.back().second;
        };
        for (size_t ii = 0; ii < s.items.size(); ++ii) {
            const auto& kv = s.items[ii];
            const std::string& k = kv.first;
            const std::string& v = kv.second;
            if (k == "name" && !have_name) { f.name = v; have_name = true; }
            else if (k == "aircrafttype" && f.type.empty()) f.type = v;
            else if (k == "alignment" && f.alignment.empty()) f.alignment = acmi::to_lower_ascii(v);
            else if (k == "missiontype" && f.mission_type.empty()) f.mission_type = v;
            else if (k == "targetarea" && f.target_area.empty()) f.target_area = v;
            else if (k == "basearea" && f.base_area.empty()) f.base_area = v;
            else if (k == "size" && !have_size) { f.size = (std::max)(1, std::atoi(v.c_str())); have_size = true; }
            else if (k == "starttime" && !have_start) { f.start = static_cast<float>(std::strtod(v.c_str(), nullptr)); have_start = true; }
            else if (k.rfind("waypoint[", 0) == 0) {
                const size_t close = k.find(']');
                if (close == std::string::npos || close + 1 >= k.size() || k[close + 1] != '.') continue;
                Waypoint& w = wp_of(std::atoi(k.c_str() + 9));
                const std::string key = k.substr(close + 2);
                if (key == "command") {
                    w.command = v;
                    std::string up = v;
                    for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    w.cmd = cmd_of(up);
                } else if (key == "position") {
                    double p[3] = {0, 0, 0};
                    if (acmi::parse_numbers(v, p, 3)) {
                        w.x = static_cast<float>(p[0]);
                        w.z = static_cast<float>(p[1]);
                        w.alt = static_cast<float>(p[2]);
                    }
                } else if (key == "speed") w.speed_tas = static_cast<float>(std::strtod(v.c_str(), nullptr));
                else if (key == "loitertime") w.loiter = static_cast<float>(std::strtod(v.c_str(), nullptr));
                else if (key == "size") w.size = static_cast<float>(std::strtod(v.c_str(), nullptr));
                else if (key == "objective") w.objective = acmi::to_lower_ascii(v) == "true";
                else w.extra.emplace_back(raw ? (*raw)[ii].substr(close + 2) : key, v);
            }
        }
        std::stable_sort(wps.begin(), wps.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (auto& p : wps) {
            p.second.src = static_cast<uint8_t>((std::min<size_t>)(f.wps.size() + 1, 255));
            f.wps.push_back(std::move(p.second));
        }
        plan.flights.push_back(std::move(f));
    }
    return plan;
}

/// <summary>Leg time into waypoint to_wp: horizontal distance (altitude ignored) over that waypoint's speed; 0 without a speed.</summary>
inline float leg_time(const Flight& f, size_t to_wp) {
    if (to_wp == 0 || to_wp >= f.wps.size() || !(f.wps[to_wp].speed_tas > 0)) return 0;
    const Waypoint& a = f.wps[to_wp - 1];
    const Waypoint& b = f.wps[to_wp];
    return std::hypot(b.x - a.x, b.z - a.z) / b.speed_tas;
}

/// <summary>Seconds from mission start at waypoint wp: StartTime at waypoint 0, the legs, and the loiter of each waypoint before it.</summary>
inline float arrival(const Flight& f, size_t wp) {
    float t = f.start;
    for (size_t i = 1; i <= wp && i < f.wps.size(); ++i) t += f.wps[i - 1].loiter + leg_time(f, i);
    return t;
}

/// <summary>Arrival at the first Objective=TRUE waypoint.</summary>
inline std::optional<float> tot(const Flight& f) {
    for (size_t i = 0; i < f.wps.size(); ++i)
        if (f.wps[i].objective) return arrival(f, i);
    return std::nullopt;
}

/// <summary>ISA density ratio, troposphere only (altitude clamped to 0..11000 m).</summary>
inline float sigma(float alt_m) {
    const float h = std::clamp(alt_m, 0.0f, 11000.0f);
    return std::pow(1.0f - 2.25577e-5f * h, 4.25588f);
}
inline float tas_from_ias(float ias, float alt) { return ias / std::sqrt(sigma(alt)); }
inline float ias_from_tas(float tas, float alt) { return tas * std::sqrt(sigma(alt)); }

/// <summary>
/// Each friendly STRIKE flight with an objective, followed by the friendly non-CAP flights with its (non-empty) TargetArea
/// whose TOT is within 70 s of its own (a flight joins one package; other strikes seed their own). Flight indexes into plan.flights.
/// </summary>
inline std::vector<std::vector<int>> packages(const Plan& plan) {
    constexpr float kWindow = 70.0f;
    auto is_strike = [](const Flight& f) { return acmi::to_lower_ascii(f.mission_type) == "strike"; };
    auto is_cap = [](const Flight& f) { return acmi::to_lower_ascii(f.mission_type) == "cap"; };
    const int n = static_cast<int>(plan.flights.size());
    std::vector<std::vector<int>> out;
    std::vector<bool> taken(static_cast<size_t>(n), false);
    for (int i = 0; i < n; ++i) {
        const Flight& s = plan.flights[static_cast<size_t>(i)];
        if (s.alignment != "friendly" || !is_strike(s) || taken[static_cast<size_t>(i)]) continue;
        const std::optional<float> t0 = tot(s);
        if (!t0) continue;
        taken[static_cast<size_t>(i)] = true;
        std::vector<int> pkg{i};
        for (int j = 0; j < n; ++j) {
            const Flight& f = plan.flights[static_cast<size_t>(j)];
            if (taken[static_cast<size_t>(j)] || f.alignment != "friendly" || is_strike(f) || is_cap(f) ||
                s.target_area.empty() || f.target_area != s.target_area)
                continue;
            const std::optional<float> t = tot(f);
            if (!t || std::fabs(*t - *t0) > kWindow) continue;
            taken[static_cast<size_t>(j)] = true;
            pkg.push_back(j);
        }
        out.push_back(std::move(pkg));
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::route
