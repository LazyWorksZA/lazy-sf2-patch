#pragma once
// The state an unguided bomb or rocket starts with on another PC, from its launch message and the message's age
// (weapon_net.cpp), and the match of a release to that message. No game or Windows types, so the rules can be tested
// without the game. Metres and seconds; x east, y north, z up.
#include <cstddef>
#include <cstdint>

#include "hooks/pilot_twist_math.h"  // body and world rotation
#include "hooks/replay_math.h"       // build_matrix: the game's orientation convention
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

struct LaunchState {
    double pos[3];
    double vel[3];  // world axes
};

inline constexpr double kLaunchGravity = 9.80665;

/// <summary>A message's age as the step uses it: 0 to 1 s.</summary>
inline double clamp_launch_age(double age) { return !(age > 0) ? 0 : age > 1.0 ? 1.0 : age; }

inline LaunchState ballistic_step(const LaunchState& in, double age) {
    age = clamp_launch_age(age);
    LaunchState out = in;
    for (int i = 0; i < 2; ++i) out.pos[i] += in.vel[i] * age;
    out.pos[2] += in.vel[2] * age - 0.5 * kLaunchGravity * age * age;
    out.vel[2] -= kLaunchGravity * age;
    return out;
}

inline float ang_from_wire(int16_t q) { return static_cast<float>(q / 65536.0 * 2.0 * 3.14159265358979323846); }

/// <summary>What is written into the store: angles (pitch, heading, roll) and the matching orientation matrix.</summary>
struct LaunchStart {
    double pos[3];
    float ang[3], wvel[3], bvel[3], mat[9];
};

inline LaunchStart launch_start(const net::WeaponLaunchMsg& m, double age) {
    LaunchState in{};
    double att[3];
    LaunchStart s{};
    for (int i = 0; i < 3; ++i) {
        in.pos[i] = m.pos[i] / 100.0;
        in.vel[i] = m.wvel[i] / 20.0;
        s.ang[i] = ang_from_wire(m.ang[i]);
        att[i] = s.ang[i];
    }
    const LaunchState now = ballistic_step(in, age);
    replay_math::build_matrix(att, s.mat);
    // From the message's attitude, not its body velocity: a rocket's scatter turns the attitude after that was taken.
    const pilot_twist::Vec3 b = pilot_twist::world_to_body(s.mat, {now.vel[0], now.vel[1], now.vel[2]});
    const double body[3] = {b.x, b.y, b.z};
    for (int i = 0; i < 3; ++i) {
        s.pos[i] = now.pos[i];
        s.wvel[i] = static_cast<float>(now.vel[i]);
        s.bvel[i] = static_cast<float>(body[i]);
    }
    return s;
}

/// <summary>Only a store without a seeker starts from its message; flags as sent, guidance_type from this PC's data.</summary>
inline bool starts_from_message(uint8_t flags, int guidance_type) {
    return !(flags & net::kLaunchGuided) && guidance_type == 0;
}

/// <summary>A launch the avatar's own fire path is about to release.</summary>
struct PendingLaunch {
    const void* avatar = nullptr;
    int weapon = -1;          // this PC's weapon id
    bool unguided = false;    // the store starts from msg; else it gets target
    uint32_t target = 0xffffffffu;
    double until = 0;         // game time
    net::WeaponLaunchMsg msg{};
};

/// <summary>Those launches in the order they were fired; a release takes the oldest of its avatar and weapon.</summary>
class PendingLaunches {
public:
    static constexpr size_t kCap = 4 * net::kMaxPilots;  // a few launches in flight for every avatar at once

    /// <summary>False when the table is full of entries still in time.</summary>
    bool add(const PendingLaunch& p, double now) {
        for (size_t i = 0; i < n_;)
            if (now > e_[i].until) erase(i);
            else ++i;
        if (n_ == kCap) return false;
        e_[n_++] = p;
        return true;
    }
    /// <param name="is_shooter">Whether an entry's avatar is the one that released the store.</param>
    template <class IsShooter>
    bool take(IsShooter&& is_shooter, int weapon, double now, PendingLaunch* out) {
        for (size_t i = 0; i < n_; ++i) {
            if (e_[i].weapon != weapon || now > e_[i].until || !is_shooter(e_[i].avatar)) continue;
            *out = e_[i];
            erase(i);
            return true;
        }
        return false;
    }
    void forget(const void* avatar) {
        for (size_t i = 0; i < n_;)
            if (e_[i].avatar == avatar) erase(i);
            else ++i;
    }
    /// <summary>A new order that was fired replaces one still waiting, whose release will not come; a refused order changes nothing.</summary>
    void order_given(const void* avatar, bool was_waiting, bool fired) {
        if (!was_waiting || !fired) return;
        for (size_t i = 0; i < n_;)
            if (e_[i].avatar == avatar && e_[i].unguided) erase(i);
            else ++i;
    }
    void clear() { n_ = 0; }

private:
    void erase(size_t i) {
        for (--n_; i < n_; ++i) e_[i] = e_[i + 1];
    }

    PendingLaunch e_[kCap];
    size_t n_ = 0;
};

}  // namespace LazyWorks::SF2Patch::hooks
