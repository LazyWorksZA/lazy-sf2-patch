#pragma once
// The path and the end of a guided missile. One PC flies the real one and says where it is and where it ended; every
// other PC's copy follows that path and ends there.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "hooks/replay_math.h"
#include "net/hit_logic.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

struct LaunchId {
    uint16_t peer = 0, seq = 0;  // WeaponLaunchMsg's
    bool operator==(const LaunchId&) const = default;
};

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
    bool sent = true;                  // Own*: the launch went out
    bool target_is_client_jet = false; // OwnHost
    bool pilot_decides = false;        // OwnClient: launch_pilot_decides
    bool harmless = false;             // Ai: ours was made harmless
    bool live = false;                 // Replayed, AiShown: the spawned copy
    bool host = false;                 // Replayed
    uint16_t flyer = 0;                // Replayed, on the host: launch_flyer
};
/// <summary>Whether this PC flies a launch's real missile, shows a copy of it, or leaves it alone (a bomb, an own
/// launch that did not go out).</summary>
inline MissileSide launch_side(LaunchSource source, const LaunchFacts& f) {
    if (!f.guided) return MissileSide::None;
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

/// <summary>The host's record of who flies each launch. When full, the oldest that is over makes room: a cruise missile
/// can fly for 990 s. Only when all kEndLaunches still fly, the oldest goes.</summary>
class LaunchFlyers {
public:
    /// <summary>A launch noted again (a new pilot in the slot restarts its numbers) replaces the old one.</summary>
    void note(LaunchId id, uint16_t flyer) {
        Entry* e = find(id);
        if (!e) e = &room();
        *e = {id, flyer, true, false, ++stamp_};
    }
    /// <summary>Whether that peer flies the launch's real missile, which has not ended.</summary>
    EndVerdict flies(LaunchId id, uint16_t from) {
        const Entry* e = find(id);
        if (!e) return EndVerdict::NoLaunch;
        if (e->flyer != from) return EndVerdict::NotFlown;
        return e->ended ? EndVerdict::Repeated : EndVerdict::Ok;
    }
    /// <summary>Whether the end of a launch is taken from that peer: one end per launch.</summary>
    EndVerdict take(LaunchId id, uint16_t from) {
        const EndVerdict v = flies(id, from);
        if (v == EndVerdict::Ok) find(id)->ended = true;
        return v;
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
        uint32_t stamp = 0;
    };
    Entry* find(LaunchId id) {
        for (Entry& e : entries_)
            if (e.used && e.id == id) return &e;
        return nullptr;
    }
    /// <summary>A free entry (its stamp is 0), else the oldest that is over, else the oldest.</summary>
    Entry& room() {
        const auto flying = [](const Entry& e) { return e.used && !e.ended && e.flyer != kNoFlyer; };
        Entry* best = &entries_[0];
        for (Entry& e : entries_)
            if (flying(e) != flying(*best) ? flying(*best) : e.stamp < best->stamp) best = &e;
        return *best;
    }
    Entry entries_[kEndLaunches];
    uint32_t stamp_ = 0;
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
    template <class Fn>
    void each(Fn fn) const {
        for (size_t i = 0; i < n_; ++i) fn(items_[i]);
    }
    void clear() { n_ = 0; }

private:
    void remove(size_t i) {
        for (--n_; i < n_; ++i) items_[i] = items_[i + 1];
    }
    FlownMissile items_[kFlownMissiles];
    size_t n_ = 0;
};

inline constexpr double kPathAccelMax = 40.0 * 9.80665;  // m/s2
inline constexpr double kPathAccelFor = 0.25;            // s of prediction with the acceleration, then the velocity only
inline constexpr double kPathFade = 0.2;                 // s over which a correction fades out
inline constexpr double kPathJump = 300.0;               // m, a larger correction is a jump
inline constexpr double kPathSilent = 1.0;               // s, a copy with no newer state flies by itself
inline constexpr double kEndNear = 300.0;                // m, well within near_off's range
inline constexpr double kPathPassed = 20.0;              // m past the target: more than PCs differ in where they draw it
inline constexpr double kPathWait = 0.5;                 // s a copy waits at its target without a message

/// <summary>A state's time this far past the clock is wrong; two PCs' clocks differ by less.</summary>
inline bool path_ahead(double t, double now) { return t > now + 0.25; }

/// <summary>The target of a copy's missile, as this PC draws it now.</summary>
struct PathTarget {
    double pos[3] = {}, vel[3] = {};
};

/// <summary>Where a copy is: the newest state of the real missile, carried forward to now by its age. Times are the
/// host's, in seconds. A copy with a target does not pass the point closest to it: it waits there for the end.</summary>
class MissilePath {
public:
    struct State {
        double t = 0;
        double pos[3] = {}, vel[3] = {};
    };
    enum class Step { None, Follow, Lost, LetGo };

    /// <summary>False: not newer than the newest, or far ahead of the clock; dropped.</summary>
    bool push(const State& s, double now) {
        if (path_ahead(s.t, now)) return false;
        if (have_ && path_ahead(newest_.t, now)) have_ = false;  // the host's clock went back: that one counts no more
        if (have_ && !(s.t > newest_.t)) return false;
        double before[3], pred[3], vel[3];
        if (following_) base(now, before, vel), predict(now, pred, vel);
        for (int i = 0; i < 3; ++i) accel_[i] = 0;
        if (have_) {
            double a2 = 0;
            for (int i = 0; i < 3; ++i) {
                accel_[i] = (s.vel[i] - newest_.vel[i]) / (s.t - newest_.t);
                a2 += accel_[i] * accel_[i];
            }
            if (a2 > kPathAccelMax * kPathAccelMax)
                for (double& a : accel_) a *= kPathAccelMax / std::sqrt(a2);
        }
        newest_ = s;
        have_ = true;
        silent_ = 0;
        waited_ = 0;
        let_go_ = false;
        ++states_;
        if (following_) {
            evaluate(now);
            const double off = correct_from(now, before, pred);
            ++corrections_;
            off_sum_ += off;
            if (off > off_max_) off_max_ = off;
        }
        return true;
    }
    bool following() const { return following_; }
    bool waiting() const { return waiting_; }
    /// <summary>s it has waited at its target in all.</summary>
    double waited() const { return waited_total_; }
    /// <summary>The size (m) of the newest correction.</summary>
    double correction() const { return correction_; }
    /// <summary>The states taken, and how far from the real missile (m) each found the copy while it followed.</summary>
    int states() const { return states_; }
    double off_max() const { return off_max_; }
    double off_mean() const { return corrections_ ? off_sum_ / corrections_ : 0.0; }
    /// <summary>Once per update of the copy, which simulates dt s: a silence also counts while the host's clock stands
    /// still. own: where it would be at now by itself; only used when it starts to
    /// follow. Follow: pos and vel are its new state. Lost, or LetGo (it waited kPathWait at its target without a new
    /// state), once: from now on it flies by itself again, as with None. target: null without one or when it is not found.</summary>
    Step step(double now, double dt, const double own[3], double pos[3], double vel[3], const PathTarget* target = nullptr) {
        silent_ += dt;
        if (target) {
            target_ = *target;
            target_at_ = now;
        }
        has_target_ = target || (waiting_ && has_target_);
        if (!have_ || now - newest_.t > kPathSilent || silent_ > kPathSilent) {
            const bool lost = following_;
            following_ = false;
            stop_waiting();
            return lost ? Step::Lost : Step::None;
        }
        if (let_go_) return Step::None;
        if (!following_) {
            for (Correction& c : fading_) c = Correction{};
            stop_waiting();
            evaluate(now);
            correct_from(now, own, own);
        } else if (!waiting_) {
            evaluate(now);
        }
        following_ = true;
        if (waiting_) {
            waited_ += dt;
            waited_total_ += dt;
            if (waited_ > kPathWait) {
                following_ = false;
                let_go_ = true;
                stop_waiting();
                return Step::LetGo;
            }
        }
        shown(now, pos, vel);
        return Step::Follow;
    }

private:
    void predict(double now, double pos[3], double vel[3]) const {
        // Under 0 when this PC's clock is behind the host's. Far under 0 the host's clock went back.
        const double age = path_ahead(newest_.t, now) ? 0.0 : now - newest_.t;
        const double h = age < kPathAccelFor ? age : kPathAccelFor;
        for (int i = 0; i < 3; ++i) {
            vel[i] = newest_.vel[i] + accel_[i] * h;
            pos[i] = newest_.pos[i] + newest_.vel[i] * h + 0.5 * accel_[i] * h * h + vel[i] * (age - h);
        }
    }
    void target_at(double t, double pos[3]) const {
        for (int i = 0; i < 3; ++i) pos[i] = target_.pos[i] + target_.vel[i] * (t - target_at_);
    }
    // Where the copy is without the fading corrections.
    void base(double now, double pos[3], double vel[3]) const {
        if (!waiting_) return predict(now, pos, vel);
        target_at(now, pos);
        for (int i = 0; i < 3; ++i) {
            pos[i] += off_[i];
            vel[i] = wait_vel_[i];
        }
    }
    // The prediction at t as the target sees it: rel m from it; returns the m it is past the closest point.
    double past(double t, double rel[3], double vel[3]) const {
        double p[3], tp[3];
        predict(t, p, vel);
        target_at(t, tp);
        double dot = 0, v2 = 0;
        for (int i = 0; i < 3; ++i) {
            rel[i] = p[i] - tp[i];
            const double rv = vel[i] - target_.vel[i];
            dot += rel[i] * rv;
            v2 += rv * rv;
        }
        return v2 < 1.0 ? 0.0 : dot / std::sqrt(v2);
    }
    // Whether the copy is to wait at now; if so, sets where (off_ from the target) and how it points.
    bool at_target(double now) {
        double rel[3], vel[3];
        const double at_state = past(newest_.t, rel, vel);
        if (at_state > kPathPassed) return false;
        if (past(now, rel, vel) <= 0) return false;
        double lo = newest_.t, hi = at_state < 0 ? now : newest_.t;
        for (int i = 0; i < 40 && at_state < 0; ++i) {
            const double mid = 0.5 * (lo + hi);
            (past(mid, rel, vel) < 0 ? lo : hi) = mid;
        }
        past(hi, off_, wait_vel_);
        return off_[0] * off_[0] + off_[1] * off_[1] + off_[2] * off_[2] <= kEndNear * kEndNear;
    }
    void evaluate(double now) {
        if (has_target_ && at_target(now)) waiting_ = true;
        else stop_waiting();
    }
    void stop_waiting() {
        waiting_ = false;
        waited_ = 0;
    }
    // The fading corrections must not carry the copy past a target the real missile has not passed.
    void hold_back(double now, double pos[3]) const {
        if (!has_target_) return;
        double rel[3], vel[3], tp[3];
        if (past(newest_.t, rel, vel) > kPathPassed) return;
        double at[3];
        base(now, at, vel);
        target_at(now, tp);
        double d2 = 0, dot = 0, v2 = 0, rv[3];
        for (int i = 0; i < 3; ++i) {
            rel[i] = pos[i] - tp[i];
            rv[i] = vel[i] - target_.vel[i];
            d2 += rel[i] * rel[i];
            dot += rel[i] * rv[i];
            v2 += rv[i] * rv[i];
        }
        if (d2 > kEndNear * kEndNear || v2 < 1.0 || dot <= 0) return;
        for (int i = 0; i < 3; ++i) pos[i] -= dot / v2 * rv[i];
    }
    struct Correction {
        double off[3] = {}, at = -1e9;
        double weight(double now) const { return hooks::replay_math::blend_weight(now - at, kPathFade); }
    };
    void shown(double now, double pos[3], double vel[3]) const {
        base(now, pos, vel);
        for (const Correction& c : fading_)
            for (int i = 0; i < 3; ++i) pos[i] += c.off[i] * c.weight(now);
        hold_back(now, pos);
    }
    // The copy's base moved from `from` to where it is now: that difference fades out, beside the ones before it. A jump
    // drops them all. Returns how far the prediction moved, from from_pred: a wait is no error of the path.
    double correct_from(double now, const double from[3], const double from_pred[3]) {
        double at[3], pred[3], vel[3], d2 = 0, p2 = 0;
        base(now, at, vel);
        predict(now, pred, vel);
        Correction n;
        n.at = now;
        for (int i = 0; i < 3; ++i) {
            n.off[i] = from[i] - at[i];
            d2 += n.off[i] * n.off[i];
            p2 += (from_pred[i] - pred[i]) * (from_pred[i] - pred[i]);
        }
        correction_ = std::sqrt(p2);
        if (d2 > kPathJump * kPathJump) {
            for (Correction& c : fading_) c = Correction{};
            return correction_;
        }
        Correction& oldest = fading_[next_];
        for (int i = 0; i < 3; ++i) n.off[i] += oldest.off[i] * oldest.weight(now);  // nothing left of it, but in a burst
        oldest = n;
        next_ = (next_ + 1) % kFading;
        return correction_;
    }
    State newest_;
    double accel_[3] = {};
    static constexpr int kFading = 8;
    Correction fading_[kFading];
    int next_ = 0;
    double correction_ = 0;
    double silent_ = 0;  // s of this PC's simulation since the newest state
    bool have_ = false, following_ = false;
    PathTarget target_;
    double target_at_ = 0, off_[3] = {}, wait_vel_[3] = {};
    double waited_ = 0, waited_total_ = 0;  // s: this wait since the newest state, all waits
    bool has_target_ = false, waiting_ = false;
    bool let_go_ = false;  // it flies by itself until a newer state
    int states_ = 0, corrections_ = 0;
    double off_max_ = 0, off_sum_ = 0;
};

/// <summary>The attitude of a missile that points along its velocity, as the game keeps it.</summary>
struct PathAttitude {
    float ang[3] = {};   // pitch, heading, roll
    float mat[9] = {};   // right, forward, up
    float body[3] = {};  // the velocity in those axes
};
/// <summary>False below 1 m/s: no direction.</summary>
inline bool path_attitude(const double vel[3], PathAttitude* a) {
    const double level = std::hypot(vel[0], vel[1]), speed = std::hypot(level, vel[2]);
    if (!(speed >= 1.0)) return false;
    const double ang[3] = {std::atan2(vel[2], level), std::atan2(vel[0], vel[1]), 0.0};
    for (int i = 0; i < 3; ++i) a->ang[i] = static_cast<float>(ang[i]);
    hooks::replay_math::build_matrix(ang, a->mat);
    a->body[0] = a->body[2] = 0;
    a->body[1] = static_cast<float>(speed);
    return true;
}

/// <summary>One part of a velocity on the wire: 0.1 m/s, clamped; not a number is 0.</summary>
inline int16_t wire_vel(double v) {
    const double q = std::isfinite(v) ? std::round(v * 10.0) : 0.0;
    return static_cast<int16_t>(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
}
/// <summary>A state as sent in a message whose head says `now` (host time).</summary>
inline MissilePathRec path_rec(LaunchId id, const MissilePath::State& s, double now) {
    MissilePathRec r{id.peer, id.seq, 0, {}, {}};
    const double age = std::round((now - s.t) * 1000.0);
    r.age_ms = static_cast<uint16_t>(age > 65535 ? 65535 : age > 0 ? age : 0);
    for (int i = 0; i < 3; ++i) {
        r.pos[i] = static_cast<int32_t>(std::lround(s.pos[i] * 100.0));
        r.vel[i] = wire_vel(s.vel[i]);
    }
    return r;
}
/// <summary>The state in a message with that head, received at `now` (host time).</summary>
inline MissilePath::State path_state(const MissilePathRec& r, uint32_t head_ms, double now) {
    MissilePath::State s{frame_time(head_ms, now) - r.age_ms / 1000.0, {}, {}};
    for (int i = 0; i < 3; ++i) {
        s.pos[i] = r.pos[i] / 100.0;
        s.vel[i] = r.vel[i] / 10.0;
    }
    return s;
}
inline constexpr int kPathHz = 10;
inline constexpr size_t kPathToHost = 3;  // missiles in one message: a client's go in the cores' 96 byte entries
inline constexpr size_t kPathToHostBytes = sizeof(MissilePathHead) + kPathToHost * sizeof(MissilePathRec);
static_assert(kPathToHostBytes <= kMaxMessage);
inline uint32_t path_ms(double host_time) {
    return static_cast<uint32_t>(static_cast<uint64_t>(std::floor(host_time * 1000.0 + 0.5)));
}

/// <summary>The host's states to send: its own missiles' and those the pilots sent, the newest of each launch, kept
/// until its end or for kPathSilent: a pilot gets the kMissilePathMax nearest of all, whenever each state came.</summary>
class PathRelay {
public:
    static constexpr size_t kCap = 256;
    void put(LaunchId id, const MissilePath::State& s, uint16_t flyer) {
        size_t i = 0;
        while (i < n_ && !(items_[i].id == id)) ++i;
        if (i < n_ && !(s.t > items_[i].state.t)) return;
        if (i == kCap) {  // full: the oldest makes room, if nothing would come of it any more
            i = 0;
            for (size_t k = 1; k < n_; ++k)
                if (items_[k].state.t < items_[i].state.t) i = k;
            if (!(s.t - items_[i].state.t > kPathSilent)) return;
        }
        items_[i] = {id, s, flyer, true};
        if (i == n_) ++n_;
    }
    /// <summary>What goes to a pilot now: of the missiles they do not fly, the new states of those nearest to jet (the
    /// first ones when it is null). flying: how many missiles that was chosen from. sent once every pilot had theirs.
    /// </summary>
    size_t take(uint16_t to, double now, const double* jet, MissilePathRec out[kMissilePathMax],
                size_t* flying = nullptr) const {
        struct Choice {
            double d2;
            size_t i;
        } choice[kCap];
        size_t n = 0;
        for (size_t i = 0; i < n_; ++i) {
            const Item& it = items_[i];
            if (it.flyer == to || !current(it, now)) continue;
            double d2 = 0;
            for (int k = 0; jet && k < 3; ++k) {
                const double d = it.state.pos[k] + it.state.vel[k] * (now - it.state.t) - jet[k];
                d2 += d * d;
            }
            choice[n++] = {d2, i};
        }
        if (flying) *flying = n;
        if (n > kMissilePathMax) {
            if (jet)
                std::nth_element(choice, choice + kMissilePathMax, choice + n,
                                 [](const Choice& a, const Choice& b) { return a.d2 < b.d2; });
            n = kMissilePathMax;
        }
        size_t m = 0;
        for (size_t k = 0; k < n; ++k)
            if (const Item& it = items_[choice[k].i]; it.fresh) out[m++] = path_rec(it.id, it.state, now);
        return m;
    }
    /// <summary>The new states went out. Drops the missiles that have none to go on with.</summary>
    void sent(double now) {
        size_t m = 0;
        for (size_t i = 0; i < n_; ++i) {
            if (!current(items_[i], now)) continue;
            items_[m] = items_[i];
            items_[m++].fresh = false;
        }
        n_ = m;
    }
    /// <summary>The missile ended.</summary>
    void drop(LaunchId id) {
        for (size_t i = 0; i < n_; ++i)
            if (items_[i].id == id) {
                items_[i] = items_[--n_];
                return;
            }
    }
    void reset() { n_ = 0; }

private:
    struct Item {
        LaunchId id;
        MissilePath::State state;
        uint16_t flyer = 0;
        bool fresh = false;
    };
    static bool current(const Item& it, double now) {
        return now - it.state.t <= kPathSilent && !path_ahead(it.state.t, now);
    }
    Item items_[kCap];
    size_t n_ = 0;
};

/// <summary>The host: a missile it flies itself ended.</summary>
inline void host_own_end(LaunchId id, LaunchFlyers& flyers, PathRelay& relay) {
    flyers.take(id, 0);
    relay.drop(id);
}

/// <summary>A copy of another PC's missile that this PC shows.</summary>
struct MissileCopy {
    LaunchId id;
    void* missile = nullptr;
    uint32_t object = 0;
    double held_at = -1.0;  // game time it first waited for the real end, < 0 never
    MissilePath path;
    ObjKey target{};  // the launch's
    /// <summary>path.step; a copy that follows does not wait for its end.</summary>
    MissilePath::Step step(double now, double dt, const double own[3], double pos[3], double vel[3],
                           const PathTarget* at = nullptr) {
        const MissilePath::Step s = path.step(now, dt, own, pos, vel, at);
        if (s == MissilePath::Step::Follow) held_at = -1.0;
        return s;
    }
};

enum class CopyEnd { Show, Gone, Early };
inline constexpr double kHoldFor = 90.0;  // s, longer than most missiles and bombs fly; a cruise missile can fly longer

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
        any_ = true;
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
    /// <summary>Whether a copy was added since the last clear: the cheap question before shown.</summary>
    bool any() const { return any_; }
    /// <summary>A state of a launch's real missile. False: not newer, or no copy of it is shown.</summary>
    bool path(LaunchId id, const MissilePath::State& s, double now) {
        Entry* e = find(id);
        return e && e->state == State::Shown && e->copy.path.push(s, now);
    }
    /// <summary>The copy that this missile is, or null.</summary>
    MissileCopy* shown(const void* missile, uint32_t object) {
        Entry* e = shown_entry(missile, object);
        return e ? &e->copy : nullptr;
    }
    /// <summary>A copy ends by itself on this PC. True: it is one of these and waits for the real end, so the caller
    /// keeps it alive without an explosion.</summary>
    bool hold(const void* missile, uint32_t object, double now) {
        Entry* e = shown_entry(missile, object);
        if (!e) return false;
        if (e->copy.held_at < 0) e->copy.held_at = now;
        return true;
    }
    /// <summary>A hit on the second object of a cruise missile on this PC. True: the missile is a copy, which only the
    /// real one's end ends, so the hit does nothing.</summary>
    bool ignores_hit(const void* missile, uint32_t object) { return shown(missile, object) != nullptr; }
    /// <summary>The copy is destroyed.</summary>
    void drop(const void* missile, uint32_t object) {
        if (Entry* e = shown_entry(missile, object)) e->state = State::Done;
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
    /// <summary>The session is over, so no end or state will come: remove gets the copies that wait for their end, free
    /// those that follow a path. The others end by themselves again.</summary>
    template <class Remove, class Free>
    void give_up(Remove remove, Free free) {
        for (Entry& e : entries_) {
            if (e.state != State::Shown) continue;
            if (e.copy.held_at >= 0) remove(static_cast<const MissileCopy&>(e.copy));
            else if (e.copy.path.following()) free(static_cast<const MissileCopy&>(e.copy));
        }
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
    Entry* shown_entry(const void* missile, uint32_t object) {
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
    bool any_ = false;
};

struct EndNear {
    ObjKey key;
    double pos[3];  // m
};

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
    for (int i = 0; i < 3; ++i) m.vel[i] = wire_vel(v[i]);
}
inline void end_vel(const MissileEndMsg& m, float v[3]) {
    for (int i = 0; i < 3; ++i) v[i] = static_cast<float>(m.vel[i] / 10.0);
}
/// <summary>Where to show the end: near_pos is where this PC draws the near object, null when it has none.</summary>
inline void end_place(const MissileEndMsg& m, const double* near_pos, double out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = m.near_kind && near_pos ? near_pos[i] + m.near_off[i] / 100.0 : m.pos[i] / 100.0;
}

/// <summary>A joined PC's states in messages for the host: send(data, len) for each.</summary>
template <class Send>
void send_paths(const MissilePathRec* recs, size_t n, double now, Send send) {
    uint8_t buf[kPathToHostBytes];
    for (size_t i = 0; i < n; i += kPathToHost) {
        const size_t part = n - i < kPathToHost ? n - i : kPathToHost;
        if (const size_t len = encode_missile_path(path_ms(now), recs + i, part, buf, sizeof(buf))) send(buf, len);
    }
}

/// <summary>The host, a joined PC's message: the states of missiles that PC flies move the copies here and go on to the
/// others; refuse(id, why) for the rest.</summary>
template <class Refuse>
void host_take_paths(const MissilePathHead& h, const MissilePathRec* r, uint16_t from, double now, LaunchFlyers& flyers,
                     MissileCopies& copies, PathRelay& relay, Refuse refuse) {
    for (size_t i = 0; i < h.count; ++i) {
        const LaunchId id{r[i].peer, r[i].seq};
        const EndVerdict v = flyers.flies(id, from);
        if (v != EndVerdict::Ok) {
            refuse(id, v);
            continue;
        }
        const MissilePath::State s = path_state(r[i], h.host_ms, now);
        copies.path(id, s, now);
        relay.put(id, s, from);
    }
}

}  // namespace LazyWorks::SF2Patch::net
