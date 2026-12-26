#pragma once
// The host's mission log entries that the joined pilots get for their debrief. No game access: see kill_log.cpp.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <set>
#include <tuple>

#include "net/handover_format.h"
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

/// <summary>A log entry of the game, with the host's ids.</summary>
struct LogEntry {
    int event;
    uint32_t shooter, victim, weapon;
};

/// <summary>Sends (entry x pilot) in one tick at most: the reliable ring is shared by all pilots, and a send it cannot
/// take drops that pilot.</summary>
inline constexpr int kLogSendsPerTick = 32;
static_assert(net::kMaxClients <= kLogSendsPerTick, "an entry for every pilot must fit in one tick");

/// <summary>The host's entries that are not sent yet. No lock of its own.</summary>
class LogBacklog {
public:
    /// <summary>The pilots' jets by client slot, 0xffffffff for none: only their building hits are taken.</summary>
    void set_jets(const uint32_t (&jets)[net::kMaxClients]) { std::copy(std::begin(jets), std::end(jets), jets_.begin()); }
    void add(const LogEntry& e) {
        if (e.event == kLogBuildingHit) {
            if (e.shooter == 0xffffffffu || std::find(jets_.begin(), jets_.end(), e.shooter) == jets_.end()) return;
            const auto same = [&e](const LogEntry& h) { return h.shooter == e.shooter && h.victim == e.victim; };
            if (std::any_of(hits_.begin(), hits_.begin() + hit_count_, same)) return;
            if (hit_count_ < hits_.size())
                hits_[hit_count_++] = e;
            else
                ++dropped_hits_;
        } else if (count_ < kills_.size()) {
            kills_[(head_ + count_++) % kills_.size()] = e;
        } else {
            ++lost_kills_;
        }
    }
    /// <summary>The next to send: kills and destroyed buildings before building hits.</summary>
    bool peek(LogEntry* out) const {
        if (count_)
            *out = kills_[head_];
        else if (hit_sent_ < hit_count_)
            *out = hits_[hit_sent_];
        else
            return false;
        return true;
    }
    /// <summary>Drops the entry peek gave, by its event: a kill may have arrived since.</summary>
    void pop(int event) {
        if (event == kLogBuildingHit) {
            ++hit_sent_;
        } else {
            head_ = (head_ + 1) % kills_.size();
            --count_;
        }
    }
    /// <summary>A mission starts.</summary>
    void reset() {
        jets_.fill(0xffffffffu);
        head_ = count_ = hit_count_ = hit_sent_ = 0;
        lost_kills_ = dropped_hits_ = 0;
    }
    uint64_t lost_kills() const { return lost_kills_; }
    uint64_t dropped_hits() const { return dropped_hits_; }

private:
    std::array<uint32_t, net::kMaxClients> jets_{};
    std::array<LogEntry, 1024> kills_{};
    size_t head_ = 0, count_ = 0;
    std::array<LogEntry, 2048> hits_{};  // the mission's: sent ones stay
    size_t hit_count_ = 0, hit_sent_ = 0;
    uint64_t lost_kills_ = 0, dropped_hits_ = 0;
};

/// <summary>One tick's sending. An entry goes to all its pilots in the same tick, or it waits.</summary>
/// <param name="lock">Returns a guard of the backlog; plan and send run without it.</param>
/// <param name="plan">The message of an entry, with the pilots' slots as bits in its member `to`.</param>
template <class Lock, class Plan, class Send>
void drain_log(LogBacklog& b, Lock lock, Plan plan, Send send) {
    int used = 0;
    for (;;) {
        LogEntry e;
        {
            [[maybe_unused]] auto held = lock();
            if (!b.peek(&e)) return;
        }
        const auto p = plan(e);
        used += std::popcount(static_cast<uint32_t>(p.to));
        if (used > kLogSendsPerTick) return;
        {
            [[maybe_unused]] auto held = lock();
            b.pop(e.event);
        }
        if (p.to) send(p);
    }
}

/// <summary>A joined PC that flew alone has logged the deaths it offers the host already: the host's entries for them,
/// from when it writes them into its world, are not logged again.</summary>
inline void mark_reported_dead(LoggedKills& logged, const net::HandoverSnapshot& s) {
    for (const net::HandoverDead& d : s.dead) logged.first(kLogObjectDestroyed, {d.kind, d.a, d.b});
    for (const net::HandoverPlaced& p : s.placed)
        if (p.damage >= 100)
            logged.first(kLogBuildingDestroyed, {static_cast<uint8_t>(net::KeyKind::Placed), p.area, p.index});
}

/// <summary>The entry's weapon on this PC, or -1.</summary>
/// <param name="by_name">A store's weapon id by its type name, or -1.</param>
template <class ByName>
int log_weapon_from_wire(const net::LogEntryMsg& m, ByName by_name) {
    if (m.weapon_kind == 1) return by_name(m.weapon);
    const uint32_t gun = net::kGunWeaponBase + m.gun_id;
    return m.weapon_kind == 2 && net::weapon_is_gun(gun) ? static_cast<int>(gun) : -1;
}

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
