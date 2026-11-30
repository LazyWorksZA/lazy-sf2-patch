#pragma once
// The player-epoch rules, free of game state so the tests can run them.
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// Two counters. epoch moves on every loss and every change of player (a run that follows one jet ends on it).
/// change moves only when a different player is found than the last one: a loss alone leaves it, so a death does not
/// end a network session, and a new flight does.
/// </summary>
struct PlayerEpoch {
    uint32_t epoch = 0;
    uint32_t change = 0;
    uint64_t cur_seq = 0;   // the cached player; 0 = none
    uint64_t last_seq = 0;  // the last player found, kept across a loss
    bool lost = false;

    void on_found(uint64_t seq) {
        if (cur_seq != 0 && seq != cur_seq) ++epoch;
        if (last_seq != 0 && seq != last_seq) ++change;
        cur_seq = last_seq = seq;
        lost = false;
    }
    /// <returns>True if a cached player was lost now.</returns>
    bool on_lost() {
        const bool had = cur_seq != 0;
        cur_seq = 0;
        if (had) {
            lost = true;
            ++epoch;
        }
        return had;
    }
    /// <summary>The player is picked anew by hand: not a loss, not a change.</summary>
    void retarget() { cur_seq = last_seq = 0, lost = false; }
};

/// <summary>"The player's jet was live and no longer is": false before its first step and on a short hitch.</summary>
struct JetLatch {
    bool was_live = false;
    bool gone = false;
    /// <returns>True once, when the jet goes from live to not live.</returns>
    bool update(bool live) {
        if (live) {
            was_live = true;
            gone = false;  // it stepped again: never leave a live jet marked gone
            return false;
        }
        if (!was_live) return false;
        was_live = false;
        gone = true;
        return true;
    }
    void reset() { was_live = gone = false; }
};

}  // namespace LazyWorks::SF2Patch::hooks
