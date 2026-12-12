// ACMI Type tags for ground objects, ships and structures. Pure: no Windows or game calls.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "acmi/ini.h"

namespace LazyWorks::SF2Patch::acmi {

/// <summary>
/// The Tacview Type tags for a ground object or structure. cls is a TacviewRec class (static, vehicle, ship, structure,
/// bridge, storage). The game's category decides first (the class: vehicle, ship, bridge, storage tank); the name's
/// generic words (truck, jeep, tank, hangar and so on) only refine it. Returns a string literal, using only tags the
/// Tacview SDK defines.
/// </summary>
const char* ground_type_tags(uint8_t cls, std::string_view name);

/// <summary>
/// The Tacview Type tags for an SF2 GroundObjectRole (TANK, MOBILE_SAM, WARSHIP and so on; case-insensitive). Null for an
/// empty or unknown role. Returns a string literal.
/// </summary>
const char* role_type_tags(std::string_view role);

/// <summary>A stock Tacview shape (.obj) for an SF2 GroundObjectRole, so a mod unit is never a box. Null for an empty or unknown role.</summary>
const char* role_shape(std::string_view role);

/// <summary>Value of [GroundObjectData] ObjectDataFile in a ground object ini, or empty.</summary>
std::string object_data_file(const Ini& object_ini);

/// <summary>Value of [MissionData] GroundObjectRole in a ground object data ini, upper-cased, or empty.</summary>
std::string ground_object_role(const Ini& data_ini);

/// <summary>True when a types-ini TargetType category names a storage or fuel tank.</summary>
bool is_storage_category(std::string_view category);

}  // namespace LazyWorks::SF2Patch::acmi
