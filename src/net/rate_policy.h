#pragma once
// How often the host sends a jet to a client, by their distance. Pure logic.
namespace LazyWorks::SF2Patch::net {

/// <summary>Frames of a jet sent to a client on every tick before its distance rate applies.</summary>
inline constexpr int kWarmSends = 3;
inline constexpr float kNearM = 5000.0f, kMidM = 20000.0f;

/// <summary>Host send ticks between two frames of a jet: 1 under 5,000 m, 2 under 20,000 m, else 5 (a NaN counts as near).</summary>
inline int frame_interval_ticks(float distance_m) {
    if (!(distance_m >= kNearM)) return 1;
    return distance_m < kMidM ? 2 : 5;
}

}  // namespace LazyWorks::SF2Patch::net
