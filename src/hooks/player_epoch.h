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
    bool found_in_flight = false;  // a player was found since the last flight end
    bool change_due = false;       // a flight ended: the next player found counts as a change

    void on_found(uint64_t seq) {
        if (cur_seq != 0 && seq != cur_seq) ++epoch;
        if (change_due) {
            ++change;
            change_due = false;
        } else if (last_seq != 0 && seq != last_seq) {
            ++change;
        }
        cur_seq = last_seq = seq;
        lost = false;
        found_in_flight = true;
    }
    /// <summary>
    /// The flight's aircraft are all gone. If a player was found in it, epoch moves once more (also after a loss: things
    /// may have been stored under the epoch since), and the next player found is a change, also after a retarget.
    /// lost stays set (or is set): the table can empty during a flight (every aircraft destroyed), and the clock must go on
    /// until the next player is found, as it does after any loss.
    /// </summary>
    void on_flight_end() {
        if (!found_in_flight) return;
        found_in_flight = false;
        ++epoch;
        cur_seq = last_seq = 0;
        lost = true;
        change_due = true;
    }
    /// <summary>The clock steps (the ObjectManager pass) while a player is cached or was lost in this flight.</summary>
    bool in_flight(bool player_cached) const { return player_cached || lost; }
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

/// <summary>
/// The jet whose damage is sent: the live one, else a gone one while its object still exists (cached, null once
/// destroyed). A jet destroyed between two polls stops stepping, and its death would otherwise never be read.
/// </summary>
inline void* damage_subject(void* live, bool gone, void* cached) { return live ? live : gone ? cached : nullptr; }

}  // namespace LazyWorks::SF2Patch::hooks
