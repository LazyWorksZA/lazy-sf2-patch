#pragma once
// Which launch of a joined pilot may claim what damage. No game or Windows dependencies.
#include <cstdint>

#include "net/hit_logic.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>One claimer's store launches, as the host saw them, and what each may still claim. now in seconds.
/// </summary>
class LaunchBook {
public:
    static constexpr double kWindow = 90.0;
    /// <summary>kBlasts: a bomb or rocket launch's explosions, one a bomblet for a dispenser (the stock ones have 50).
    /// </summary>
    static constexpr int kLaunches = 32, kBlasts = 256, kUnits = 16;
    /// <summary>local_id: the host's id for the weapon. Guided and unguided launches each keep the last kLaunches, so a
    /// volley of rockets does not forget a missile in flight.</summary>
    void note(uint16_t seq, uint16_t weapon_id, uint16_t local_id, bool guided, bool pilot_decides, double now,
              bool dispenses = false) {
        (guided ? guided_ : unguided_)
            .add({true, pilot_decides, seq, weapon_id, local_id, now, guided && !dispenses ? 1 : kBlasts});
    }
    /// <summary>launch_seq 0: the oldest unguided launch of that weapon with blasts left. Guided: that launch, one
    /// blast, or a dispenser's kBlasts.</summary>
    HitVerdict take_blast(uint16_t launch_seq, uint16_t weapon_id, double now, uint16_t* local_id) {
        if (launch_seq != 0) {
            Launch* l = guided_launch(launch_seq, weapon_id, now);
            if (!l) return HitVerdict::NoShot;
            if (!l->pilot_decides) return HitVerdict::HostFlies;
            return l->take_blast(local_id);
        }
        HitVerdict v = HitVerdict::NoShot;
        for (int i = 0; i < kLaunches; ++i) {
            Launch& l = unguided_.l[(unguided_.next + i) % kLaunches];  // oldest first
            if (!l.matches(weapon_id, now)) continue;
            v = l.take_blast(local_id);
            if (v == HitVerdict::Ok) return v;
        }
        return v;
    }
    /// <summary>A guided launch's hit on a unit: each target once, kUnits at most.</summary>
    HitVerdict take_unit(uint16_t launch_seq, uint16_t weapon_id, ObjKey target, double now, uint16_t* local_id) {
        Launch* l = guided_launch(launch_seq, weapon_id, now);
        if (!l) return HitVerdict::NoShot;
        if (!l->pilot_decides) return HitVerdict::HostFlies;
        for (int i = 0; i < l->units; ++i)
            if (l->unit[i] == target) return HitVerdict::Repeated;
        if (l->units >= kUnits) return HitVerdict::UsedUp;
        l->unit[l->units++] = target;
        *local_id = l->local;
        return HitVerdict::Ok;
    }
    /// <summary>BuildingHitMsg::seq, as ShotLedger::fresh.</summary>
    bool fresh(uint16_t seq) { return seq_.fresh(seq); }
    void reset() { *this = LaunchBook{}; }

private:
    struct Launch {
        bool live = false, pilot_decides = false;
        uint16_t seq = 0, id = 0, local = 0;
        double t = 0;
        int blasts = 0;
        ObjKey unit[kUnits]{};
        int units = 0;
        bool matches(uint16_t weapon_id, double now) const {
            return live && id == weapon_id && now >= t && now - t <= kWindow;
        }
        HitVerdict take_blast(uint16_t* local_id) {
            if (blasts <= 0) return HitVerdict::UsedUp;
            --blasts;
            *local_id = local;
            return HitVerdict::Ok;
        }
    };
    struct Ring {
        Launch l[kLaunches];
        unsigned next = 0;
        void add(const Launch& launch) { l[next++ % kLaunches] = launch; }
    };
    /// <summary>The newest guided launch with that number.</summary>
    Launch* guided_launch(uint16_t seq, uint16_t weapon_id, double now) {
        for (int i = 1; i <= kLaunches; ++i) {
            Launch& l = guided_.l[(guided_.next + kLaunches - i) % kLaunches];
            if (l.seq == seq && l.matches(weapon_id, now)) return &l;
        }
        return nullptr;
    }
    Ring guided_, unguided_;
    ShotLedger seq_;  // only its sequence check
};

/// <summary>The host's shot check of a claim for a unit hit by the claimer's own guided missile (hit_is_guided,
/// shooter_kind 0): m.shooter_a is the launch. local_id gets the host's id for the weapon. claimer: the key of the
/// claimer's jet, which its own hit may not target.</summary>
inline HitVerdict check_own_guided(const HitMsg& m, ShotLedger& ledger, LaunchBook& book, double now,
                                   uint16_t* local_id, ObjKey claimer = {}) {
    if (!ledger.fresh(m.seq)) return HitVerdict::Replayed;
    const ObjKey target{m.target_kind, m.target_a, m.target_b};
    if (claimer.kind != 0 && target == claimer) return HitVerdict::OwnTarget;
    if (m.slot == 4) return HitVerdict::BadSlot;  // kinetic: guns only
    const uint16_t id = static_cast<uint16_t>(m.weapon & ~(kHitStoreBit | kHitGuidedBit));
    return book.take_unit(m.shooter_a, id, target, now, local_id);
}

}  // namespace LazyWorks::SF2Patch::net
