#pragma once
// Which guns of the AI the host says fire, and what a joined PC holds of them.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>

#include "net/hit_logic.h"
#include "net/state_follow.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

struct GunLimits {
    double range = 20000.0;  // m, from the nearest pilot to the shooter or the target
    size_t guns = 64;
    double period = 0.1, stop_after = 0.2;  // game seconds
};

/// <summary>One gun of an AI shooter, as the host reads it.</summary>
struct GunSample {
    ObjKey shooter;
    uint8_t gun;  // its place in the shooter's list of systems
    bool firing;
    double pos[3];
    ObjKey target{};
    double target_pos[3]{};
};

struct GunCounts {
    size_t peak = 0;  // most guns firing within range at one step
    uint64_t over_limit = 0, out_of_range = 0;  // bursts left out for each reason
};

struct GunTraits {
    using Rec = GunStateRec;
    static constexpr size_t kMax = kGunStatesMax;
    static constexpr uint8_t kFullList = kGunFullList;
    static uint64_t id(const Rec& r) { return key_id({r.shooter_kind, r.shooter_a, r.shooter_b}) << 8 | r.gun; }
    static bool on(const Rec& r) { return r.firing != 0; }
    static Rec off(const Rec& r) { return {r.shooter_kind, r.shooter_a, r.shooter_b, r.gun, 0, 0, 0, 0}; }
};

/// <summary>The host's side.</summary>
class GunWatch {
public:
    GunWatch() = default;
    explicit GunWatch(const GunLimits& limits) : limits_(limits) {}

    template <class Each, class Send>
    void step(double now, const double (*pilots)[3], size_t n_pilots, Each each, Send send) {
        if (now >= last_ && now - last_ < limits_.period - kSlack) return;
        if (now < last_) bursts_.clear();  // their times are of the clock as it was
        last_ = now;
        sent_.begin();
        ++pass_;
        heard_.clear();
        each([&](const GunSample& g) {
            const GunStateRec off{g.shooter.kind, g.shooter.a, g.shooter.b, g.gun, 0, 0, 0, 0};
            const uint64_t id = GunTraits::id(off);
            auto it = bursts_.find(id);
            if (g.firing) {
                if (it == bursts_.end()) it = bursts_.emplace(id, Burst{}).first;
                Burst& burst = it->second;
                burst.fired_at = now;
                if (g.target.kind != 0) {  // a gunner can drop its target while the gun fires the rest of its burst
                    burst.target = g.target;
                    std::copy_n(g.target_pos, 3, burst.target_pos);
                }
            } else if (it != bursts_.end() && now - it->second.fired_at >= limits_.stop_after - kSlack) {
                bursts_.erase(it);
                it = bursts_.end();
            }
            if (it != bursts_.end()) {
                Burst& burst = it->second;
                burst.seen = pass_;
                double d = distance2(g.pos, pilots, n_pilots);
                if (burst.target.kind != 0) d = std::min(d, distance2(burst.target_pos, pilots, n_pilots));
                if (d <= limits_.range * limits_.range) {
                    heard_.push_back({d, id,
                                      {off.shooter_kind, off.shooter_a, off.shooter_b, off.gun, 1, burst.target.kind,
                                       burst.target.a, burst.target.b}});
                    return;
                }
                if (!burst.counted_far) ++counts_.out_of_range;
                burst.counted_far = true;
            }
            sent_.state(off);
        });
        std::sort(heard_.begin(), heard_.end(),
                  [](const Heard& a, const Heard& b) { return a.d != b.d ? a.d < b.d : a.id < b.id; });
        counts_.peak = std::max(counts_.peak, heard_.size());
        for (size_t i = 0; i < heard_.size(); ++i) {
            const bool over = i >= limits_.guns;
            sent_.state(over ? GunTraits::off(heard_[i].rec) : heard_[i].rec);
            if (!over) continue;
            Burst& burst = bursts_[heard_[i].id];
            if (!burst.counted_over) ++counts_.over_limit;
            burst.counted_over = true;
        }
        std::erase_if(bursts_, [this](const auto& b) { return b.second.seen != pass_; });
        sent_.finish(send);
    }

