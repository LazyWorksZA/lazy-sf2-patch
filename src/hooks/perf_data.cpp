// The data behind the lobby performance card. Key names: lazy-sf2-recon recon-notes §39.3, §39.5, §39.7.
#include "hooks/perf_data.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>

#include "acmi/ini.h"
#include "hooks/hook_util.h"
#include "hooks/mission_content.h"
#include "log.h"
#include "text_codec.h"

namespace LazyWorks::SF2Patch::perf {
namespace {

struct Station {
    float pylon_kg = 0, pylon_cda = 0;
};

struct TypeData {
    std::optional<Aircraft> aircraft;
    std::map<int, Station> stations;  // by StationID
};

std::mutex g_mutex;
std::map<std::string, TypeData> g_types;  // key: lower-case type
bool g_weapons_loaded = false;
acmi::Ini g_weapons;
std::set<std::string> g_weapon_logged;

std::optional<float> number(const acmi::Ini& ini, std::string_view section, std::string_view key) {
    const std::string* v = ini.get(section, key);
    if (!v || v->empty()) return std::nullopt;
    char* end = nullptr;
    const double d = std::strtod(v->c_str(), &end);
    if (end == v->c_str() || !std::isfinite(d)) return std::nullopt;
    return static_cast<float>(d);
}

float number_or(const acmi::Ini& ini, std::string_view section, std::string_view key, float fallback) {
    return number(ini, section, key).value_or(fallback);
}

bool flag(const acmi::Ini& ini, std::string_view section, std::string_view key) {
    const std::string* v = ini.get(section, key);
    return v && acmi::to_lower_ascii(*v) == "true";
}

/// <summary>A table stored as four keys: &lt;name&gt;StartX, DeltaX, NumData, Data. False if the keys are missing.</summary>
bool read_table(const acmi::Ini& ini, std::string_view section, const std::string& name, Table* t) {
    const std::optional<float> n = number(ini, section, name + "NumData");
    const std::string* data = ini.get(section, name + "Data");
    if (!n || !data || *n < 1 || *n > 4096) return false;
    std::vector<double> v(static_cast<size_t>(*n));
    if (!acmi::parse_numbers(*data, v.data(), v.size())) return false;
    t->x0 = number_or(ini, section, name + "StartX", 0.0f);
    t->dx = number_or(ini, section, name + "DeltaX", 1.0f);
    t->y.clear();
    for (const double x : v) t->y.push_back(static_cast<float>(x));
    return true;
}

/// <summary>The section names listed as KEY[001], KEY[002], ... in `section`, in order.</summary>
std::vector<std::string> indexed_names(const acmi::Ini& ini, const char* key, const std::string& section = "AircraftData") {
    std::vector<std::string> out;
    for (int i = 1; i < 512; ++i) {
        char k[48];
        std::snprintf(k, sizeof(k), "%s[%03d]", key, i);
        const std::string* v = ini.get(section, k);
        if (!v) break;
        out.push_back(*v);
    }
    return out;
}

/// <summary>The systems (engine, tanks, stations): each component section lists its own as SystemName[nnn] (the A-4B's data
/// has none in [AircraftData]); [AircraftData]'s own list, if a type has one, comes first.</summary>
std::vector<std::string> system_names(const acmi::Ini& ini) {
    std::vector<std::string> out = indexed_names(ini, "SystemName");
    for (const std::string& comp : indexed_names(ini, "Component"))
        for (std::string& n : indexed_names(ini, "SystemName", comp))
            if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(std::move(n));
    return out;
}

bool read_ini(const std::wstring& rel, acmi::Ini* out) {
    std::vector<uint8_t> bytes;
    if (!hooks::read_aircraft_file(rel, &bytes)) return false;
    *out = acmi::parse_ini(bytes.data(), bytes.size());
    return true;
}

/// <summary>Reads the [FlightControl] speeds; fine to be partial.</summary>
void read_speeds(const acmi::Ini& d, Aircraft* a) {
    a->stall = number_or(d, "FlightControl", "StallSpeed", kNaN);
    a->cruise = number_or(d, "FlightControl", "CruiseSpeed", kNaN);
    a->climb = number_or(d, "FlightControl", "ClimbSpeed", kNaN);
    a->max_sl = number_or(d, "FlightControl", "MaxSpeedSL", kNaN);
    a->mach_limit = number_or(d, "FlightControl", "MachLimit", kNaN);
    a->ceiling_m = number_or(d, "MissionData", "Ceiling", kNaN);
}

/// <summary>Reads the drag, mass and engine data. Returns why it is incomplete, or an empty string.</summary>
std::string read_power(const acmi::Ini& d, Aircraft* a, std::map<int, Station>* stations) {
    const float ref = number_or(d, "AircraftData", "ReferenceArea", 0.0f);
    a->empty_kg = number_or(d, "AircraftData", "EmptyMass", kNaN);
    if (!(ref > 0)) return "no ReferenceArea";
    if (!std::isfinite(a->empty_kg)) return "no EmptyMass";

    for (const std::string& name : indexed_names(d, "Component")) {
        if (!d.find(name) || !flag(d, name, "HasAeroCoefficients")) continue;
        Component c;
        c.cd0_a = number_or(d, name, "CD0", 0.0f) * ref;
        c.cdl_a = number_or(d, name, "CDL", 0.0f) * ref;
        c.cl0_a = number_or(d, name, "CL0", 0.0f) * ref;
        c.cla_a = number_or(d, name, "CLa", 0.0f) * ref;
        read_table(d, name, "CD0MachTable", &c.cd0_mach);
        read_table(d, name, "CL0MachTable", &c.cl0_mach);
        read_table(d, name, "CLaMachTable", &c.cla_mach);
        if (!read_table(d, name, "CDLAlphaTable", &c.cdl_alpha) && c.cdl_a != 0.0f)
            return "component " + name + " has CDL but no CDLAlphaTable";
        a->parts.push_back(std::move(c));
    }
    if (a->parts.empty()) return "no components with aero coefficients";

    float fuel = 0;
    int engines = 0;
    for (const std::string& name : system_names(d)) {
        const std::string* type = d.get(name, "SystemType");
        if (!type) continue;
        const std::string t = acmi::to_lower_ascii(*type);
        if (t == "fuel_tank") {
            fuel += number_or(d, name, "MaxFuelAmount", 0.0f);
        } else if (t == "weapon_station") {
            const std::optional<float> id = number(d, name, "StationID");
            if (!id) continue;
            Station s;
            s.pylon_kg = number_or(d, name, "PylonMass", 0.0f);
            s.pylon_cda = number_or(d, name, "PylonDragArea", 0.0f);
            stations->emplace(static_cast<int>(*id), s);
        } else if (t.find("engine") != std::string::npos) {
            const float thrust = number_or(d, name, "SLThrustDry", 0.0f);
            if (!(thrust > 0)) continue;
            if (engines == 0) {
                a->engine.sl_thrust_dry = 0;
                const float mil = number_or(d, name, "MilThrottle", 0.0f), max = number_or(d, name, "MaxThrottle", 0.0f);
                a->engine.mil_share = max > 0 ? mil / max : 0.0f;
                read_table(d, name, "DryMachTable", &a->engine.dry_mach);
                read_table(d, name, "AltitudeTable", &a->engine.altitude);
                a->engine.mach_limit_dry = number_or(d, name, "MachLimitDry", 0.0f);
                if (a->engine.mach_limit_dry <= 0) a->engine.mach_limit_dry = number_or(d, "FlightControl", "MachLimitDry", 0.0f);
            }
            a->engine.sl_thrust_dry += thrust;
            ++engines;
        }
    }
    a->fuel_kg = fuel;
    if (engines == 0) return "no engine section with SLThrustDry";
    if (!(a->engine.mil_share > 0)) return "engine has no MilThrottle or MaxThrottle";
    if (engines > 1) LOG("perf: %zu engines counted from SystemName sections; the first one's tables are used", static_cast<size_t>(engines));
    return {};
}

TypeData load_type(const std::string& type) {
    TypeData td;
    acmi::Ini data;
    std::string data_name;
    bool main_found = false;
    const bool data_found = find_data_ini(type, &data, &data_name, &main_found);
    if (!main_found) LOG("perf: %s: main ini not found, trying %s", type.c_str(), data_name.c_str());
    if (!data_found) {
        LOG("perf: %s: data ini %s not found; no performance card", type.c_str(), data_name.c_str());
        return td;
    }
    Aircraft a;
    read_speeds(data, &a);
    if (!data.find("FlightControl")) LOG("perf: %s: %s has no [FlightControl]", type.c_str(), data_name.c_str());
    if (!std::isfinite(a.ceiling_m)) LOG("perf: %s: %s has no [MissionData] Ceiling; no ceiling check", type.c_str(), data_name.c_str());
    const std::string why = read_power(data, &a, &td.stations);
    a.power_ok = why.empty();
    if (!a.power_ok) LOG("perf: %s: no cruise power line: %s", type.c_str(), why.c_str());
    td.aircraft = std::move(a);
    return td;
}

TypeData& type_data(const std::string& type) {
    const std::string key = acmi::to_lower_ascii(type);
    auto it = g_types.find(key);
    if (it == g_types.end()) it = g_types.emplace(key, load_type(type)).first;
    return it->second;
}

const acmi::IniSection* find_weapon(const std::string& name) {
    if (!g_weapons_loaded) {
        g_weapons_loaded = true;
        std::vector<uint8_t> bytes;
        if (hooks::read_aircraft_file(L"Objects\\Weapons\\WeaponData.ini", &bytes))
            g_weapons = acmi::parse_ini(bytes.data(), bytes.size());
        else
            LOG("perf: WeaponData.ini not found; stores add no mass or drag");
    }
    const std::string want = acmi::to_lower_ascii(name);
    for (const acmi::IniSection& s : g_weapons.sections)
        for (const auto& kv : s.items)
            if (kv.first == "typename") {
                if (acmi::to_lower_ascii(kv.second) == want) return &s;
                break;
            }
    return nullptr;
}

float section_number(const acmi::IniSection& s, const char* key, float fallback) {
    for (const auto& kv : s.items)
        if (kv.first == key) {
            char* end = nullptr;
            const double d = std::strtod(kv.second.c_str(), &end);
            if (end != kv.second.c_str() && std::isfinite(d)) return static_cast<float>(d);
        }
    return fallback;
}

/// <summary>Logs a lookup miss once per (type, what).</summary>
void log_miss(const std::string& type, const std::string& what, const std::string& why) {
    if (g_weapon_logged.insert(acmi::to_lower_ascii(type + "|" + what)).second)
        LOG("perf: %s: %s %s", type.c_str(), what.c_str(), why.c_str());
}

/// <summary>A weapon or rack from WeaponData.ini: its mass and Diameter x SubsonicDragCoeff drag area; zero (logged
/// once) where it or its drag keys are missing.</summary>
Store weapon_store(const std::string& type, const std::string& name) {
    const acmi::IniSection* w = find_weapon(name);
    if (!w) {
        log_miss(type, "weapon " + name, "is not in WeaponData.ini; it adds no mass or drag");
        return {};
    }
    const float d = section_number(*w, "diameter", -1.0f);
    bool streamlined = false;
    for (const auto& kv : w->items)
        if (kv.first == "streamlined") streamlined = acmi::to_lower_ascii(kv.second) == "true";
    const float cd = section_number(*w, "subsonicdragcoeff", streamlined ? 0.12f : 0.2f);
    Store s;
    s.mass_kg = section_number(*w, "mass", 0.0f);
    if (d > 0)
        s.cda_m2 = 3.14159265f / 4.0f * d * d * cd;
    else
        log_miss(type, "weapon " + name, "has no Diameter; it adds no drag");
    return s;
}

}  // namespace

bool find_data_ini(const std::string& type, acmi::Ini* data, std::string* data_name, bool* main_found) {
    const std::wstring folder = L"Objects\\Aircraft\\" + text::utf8_to_wide(type) + L"\\";
    *data_name = type + "_DATA.INI";
    acmi::Ini main;
    *main_found = read_ini(folder + text::utf8_to_wide(type) + L".ini", &main);
    if (*main_found) {
        if (const std::string* n = main.get("AircraftData", "AircraftDataFile"); n && hooks::content_name_ok(*n)) *data_name = *n;
    }
    return read_ini(folder + text::utf8_to_wide(*data_name), data);
}

std::optional<Aircraft> load_aircraft(const std::string& type) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return type_data(type).aircraft;
}

std::vector<Store> load_stores(const std::string& type, const std::vector<StationLoad>& load) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const TypeData& td = type_data(type);
    std::vector<Store> out;
    for (const StationLoad& sl : load) {
        if (sl.weapon.empty()) continue;
        Store pylon;
        const auto st = td.stations.find(sl.station + 1);
        if (st != td.stations.end()) {
            pylon = {st->second.pylon_kg, st->second.pylon_cda};
        } else {
            log_miss(type, "station " + std::to_string(sl.station), "has no weapon station with that StationID; no pylon counted");
        }
        const Store weapon = weapon_store(type, sl.weapon);
        const Store rack = sl.rack.empty() ? Store{} : weapon_store(type, sl.rack);
        out.push_back(station_store(weapon, sl.quantity, rack, pylon));
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::perf
