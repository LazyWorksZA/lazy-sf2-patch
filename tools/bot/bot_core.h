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
#include <cstdlib>
#include <string>
#include <vector>

#include "net/clock_sync.h"
#include "net/missile_path.h"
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

// The options that name a mission object: comma separated fields, parsed strictly (a bad value is never read as a
// shorter or wrapped one). Numbers may have leading spaces.
namespace detail {
inline std::vector<std::string> fields(const char* s) {
    std::vector<std::string> out(1);
    for (; s && *s; ++s)
        if (*s == ',') out.emplace_back();
        else out.back() += *s;
    return out;
}
inline bool whole_number(const std::string& t, uint32_t max, uint32_t* out) {
    const char* p = t.c_str();
    while (*p == ' ') ++p;
    if (*p == '+') ++p;
    if (!*p) return false;
    uint64_t v = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + static_cast<uint64_t>(*p - '0');
        if (v > max) return false;
    }
    *out = static_cast<uint32_t>(v);
    return true;
}
inline bool finite_number(const std::string& t, double* out) {
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (end == t.c_str() || *end || !std::isfinite(v)) return false;
    *out = v;
    return true;
}
/// <summary>"KIND,A,B": a letter of `allowed` (A aircraft, G ground, P placed, N none) and two numbers to 65535.
/// </summary>
inline bool object_key(const std::vector<std::string>& f, size_t at, const char* allowed, uint8_t* kind, uint16_t* a,
                       uint16_t* b) {
    if (f[at].size() != 1 || !std::strchr(allowed, f[at][0])) return false;
    uint32_t x = 0, y = 0;
    if (!whole_number(f[at + 1], 0xffff, &x) || !whole_number(f[at + 2], 0xffff, &y)) return false;
    *kind = f[at][0] == 'A' ? 1 : f[at][0] == 'G' ? 2 : f[at][0] == 'P' ? 3 : 0;
    *a = static_cast<uint16_t>(x);
    *b = static_cast<uint16_t>(y);
    return true;
}
}  // namespace detail

/// <summary>--at: the height of its orbit, metres (world z).</summary>
inline constexpr double kAtHeight = 3000.0;
/// <summary>The farthest --at takes on either axis, metres: a JetFrame holds about 8,388 km.</summary>
inline constexpr double kAtLimit = 8.0e6;
/// <summary>--at X,Y.</summary>
inline bool parse_at(const char* s, double out[2]) {
    const std::vector<std::string> f = detail::fields(s);
    double x = 0, y = 0;
    if (f.size() != 2 || !detail::finite_number(f[0], &x) || !detail::finite_number(f[1], &y) ||
        !(std::fabs(x) <= kAtLimit && std::fabs(y) <= kAtLimit))
        return false;
    out[0] = x;
    out[1] = y;
    return true;
}
/// <summary>Where the --at orbit (a 3 g right turn) starts, heading north, so that it goes round the point.</summary>
inline void at_start(const double at[2], double pos[3], double* heading) {
    const double radius = kSpeed / turn_rate(bank_for_load(3.0));
    pos[0] = at[0] - radius;
    pos[1] = at[1];
    pos[2] = kAtHeight;
    *heading = 0.0;
}

/// <summary>--hit KIND,A,B,EVERY_S.</summary>
struct HitScript {
    uint8_t kind = 1;
    uint16_t a = 0, b = 0;
    double every = 0;
};
inline bool parse_hit(const char* s, HitScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    HitScript h;
    if (f.size() != 4 || !detail::object_key(f, 0, "AGP", &h.kind, &h.a, &h.b) ||
        !detail::finite_number(f[3], &h.every) || !(h.every > 0))
        return false;
    *out = h;
    return true;
}

/// <summary>--claim P,AREA,INDEX,WEAPON,ENERGY_J,EVERY_S: every `every` seconds WEAPON is launched at that placed
/// object, and kClaimDelay later the bot claims the hit.</summary>
struct ClaimScript {
    bool on = false;
    uint16_t a = 0, b = 0;  // area and structure index
    std::string weapon;
    double energy = 0;  // joules
    double every = 0;
};
inline bool parse_claim(const char* s, ClaimScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    ClaimScript c;
    c.on = true;
    uint8_t kind = 0;
    double energy = 0;
    if (f.size() != 6 || !detail::object_key(f, 0, "P", &kind, &c.a, &c.b) || f[3].empty() ||
        f[3].size() >= sizeof(net::WeaponLaunchMsg::weapon) || !detail::finite_number(f[4], &energy) ||
        !(energy >= net::kHitEnergyUnit && energy <= 4294967295.0 * net::kHitEnergyUnit) || energy != std::floor(energy) ||
        !detail::finite_number(f[5], &c.every) || !(c.every > 0))
        return false;
    c.weapon = f[3];
    c.energy = energy;
    *out = c;
    return true;
}

