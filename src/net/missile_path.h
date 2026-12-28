#pragma once
// The end of a guided missile. One PC flies the real one and says where it ended; every other PC's copy ends there.
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "net/ai_launch_logic.h"
#include "net/hit_logic.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

struct LaunchId {
    uint16_t peer = 0, seq = 0;  // WeaponLaunchMsg's
    bool operator==(const LaunchId&) const = default;
};

inline bool launch_end_sent(bool guided, int data_type) { return guided && data_type != kCruiseDataType; }

/// <summary>The peer that flies the real missile, as the host decides it. target_client_slot: the client whose jet is
/// the target, -1 none.</summary>
inline uint16_t launch_flyer(const WeaponLaunchMsg& m, int guidance_type, int target_client_slot) {
    if (target_client_slot >= 0) return static_cast<uint16_t>(target_client_slot + 1);
    return launch_pilot_decides(m, guidance_type) ? m.peer : 0;
}

enum class EndVerdict { Ok, NoLaunch, NotFlown, Repeated };
inline const char* end_verdict_name(EndVerdict v) {
    switch (v) {
        case EndVerdict::Ok: return "ok";
        case EndVerdict::NoLaunch: return "unknown launch";
        case EndVerdict::NotFlown: return "not the flyer";
        case EndVerdict::Repeated: return "already ended";
    }
    return "?";
}

inline constexpr int kEndLaunches = 256;

enum class LaunchSource : uint8_t { OwnHost, OwnClient, Ai, ReleasedForUs, Replayed, AiShown };
enum class MissileSide : uint8_t { None, Fly, Copy };
struct LaunchFacts {
    bool guided = false;
    int data_type = 0;
    bool sent = true;                  // Own*: the launch went out
    bool target_is_client_jet = false; // OwnHost
    bool pilot_decides = false;        // OwnClient: launch_pilot_decides
    bool harmless = false;             // Ai: ours was made harmless
    bool live = false;                 // Replayed, AiShown: the spawned copy
    bool host = false;                 // Replayed
    uint16_t flyer = 0;                // Replayed, on the host: launch_flyer
};
/// <summary>Whether this PC flies a launch's real missile, shows a copy of it, or leaves it alone (a bomb, a cruise
/// missile, an own launch that did not go out).</summary>
inline MissileSide launch_side(LaunchSource source, const LaunchFacts& f) {
    if (!launch_end_sent(f.guided, f.data_type)) return MissileSide::None;
    bool fly = true;  // ReleasedForUs
    switch (source) {
        case LaunchSource::OwnHost:
            if (!f.sent) return MissileSide::None;
            fly = !f.target_is_client_jet;
            break;
        case LaunchSource::OwnClient:
            if (!f.sent) return MissileSide::None;
            fly = f.pilot_decides;
            break;
        case LaunchSource::Ai: fly = !f.harmless; break;
        case LaunchSource::ReleasedForUs: break;
        case LaunchSource::Replayed: fly = f.live || (f.host && f.flyer == 0); break;
        case LaunchSource::AiShown: fly = f.live; break;
    }
    return fly ? MissileSide::Fly : MissileSide::Copy;
}

/// <summary>The host's record of who flies each launch: the newest kEndLaunches.</summary>
class LaunchFlyers {
public:
    /// <summary>A launch noted again (a new pilot in the slot restarts its numbers) replaces the old one.</summary>
    void note(LaunchId id, uint16_t flyer) {
        Entry* e = find(id);
        if (!e) {
            e = &entries_[next_];
            next_ = (next_ + 1) % kEndLaunches;
        }
        *e = {id, flyer, true, false};
    }
    /// <summary>Whether the end of a launch is taken from that peer: one end per launch.</summary>
    EndVerdict take(LaunchId id, uint16_t from) {
        Entry* e = find(id);
        if (!e) return EndVerdict::NoLaunch;
        if (e->flyer != from) return EndVerdict::NotFlown;
        if (e->ended) return EndVerdict::Repeated;
        e->ended = true;
        return EndVerdict::Ok;
    }
    /// <summary>A slot was released: the launches it flew take no end any more.</summary>
    void forget_flyer(uint16_t peer) {
        for (Entry& e : entries_)
            if (e.flyer == peer) e.flyer = kNoFlyer;
    }
    void reset() { *this = LaunchFlyers{}; }

private:
    static constexpr uint16_t kNoFlyer = 0xffff;
    struct Entry {
        LaunchId id;
        uint16_t flyer = kNoFlyer;
        bool used = false, ended = false;
    };
    Entry* find(LaunchId id) {
        for (Entry& e : entries_)
            if (e.used && e.id == id) return &e;
        return nullptr;
    }
    Entry entries_[kEndLaunches];
    int next_ = 0;
};

