#pragma once
// The synthetic client's pure logic: the scripted flights and the clock sync. No sockets and no wall clock (callers
// pass times in), so the tests can drive both deterministically. Header only.
//
// Angle conventions (the same as the game's and protocol.h's): heading in (-pi, pi], measured from north (+y) toward
// east (+x); pitch positive nose-up; roll positive right-wing-down. Angles and rates are in the order
// (pitch, heading, roll). z is altitude in metres.
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>

#include "net/clock_sync.h"
#include "net/protocol.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::bot {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kSpeed = 220.0;                   // m/s along the path
inline constexpr double kG = 9.80665;                     // m/s^2
inline constexpr double kRollRate = 180.0 * kPi / 180.0;  // roll-in and roll-out, rad/s (180 deg/s)
inline constexpr double kPitchRate = 20.0 * kPi / 180.0;  // rad/s, how fast the nose moves in `climb`
inline constexpr double kBreakPeriod = 8.0;               // seconds per `breaks` turn
inline constexpr double kClimbPitch = 30.0 * kPi / 180.0;
inline constexpr double kClimbTime = 10.0;  // seconds
inline constexpr double kStep = 0.005;      // integration sub-step, seconds

/// <summary>Formation flies on the host's predicted jet (bot_client.cpp); Flight flies it as Straight.</summary>
enum class Script { Straight, Orbit, Breaks, Climb, Formation };

inline bool parse_script(const char* name, Script* out) {
    if (!name) return false;
    if (!std::strcmp(name, "straight")) *out = Script::Straight;
    else if (!std::strcmp(name, "orbit")) *out = Script::Orbit;
    else if (!std::strcmp(name, "breaks")) *out = Script::Breaks;
    else if (!std::strcmp(name, "climb")) *out = Script::Climb;
    else if (!std::strcmp(name, "formation")) *out = Script::Formation;
    else return false;
    return true;
}

inline const char* script_name(Script s) {
    switch (s) {
        case Script::Straight: return "straight";
        case Script::Orbit: return "orbit";
        case Script::Breaks: return "breaks";
        case Script::Climb: return "climb";
        case Script::Formation: return "formation";
    }
    return "?";
}

/// <summary>
/// The formation point of a lead at lead[3] with heading h (from +y towards +x): off = (right, back, up) in the lead's
/// heading frame. Right is (cos h, -sin h), ahead (sin h, cos h): the same frame as net::join_position.
/// </summary>
inline void formation_point(const double lead[3], double h, const double off[3], double out[3]) {
    const double sh = std::sin(h), ch = std::cos(h);
    out[0] = lead[0] + off[0] * ch - off[1] * sh;
    out[1] = lead[1] - off[0] * sh - off[1] * ch;
    out[2] = lead[2] + off[2];
}

/// <summary>
/// The velocity of that point: the lead's, plus the offset turning with the lead's heading rate (the outside of a
/// turn is faster). The derivative of formation_point along a turn.
/// </summary>
inline void formation_velocity(const double v[3], double h, double heading_rate, const double off[3], double out[3]) {
    const double sh = std::sin(h), ch = std::cos(h);
    out[0] = v[0] + heading_rate * (-off[0] * sh - off[1] * ch);
    out[1] = v[1] + heading_rate * (-off[0] * ch + off[1] * sh);
    out[2] = v[2];
}

/// <summary>
/// The lead's heading rate from two of its headings (h0 at t0, h1 at t1), the shorter way round. A State's rates are
/// the game's own (body axes, not Euler rates), so formation_velocity takes this, never rates[1]. 0 if the samples are
/// not 0 &lt; dt &lt;= max_dt apart.
/// </summary>
inline double heading_rate(double h0, double t0, double h1, double t1, double max_dt = 0.25) {
    const double dt = t1 - t0;
    if (!(dt > 0.0) || dt > max_dt) return 0.0;
    return std::remainder(h1 - h0, 2.0 * kPi) / dt;  // the shorter way round
}

inline double wrap_pi(double a) {  // into (-pi, pi]
    a = std::fmod(a, 2.0 * kPi);
    if (a > kPi) a -= 2.0 * kPi;
    else if (a <= -kPi) a += 2.0 * kPi;
    return a;
}

