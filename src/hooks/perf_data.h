#pragma once
// Reads an aircraft type's performance data (its data ini and the stores' WeaponData entries) for the lobby
// performance card. The math is perf_card.h. Callable from the menu thread or a worker: one mutex, cached per type.
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "hooks/perf_card.h"

namespace LazyWorks::SF2Patch::perf {

/// <summary>The type's data (cached). nullopt if its inis cannot be read; the reason is logged once per type. A
/// type with incomplete drag or engine data comes back with power_ok false and still has its speeds.</summary>
std::optional<Aircraft> load_aircraft(const std::string& type);

/// <summary>The stores for (StationID, weapon TypeName) pairs of a loadout: mass and drag area of each weapon, plus its
/// station's pylon. A weapon or station that is not found is left out and logged once.</summary>
std::vector<Store> load_stores(const std::string& type, const std::vector<std::pair<int, std::string>>& station_weapon);

}  // namespace LazyWorks::SF2Patch::perf
