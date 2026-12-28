#pragma once
// Hit claims: who sends a hit where, and the host's check of a claim (Phase 5 T3). No game or Windows dependencies. See lazy-sf2-recon:
// network-recon §9.5 and §9.6.
#include <cmath>
#include <cstdint>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

enum class HitVerdict : uint8_t { Ok, RateLimited, TooMuchEnergy, TooFar, OffTarget, TargetGone, BadSlot, NoShot,
                                  NoShooter, Replayed, NoLaunch, NotFlown, Repeated, SelfShooter,
                                  OwnTarget, ShooterTarget, HostFlies, UsedUp, TooWide, BadPlace, Count };

inline const char* hit_verdict_name(HitVerdict v) {
    switch (v) {
        case HitVerdict::Ok: return "applied";
        case HitVerdict::RateLimited: return "over the rate limit";
        case HitVerdict::TooMuchEnergy: return "too much energy";
        case HitVerdict::TooFar: return "the shooter too far from the target";
        case HitVerdict::OffTarget: return "the hit too far from the target";
        case HitVerdict::TargetGone: return "no live target";
        case HitVerdict::BadSlot: return "not a damage slot for that weapon";
        case HitVerdict::NoShot: return "no recent shot of that weapon by the claimer";
        case HitVerdict::NoShooter: return "the claimer has no avatar here";
        case HitVerdict::Replayed: return "an old or repeated claim";
        case HitVerdict::NoLaunch: return "no recent launch of that missile by the named shooter";
        case HitVerdict::NotFlown: return "the claimer did not fly the live missile";
        case HitVerdict::Repeated: return "the missile already hit that target";
        case HitVerdict::SelfShooter: return "the claimer names itself as the shooter";
        case HitVerdict::OwnTarget: return "the claimer is the target";
        case HitVerdict::ShooterTarget: return "the target is the shooter, whose own copy takes it";
        case HitVerdict::HostFlies: return "another PC flew that missile itself";
        case HitVerdict::UsedUp: return "that launch has no hits left";
        case HitVerdict::TooWide: return "the blast radius too large";
        case HitVerdict::BadPlace: return "not a place in the world";
        case HitVerdict::Count: break;
    }
    return "?";
}

/// <summary>What a hit may plausibly be: gun rounds (the defaults), and unguided stores (store_limits()).</summary>
struct HitLimits {
    double energy_max = 2.0e6;  // joules: a 30 mm round (0.4 kg) at 1,100 m/s is about 0.25 MJ, HE adds its blast
    double range_max = 5000.0;  // metres from the shooter's jet to the target, with lag
    double offset_max = 150.0;  // metres from the target to any position in the hit (the target's size and lag)
    double rate = 60.0;         // claims a second per shooter, on average ...
    double burst = 60.0;        // ... and at once
};

/// <summary>A bomb or rocket: a big warhead (see kHitEnergyUnit), a shooter far from the impact, a blast centre up to the
/// wire's 327 m from the target.</summary>
inline HitLimits store_limits() {
    HitLimits l;
    l.energy_max = 2.0e11;
    l.range_max = 40000.0;
    l.offset_max = 330.0;
    return l;
}

/// <summary>A guided missile: a bomb's limits, and a shooter as far as the longest missile shot.</summary>
inline HitLimits guided_limits() {
    HitLimits l = store_limits();
    l.range_max = 200000.0;
    return l;
}

/// <summary>A token bucket per shooter: rate a second, burst at once. now is any monotonic seconds.</summary>
class HitRate {
public:
    bool take(double now, const HitLimits& l) {
        if (!started_) {
            started_ = true;
            tokens_ = l.burst;
        } else if (now > last_) {
            tokens_ += (now - last_) * l.rate;
            if (tokens_ > l.burst) tokens_ = l.burst;
        }
        last_ = now;
        if (tokens_ < 1.0) return false;
        tokens_ -= 1.0;
        return true;
    }
    void reset() { started_ = false; }

private:
    bool started_ = false;
    double tokens_ = 0, last_ = 0;
};

