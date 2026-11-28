#pragma once
// Pure parts of the world stream (T6): how often each moving object is sent, what changed for the events, and how
// records are cut into messages. No game or Windows dependencies. See lazy-sf2-recon: network-recon §10.4 and §10.15.
#include <cstddef>
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>Seconds between states of an object this far (metres) from the nearest player: 10 Hz, 2 Hz or 1 Hz.</summary>
inline double world_send_interval(double dist_m) {
    if (!(dist_m < 80000.0)) return 1.0;  // NaN too
    return dist_m < 20000.0 ? 0.1 : 0.5;
}

/// <summary>A stable key as one number (kind, a, b), for maps.</summary>
inline uint64_t world_key(uint8_t kind, uint16_t a, uint16_t b) {
    return (static_cast<uint64_t>(kind) << 32) | (static_cast<uint64_t>(a) << 16) | b;
}

inline constexpr double kParkedSpeed = 0.5;  // m/s: below it, and not 1 m from where it became still, an object is still
inline constexpr double kParkedDrift = 1.0;  // metres
inline constexpr int kParkedAngle = 36;      // 2^-16 turns (0.2 degrees) per axis from where it became still
inline constexpr double kParkedAfter = 2.0;  // seconds still before it counts as parked
inline constexpr double kParkedEvery = 5.0;  // seconds between states of a parked object

/// <summary>
/// Per key: when it was last sent and since when it is still. Due when the interval for its distance has passed or,
/// parked (still for kParkedAfter), every kParkedEvery. A clock going back sends at once and starts over.
/// </summary>
class WorldSendClock {
public:
    /// <summary>want() and, if it is due, sent(): for callers that know the send is taken.</summary>
    bool due(uint16_t key, double now, double dist_m, const WorldObjState2& q, double speed) {
        if (!want(key, now, dist_m, q, speed)) return false;
        sent(key, now);
        return true;
    }
    /// <summary>Whether a state is due now (stillness is updated); nothing is marked sent.</summary>
    bool want(uint16_t key, double now, double dist_m, const WorldObjState2& q, double speed) {
        Entry& e = map_[key];
        if (!e.seen || now < e.still_since || !still(e, q, speed)) {
            e.seen = true;
            e.still_since = now;
            for (int i = 0; i < 3; ++i) {
                e.pos[i] = q.pos[i];
                e.ang[i] = q.ang[i];
            }
        }
        const double iv = now - e.still_since >= kParkedAfter - 1e-6 ? kParkedEvery : world_send_interval(dist_m);
        return !(e.sent && now >= e.last && now - e.last < iv - 1e-6);
    }
    /// <summary>Its state went out (the message was taken): the next is due after its interval.</summary>
    void sent(uint16_t key, double now) {
        Entry& e = map_[key];
        e.sent = true;
        e.last = now;
    }
    bool parked(uint16_t key, double now) const {
        auto it = map_.find(key);
        return it != map_.end() && it->second.seen && now - it->second.still_since >= kParkedAfter - 1e-6;
    }
    void clear() { map_.clear(); }
    size_t size() const { return map_.size(); }

private:
    struct Entry {
        bool seen = false, sent = false;
        double last = 0, still_since = 0;
        int32_t pos[3] = {};
        int16_t ang[3] = {};
    };
    static bool still(const Entry& e, const WorldObjState2& q, double speed) {
        if (!(speed < kParkedSpeed)) return false;
        double d2 = 0;
        for (int i = 0; i < 3; ++i) {
            const double d = (static_cast<double>(q.pos[i]) - e.pos[i]) / 256.0;
            d2 += d * d;
            const int da = static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint16_t>(q.ang[i]) - static_cast<uint16_t>(e.ang[i])));
            if (da > kParkedAngle || da < -kParkedAngle) return false;
        }
        return d2 < kParkedDrift * kParkedDrift;
    }
    std::unordered_map<uint16_t, Entry> map_;
};

