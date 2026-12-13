#pragma once
// Reads an aircraft type's performance data (its data ini and the stores' WeaponData entries) for the lobby
// performance card. The math is perf_card.h. Callable from the menu thread or a worker: one mutex, cached per type.
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "acmi/ini.h"
#include "hooks/perf_card.h"

namespace LazyWorks::SF2Patch::perf {

/// <summary>The type's data (cached). nullopt if its inis cannot be read; the reason is logged once per type. A
/// type with incomplete drag or engine data comes back with power_ok false and still has its speeds.</summary>
std::optional<Aircraft> load_aircraft(const std::string& type);

/// <summary>
/// Finds and parses the type's data ini: the main ini's AircraftDataFile, else TYPE_DATA.INI, in the type's folder.
/// *data_name is the file name tried; *main_found tells whether the main ini was read. No logging, no cache.
/// </summary>
bool find_data_ini(const std::string& type, acmi::Ini* data, std::string* data_name, bool* main_found);

/// <summary>One used station of a loadout, as the lobby's net::LoadoutStation: station is that message's 0-based
/// station index (the data ini's StationID minus 1).</summary>
struct StationLoad {
    int station = 0, quantity = 0;
    std::string weapon, rack;
};

/// <summary>One Store per used station: quantity x the weapon, plus the rack, plus the station's pylon once. A weapon,
/// rack or station that is not found counts as nothing and is logged once per type.</summary>
std::vector<Store> load_stores(const std::string& type, const std::vector<StationLoad>& load);

}  // namespace LazyWorks::SF2Patch::perf