/// <summary>
/// The claimer's recent shots, as the host saw them: its guns (AvatarState) and its store launches (WeaponLaunch, by
/// the claimer's own weapon id). A gun claim needs the trigger on now or released at most kGunGrace ago; a store
/// claim takes one of kStoreBudget hits from a launch of that weapon at most kStoreWindow ago. now in seconds.
/// </summary>
class ShotLedger {
public:
    // A round's time of flight: about 3 s to the 5 km claim range limit, as rounds slow down.
    static constexpr double kGunGrace = 3.0, kStoreWindow = 90.0;
    static constexpr int kStoreBudget = 64;  // objects in the blasts of one bomb or cluster, at most
    static constexpr int kLaunches = 16;
    void guns(bool on, double now) {
        if (on_ && !on) off_at_ = now;
        on_ = on;
        seen_ = true;
    }
    bool allow_gun(double now) const { return on_ || (seen_ && now - off_at_ <= kGunGrace && now >= off_at_); }
    void launch(uint16_t weapon_id, double now) {
        Launch& l = l_[next_++ % kLaunches];
        l = Launch{weapon_id, now, kStoreBudget};
    }
    bool take_store(uint16_t weapon_id, double now) {
        for (Launch& l : l_)
            if (l.budget > 0 && l.id == weapon_id && now >= l.t && now - l.t <= kStoreWindow) {
                --l.budget;
                return true;
            }
        return false;
    }
    /// <summary>Claims come in the claimer's seq order (reliable channel): an old or repeated one is refused.</summary>
    bool fresh(uint16_t seq) {
        if (have_seq_ && static_cast<int16_t>(seq - last_seq_) <= 0) return false;
        have_seq_ = true;
        last_seq_ = seq;
        return true;
    }
    void reset() { *this = ShotLedger{}; }

private:
    struct Launch {
        uint16_t id = 0;
        double t = 0;
        int budget = 0;
    };
    Launch l_[kLaunches];
    unsigned next_ = 0;
    bool on_ = false, seen_ = false, have_seq_ = false;
    double off_at_ = 0;
    uint16_t last_seq_ = 0;
};

/// <summary>A mission object's key (KeyKind, a, b).</summary>
struct ObjKey {
    uint8_t kind = 0;
    uint16_t a = 0, b = 0;
    bool operator==(const ObjKey&) const = default;
};

