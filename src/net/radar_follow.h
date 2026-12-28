#pragma once
// Which states of the AI's radars the host sends, and what a joined PC holds them at.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "net/hit_logic.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>Command and semi-active missiles guide only while their shooter's radar has the lock.</summary>
inline bool needs_radar(int guidance_type) { return guidance_type == 11 || guidance_type == 12; }

/// <summary>The mode a copy's radar (an avatar's, or on a joined PC the AI's) is set to for the one sent for it: a lock
/// (3) counts as 4 while a live missile of that radar is on the lock's target.</summary>
inline uint8_t guiding_radar_mode(uint8_t sent, bool guides_on_lock) { return guides_on_lock && sent == 3 ? uint8_t{4} : sent; }

/// <summary>Whether an avatar's whole radar is set again: it is another object than the one set last, or the lock's
/// target was not here and its next try is due.</summary>
inline bool avatar_radar_whole(const void* set_to, const void* avatar, bool unresolved, uint64_t now_ms, uint64_t retry_ms) {
    return set_to != avatar || (unresolved && now_ms >= retry_ms);
}
/// <summary>Whether the lock's target is to hear the lock: once for a new one, and for an avatar that was not set yet or
/// whose target was not here before.</summary>
inline bool avatar_rwr_due(const AvatarStateMsg& m, bool new_avatar, bool lock_started, bool still_due) {
    return m.radar_mode == 3 && m.target_kind != 0 && (new_avatar || lock_started || still_due);
}

struct RadarState {
    uint8_t mode = 0;  // 0 off, 1 search, 2 track, 3 lock, 4 launch
    ObjKey target{};
    bool operator==(const RadarState&) const = default;
};

inline uint64_t radar_id(const ObjKey& k) {
    return static_cast<uint64_t>(k.kind) << 32 | static_cast<uint64_t>(k.a) << 16 | k.b;
}
inline RadarStateRec radar_rec(const ObjKey& radar, const RadarState& s) {
    return {radar.kind, radar.a, radar.b, s.mode, s.target.kind, s.target.a, s.target.b};
}

struct KeyedRadarState {
    ObjKey radar;
    RadarState state;
};
/// <summary>The inverse of radar_rec.</summary>
inline KeyedRadarState radar_of(const RadarStateRec& r) {
    return {{r.radar_kind, r.radar_a, r.radar_b}, {r.mode, {r.target_kind, r.target_a, r.target_b}}};
}

/// <summary>The host's side. Sends each radar whose state differs from the last one sent.</summary>
class RadarWatch {
public:
    static constexpr double kPeriod = 0.1;
    /// <summary>each(visit) calls visit(ObjKey, const RadarState&) for every AI radar that is alive and awake;
    /// send(const RadarStateRec*, size_t n, uint8_t flags) is false when nothing went out.</summary>
    /// <param name="now">Game seconds.</param>
    template <class Each, class Send>
    void step(double now, Each each, Send send) {
        if (now >= last_ && now - last_ < kPeriod) return;
        last_ = now;
        changed_.clear();
        ++pass_;
        each([this](const ObjKey& radar, const RadarState& s) { check(radar, s); });
        for (const auto& [id, sent] : sent_)
            if (sent.seen != pass_) changed_.push_back(radar_rec(sent.radar, {}));
        for (size_t at = 0; at < changed_.size(); at += kRadarStatesMax) {
            const size_t n = std::min(kRadarStatesMax, changed_.size() - at);
            if (!send(changed_.data() + at, n, uint8_t{0})) break;
            for (size_t i = 0; i < n; ++i) note(changed_[at + i]);
        }
    }

    /// <summary>A launch is about to go out: its radar's state first, if it changed.</summary>
    template <class Send>
    void before_launch(const ObjKey& radar, const RadarState& s, Send send) {
        const auto it = sent_.find(radar_id(radar));
        if (it == sent_.end() ? s.mode == 0 : it->second.state == s) return;
        const RadarStateRec r = radar_rec(radar, s);
        if (send(&r, size_t{1}, uint8_t{0})) note(r);
    }
    /// <summary>For a joiner: every radar that is on; one empty part when there is none.</summary>
    template <class Send>
    void full_list(Send send) const {
        RadarStateRec part[kRadarStatesMax];
        size_t n = 0;
        uint8_t flags = kRadarFullList;
        for (const auto& [id, sent] : sent_) {
            if (n == kRadarStatesMax) {
                if (!send(part, n, flags)) return;
                n = 0;
                flags = 0;
            }
            part[n++] = radar_rec(sent.radar, sent.state);
        }
        send(part, n, flags);
    }
    void reset() {
        sent_.clear();
        changed_.clear();
        last_ = -1e30;
    }

private:
    /// Only radars last sent with a mode above 0 are held: any other one is as if it was sent as off.
    void check(const ObjKey& radar, const RadarState& s) {
        const auto it = sent_.find(radar_id(radar));
        if (it != sent_.end()) it->second.seen = pass_;
        if (it == sent_.end() ? s.mode != 0 : !(it->second.state == s)) changed_.push_back(radar_rec(radar, s));
    }
    void note(const RadarStateRec& r) {
        const auto [radar, state] = radar_of(r);
        if (state.mode == 0)
            sent_.erase(radar_id(radar));
        else
            sent_[radar_id(radar)] = {radar, state, pass_};
    }
    struct Sent {
        ObjKey radar;
        RadarState state;
        uint32_t seen;  // the last pass that visited it
    };
    std::unordered_map<uint64_t, Sent> sent_;
    std::vector<RadarStateRec> changed_;
    double last_ = -1e30;
    uint32_t pass_ = 0;
};