/// <summary>A real missile this PC flies, as last read.</summary>
struct FlownMissile {
    LaunchId id;
    const void* missile = nullptr;
    uint32_t object = 0;  // the game reuses addresses, so the object id must match too
    ObjKey launch_target, target;
    double pos[3] = {};
    float vel[3] = {};
    uint32_t weapon = 0, target_object = 0xffffffffu;  // target is target_object's key
};

inline constexpr size_t kFlownMissiles = 128;

/// <summary>The missiles this PC flies; the oldest goes when full.</summary>
class FlownMissiles {
public:
    void add(const FlownMissile& m) {
        size_t i = 0;
        while (i < n_ && items_[i].missile != m.missile) ++i;
        if (i < n_) remove(i);
        if (n_ == kFlownMissiles) remove(0);
        items_[n_++] = m;
    }
    /// <summary>Its end was seen: removes and returns it.</summary>
    bool take(const void* missile, uint32_t object, FlownMissile* out) {
        for (size_t i = 0; i < n_; ++i)
            if (items_[i].missile == missile && items_[i].object == object) {
                *out = items_[i];
                remove(i);
                return true;
            }
        return false;
    }
    /// <summary>read(FlownMissile&) refreshes an entry; false: the game cleared it, so gone gets it as last read.</summary>
    template <class Read, class Gone>
    void step(Read read, Gone gone) {
        for (size_t i = 0; i < n_;) {
            FlownMissile m = items_[i];
            if (read(m)) {
                items_[i++] = m;
                continue;
            }
            m = items_[i];
            remove(i);
            gone(static_cast<const FlownMissile&>(m));
        }
    }
    void clear() { n_ = 0; }

private:
    void remove(size_t i) {
        for (--n_; i < n_; ++i) items_[i] = items_[i + 1];
    }
    FlownMissile items_[kFlownMissiles];
    size_t n_ = 0;
};

/// <summary>A copy of another PC's missile that this PC shows.</summary>
struct MissileCopy {
    LaunchId id;
    void* missile = nullptr;
    uint32_t object = 0;
    double held_at = -1.0;  // game time it first waited for the real end, < 0 never
};

enum class CopyEnd { Show, Gone, Early };
inline constexpr double kHoldFor = 90.0;  // s, longer than a missile or a bomb flies

inline constexpr size_t kMissileCopies = 256;