/// <summary>--building X,Y,Z,WEAPON,ENERGY_J,RADIUS_M,EVERY_S: every `every` seconds WEAPON is launched unguided, and
/// kClaimDelay later the bot claims its blast on the buildings at that place.</summary>
struct BuildingScript {
    bool on = false;
    double pos[3] = {};  // metres, the mission's world
    std::string weapon;
    uint32_t energy_100j = 0, radius2 = 0;  // as BuildingHitMsg carries them
    double every = 0;
};
inline bool parse_building(const char* s, BuildingScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    BuildingScript b;
    b.on = true;
    double energy = 0, radius = 0;
    if (f.size() != 7) return false;
    for (int i = 0; i < 3; ++i)
        if (!detail::finite_number(f[i], &b.pos[i]) || !(std::fabs(b.pos[i]) <= kAtLimit)) return false;
    if (f[3].empty() || f[3].size() >= sizeof(net::WeaponLaunchMsg::weapon) || !detail::finite_number(f[4], &energy) ||
        !(energy >= 0 && energy / net::kHitEnergyUnit <= 4294967295.0) || !detail::finite_number(f[5], &radius) ||
        !(radius >= 0 && radius * radius * 1e4 <= 4294967295.0) || !detail::finite_number(f[6], &b.every) || !(b.every > 0))
        return false;
    b.weapon = f[3];
    b.energy_100j = net::hit_energy_to_wire(energy);
    b.radius2 = static_cast<uint32_t>(std::llround(radius * radius * 1e4));
    *out = b;
    return true;
}

/// <summary>--placed AREA,INDEX,VALUE,AT_S: one kEventPlacedDamage, AT_S seconds after the client's Welcome.
/// </summary>
struct PlacedDamage {
    uint16_t a = 0, b = 0;  // area and structure index
    int16_t value = 0;      // damage 0..100
    double at = 0;
};
inline bool parse_placed(const char* s, PlacedDamage* out) {
    const std::vector<std::string> f = detail::fields(s);
    uint32_t a = 0, b = 0, value = 0;
    double at = 0;
    if (f.size() != 4 || !detail::whole_number(f[0], 0xffff, &a) || !detail::whole_number(f[1], 0xffff, &b) ||
        !detail::whole_number(f[2], 100, &value) || !detail::finite_number(f[3], &at) || !(at >= 0))
        return false;
    *out = PlacedDamage{static_cast<uint16_t>(a), static_cast<uint16_t>(b), static_cast<int16_t>(value), at};
    return true;
}

/// <summary>--kill-log A|G|P,A,B,AT_S: one LogEntry, AT_S seconds after the client's Welcome: the client's seat killed
/// that aircraft or ground object (event 1), or destroyed that building (P, event 2).</summary>
struct KillLogScript {
    uint8_t kind = 1;  // net::KeyKind
    uint16_t a = 0, b = 0;
    double at = 0;
};
inline bool parse_kill_log(const char* s, KillLogScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    if (f.size() != 4 || (f[0] != "A" && f[0] != "G" && f[0] != "P")) return false;
    uint32_t a = 0, b = 0;
    double at = 0;
    if (!detail::whole_number(f[1], 0xffff, &a) || !detail::whole_number(f[2], 0xffff, &b) ||
        !detail::finite_number(f[3], &at) || !(at >= 0))
        return false;
    const net::KeyKind kind = f[0] == "A"   ? net::KeyKind::Aircraft
                              : f[0] == "G" ? net::KeyKind::Ground
                                            : net::KeyKind::Placed;
    *out = KillLogScript{static_cast<uint8_t>(kind), static_cast<uint16_t>(a), static_cast<uint16_t>(b), at};
    return true;
}
/// <param name="seat">The client's seat, or -1: the shooter is then unknown.</param>
inline net::LogEntryMsg kill_log_msg(const KillLogScript& k, int seat) {
    net::LogEntryMsg m{};
    m.event = k.kind == static_cast<uint8_t>(net::KeyKind::Placed) ? 2 : 1;
    net::Seat st;
    if (seat >= 0 && net::seat_from_byte(net::seat_wire(seat), &st)) {
        m.shooter_kind = static_cast<uint8_t>(net::KeyKind::Aircraft);
        m.shooter_a = st.flight;
        m.shooter_b = st.member;
    }
    m.victim_kind = k.kind;
    m.victim_a = k.a;
    m.victim_b = k.b;
    return m;
}