/// <summary>A joined PC's radars that are on, as the host last reported them.</summary>
class HeldRadars {
public:
    /// <summary>One RadarStates message. True: a full list, so every AI radar goes off before its records.</summary>
    bool apply(uint8_t flags, const RadarStateRec* r, size_t n) {
        const bool full = (flags & kRadarFullList) != 0;
        if (full) clear();
        for (size_t i = 0; i < n; ++i) set(radar_of(r[i]).radar, radar_of(r[i]).state);
        return full;
    }
    void set(const ObjKey& radar, const RadarState& s) {
        if (s.mode == 0)
            held_.erase(radar_id(radar));
        else
            held_[radar_id(radar)] = {radar, s};
    }
    /// <summary>set(ObjKey, const RadarState&) for every radar held; it must not call this object.</summary>
    template <class Set>
    void each(Set set) const {
        for (const auto& [id, h] : held_) set(h.radar, h.state);
    }
    void clear() { held_.clear(); }

private:
    struct Held {
        ObjKey radar;
        RadarState state;
    };
    std::unordered_map<uint64_t, Held> held_;
};

/// <summary>The distance from a missile to its target and the angle its velocity is off the direction to it.</summary>
struct MissileAim {
    double range = 0, off_deg = 0;  // m, degrees (0 for a missile that does not move)
};
inline MissileAim missile_aim(const double* from, const float* vel, const double* to) {
    double dot = 0, v2 = 0, d2 = 0;
    for (int i = 0; i < 3; ++i) {
        const double d = to[i] - from[i];
        dot += d * vel[i];
        v2 += static_cast<double>(vel[i]) * vel[i];
        d2 += d * d;
    }
    const double len = std::sqrt(v2 * d2);
    return {std::sqrt(d2), len > 0 ? std::acos(std::clamp(dot / len, -1.0, 1.0)) * 180.0 / 3.14159265358979323846 : 0};
}

/// <summary>A live missile on this PC, of a player or the AI, that needs its shooter's radar.</summary>
struct RadarMissile {
    const void* missile = nullptr;
    uint32_t id = 0;
    const void* shooter = nullptr;
    uint32_t target = 0xffffffffu;  // as the missile has it now
    /// <summary>Only for the log.</summary>
    struct Log {
        uint32_t launch_target = 0xffffffffu;
        char weapon[24] = {};
        double start = 0, next_line = 0;  // game seconds
        MissileAim aim{-1, 0};            // to the launch target, as last read; range -1: not yet
        bool was_guiding = false, lost = false, traced = false;
    } log;
};

/// <summary>Held so that its shooter's radar can count as mode 4 for them, and so that each is logged until it ends.</summary>
class RadarMissiles {
public:
    static constexpr size_t kCap = 64;
    /// <summary>The same missile address replaces its old entry; when full the oldest goes.</summary>
    void add(const RadarMissile& m) {
        std::erase_if(held_, [&](const RadarMissile& o) { return o.missile == m.missile; });
        if (held_.size() == kCap) held_.erase(held_.begin());
        held_.push_back(m);
    }
    /// <summary>True if a held missile of that shooter has that target.</summary>
    bool guides(const void* shooter, uint32_t target) const {
        if (!shooter || target == 0xffffffffu) return false;
        return std::any_of(held_.begin(), held_.end(),
                           [&](const RadarMissile& m) { return m.shooter == shooter && m.target == target; });
    }
    void clear() { held_.clear(); }
    /// <summary>bool read(RadarMissile&) refreshes an entry; false: that missile ended.</summary>
    template <class Read>
    void step(Read read) {
        std::erase_if(held_, [&](RadarMissile& m) { return !read(m); });
    }

private:
    std::vector<RadarMissile> held_;
};

}  // namespace LazyWorks::SF2Patch::net