    /// <summary>For a joiner: every gun last sent as firing; one empty part when there is none.</summary>
    template <class Send>
    void full_list(Send send) const {
        sent_.full_list(send);
    }
    GunCounts counts() const { return counts_; }
    /// <summary>A new mission: the tables and the counts.</summary>
    void reset() {
        forget();
        counts_ = {};
    }
    /// <summary>Nobody is joined: the tables only.</summary>
    void forget() {
        sent_.clear();
        bursts_.clear();
        last_ = -1e30;
    }

private:
    static constexpr double kSlack = 1e-6;  // so that steps of an exact period count whole, however they round
    /// The squared distance to the nearest pilot; infinite without one.
    static double distance2(const double* at, const double (*pilots)[3], size_t n) {
        double best = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < n; ++i) {
            const double x = at[0] - pilots[i][0], y = at[1] - pilots[i][1], z = at[2] - pilots[i][2];
            best = std::min(best, x * x + y * y + z * z);
        }
        return best;
    }
    /// A gun from the sample that first had it firing until it stops.
    struct Burst {
        double fired_at = 0;
        ObjKey target{};  // the last one it had while it fired
        double target_pos[3]{};
        uint32_t seen = 0;  // the last pass that visited it
        bool counted_far = false, counted_over = false;
    };
    /// A gun that fires within range, at this step.
    struct Heard {
        double d;  // squared, to the nearest pilot
        uint64_t id;
        GunStateRec rec;
    };
    std::vector<Heard> heard_;
    GunCounts counts_;
    GunLimits limits_;
    StateSender<GunTraits> sent_;
    std::unordered_map<uint64_t, Burst> bursts_;
    double last_ = -1e30;
    uint32_t pass_ = 0;
};

/// <summary>A joined PC's guns that fire, as the host last reported them.</summary>
class HeldGuns {
public:
    /// <summary>One GunStates message; bool is_player(const ObjKey&): a player's jet fires on its own, so a start
    /// for it is refused. A stop always counts: a pilot can have taken the jet since the start.</summary>
    template <class IsPlayer>
    void apply(uint8_t flags, const GunStateRec* r, size_t n, IsPlayer is_player) {
        if (flags & kGunFullList) clear();
        for (size_t i = 0; i < n; ++i) {
            const ObjKey key{r[i].shooter_kind, r[i].shooter_a, r[i].shooter_b};
            if (r[i].firing) {
                if (is_player(key)) {
                    ++refused_;
                    continue;
                }
                Shooter& s = held_[key_id(key)];
                s.key = key;
                s.guns[r[i].gun] = {{r[i].target_kind, r[i].target_a, r[i].target_b}};
            } else if (const auto it = held_.find(key_id(key)); it != held_.end()) {
                it->second.guns.erase(r[i].gun);
                if (it->second.guns.empty()) held_.erase(it);
            }
        }
    }
    /// <summary>visit(const ObjKey& shooter, const uint8_t* guns, size_t n), the guns ascending; it must not change this
    /// object.</summary>
    template <class Visit>
    void each(Visit visit) const {
        uint8_t guns[256];
        for (const auto& [id, s] : held_) {
            size_t n = 0;
            for (const auto& [gun, held] : s.guns) guns[n++] = gun;
            visit(s.key, static_cast<const uint8_t*>(guns), n);
        }
    }
    /// <summary>Kind 0: none, or the gun is not held.</summary>
    ObjKey target(const ObjKey& shooter, uint8_t gun) const {
        const auto it = held_.find(key_id(shooter));
        if (it == held_.end()) return {};
        const auto g = it->second.guns.find(gun);
        return g == it->second.guns.end() ? ObjKey{} : g->second.target;
    }
    /// <summary>This held gun's target is not here, so it does not fire: true the first time for this target. Allowed
    /// inside each.</summary>
    bool note_no_target(const ObjKey& shooter, uint8_t gun) {
        const auto it = held_.find(key_id(shooter));
        if (it == held_.end()) return false;
        const auto g = it->second.guns.find(gun);
        if (g == it->second.guns.end() || g->second.no_target) return false;
        g->second.no_target = true;
        ++no_target_;
        return true;
    }
    uint64_t no_target() const { return no_target_; }
    void stop(const ObjKey& shooter) { held_.erase(key_id(shooter)); }
    void clear() { held_.clear(); }
    bool empty() const { return held_.empty(); }
    uint64_t refused() const { return refused_; }

private:
    struct Gun {
        ObjKey target{};
        bool no_target = false;  // counted
    };
    struct Shooter {
        ObjKey key;
        std::map<uint8_t, Gun> guns;  // the firing ones
    };
    std::map<uint64_t, Shooter> held_;
    uint64_t refused_ = 0, no_target_ = 0;
};

/// <summary>On a joined PC: an explosion that a copy's gun queued (flak, high explosive rounds). It would do real damage
/// here, on top of the hits that the host decides.</summary>
inline bool drop_copy_blast(uint32_t weapon, uint32_t shooter, uint32_t own_jet) {
    return weapon_is_gun(weapon) && shooter != own_jet;
}

}  // namespace LazyWorks::SF2Patch::net
