// Damage events for the Tacview recorder: diffing two damage snapshots and naming aircraft parts. Pure.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "acmi/ini.h"

namespace LazyWorks::SF2Patch::acmi {

constexpr size_t kHitMaxSystems = 64;

struct DamageSnap {
    bool valid = false;
    uint8_t parts = 0;               // parts described by the bits (<= 64)
    uint64_t damaged = 0, lost = 0;  // per part: damage > 0 or shows damage; detached
    uint8_t systems = 0;             // tracked systems (engines, fuel tanks, guns) listed below
    uint8_t sys_part[kHitMaxSystems] = {}, sys_index[kHitMaxSystems] = {};
    uint64_t dead = 0;               // per listed system: not working
    bool fire = false, pilot_gone = false;
    uint32_t attacker = 0xffffffffu;  // the game's object id of the last attacker
};

struct HitChange {
    enum Kind : uint8_t { PartDamaged, PartLost, SystemDestroyed, Fire, PilotGone } kind = PartDamaged;
    uint8_t part = 0, index = 0;
};

/// <summary>
/// Writes what got worse from was to now (lost parts, damaged parts, destroyed systems, fire, pilot) into out, up to
/// cap entries, and returns the count. An invalid was is a baseline and gives nothing.
/// </summary>
size_t diff_damage(const DamageSnap& was, const DamageSnap& now, HitChange* out, size_t cap);

struct PartNames {
    std::vector<std::string> parts;                  // raw ini names, by part index
    std::vector<std::vector<std::string>> systems;   // per part, by system index; same length as parts
};

/// <summary>Reads Component[nnn] and each part's SystemName[nnn] from the aircraft data ini.</summary>
PartNames parse_part_names(const Ini& data);

/// <summary>"LeftOuterWing" becomes "left outer wing".</summary>
std::string humanize_name(std::string_view raw);

/// <summary>The event text for a change; names may be null.</summary>
std::string describe_hit(const HitChange& c, const PartNames* names);

}  // namespace LazyWorks::SF2Patch::acmi