/// <summary>
/// Guided missile launches, as this PC saw them; one list for the players' and one for the AI's. On the host every
/// player's (its own too) and the AI's that a joined pilot flies, to check claims; on a client the received ones, to name a
/// claim's weapon by the shooter's own id (ids are local to each PC).
/// now in seconds.
/// </summary>
class GuidedLaunches {
public:
    static constexpr double kWindow = 90.0;
    static constexpr int kLaunches = 128;
    /// <summary>owner: the client slot the launch came from, or -1. local_id: this PC's id for the weapon.</summary>
    void note(int owner, ObjKey shooter, uint16_t sender_id, uint16_t local_id, ObjKey target, double now) {
        l_[next_++ % kLaunches] = Launch{true, owner, shooter, target, sender_id, local_id, now, {}, 0};
    }
    /// <summary>A claimed hit on target by the shooter's weapon sender_id, from the PC that owns the jet claimer: it
    /// flew the live copy only if the launch was aimed at that jet. One missile hits a target once.</summary>
    HitVerdict take(ObjKey shooter, uint16_t sender_id, ObjKey claimer, ObjKey target, double now,
                    uint16_t* local_id) {
        HitVerdict v = HitVerdict::NoLaunch;
        for (int i = 0; i < kLaunches; ++i) {
            Launch& l = l_[(next_ + i) % kLaunches];  // oldest first
            if (!l.live || !(l.shooter == shooter) || l.id != sender_id || now < l.t || now - l.t > kWindow) continue;
            if (!(l.target == claimer)) {
                if (v == HitVerdict::NoLaunch) v = HitVerdict::NotFlown;
                continue;
            }
            if (!l.add_hit(target)) {
                v = HitVerdict::Repeated;
                continue;
            }
            *local_id = l.local;
            return HitVerdict::Ok;
        }
        return v;
    }
    /// <summary>A released client slot: its launches go.</summary>
    void forget(int owner) {
        for (Launch& l : l_)
            if (l.owner == owner) l.live = false;
    }
    void reset() {
        for (Launch& l : l_) l.live = false;
    }
    /// <summary>The shooter's id for this PC's weapon local_id, from its newest such launch.</summary>
    bool sender_id(ObjKey shooter, uint16_t local_id, uint16_t* out) const {
        for (int i = 1; i <= kLaunches; ++i) {
            const Launch& l = l_[(next_ + kLaunches - i) % kLaunches];
            if (!l.live || !(l.shooter == shooter) || l.local != local_id) continue;
            *out = l.id;
            return true;
        }
        return false;
    }

private:
    struct Launch {
        bool live = false;
        int owner = -1;
        ObjKey shooter, target;
        uint16_t id = 0, local = 0;
        double t = 0;
        static constexpr int kHits = 16;  // objects one missile's direct hit and blast may damage
        ObjKey hit[kHits];
        int hits = 0;
        /// <summary>False if the missile already hit target, or has no room for another.</summary>
        bool add_hit(ObjKey target_key) {
            for (int i = 0; i < hits; ++i)
                if (hit[i] == target_key) return false;
            if (hits >= kHits) return false;
            hit[hits++] = target_key;
            return true;
        }
    };
    Launch l_[kLaunches];
    unsigned next_ = 0;
};

/// <summary>Who a claim's named shooter is on the host.</summary>
enum class ShooterSeat : uint8_t { NotAPlayer, Host, Client };
/// <summary>
/// The shot check of a guided claim from the PC that owns the jet claimer, before the plausibility checks. The claim
/// names its shooter and the shooter's own weapon id; local_id gets the host's. who: the named shooter here. A player's
/// launch is looked up in launches, the AI's (NotAPlayer) in ai_launches.
/// </summary>
inline HitVerdict check_guided_shot(const HitMsg& m, ShotLedger& claimer_ledger, GuidedLaunches& launches,
                                    GuidedLaunches& ai_launches, ObjKey claimer, ShooterSeat who, double now, uint16_t* local_id) {
    if (!claimer_ledger.fresh(m.seq)) return HitVerdict::Replayed;
    // Without its own key, a parked or unreadable jet would match the empty target of a launch without one.
    if (claimer.kind == 0) return HitVerdict::NoShooter;
    const ObjKey shooter{m.shooter_kind, m.shooter_a, m.shooter_b}, target{m.target_kind, m.target_a, m.target_b};
    if (target == claimer) return HitVerdict::OwnTarget;
    if (shooter == claimer) return HitVerdict::SelfShooter;
    // The shooter's own copy is live against its own jet, except the host's when it was aimed at a client's jet.
    if (who == ShooterSeat::Client && target == shooter) return HitVerdict::ShooterTarget;
    if (m.slot == 4) return HitVerdict::BadSlot;  // kinetic: guns only
    const uint16_t id = static_cast<uint16_t>(m.weapon & ~(kHitStoreBit | kHitGuidedBit));
    GuidedLaunches& shots = who == ShooterSeat::NotAPlayer ? ai_launches : launches;
    return shots.take(shooter, id, claimer, target, now, local_id);
}