/// <summary>The --serve bot's own slot: that of --hit's key, or 0 (also when --hit names a placed object).</summary>
inline uint16_t shooter_slot(bool hit, uint8_t hit_kind, uint16_t hit_a) {
    return hit && hit_kind != static_cast<uint8_t>(net::KeyKind::Placed) ? hit_a : 0;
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

/// <summary>--launch-shooter: the object a scripted launch names as its shooter, and where it starts (m).</summary>
struct LaunchShooter {
    bool on = false;
    uint8_t kind = 0;
    uint16_t a = 0, b = 0;
    double pos[3] = {};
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
    LaunchShooter shooter;
};
/// <summary>--launch-shooter G|P|A,A,B,X,Y,Z.</summary>
inline bool parse_launch_shooter(const char* s, LaunchScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    LaunchShooter v;
    v.on = true;
    if (f.size() != 6 || !detail::object_key(f, 0, "AGP", &v.kind, &v.a, &v.b)) return false;
    for (int i = 0; i < 3; ++i)
        if (!detail::finite_number(f[3 + i], &v.pos[i]) || std::fabs(v.pos[i]) > kAtLimit) return false;
    out->shooter = v;
    return true;
}
/// <summary>--launch WEAPON,GUIDED,KIND,A,B,EVERY_S. Sets only what the value says: the station, effectiveness and
/// release point come from their own options.</summary>
inline bool parse_launch(const char* s, LaunchScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    uint8_t kind = 0;
    uint16_t a = 0, b = 0;
    uint32_t guided = 0;
    double every = 0;
    if (f.size() != 6 || f[0].empty() || f[0].size() >= sizeof(net::WeaponLaunchMsg::weapon) ||
        !detail::whole_number(f[1], 1, &guided) || !detail::object_key(f, 2, "AGPN", &kind, &a, &b) ||
        !detail::finite_number(f[5], &every) || !(every > 0))
        return false;
    out->on = true;
    out->weapon = f[0];
    out->guided = guided != 0;
    out->kind = kind;
    out->a = a;
    out->b = b;
    out->every = every;
    return true;
}
/// <summary>Why --launch-shooter cannot be used as given, or null.</summary>
inline const char* launch_shooter_error(bool has_shooter, bool has_launch, bool serve) {
    if (!has_shooter) return nullptr;
    if (!has_launch) return "--launch-shooter needs --launch";
    return serve ? nullptr : "--launch-shooter needs --serve or --serve-lobby";
}
/// <summary>--radar-mode K,A,B,MODE: the radar of one object.</summary>
struct RadarScript {
    uint8_t kind = 0;  // net::KeyKind
    uint16_t a = 0, b = 0;
    uint8_t mode = 0;  // 1..4
};
inline constexpr size_t kRadarScripts = 4;
inline bool parse_radar_mode(const char* s, RadarScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    RadarScript r;
    uint32_t mode = 0;
    if (f.size() != 4 || !detail::object_key(f, 0, "AGP", &r.kind, &r.a, &r.b) || !detail::whole_number(f[3], 4, &mode) || mode == 0)
        return false;
    r.mode = static_cast<uint8_t>(mode);
    *out = r;
    return true;
}
/// <summary>The mission key (flight, member) of the aircraft at a seat; false without one.</summary>
inline bool seat_key(int seat, uint16_t* a, uint16_t* b) {
    net::Seat st;
    if (seat < 0 || !net::seat_from_byte(net::seat_wire(seat), &st)) return false;
    *a = st.flight;
    *b = st.member;
    return true;
}
/// <summary>The key of the bot's own jet: in a lobby its seat's, else host_member of `slot`.</summary>
inline void bot_jet_key(bool lobby, int host_seat, uint16_t slot, int host_member, uint16_t* a, uint16_t* b) {
    if (lobby && seat_key(host_seat, a, b)) return;
    *a = slot;
    *b = static_cast<uint16_t>(host_member);
}
/// <summary>One radar's record: on, in its mode, at the client's seat (-1: none; a search has no target); or off.
/// </summary>
inline net::RadarStateRec radar_record(const RadarScript& r, bool on, int seat) {
    net::RadarStateRec m{};
    m.radar_kind = r.kind;
    m.radar_a = r.a;
    m.radar_b = r.b;
    if (!on) return m;
    m.mode = r.mode;
    if (r.mode > 1 && seat_key(seat, &m.target_a, &m.target_b)) m.target_kind = static_cast<uint8_t>(net::KeyKind::Aircraft);
    return m;
}
/// <summary>Why `count` uses of --radar-mode cannot be taken, or null.</summary>
inline const char* radar_mode_error(size_t count, bool serve) {
    if (count > kRadarScripts) return "--radar-mode can be given up to 4 times";
    return !count || serve ? nullptr : "--radar-mode needs --serve or --serve-lobby";
}
/// <summary>--gun-fire K,A,B,GUN: one gun of one object, by its place in the object's systems.</summary>
struct GunScript {
    uint8_t kind = 0;  // net::KeyKind
    uint16_t a = 0, b = 0;
    uint8_t gun = 0;
};
inline constexpr size_t kGunScripts = 4;
inline bool parse_gun_fire(const char* s, GunScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    GunScript g;
    uint32_t gun = 0;
    if (f.size() != 4 || !detail::object_key(f, 0, "AGP", &g.kind, &g.a, &g.b) || !detail::whole_number(f[3], 255, &gun))
        return false;
    g.gun = static_cast<uint8_t>(gun);
    *out = g;
    return true;
}
/// <summary>One gun's record: firing, at the client's seat (-1: none); or stopped.</summary>
inline net::GunStateRec gun_record(const GunScript& g, bool on, int seat) {
    net::GunStateRec m{};
    m.shooter_kind = g.kind;
    m.shooter_a = g.a;
    m.shooter_b = g.b;
    m.gun = g.gun;
    if (!on) return m;
    m.firing = 1;
    if (seat_key(seat, &m.target_a, &m.target_b)) m.target_kind = static_cast<uint8_t>(net::KeyKind::Aircraft);
    return m;
}
/// <summary>Why `count` uses of --gun-fire cannot be taken, or null.</summary>
inline const char* gun_fire_error(size_t count, bool serve) {
    if (count > kGunScripts) return "--gun-fire can be given up to 4 times";
    return !count || serve ? nullptr : "--gun-fire needs --serve or --serve-lobby";
}
/// <summary>--flak GUN,OFF_M,PER_S: bursts of a gun type at the client's jet, OFF_M metres to the side of its path.
/// </summary>
struct FlakScript {
    bool on = false;
    uint16_t gun = 0;
    double off = 0;  // m
    uint32_t per_s = 0;
};
inline bool parse_flak(const char* s, FlakScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    FlakScript v;
    v.on = true;
    uint32_t gun = 0;
    if (f.size() != 3 || !detail::whole_number(f[0], 32767, &gun) || !detail::finite_number(f[1], &v.off) ||
        !(v.off >= 0 && v.off <= 2000.0) || !detail::whole_number(f[2], 40, &v.per_s) || !v.per_s)
        return false;
    v.gun = static_cast<uint16_t>(gun);
    *out = v;
    return true;
}
/// <summary>Why `count` uses of --flak cannot be taken, or null.</summary>
inline const char* flak_error(size_t count, bool serve) {
    if (count > 1) return "--flak can be given once";
    return !count || serve ? nullptr : "--flak needs --serve or --serve-lobby";
}
/// <summary>--jet-lock SECONDS: the dropped lock is back this long before the next launch.</summary>
inline constexpr double kJetLockBefore = 3.0;
/// <summary>--jet-lock, --radar-lock HOLD|SECONDS: hold 0 is HOLD.</summary>
inline bool parse_lock_hold(const char* s, double* hold) {
    if (!std::strcmp(s, "HOLD")) {
        *hold = 0;
        return true;
    }
    double v = 0;
    if (!detail::finite_number(s, &v) || !(v > 0)) return false;
    *hold = v;
    return true;
}
/// <summary>Why --jet-lock cannot be used as given, or null.</summary>
inline const char* jet_lock_error(bool on, bool serve, double hold = 0, double every = 0) {
    if (!on) return nullptr;
    if (!serve) return "--jet-lock needs --serve or --serve-lobby";
    return hold > 0 && every > 0 && hold >= every - kJetLockBefore
               ? "--jet-lock SECONDS must be under the --launch period less 3 s, or the lock never drops"
               : nullptr;
}
/// <summary>Why --radar-lock cannot be used as given, or null.</summary>
inline const char* radar_lock_error(bool on, bool serve, bool has_shooter, double hold = 0, double every = 0) {
    if (!on) return nullptr;
    if (!serve) return "--radar-lock needs --serve or --serve-lobby";
    if (!has_shooter) return "--radar-lock needs --launch-shooter";
    return hold > 0 && every > 0 && hold >= every ? "--radar-lock SECONDS must be under the --launch period" : nullptr;
}
/// <summary>--launch-end AFTER_S,KIND,X,Y,Z: the end of each scripted launch's missile, `after` s after it, at (m) from
/// the launch's place.</summary>
struct LaunchEndScript {
    bool on = false;
    double after = 0;
    uint8_t kind = 0;
    double at[3] = {};
};
inline bool parse_launch_end(const char* s, LaunchEndScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    LaunchEndScript v;
    v.on = true;
    uint32_t kind = 0;
    if (f.size() != 5 || !detail::finite_number(f[0], &v.after) || !(v.after > 0) ||
        !detail::whole_number(f[1], net::kEndSelfDestruct, &kind))
        return false;
    v.kind = static_cast<uint8_t>(kind);
    for (int i = 0; i < 3; ++i)
        if (!detail::finite_number(f[2 + i], &v.at[i]) || std::fabs(v.at[i]) > kAtLimit) return false;
    *out = v;
    return true;
}
/// <summary>Why --launch-end cannot be used as given, or null. guided_launch: a --launch with GUIDED 1.</summary>
inline const char* launch_end_error(bool on, bool serve, bool guided_launch, double after = 0, double every = 0) {
    if (!on) return nullptr;
    if (!serve) return "--launch-end needs --serve or --serve-lobby";
    if (!guided_launch) return "--launch-end needs a guided --launch";
    return after < every ? nullptr : "--launch-end AFTER_S must be under the --launch period";
}
/// <summary>--launch-end: the end of `launch`'s missile, `after` s on.</summary>
inline net::MissileEndMsg scripted_end(const LaunchEndScript& s, const net::WeaponLaunchMsg& launch, double host_t) {
    net::MissileEndMsg m{};
    m.peer = launch.peer;
    m.seq = launch.seq;
    m.host_ms = static_cast<uint32_t>(host_t * 1000.0);
    m.kind = s.kind;
    for (int i = 0; i < 3; ++i) m.pos[i] = launch.pos[i] + static_cast<int32_t>(std::lround(s.at[i] * 100.0));
    return m;
}
/// <summary>--launch-path FOR_S,SPEED,RADIUS_M,PERIOD_S: the path of each scripted launch's missile, sent for `for_s` s:
/// a corkscrew along the launch's heading at `speed` m/s, once round the circle per period.</summary>
struct LaunchPathScript {
    bool on = false;
    double for_s = 0, speed = 0, radius = 0, period = 1;
};
inline bool parse_launch_path(const char* s, LaunchPathScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    LaunchPathScript v;
    v.on = true;
    if (f.size() != 4 || !detail::finite_number(f[0], &v.for_s) || !(v.for_s > 0) || !detail::finite_number(f[1], &v.speed) ||
        !(v.speed >= 0 && v.speed <= 3000.0) || !detail::finite_number(f[2], &v.radius) ||
        !(v.radius >= 0 && v.radius <= 10000.0) || !detail::finite_number(f[3], &v.period) || !(v.period >= 0.1))
        return false;
    *out = v;
    return true;
}
/// <summary>Why --launch-path cannot be used as given, or null. guided_launch: a --launch with GUIDED 1.</summary>
inline const char* launch_path_error(bool on, bool serve, bool guided_launch, double for_s = 0, double every = 0) {
    if (!on) return nullptr;
    if (!serve) return "--launch-path needs --serve or --serve-lobby";
    if (!guided_launch) return "--launch-path needs a guided --launch";
    return for_s < every ? nullptr : "--launch-path FOR_S must be under the --launch period";
}
/// <summary>--launch-path: where `launch`'s missile is `dt` s after it.</summary>
inline net::MissilePath::State scripted_path(const LaunchPathScript& s, const net::WeaponLaunchMsg& launch, double launch_t,
                                             double dt) {
    const double w = 2.0 * kPi / s.period, heading = launch.ang[1] / 65536.0 * 2.0 * kPi;
    const double ahead = s.speed * dt, right = s.radius * std::sin(w * dt), v_right = s.radius * w * std::cos(w * dt);
    const double east = std::sin(heading), north = std::cos(heading);
    return {launch_t + dt,
            {launch.pos[0] / 100.0 + east * ahead + north * right, launch.pos[1] / 100.0 + north * ahead - east * right,
             launch.pos[2] / 100.0 + s.radius * (1.0 - std::cos(w * dt))},
            {east * s.speed + north * v_right, north * s.speed - east * v_right, s.radius * w * std::sin(w * dt)}};
}
/// <summary>--launch-hit SPEED,MISS_M: each scripted launch's missile homes on the bot's own jet.</summary>
struct LaunchHitScript {
    bool on = false;
    double speed = 0, miss = 0;  // m/s; m beside the jet (0: it hits)
};
inline bool parse_launch_hit(const char* s, LaunchHitScript* out) {
    const std::vector<std::string> f = detail::fields(s);
    LaunchHitScript v;
    v.on = true;
    if (f.size() != 2 || !detail::finite_number(f[0], &v.speed) || !(v.speed > 0 && v.speed <= 3000.0) ||
        !detail::finite_number(f[1], &v.miss) || !(v.miss >= 0 && v.miss <= 300.0))
        return false;
    *out = v;
    return true;
}
/// <summary>Why --launch-hit cannot be used as given, or null. guided_launch: a --launch with GUIDED 1.</summary>
inline const char* launch_hit_error(bool on, bool serve, bool guided_launch, bool has_end, bool has_path, bool jet_lock) {
    if (!on) return nullptr;
    if (!serve) return "--launch-hit needs --serve or --serve-lobby";
    if (!guided_launch) return "--launch-hit needs a guided --launch";
    return has_end || has_path || jet_lock ? "--launch-hit does not go with --launch-end, --launch-path or --jet-lock"
                                           : nullptr;
}
/// <summary>--launch-hit: a missile that homes on a jet: at `speed` m/s towards the jet's lead point, moved `miss` m to
/// the side, turning at most 30 g.</summary>
class HomingMissile {
public:
    enum class Step { Flying, Hit, Passed };
    double pos[3] = {}, vel[3] = {};
    double jet_at[3] = {};  // the jet at the closest point
    double distance = 0;    // m from it there
    double back = 0;        // s before the end of the step that reached it

    void start(const double from[3], const double first_dir[3], double speed, double miss) {
        *this = HomingMissile{};
        speed_ = speed;
        miss_ = miss;
        const double n = norm(first_dir);
        for (int i = 0; i < 3; ++i) {
            pos[i] = from[i];
            vel[i] = n > 0 ? first_dir[i] * speed / n : 0;
        }
        if (!(n > 0)) vel[1] = speed;
    }
    /// <summary>dt s on; jet_pos and jet_vel are the jet's at the end of them. Hit: it stays at the closest point.
    /// Passed: it flies straight on.</summary>
    Step step(double dt, const double jet_pos[3], const double jet_vel[3]) {
        if (end_ == Step::Hit || !(dt > 0)) return end_;
        double jet[3];  // at the start of the step
        for (int i = 0; i < 3; ++i) jet[i] = jet_pos[i] - jet_vel[i] * dt;
        if (end_ == Step::Passed) {
            for (int i = 0; i < 3; ++i) pos[i] += vel[i] * dt;
            return end_;
        }
        steer(dt, jet, jet_vel);
        double d[3], w[3];
        for (int i = 0; i < 3; ++i) {
            d[i] = pos[i] - jet[i];
            w[i] = vel[i] - jet_vel[i];
        }
        const double closing = -dot(d, w), ww = dot(w, w);
        double at = -1;  // into the step, of the closest point; below 0 not in it
        if (closing > 0) {
            if (ww > 0 && closing / ww <= dt) at = closing / ww;
            closing_ = true;
        } else if (closing_) {
            at = 0;
        }
        if (at >= 0) {
            for (int i = 0; i < 3; ++i) {
                jet_at[i] = jet[i] + jet_vel[i] * at;
                d[i] += w[i] * at;
            }
            distance = norm(d);
            back = dt - at;
            end_ = miss_ == 0 && distance <= kHitWithin ? Step::Hit : Step::Passed;
        }
        const double flown = end_ == Step::Hit ? at : dt;
        for (int i = 0; i < 3; ++i) pos[i] += vel[i] * flown;
        return end_;
    }

private:
    static constexpr double kTurn = 30.0 * kG;
    static constexpr double kHitWithin = 10.0;  // m
    static double dot(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
    static double norm(const double a[3]) { return std::sqrt(dot(a, a)); }

    void steer(double dt, const double jet[3], const double jet_vel[3]) {
        double aim[3];
        for (int i = 0; i < 3; ++i) aim[i] = jet[i] - pos[i];
        if (miss_ > 0) {
            if (dot(side_, side_) == 0) {  // level, right of the line of sight
                side_[0] = aim[1];
                side_[1] = -aim[0];
                if (!(norm(side_) > 0)) side_[0] = 1;
            }
            // Kept at right angles to the closing velocity, so that the closest point is `miss` from the jet.
            double w[3];
            for (int i = 0; i < 3; ++i) w[i] = vel[i] - jet_vel[i];
            const double ww = dot(w, w), along = ww > 0 ? dot(side_, w) / ww : 0;
            for (int i = 0; i < 3; ++i) side_[i] -= w[i] * along;
            const double n = norm(side_);
            for (int i = 0; i < 3; ++i) {
                side_[i] = n > 0 ? side_[i] / n : 0;
                aim[i] += side_[i] * miss_;
            }
        }
        // The lead point: where speed * t reaches the point that flies on with the jet.
        const double a = dot(jet_vel, jet_vel) - speed_ * speed_, b = 2 * dot(aim, jet_vel), c = dot(aim, aim);
        const double disc = b * b - 4 * a * c;
        const double lead = a < 0 && disc >= 0 ? (-b - std::sqrt(disc)) / (2 * a) : std::sqrt(c) / speed_;
        for (int i = 0; i < 3; ++i) aim[i] += jet_vel[i] * lead;
        turn_towards(aim, kTurn / speed_ * dt);
    }
    void turn_towards(const double to[3], double most) {
        const double n = norm(to);
        if (!(n > 0)) return;
        double u[3], v[3];
        for (int i = 0; i < 3; ++i) {
            u[i] = vel[i] / speed_;
            v[i] = to[i] / n;
        }
        const double c = dot(u, v);
        if (std::acos(c > 1 ? 1 : c < -1 ? -1 : c) <= most) {
            for (int i = 0; i < 3; ++i) vel[i] = v[i] * speed_;
            return;
        }
        double side[3];
        for (int i = 0; i < 3; ++i) side[i] = v[i] - u[i] * c;
        double s = norm(side);
        if (!(s > 1e-9)) {  // straight behind: any way round
            side[0] = u[1];
            side[1] = -u[0];
            side[2] = 0;
            s = norm(side);
            if (!(s > 1e-9)) side[0] = s = 1;
        }
        for (int i = 0; i < 3; ++i) vel[i] = (u[i] * std::cos(most) + side[i] / s * std::sin(most)) * speed_;
    }

    double speed_ = 1, miss_ = 0;
    double side_[3] = {};
    bool closing_ = false;
    Step end_ = Step::Flying;
};
/// <summary>--jet-lock: whether the jet holds its lock, this long after its newest launch (below 0: none yet).</summary>
inline bool jet_locked(double since_launch, double hold, double every) {
    return since_launch < 0 || hold <= 0 || since_launch < hold || since_launch >= every - kJetLockBefore;
}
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

/// <summary>scripted_launch from `from` along the line to `at` turned `right` radians, at `speed` m/s, the nose along
/// it.</summary>
inline net::WeaponLaunchMsg aimed_launch(const LaunchScript& l, uint16_t seq, double host_t, const double from[3],
                                         const double at[3], double speed, double right) {
    double d[3];
    for (int i = 0; i < 3; ++i) d[i] = at[i] - from[i];
    const double ground = std::hypot(d[0], d[1]), range = std::hypot(ground, d[2]);
    const double heading = std::atan2(d[0], d[1]) + right;
    const double flat = range > 0 ? speed * ground / range : 0;
    const float vel[3] = {static_cast<float>(flat * std::sin(heading)), static_cast<float>(flat * std::cos(heading)),
                          static_cast<float>(range > 0 ? speed * d[2] / range : 0)};
    net::WeaponLaunchMsg m = scripted_launch(l, seq, host_t, from, vel, heading);
    m.ang[0] = static_cast<int16_t>(std::lround(std::atan2(d[2], ground) / (2.0 * kPi) * 65536.0));
    m.bvel[1] = static_cast<int16_t>(std::lround(speed * 20.0));
    return m;
}

/// <summary>--launch-shooter: the same release by that object instead, without a station, from its place towards
/// `at` at 50 m/s.</summary>
inline net::WeaponLaunchMsg object_launch(const LaunchScript& l, uint16_t seq, double host_t, const double at[3],
                                          double right = 0.0) {
    constexpr double kObjectSpeed = 50.0;  // m/s
    net::WeaponLaunchMsg m = aimed_launch(l, seq, host_t, l.shooter.pos, at, kObjectSpeed, right);
    m.shooter_kind = l.shooter.kind;
    m.shooter_a = l.shooter.a;
    m.shooter_b = l.shooter.b;
    m.station = 0xff;
    m.flags |= net::kLaunchAi;
    m.pos[2] += 200;  // no pylon: it starts at the place itself
    return m;
}

/// <summary>--claim: a claim follows its launch by this (the host only accepts one for a launch it has seen).</summary>
inline constexpr double kClaimDelay = 2.0;
/// <summary>The weapon id the bot's claim launches carry. The host's game applies the claim with this id, which is not
/// the id of the named weapon there.</summary>
inline constexpr uint16_t kClaimWeaponId = 1;
inline constexpr double kClaimRadius = 30.0;  // metres: the blast radius a claim carries
inline constexpr uint8_t kClaimWarhead = 0;   // the warhead type a claim carries
/// <summary>The unguided store release a claim is for. jet gives the shooter key and the effectiveness.</summary>
inline LaunchScript claim_launch(const ClaimScript& c, const LaunchScript& jet) {
    LaunchScript l;
    l.on = true;
    l.weapon = c.weapon;
    l.kind = static_cast<uint8_t>(net::KeyKind::Placed);
    l.a = c.a;
    l.b = c.b;
    l.shooter_a = jet.shooter_a;
    l.shooter_b = jet.shooter_b;
    l.effectiveness = jet.effectiveness;
    return l;
}
/// <summary>The claim for that release, as the game's client sends an unguided store's blast: at the object's own
/// place.</summary>
inline net::HitMsg claim_hit(const ClaimScript& c, const net::WeaponLaunchMsg& launch, uint16_t seq) {
    net::HitMsg m{};
    m.seq = seq;
    m.target_kind = launch.target_kind;
    m.target_a = launch.target_a;
    m.target_b = launch.target_b;
    m.shooter_kind = launch.shooter_kind;
    m.shooter_a = launch.shooter_a;
    m.shooter_b = launch.shooter_b;
    m.slot = 6;
    net::hit_weapon_to_wire(launch.weapon_id, &m.weapon);
    m.energy_100j = net::hit_energy_to_wire(c.energy);
    m.radius2 = static_cast<uint32_t>(kClaimRadius * kClaimRadius * 1e4);
    m.warhead = kClaimWarhead;
    return m;
}

/// <summary>The unguided store release a building claim is for, at no target.</summary>
inline LaunchScript building_launch(const BuildingScript& b, const LaunchScript& jet) {
    LaunchScript l;
    l.on = true;
    l.weapon = b.weapon;
    l.shooter_a = jet.shooter_a;
    l.shooter_b = jet.shooter_b;
    l.effectiveness = jet.effectiveness;
    return l;
}
/// <summary>The claim for that release, as the game's client sends a bomb's blast near a building.</summary>
inline net::BuildingHitMsg building_hit(const BuildingScript& b, const net::WeaponLaunchMsg& launch, uint16_t seq) {
    net::BuildingHitMsg m{};
    m.seq = seq;
    net::hit_weapon_to_wire(launch.weapon_id, &m.weapon);
    m.energy_100j = b.energy_100j;
    m.radius2 = b.radius2;
    m.area = m.index = 0xffff;
    for (int i = 0; i < 3; ++i) m.pos[i] = static_cast<int32_t>(std::llround(b.pos[i] * 100.0));
    return m;
}

}  // namespace LazyWorks::SF2Patch::bot