/// <summary>The copies this PC shows, and what it knows of the launches whose end it had.</summary>
class MissileCopies {
public:
    /// <returns>True: the end came before the copy. early gets it, and the copy is not kept.</returns>
    bool add(const MissileCopy& copy, MissileEndMsg* early) {
        Entry* e = find(copy.id);
        if (e && e->state == State::Early) {
            *early = e->end;
            e->state = State::Done;
            return true;
        }
        Entry& n = e ? *e : room();
        n = {copy, {}, State::Shown, ++stamp_};
        return false;
    }
    /// <summary>Show: out gets the copy, which is not kept. Gone: the launch had its copy or end already. Early: kept
    /// for add.</summary>
    CopyEnd end(const MissileEndMsg& m, MissileCopy* out) {
        const LaunchId id{m.peer, m.seq};
        if (Entry* e = find(id)) {
            if (e->state != State::Shown) return CopyEnd::Gone;
            *out = e->copy;
            e->state = State::Done;
            return CopyEnd::Show;
        }
        room() = {{id}, m, State::Early, ++stamp_};
        return CopyEnd::Early;
    }
    /// <summary>A copy ends by itself on this PC. True: it is one of these and waits for the real end, so the caller
    /// keeps it alive without an explosion.</summary>
    bool hold(const void* missile, uint32_t object, double now) {
        Entry* e = shown(missile, object);
        if (!e) return false;
        if (e->copy.held_at < 0) e->copy.held_at = now;
        return true;
    }
    /// <summary>The copy is destroyed.</summary>
    void drop(const void* missile, uint32_t object) {
        if (Entry* e = shown(missile, object)) e->state = State::Done;
    }
    /// <summary>Gives up the copies held for over kHoldFor: their flyer left.</summary>
    template <class Fn>
    void expire(double now, Fn fn) {
        for (Entry& e : entries_)
            if (e.state == State::Shown && e.copy.held_at >= 0 && now - e.copy.held_at > kHoldFor) {
                e.state = State::Done;
                fn(static_cast<const MissileCopy&>(e.copy));
            }
    }
    /// <summary>The session is over, so no end will come: fn gets the copies that wait for one, and the others end by
    /// themselves again.</summary>
    template <class Fn>
    void give_up(Fn fn) {
        for (Entry& e : entries_)
            if (e.state == State::Shown && e.copy.held_at >= 0) fn(static_cast<const MissileCopy&>(e.copy));
        clear();
    }
    /// <summary>A pilot left: the next one in the slot restarts its numbers. Copies still shown stay.</summary>
    void forget_peer(uint16_t peer) {
        for (Entry& e : entries_)
            if (e.copy.id.peer == peer && e.state != State::Shown) e.state = State::Free;
    }
    void clear() { *this = MissileCopies{}; }

private:
    enum class State : uint8_t { Free, Shown, Early, Done };
    struct Entry {
        MissileCopy copy;
        MissileEndMsg end{};
        State state = State::Free;
        uint32_t stamp = 0;
    };
    Entry* find(LaunchId id) {
        for (Entry& e : entries_)
            if (e.state != State::Free && e.copy.id == id) return &e;
        return nullptr;
    }
    Entry* shown(const void* missile, uint32_t object) {
        for (Entry& e : entries_)
            if (e.state == State::Shown && e.copy.missile == missile && e.copy.object == object) return &e;
        return nullptr;
    }
    /// <summary>A free entry, else the oldest without a copy, else the oldest.</summary>
    Entry& room() {
        Entry* best = &entries_[0];
        const auto rank = [](const Entry& e) { return e.state == State::Free ? 0 : e.state == State::Shown ? 2 : 1; };
        for (Entry& e : entries_)
            if (rank(e) < rank(*best) || (rank(e) == rank(*best) && e.stamp < best->stamp)) best = &e;
        return *best;
    }
    Entry entries_[kMissileCopies];
    uint32_t stamp_ = 0;
};

struct EndNear {
    ObjKey key;
    double pos[3];  // m
};
inline constexpr double kEndNear = 300.0;  // m, well within near_off's range

/// <summary>Writes the end's place, and the first candidate with a key within kEndNear of it.</summary>
inline void set_end_near(MissileEndMsg& m, const double end[3], const EndNear* c, size_t n) {
    for (int i = 0; i < 3; ++i) m.pos[i] = static_cast<int32_t>(std::lround(end[i] * 100.0));
    m.near_kind = 0;
    m.near_a = m.near_b = 0;
    for (int i = 0; i < 3; ++i) m.near_off[i] = 0;
    for (size_t k = 0; k < n; ++k) {
        const double d[3] = {end[0] - c[k].pos[0], end[1] - c[k].pos[1], end[2] - c[k].pos[2]};
        if (!c[k].key.kind || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > kEndNear * kEndNear) continue;
        m.near_kind = c[k].key.kind;
        m.near_a = c[k].key.a;
        m.near_b = c[k].key.b;
        for (int i = 0; i < 3; ++i) m.near_off[i] = static_cast<int16_t>(std::lround(d[i] * 100.0));
        return;
    }
}
inline void set_end_vel(MissileEndMsg& m, const float v[3]) {
    for (int i = 0; i < 3; ++i) {
        const double q = std::isfinite(v[i]) ? std::round(static_cast<double>(v[i]) * 10.0) : 0.0;
        m.vel[i] = static_cast<int16_t>(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
    }
}
inline void end_vel(const MissileEndMsg& m, float v[3]) {
    for (int i = 0; i < 3; ++i) v[i] = static_cast<float>(m.vel[i] / 10.0);
}
/// <summary>Where to show the end: near_pos is where this PC draws the near object, null when it has none.</summary>
inline void end_place(const MissileEndMsg& m, const double* near_pos, double out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = m.near_kind && near_pos ? near_pos[i] + m.near_off[i] / 100.0 : m.pos[i] / 100.0;
}

}  // namespace LazyWorks::SF2Patch::net