/// <summary>Bank of a coordinated level turn at load factor n: n = 1/cos(bank).</summary>
inline double bank_for_load(double n) { return std::acos(1.0 / n); }
/// <summary>Turn rate of a coordinated turn: g * tan(bank) / V. Right turns (bank &gt; 0) are positive (heading increases).</summary>
inline double turn_rate(double bank) { return kG * std::tan(bank) / kSpeed; }

/// <summary>
/// One scripted flight. Position is integrated from the velocity in small sub-steps (midpoint heading), so the
/// reported velocity is the derivative of the reported path.
/// </summary>
class Flight {
public:
    struct Sample {
        double pos[3];
        float vel[3], ang[3], rates[3];  // ang and rates: pitch, heading, roll
    };

    void start(Script s, const double spawn[3], double heading, double t0) {
        script_ = s;
        for (int i = 0; i < 3; ++i) pos_[i] = spawn[i];
        heading_ = wrap_pi(heading);
        pitch_ = bank_ = 0.0;
        pitch_rate_ = roll_rate_ = 0.0;
        t0_ = t_ = t0;
    }
    double time() const { return t_; }

    /// <summary>Advances to host game time t (never backwards).</summary>
    void advance_to(double t) {
        while (t - t_ > 1e-9) {  // ignore a remainder below a nanosecond (a rate from it would be rounding noise)
            const double dt = (t - t_) < kStep ? (t - t_) : kStep;
            step(dt);
            t_ += dt;
        }
    }

    Sample sample() const {
        Sample s{};
        const double cp = std::cos(pitch_);
        for (int i = 0; i < 3; ++i) s.pos[i] = pos_[i];
        s.vel[0] = static_cast<float>(kSpeed * cp * std::sin(heading_));
        s.vel[1] = static_cast<float>(kSpeed * cp * std::cos(heading_));
        s.vel[2] = static_cast<float>(kSpeed * std::sin(pitch_));
        s.ang[0] = static_cast<float>(pitch_);
        s.ang[1] = static_cast<float>(heading_);
        s.ang[2] = static_cast<float>(bank_);
        s.rates[0] = static_cast<float>(pitch_rate_);
        s.rates[1] = static_cast<float>(turn_rate(bank_));
        s.rates[2] = static_cast<float>(roll_rate_);
        return s;
    }

private:
    static double slew(double cur, double target, double max_step) {
        const double d = target - cur;
        return d > max_step ? cur + max_step : (d < -max_step ? cur - max_step : target);
    }
    void targets(double tau, double* bank, double* pitch) const {
        *bank = 0.0;
        *pitch = 0.0;
        switch (script_) {
            case Script::Straight:
            case Script::Formation: break;
            case Script::Orbit: *bank = bank_for_load(3.0); break;
            case Script::Breaks: {
                const long seg = static_cast<long>(std::floor(tau / kBreakPeriod));
                *bank = ((seg % 2) == 0 ? 1.0 : -1.0) * bank_for_load(6.0);  // right first, then alternating
                break;
            }
            case Script::Climb: *pitch = tau < kClimbTime ? kClimbPitch : 0.0; break;
        }
    }
    void step(double dt) {
        double tb, tp;
        targets(t_ - t0_, &tb, &tp);
        const double nb = slew(bank_, tb, kRollRate * dt);
        const double np = slew(pitch_, tp, kPitchRate * dt);
        roll_rate_ = (nb - bank_) / dt;
        pitch_rate_ = (np - pitch_) / dt;
        // Midpoint integration over the step, with the attitude at the midpoint.
        const double mb = 0.5 * (bank_ + nb), mp = 0.5 * (pitch_ + np);
        const double hr = turn_rate(mb);
        const double hm = heading_ + 0.5 * hr * dt;
        const double cp = std::cos(mp);
        pos_[0] += kSpeed * cp * std::sin(hm) * dt;
        pos_[1] += kSpeed * cp * std::cos(hm) * dt;
        pos_[2] += kSpeed * std::sin(mp) * dt;
        heading_ = wrap_pi(heading_ + hr * dt);
        bank_ = nb;
        pitch_ = np;
    }

