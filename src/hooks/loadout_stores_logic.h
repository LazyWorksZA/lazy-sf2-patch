#pragma once
// Hand-edited loadouts (loadout_sync.cpp): a member record's stores in this PC's ids, and how a received edit's names turn
// into them. The weapon registry is a template parameter so the rules can be tested without the game.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

struct Station {
    int32_t weapon = -1, rack = -1;
    int16_t quantity = 0;
    bool operator==(const Station& o) const { return weapon == o.weapon && rack == o.rack && quantity == o.quantity; }
};

/// <summary>A member record's stores in this PC's ids; an empty station is always (-1, -1, 0).</summary>
struct Stores {
    Station s[net::kLoadoutStations];
    bool operator==(const Stores& o) const {
        for (int i = 0; i < net::kLoadoutStations; ++i)
            if (!(s[i] == o.s[i])) return false;
        return true;
    }
};

/// <summary>The name a weapon or rack id is sent by: its type name (the one the game's ini files and its name lookup use,
/// not the display name). False when it has none, it does not fit the wire, or this PC's lookup gives another id for it
/// (two types with one name). A Reg has `bool type_name(int id, std::string*) const` and `int id_of(const std::string&)
/// const` (-1: unknown).</summary>
template <class Reg>
bool loadout_name(const Reg& reg, int id, std::string* out) {
    std::string name;
    if (!reg.type_name(id, &name) || name.empty() || name.size() > net::kLoadoutMaxName) return false;
    for (const char c : name)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    if (reg.id_of(name) != id) return false;
    *out = std::move(name);
    return true;
}

/// <summary>This PC's stores for a received edit. A station named in the edit whose weapon or rack this PC does not know
/// keeps what this PC has there (its names go to `unknown`, if given); a station the edit does not name is empty.</summary>
template <class Reg>
Stores loadout_stores(const Reg& reg, const net::AircraftLoadout& m, const Stores& current, std::vector<std::string>* unknown) {
    Stores st;
    for (const net::LoadoutStation& s : m.stations) {
        const int w = reg.id_of(s.weapon);
        const int r = s.rack.empty() ? -1 : reg.id_of(s.rack);
        if (w == -1 || (!s.rack.empty() && r == -1)) {
            if (unknown) unknown->push_back(w == -1 ? s.weapon : s.rack);
            st.s[s.station] = current.s[s.station];
            continue;
        }
        st.s[s.station] = Station{w, r, static_cast<int16_t>(s.quantity)};
    }
    return st;
}

}  // namespace LazyWorks::SF2Patch::hooks
