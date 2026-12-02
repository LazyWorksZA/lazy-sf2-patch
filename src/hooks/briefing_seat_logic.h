#pragma once
// The briefing seat (briefing_seat.cpp): the arithmetic and bookkeeping that need no game memory.
#include <cstdint>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// The time of a flight's objective waypoint: the first waypoint with flag bit 0, else the last waypoint's, 0 for none
/// (the stock reader, SingleMission +0x2ba30). flags[i] is the first byte of waypoint record i, times[i] its float at +0x24.
/// </summary>
inline float objective_time(const uint8_t* flags, const float* times, int count) {
    float t = 0.0f;
    for (int i = 0; i < count; ++i) {
        t = times[i];
        if (flags[i] & 1) break;
    }
    return t;
}

/// <summary>
/// The per-flight +0x90 values with flight `player` as the player flight: every other flight's objective time minus the
/// player flight's (Load's loop, +0x2bb40), the player flight's 0.
/// </summary>
inline std::vector<float> time_offsets(const std::vector<float>& objective, int player) {
    std::vector<float> out(objective.size(), 0.0f);
    if (player < 0 || static_cast<size_t>(player) >= objective.size()) return out;
    for (size_t i = 0; i < objective.size(); ++i)
        if (static_cast<int>(i) != player) out[i] = objective[i] - objective[static_cast<size_t>(player)];
    return out;
}

/// <summary>The mission's own player flight as it stood before the briefing moved it: the five mission fields and every
/// flight's +0x90.</summary>
struct SeatCanon {
    int32_t flight = 0, member = 0, type = 0, nation = 0;
    uint32_t side = 0;
    std::vector<float> offsets;
};

/// <summary>Whether the briefing seat is applied, and what to put back. The mission object tells a new image from the one
/// the canon was taken from.</summary>
struct SeatState {
    const void* msn = nullptr;  // catches only a DLL reload; a new mission is covered because every non-briefing screen restores first
    bool applied = false;
    SeatCanon canon;

    /// <summary>The mission object changed under us (the DLL was loaded again) or a load replaced the mission: nothing is
    /// applied any more, and what was kept is not the mission's.</summary>
    void forget() {
        applied = false;
        msn = nullptr;
        canon = SeatCanon{};
    }
    /// <summary>Takes the canon when nothing is applied (the fields then are the mission's own); false when it is applied
    /// already for this mission object, so the fields hold the seat's values and must not be read as canon.</summary>
    bool take_canon(const void* m, const SeatCanon& live) {
        if (applied && msn == m) return false;
        msn = m;
        canon = live;
        return true;
    }
};

}  // namespace LazyWorks::SF2Patch::hooks