    Script script_ = Script::Straight;
    double pos_[3] = {};
    double heading_ = 0, pitch_ = 0, bank_ = 0, pitch_rate_ = 0, roll_rate_ = 0;
    double t0_ = 0, t_ = 0;
};

using net::ClockSync;  // the shared clock estimate lives in net/clock_sync.h

/// <summary>
/// The bot's damage story (--damage), t seconds from its start: hit at 3 s (level 1, part 1 shows damage), part 2 lost
/// at 6 s (level 2, a system destroyed), on fire at 8 s (level 3), the pilot ejects at 10 s, destroyed at 12 s.
/// </summary>
struct DamageStep {
    uint8_t level = 0, flags = 0;  // net::kDmg*
    uint64_t lost = 0, shown = 0, dead = 0;
};
inline DamageStep damage_script_at(double t) {
    DamageStep d;
    if (t >= 3) {
        d.level = 1;
        d.shown = 1ull << 1;
    }
    if (t >= 6) {
        d.level = 2;
        d.lost = 1ull << 2;
        d.dead = 1ull << 3;
    }
    if (t >= 8) {
        d.level = 3;
        d.flags |= 0x01;
    }
    if (t >= 10) d.flags |= 0x02;
    if (t >= 12) {
        d.level = 5;
        d.flags |= 0x04;
    }
    return d;
}

/// <summary>Scripted jet controls for the bot's AvatarState (Phase 5): none, `ab` (a 14 s cycle), `guns` (Mil, a 1 s
/// primary-gun burst every 4 s) or `ab+guns` (both).</summary>
enum class JetScript { None, Ab, Guns, AbGuns };
inline bool parse_jet_script(const char* name, JetScript* out) {
    if (!name) return false;
    if (!std::strcmp(name, "none")) *out = JetScript::None;
    else if (!std::strcmp(name, "ab")) *out = JetScript::Ab;
    else if (!std::strcmp(name, "guns")) *out = JetScript::Guns;
    else if (!std::strcmp(name, "ab+guns")) *out = JetScript::AbGuns;
    else return false;
    return true;
}
/// <summary>
/// `ab` at t seconds from its start: idle 4 s, Mil (0.7) 4 s, full afterburner 4 s, then the engines off at idle
/// for 2 s, and again. throttle is input channel 3 (0..1); engines has bit 0 set while running.
/// </summary>
inline void jet_script_at(JetScript s, double t, float* throttle, uint8_t* engines, uint8_t* guns = nullptr) {
    *throttle = 0.0f;
    *engines = 0xff;
    if (guns) *guns = 0;
    if (s == JetScript::None || !(t >= 0)) return;
    if (guns && s != JetScript::Ab && std::fmod(t, 4.0) >= 3.0) *guns = 1;
    if (s == JetScript::Guns) {
        *throttle = 0.7f;
        return;
    }
    const double p = std::fmod(t, 14.0);
    if (p < 4.0) *throttle = 0.0f;
    else if (p < 8.0) *throttle = 0.7f;
    else if (p < 12.0) *throttle = 1.0f;
    else *engines = 0;
}

