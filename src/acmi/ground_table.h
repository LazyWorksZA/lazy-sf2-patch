// The Tacview ground table: SF2 ground object name -> Tacview Type, Name, Shape. Pure.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace LazyWorks::SF2Patch::acmi {

struct GroundEntry {
    std::string type, name, shape;  // each may be empty
};

struct GroundTable {
    std::unordered_map<std::string, GroundEntry> rows;  // key: SF2 name, lower case
    size_t bad = 0;                                     // lines skipped
    std::string first_bad;                              // the lower-case key of the first skipped line
    /// <summary>The row for an SF2 name (case-insensitive), or null.</summary>
    const GroundEntry* find(std::string_view sf2_name) const;
};

/// <summary>
/// Reads the [TacviewGroundObjects] section: "SF2 name = Type | Tacview name | Shape". A line with other than two '|',
/// three empty fields, a Type outside A-Za-z+, or a Shape not ending in ".obj" is skipped and counted.
/// </summary>
GroundTable parse_ground_table(const uint8_t* data, size_t n);

/// <summary>Rows of over replace those of base by name; the bad counts add, and first_bad keeps the base's if set.</summary>
void merge_ground_table(GroundTable& base, const GroundTable& over);

}  // namespace LazyWorks::SF2Patch::acmi
