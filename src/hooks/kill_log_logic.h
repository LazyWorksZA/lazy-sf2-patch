#pragma once
// The host's mission log entries that the joined pilots get for their debrief. No game access: see kill_log.cpp.
#include <cstdint>
#include <cstring>
#include <set>
#include <tuple>

#include "net/hit_logic.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The log's events that are sent.</summary>
inline constexpr int kLogObjectDestroyed = 1, kLogBuildingDestroyed = 2, kLogBuildingHit = 10;

/// <summary>Who gets a log entry of the host.</summary>
enum class LogSend { None, Everyone, ShooterOnly };

inline LogSend log_send(int event, bool shooter_is_client) {
    if (event == kLogObjectDestroyed || event == kLogBuildingDestroyed) return LogSend::Everyone;
    return event == kLogBuildingHit && shooter_is_client ? LogSend::ShooterOnly : LogSend::None;
}

/// <param name="shooter_slot">The client slot that made the entry, or -1.</param>
/// <param name="victim_slot">The client slot whose own jet is the victim, or -1: that PC logs its own loss.</param>
inline bool log_send_to(LogSend s, int slot, int shooter_slot, int victim_slot) {
    if (slot == victim_slot) return false;
    return s == LogSend::Everyone || (s == LogSend::ShooterOnly && slot == shooter_slot);
}

/// <summary>The kills and destroyed buildings already sent this mission: each once. Building hits always pass.</summary>
class LoggedKills {
public:
    bool first(uint8_t event, net::ObjKey victim) {
        if (event == kLogBuildingHit) return true;
        return sent_.insert({event, victim.kind, victim.a, victim.b}).second;
    }
    void reset() { sent_.clear(); }

private:
    std::set<std::tuple<uint8_t, uint8_t, uint16_t, uint16_t>> sent_;
};

/// <summary>A log entry as the game's log function takes it: 14 ints.</summary>
/// <param name="event">1, 2 or 10.</param>
/// <param name="shooter">An object id, or -1.</param>
/// <param name="victim">An object id; a structure's id for events 2 and 10.</param>
/// <param name="weapon">A weapon id, or -1.</param>
inline void build_log_entry(int event, int32_t shooter, int32_t victim, int32_t weapon, double x, double y,
                            int32_t out[14]) {
    std::memset(out, 0, 14 * sizeof(int32_t));
    // The event in the low half, then the entry's count, which the game keeps in the next int's high half.
    out[0] = event == kLogObjectDestroyed ? event : 0x10000 | event;
    out[1] = 0x10000;
    out[2] = shooter;
    out[3] = victim;
    out[4] = weapon;
    out[5] = out[6] = -1;
    std::memcpy(out + 8, &x, sizeof(x));
    std::memcpy(out + 10, &y, sizeof(y));
}

/// <summary>Puts the entry's weapon into the message.</summary>
/// <param name="name">The store's type name on this PC, or null. A name the wire refuses is left out, so that the kill
/// still arrives.</param>
inline void log_weapon_to_wire(uint32_t weapon, const char* name, net::LogEntryMsg* m) {
    m->weapon_kind = 0;
    m->gun_id = 0;
    std::memset(m->weapon, 0, sizeof(m->weapon));
    if (net::weapon_is_gun(weapon)) {
        m->weapon_kind = 2;
        m->gun_id = static_cast<uint16_t>(weapon - net::kGunWeaponBase);
        return;
    }
    if (weapon == 0xffffffffu || !name || !name[0]) return;
    size_t n = 0;
    for (; name[n]; ++n)
        if (n + 1 >= sizeof(m->weapon) || static_cast<unsigned char>(name[n]) < 0x20 ||
            static_cast<unsigned char>(name[n]) > 0x7e)
            return;
    m->weapon_kind = 1;
    std::memcpy(m->weapon, name, n);
}

}  // namespace LazyWorks::SF2Patch::hooks
