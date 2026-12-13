#pragma once
// Pure decision of the probe bench line-up. No game includes. Unit tested in tests/net_tests.cpp.

namespace LazyWorks::SF2Patch::hooks::bench {

/// <summary>True when the line-up holds a player object that is not the aircraft now stepping: a new flight began, so the
/// held objects are freed and must be dropped without being written to.</summary>
inline bool state_is_stale(const void* held_player, const void* stepping_player) {
    return held_player != nullptr && held_player != stepping_player;
}

}  // namespace LazyWorks::SF2Patch::hooks::bench