/// <summary>--launch-station auto: the station of the host's loadout each release is from.</summary>
class LaunchStations {
public:
    /// <summary>Takes one part of a loadout; true when it completes the host's first one. Other pilots' are ignored.
    /// What has been released stays released through the host's resends.</summary>
    bool add(const net::LoadoutMsg& m) {
        constexpr int kParts = (net::kLoadoutStations + net::kLoadoutPart - 1) / net::kLoadoutPart;
        if (m.peer != 0 || m.parts > kParts) return false;
        if (m.seq != seq_ || m.parts != parts_) {
            seq_ = m.seq;
            parts_ = m.parts;
            have_ = 0;
            next_ = {};
        }
        for (int i = 0; i < m.n; ++i)
            if (m.e[i].station < net::kLoadoutStations) next_[m.e[i].station] = {true, m.e[i].hash, m.e[i].count};
        have_ |= 1u << m.part;
        if (have_ != (1u << m.parts) - 1) return false;
        for (int s = 0; s < net::kLoadoutStations; ++s)
            if (next_[s].hash != stations_[s].hash) released_[s] = 0;  // another weapon: nothing of it released yet
        stations_ = next_;
        const bool first = !loaded_;
        loaded_ = true;
        return first;
    }
    bool loaded() const { return loaded_; }
    /// <summary>The lowest station with a store of this weapon (net::weapon_name_hash) left, which it uses up; -1: none.</summary>
    int take(uint16_t hash) {
        for (int s = 0; s < net::kLoadoutStations; ++s)
            if (stations_[s].used && stations_[s].hash == hash && released_[s] < stations_[s].count) {
                ++released_[s];
                return s;
            }
        return -1;
    }
    /// <summary>"station:hash:count" of each entry, the hash in hex.</summary>
    std::string listing() const {
        std::string out;
        for (int s = 0; s < net::kLoadoutStations; ++s) {
            if (!stations_[s].used) continue;
            char one[24];
            std::snprintf(one, sizeof(one), "%s%d:%04x:%u", out.empty() ? "" : " ", s, static_cast<unsigned>(stations_[s].hash),
                          static_cast<unsigned>(stations_[s].count));
            out += one;
        }
        return out;
    }

private:
    struct Station {
        bool used = false;
        uint16_t hash = 0;
        uint8_t count = 0;
    };
    std::array<Station, net::kLoadoutStations> stations_{}, next_{};  // the last whole loadout, the one still arriving
    std::array<int, net::kLoadoutStations> released_{};
    uint16_t seq_ = 0;
    uint8_t parts_ = 0;
    uint32_t have_ = 0;
    bool loaded_ = false;
};

/// <summary>--launch: a scripted weapon release from the bot's jet (its mission key: shooter_a, shooter_b) every `every`
/// seconds: the weapon's name, guided or not, and a target key (kind 0: none).</summary>
struct LaunchScript {
    bool on = false;
    std::string weapon;
    bool guided = false;
    uint8_t kind = 0;
    uint16_t a = 0, b = 0, shooter_a = 0, shooter_b = 0;
    double every = 0;
    int station = 0;           // --launch-station N
    int effectiveness = 2;     // --launch-effectiveness: the Weapon Effectiveness the launch carries
    bool auto_station = false;  // --launch-station auto: from the host's loadout (LaunchStations)
    std::string from;  // --launch-from: a file with X Y Z HEADING (m, degrees), read at each release; none yet: no release
};
/// <summary>The release point in l.from; false while the file is missing or incomplete.</summary>
inline bool launch_point(const LaunchScript& l, double pos[3], double* heading) {
    std::FILE* f = nullptr;
    if (fopen_s(&f, l.from.c_str(), "r") != 0 || !f) return false;
    const bool ok = fscanf_s(f, "%lf %lf %lf %lf", &pos[0], &pos[1], &pos[2], heading) == 4;
    std::fclose(f);
    *heading *= kPi / 180.0;
    return ok;
}
inline net::WeaponLaunchMsg scripted_launch(const LaunchScript& l, uint16_t seq, double host_t, const double pos[3],
                                            const float vel[3], double heading) {
    net::WeaponLaunchMsg m{};
    m.seq = seq;
    m.shooter_kind = 1;
    m.shooter_a = l.shooter_a;
    m.shooter_b = l.shooter_b;
    m.target_kind = l.kind;
    m.target_a = l.a;
    m.target_b = l.b;
    m.station = static_cast<uint8_t>(l.station);
    m.flags = l.guided ? net::kLaunchGuided : 0;
    net::set_launch_effectiveness(m, l.effectiveness);
    m.host_ms = static_cast<uint32_t>(host_t * 1000.0);
    for (int i = 0; i < 3; ++i) {
        m.pos[i] = static_cast<int32_t>(std::lround(pos[i] * 100.0));
        m.wvel[i] = static_cast<int16_t>(std::lround(vel[i] * 20.0));
    }
    m.pos[2] -= 200;  // 2 m below the jet, as from a pylon
    m.ang[1] = static_cast<int16_t>(std::lround(std::remainder(heading, 2.0 * kPi) / (2.0 * kPi) * 65536.0));
    m.bvel[1] = static_cast<int16_t>(std::lround(kSpeed * 20.0));  // forward at the jet's speed
    std::snprintf(m.weapon, sizeof(m.weapon), "%s", l.weapon.c_str());
    return m;
}

}  // namespace LazyWorks::SF2Patch::bot
