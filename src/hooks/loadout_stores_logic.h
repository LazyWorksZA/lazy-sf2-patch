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

/// <summary>The name sent for a weapon or rack that has no sendable name. No type has it, so every PC (the sender too)
/// finds it unknown and keeps its own store at that station. The brief's performance data finds no weapon of that name:
/// no mass or drag for it.</summary>
inline constexpr const char* kUnsendableName = "?";

/// <summary>The message for one aircraft's stores, in names. A station with a weapon or rack that has no sendable name is
/// sent with kUnsendableName for it, never left out (that would empty it on every PC, the sender's included).</summary>
template <class Reg>
net::AircraftLoadout loadout_message(const Reg& reg, int flight, int member, const Stores& st) {
    net::AircraftLoadout m;
    m.flight = static_cast<uint8_t>(flight);
    m.member = static_cast<uint8_t>(member);
    for (int i = 0; i < net::kLoadoutStations; ++i) {
        if (st.s[i].weapon == -1) continue;
        net::LoadoutStation out;
        out.station = static_cast<uint8_t>(i);
        const int q = st.s[i].quantity;
        out.quantity = static_cast<uint8_t>(q < 0 ? 0 : q > net::kLoadoutMaxQuantity ? net::kLoadoutMaxQuantity : q);
        if (!loadout_name(reg, st.s[i].weapon, &out.weapon)) out.weapon = kUnsendableName;
        if (st.s[i].rack != -1 && !loadout_name(reg, st.s[i].rack, &out.rack)) out.rack = kUnsendableName;
        m.stations.push_back(std::move(out));
    }
    return m;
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