inline constexpr size_t kCatchUpPerTick = 4;  // catch-up messages a tick over all joiners (the host's out ring holds 64)

/// <summary>
/// The joiners' catch-up: every streamed object's current state once, to the joiner only, in key order, at most
/// `budget` messages a tick over all joiners (round robin), so the shared out ring is never flooded. A joiner's cursor
/// moves only past a message its send took; a refused one is tried again at the next tick.
/// </summary>
class WorldCatchUp {
public:
    static constexpr int kGiveUp = 600;  // refused sends in a row (10 s of ticks at 60 Hz)
    void add(int slot) {
        for (Joiner& j : joiners_)
            if (j.slot == slot) {
                j.next = 0;
                j.refused = 0;
                return;
            }
        joiners_.push_back(Joiner{slot, 0, 0});
    }
    void forget(int slot) {
        joiners_.erase(std::remove_if(joiners_.begin(), joiners_.end(), [&](const Joiner& j) { return j.slot == slot; }),
                       joiners_.end());
    }
    void clear() { joiners_.clear(); }
    /// <summary>A new key table: every joiner still catching up starts over from its first key.</summary>
    void restart() {
        for (Joiner& j : joiners_) {
            j.next = 0;
            j.refused = 0;
        }
    }
    bool empty() const { return joiners_.empty(); }
    size_t size() const { return joiners_.size(); }
    /// <summary>
    /// One tick. all[0..n) are this tick's streamed states, sorted by key. send(slot, states, count) is true when
    /// taken. done(slot, true) is called once a joiner has had every key, done(slot, false) when it refused kGiveUp
    /// sends in a row (it left). Returns the messages taken.
    /// </summary>
    template <class Send, class Done>
    size_t step(const WorldObjState2* all, size_t n, size_t budget, Send&& send, Done&& done) {
        size_t taken = 0;
        for (bool progress = true; progress && taken < budget && !joiners_.empty();) {
            progress = false;
            for (size_t i = 0; i < joiners_.size() && taken < budget;) {
                Joiner& j = joiners_[i];
                const WorldObjState2* first = std::lower_bound(all, all + n, j.next, [](const WorldObjState2& s, uint32_t k) {
                    return s.key < k;
                });
                const size_t left = static_cast<size_t>(all + n - first);
                if (left == 0) {
                    done(j.slot, true);
                    joiners_.erase(joiners_.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                const size_t k = left < kWorldStatesMax ? left : kWorldStatesMax;
                if (send(j.slot, first, k)) {
                    j.next = static_cast<uint32_t>(first[k - 1].key) + 1;
                    j.refused = 0;
                    ++taken;
                    progress = true;
                } else if (++j.refused >= kGiveUp) {
                    done(j.slot, false);
                    joiners_.erase(joiners_.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                ++i;
            }
        }
        if (joiners_.size() > 1) std::rotate(joiners_.begin(), joiners_.begin() + 1, joiners_.end());  // fair across ticks
        return taken;
    }

private:
    struct Joiner {
        int slot;
        uint32_t next;  // the lowest key not yet sent
        int refused = 0;
    };
    std::vector<Joiner> joiners_;
};

/// <summary>FNV-1a over a type name in lower case, chained onto h (a slot's hash, in member order; 0 starts one).</summary>
inline uint32_t world_type_hash(uint32_t h, const char* name) {
    if (h == 0) h = 2166136261u;
    for (const char* c = name; c && *c; ++c) {
        const char l = (*c >= 'A' && *c <= 'Z') ? static_cast<char>(*c - 'A' + 'a') : *c;
        h = (h ^ static_cast<uint8_t>(l)) * 16777619u;
    }
    return (h ^ 0x1fu) * 16777619u;  // a separator: "AB" then "C" is not "A" then "BC"
}

/// <summary>
/// The v11 stream keys: the members of the slots in the order given (the mission's slot order), numbered from 0. An
/// absent slot (0 members) takes none. Slots that would pass key 65,535 get none (truncated()).
/// </summary>
class WorldKeyTable {
public:
    static constexpr size_t kMaxKeys = 65535;
    void build(const std::vector<WorldKeySlot>& slots) {
        slots_.clear();
        base_.clear();
        by_slot_.clear();
        truncated_ = false;
        size_t n = 0;
        for (const WorldKeySlot& s : slots) {
            if (n + s.members > kMaxKeys) {
                truncated_ = true;
                break;
            }
            by_slot_[s.slot] = slots_.size();
            slots_.push_back(s);
            base_.push_back(static_cast<uint32_t>(n));
            n += s.members;
        }
        size_ = n;
    }
    void clear() { build({}); }
    /// <summary>The key of member `member` of slot `slot`, or -1.</summary>
    int key_of(uint16_t slot, int member) const {
        auto it = by_slot_.find(slot);
        if (it == by_slot_.end() || member < 0 || member >= slots_[it->second].members) return -1;
        return static_cast<int>(base_[it->second]) + member;
    }
    /// <summary>The slot and member a key names, and the index of its slot in slots().</summary>
    bool member_of(uint16_t key, uint16_t* slot, uint8_t* member, size_t* entry = nullptr) const {
        if (key >= size_) return false;
        size_t i = static_cast<size_t>(std::upper_bound(base_.begin(), base_.end(), static_cast<uint32_t>(key)) - base_.begin());
        while (i > 0) {  // the last slot starting at or before key that has members past it
            --i;
            if (key < base_[i] + slots_[i].members) {
                *slot = slots_[i].slot;
                *member = static_cast<uint8_t>(key - base_[i]);
                if (entry) *entry = i;
                return true;
            }
        }
        return false;
    }
    size_t size() const { return size_; }
    bool truncated() const { return truncated_; }
    const std::vector<WorldKeySlot>& slots() const { return slots_; }

private:
    std::vector<WorldKeySlot> slots_;
    std::vector<uint32_t> base_;
    std::unordered_map<uint16_t, size_t> by_slot_;
    size_t size_ = 0;
    bool truncated_ = false;
};

/// <summary>
/// The host's table against ours, slot by slot: ok[i] when our slot host.slots()[i].slot has the same members and type
/// hash. The others fail closed (their states are not applied); differing lists them and our slots the host lacks,
/// sorted.
/// </summary>
struct KeyTableMatch {
    std::vector<uint8_t> ok;
    std::vector<uint16_t> differing;
    size_t keys_ok = 0, keys_off = 0;
};
inline KeyTableMatch match_key_tables(const WorldKeyTable& host, const std::vector<WorldKeySlot>& ours) {
    KeyTableMatch m;
    std::unordered_map<uint16_t, const WorldKeySlot*> mine;
    for (const WorldKeySlot& s : ours) mine[s.slot] = &s;
    for (const WorldKeySlot& h : host.slots()) {
        auto it = mine.find(h.slot);
        const WorldKeySlot* o = it == mine.end() ? nullptr : it->second;
        const bool same = o ? (o->members == h.members && o->hash == h.hash) : h.members == 0;
        m.ok.push_back(same ? 1 : 0);
        (same ? m.keys_ok : m.keys_off) += h.members;
        if (!same) m.differing.push_back(h.slot);
        if (o) mine.erase(it);
    }
    for (const auto& kv : mine)
        if (kv.second->members) m.differing.push_back(kv.first);
    std::sort(m.differing.begin(), m.differing.end());
    return m;
}

/// <summary>A key table's parts, in order (they come on the reliable channel). add() is true when a part completes one.</summary>
class KeyTableAssembly {
public:
    bool add(const WorldKeyTableHead& h, const WorldKeySlot* s) {
        if (h.part == 0) {
            building_.clear();
            mission_b_ = h.mission_id;
            table_b_ = h.table;
            parts_b_ = h.parts;
            next_ = 0;
        }
        if (h.part != next_ || h.mission_id != mission_b_ || h.table != table_b_ || h.parts != parts_b_) {
            next_ = kIdle;  // out of order: wait for a new part 0
            return false;
        }
        building_.insert(building_.end(), s, s + h.count);
        if (++next_ < parts_b_) return false;
        next_ = kIdle;
        // The same table again (the host resends it to everyone when a part could not be queued for one client):
        // nothing new.
        if (mission_b_ == mission_ && table_b_ == table_ && same_slots(building_, slots_) && !slots_.empty()) {
            building_.clear();
            return false;
        }
        slots_.swap(building_);
        building_.clear();
        mission_ = mission_b_;
        table_ = table_b_;
        next_ = kIdle;
        return true;
    }
    uint32_t mission() const { return mission_; }
    uint8_t table_id() const { return table_; }
    const std::vector<WorldKeySlot>& slots() const { return slots_; }

private:
    static bool same_slots(const std::vector<WorldKeySlot>& a, const std::vector<WorldKeySlot>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].slot != b[i].slot || a[i].members != b[i].members || a[i].hash != b[i].hash) return false;
        return true;
    }
    static constexpr uint8_t kIdle = 0xff;
    std::vector<WorldKeySlot> slots_, building_;
    uint32_t mission_ = 0, mission_b_ = 0;
    uint8_t table_ = 0, table_b_ = 0, parts_b_ = 0, next_ = kIdle;
};

/// <summary>What the host saw of an object at one walk.</summary>
struct WorldSeen {
    bool alive = true;   // resolvable and not at damage level 5
    bool awake = false;  // AWAKE bit
    bool asleep = false; // ASLEEP bit
    int16_t level = 0;   // damage level (+0x16c), or a placed record's damage 0..100
    int16_t waypoint = -1;  // a flight key: its current waypoint index; -1 = not a flight / unknown
};

/// <summary>
/// The events between walks: the first sighting of a key only remembers it (the client starts from the same mission
/// file, so the start state is shared); later changes give Destroyed (once), Awake/Asleep on the bit turning on, and
/// a placed record's new damage when it changes (objects' damage levels are not sent).
/// </summary>
class WorldEventTracker {
public:
    /// <summary>Appends to out what changed for this key since the last call.</summary>
    void observe(uint8_t kind, uint16_t a, uint16_t b, const WorldSeen& s, std::vector<WorldEventRec>* out) {
        const uint64_t k = world_key(kind, a, b);
        auto it = prev_.find(k);
        if (it == prev_.end()) {
            prev_.emplace(k, s);
            first_.emplace(k, s);  // the mission's start state, as the client's copy also begins
            return;
        }
        WorldSeen& p = it->second;
        auto ev = [&](uint8_t e, int16_t v) { out->push_back(WorldEventRec{e, kind, a, b, v}); };
        if (!p.alive) return;  // nothing after a destruction
        // Objects' damage levels are not sent (the client cannot apply them yet); placed records' damage is.
        if (kind == static_cast<uint8_t>(KeyKind::Placed) && s.level != p.level) ev(kEventPlacedDamage, s.level);
        if (s.waypoint >= 0 && s.waypoint != p.waypoint) ev(kEventWaypoint, s.waypoint);
        if (s.awake && !p.awake) ev(kEventAwake, 0);
        if (s.asleep && !p.asleep) ev(kEventAsleep, 0);
        if (!s.alive) ev(kEventDestroyed, 0);
        p = s;
    }
    void clear() {
        prev_.clear();
        first_.clear();
    }
    /// <summary>
    /// The late-join snapshot: per key, sorted, what differs from the mission's start (the first sighting; the
    /// tracker runs from the host's mission start): destroyed; else woke, went to sleep, a placed record's changed
    /// damage; and every flight's waypoint. Applying them to a fresh copy of the mission brings it to the host's
    /// state, as far as events go.
    /// </summary>
    void snapshot(std::vector<WorldEventRec>* out) const {
        std::vector<uint64_t> keys;
        keys.reserve(prev_.size());
        for (const auto& kv : prev_) keys.push_back(kv.first);
        std::sort(keys.begin(), keys.end());
        for (uint64_t k : keys) {
            const WorldSeen& s = prev_.at(k);
            const WorldSeen& f = first_.at(k);
            const uint8_t kind = static_cast<uint8_t>(k >> 32);
            const uint16_t a = static_cast<uint16_t>(k >> 16), b = static_cast<uint16_t>(k);
            auto ev = [&](uint8_t e, int16_t v) { out->push_back(WorldEventRec{e, kind, a, b, v}); };
            if (!s.alive) {
                if (f.alive) ev(kEventDestroyed, 0);
                continue;
            }
            if (s.awake && !f.awake) ev(kEventAwake, 0);
            if (s.asleep && !f.asleep) ev(kEventAsleep, 0);
            if (kind == static_cast<uint8_t>(KeyKind::Placed) && s.level != f.level) ev(kEventPlacedDamage, s.level);
            if (s.waypoint >= 0) ev(kEventWaypoint, s.waypoint);
        }
    }
    size_t size() const { return prev_.size(); }

    /// <summary>Every flight key's current waypoint (the periodic resend that keeps the clients from drifting).</summary>
    void waypoints(std::vector<WorldEventRec>* out) const {
        for (const auto& kv : prev_)
            if (kv.second.waypoint >= 0)
                out->push_back(WorldEventRec{kEventWaypoint, static_cast<uint8_t>(kv.first >> 32),
                                             static_cast<uint16_t>(kv.first >> 16), static_cast<uint16_t>(kv.first),
                                             kv.second.waypoint});
    }

private:
    std::unordered_map<uint64_t, WorldSeen> prev_, first_;
};

/// <summary>
/// The latest AvatarState of each peer as the host knows it (its own as peer 0, each client's as received), so that a
/// joiner gets everyone's current lock and configuration right after its snapshot.
/// </summary>
class AvatarStateCache {
public:
    static constexpr int kPeers = 5;
    void set(const AvatarStateMsg& m) {
        if (m.peer < kPeers) {
            have_[m.peer] = true;
            last_[m.peer] = m;
        }
    }
    void forget(int peer) {
        if (peer >= 0 && peer < kPeers) have_[peer] = false;
    }
    void clear() {
        for (bool& h : have_) h = false;
    }
    /// <summary>The states a joiner (peer id) should get: everyone's but its own.</summary>
    size_t for_joiner(int joiner, AvatarStateMsg* out) const {
        size_t n = 0;
        for (int p = 0; p < kPeers; ++p)
            if (have_[p] && p != joiner) out[n++] = last_[p];
        return n;
    }

private:
    bool have_[kPeers] = {};
    AvatarStateMsg last_[kPeers] = {};
};

/// <summary>The most parts a snapshot sends: well inside the client's 256-entry events ring, shared with live traffic.</summary>
inline constexpr size_t kSnapshotMaxParts = 64;

/// <summary>Cuts n records into messages of at most per_msg; calls emit(first, count) for each.</summary>
template <class Rec, class Emit>
size_t world_batches(const Rec* r, size_t n, size_t per_msg, Emit&& emit) {
    size_t msgs = 0;
    for (size_t i = 0; i < n; i += per_msg) {
        emit(r + i, n - i < per_msg ? n - i : per_msg);
        ++msgs;
    }
    return msgs;
}

/// <summary>Bytes on the wire for n states sent in full messages (UDP/ENet headers not included).</summary>
inline size_t world_states_bytes(size_t n) {
    const size_t msgs = (n + kWorldStatesMax - 1) / kWorldStatesMax;
    return msgs * sizeof(WorldStatesHead) + n * sizeof(WorldObjState2);
}

}  // namespace LazyWorks::SF2Patch::net
