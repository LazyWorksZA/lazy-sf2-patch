#pragma once
#include <cstdint>

// The choices of laser_target.cpp, with no game access. See lazy-sf2-recon: kb/multiplayer-issues.

namespace LazyWorks::SF2Patch::hooks {

/// <summary>What one guidance update of a laser weapon reads before the original runs.</summary>
struct LaserFacts {
    bool target_object;       // the missile has a target object
    uint32_t target_id;
    bool shooter;
    bool shooter_aircraft;    // by its vtable
    uint32_t shooter_flags;
    uint32_t remote_mask;     // the REMOTEOBJECT flag, 0 until the game has set it
    bool ai;
    bool ai_aircraft;         // by its vtable
};

/// <returns>True if the shooter's current target is to be the weapon's own for this update: only for a remote jet,
/// which has none of its own.</returns>
inline bool laser_lend(const LaserFacts& f) {
    if (!f.target_object) return false;
    if (f.target_id == 0xffffffffu) return false;
    if (!f.shooter) return false;
    if (!f.shooter_aircraft) return false;
    if ((f.shooter_flags & f.remote_mask) == 0) return false;
    if (!f.ai) return false;
    if (!f.ai_aircraft) return false;
    return true;
}

/// <returns>The value to give back to laser_restore_field.</returns>
inline uint32_t laser_lend_field(uint32_t& field, uint32_t id) {
    const uint32_t old = field;
    field = id;
    return old;
}

inline void laser_restore_field(uint32_t& field, uint32_t lent, uint32_t old) {
    if (field == lent) field = old;  // else the game set it meanwhile
}

enum class LaserOutcome { Kept, Hit, Dropped };

/// <summary>What became of a weapon that was lent its target, read after the original.</summary>
inline LaserOutcome laser_outcome(bool alive, uint32_t target_id) {
    if (!alive) return LaserOutcome::Hit;  // the game clears the target of a hit too
    return target_id == 0xffffffffu ? LaserOutcome::Dropped : LaserOutcome::Kept;
}

}  // namespace LazyWorks::SF2Patch::hooks
