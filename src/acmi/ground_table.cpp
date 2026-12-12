#include "ground_table.h"

#include "ini.h"

#include <algorithm>

namespace LazyWorks::SF2Patch::acmi {

namespace {

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    return std::string(s.substr(a, b - a));
}

bool valid_type(const std::string& t) {
    return std::all_of(t.begin(), t.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '+'; });
}

bool valid_shape(const std::string& s) {
    if (s.empty()) return true;
    const std::string l = to_lower_ascii(s);
    return l.size() >= 4 && l.compare(l.size() - 4, 4, ".obj") == 0;
}

bool parse_row(const std::string& value, GroundEntry& out) {
    if (std::count(value.begin(), value.end(), '|') != 2) return false;
    const size_t p1 = value.find('|'), p2 = value.find('|', p1 + 1);
    out.type = trim(std::string_view(value).substr(0, p1));
    out.name = trim(std::string_view(value).substr(p1 + 1, p2 - p1 - 1));
    out.shape = trim(std::string_view(value).substr(p2 + 1));
    if (out.type.empty() && out.name.empty() && out.shape.empty()) return false;
    return valid_type(out.type) && valid_shape(out.shape);
}

}  // namespace

const GroundEntry* GroundTable::find(std::string_view sf2_name) const {
    const auto it = rows.find(to_lower_ascii(sf2_name));
    return it == rows.end() ? nullptr : &it->second;
}

GroundTable parse_ground_table(const uint8_t* data, size_t n) {
    GroundTable t;
    const Ini ini = parse_ini(data, n);
    const IniSection* s = ini.find("TacviewGroundObjects");
    if (!s) return t;
    for (const auto& [key, value] : s->items) {
        GroundEntry e;
        if (parse_row(value, e)) {
            t.rows[key] = std::move(e);
        } else {
            if (t.bad++ == 0) t.first_bad = key;
        }
    }
    return t;
}

void merge_ground_table(GroundTable& base, const GroundTable& over) {
    for (const auto& [key, e] : over.rows) base.rows[key] = e;
    if (base.first_bad.empty()) base.first_bad = over.first_bad;
    base.bad += over.bad;
}

}  // namespace LazyWorks::SF2Patch::acmi