/// <summary>The shot check before the plausibility checks: replay, then the claimer's matching shot.</summary>
inline HitVerdict check_hit_shot(const HitMsg& m, ShotLedger& ledger, double now) {
    if (!ledger.fresh(m.seq)) return HitVerdict::Replayed;
    if (m.weapon & kHitStoreBit) {
        if (!ledger.take_store(static_cast<uint16_t>(m.weapon & ~kHitStoreBit), now)) return HitVerdict::NoShot;
    } else if (!ledger.allow_gun(now)) {
        return HitVerdict::NoShot;
    }
    return HitVerdict::Ok;
}

/// <summary>An accepted claim as the host applies or forwards it: shooter is the object credited here, and a guided
/// hit goes on as a store hit with the host's own id local_id for the weapon.</summary>
inline HitMsg relayed_hit(HitMsg m, ObjKey shooter, uint16_t local_id) {
    if (hit_is_guided(m)) m.weapon = static_cast<uint16_t>(kHitStoreBit | local_id);
    m.shooter_kind = shooter.kind;
    m.shooter_a = shooter.a;
    m.shooter_b = shooter.b;
    return m;
}

/// <summary>Whose weapon hit, as this PC sees it. OtherPlayer: on a client, a received launch of
/// another player or of the AI, whose live copy it flies.</summary>
enum class HitShooter : uint8_t { Ai, OwnPlayer, OtherPlayer };
/// <summary>NotOurs: the damage call is left alone (applied here, or blocked on a copy). Claim: sent to the host.
/// Forward: sent to the PC that owns the jet. Drop: neither sent nor applied.</summary>
enum class HitRoute : uint8_t { NotOurs, Claim, Forward, Drop };
/// <summary>
/// What a damage call means on this PC. A client claims its player's guns and unguided stores, and the hits of the
/// live copy it flies of another player's missile. Its own missile's copy claims only with own_decides: no other PC
/// flies a copy that does damage. The host forwards every hit on a client's jet, except a missile's on the jet that
/// fired it, which that PC's own copy takes.
/// </summary>
inline HitRoute hit_route(bool remote_copy, bool client_avatar, bool guided, HitShooter who, bool target_is_shooter,
                          bool own_decides = false) {
    if (remote_copy) {
        if (guided && own_decides && who == HitShooter::OwnPlayer) return HitRoute::Claim;
        const HitShooter claims = guided ? HitShooter::OtherPlayer : HitShooter::OwnPlayer;
        return who == claims ? HitRoute::Claim : HitRoute::NotOurs;
    }
    if (!client_avatar) return HitRoute::NotOurs;
    return guided && target_is_shooter ? HitRoute::Drop : HitRoute::Forward;
}

inline double hit_offset_m(const int16_t p[3]) {
    const double x = hit_rel_from_wire(p[0]), y = hit_rel_from_wire(p[1]), z = hit_rel_from_wire(p[2]);
    return std::sqrt(x * x + y * y + z * z);
}

/// <summary>
/// The host's verdict on a claim. shooter_dist is metres between the host's copies of the shooter's jet and the
/// target; target_alive that the target exists here and is not destroyed. The rate bucket is charged only for claims
/// that pass the other checks.
/// </summary>
inline HitVerdict check_hit_claim(const HitMsg& m, double shooter_dist, bool target_alive, HitRate& rate, double now,
                                  const HitLimits& l = HitLimits{}) {
    if (!target_alive) return HitVerdict::TargetGone;
    if (m.slot < 4 || m.slot > 6) return HitVerdict::BadSlot;
    if (!(hit_energy_from_wire(m.energy_100j) <= l.energy_max)) return HitVerdict::TooMuchEnergy;
    if (!(shooter_dist <= l.range_max)) return HitVerdict::TooFar;
    if (hit_offset_m(m.p0) > l.offset_max || (m.slot == 4 && hit_offset_m(m.p1) > l.offset_max))
        return HitVerdict::OffTarget;
    if (!rate.take(now, l)) return HitVerdict::RateLimited;
    return HitVerdict::Ok;
}

}  // namespace LazyWorks::SF2Patch::net
