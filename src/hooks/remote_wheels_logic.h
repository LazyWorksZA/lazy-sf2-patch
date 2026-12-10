#pragma once

#include <cstdint>

namespace LazyWorks::SF2Patch::remote_wheels {

inline constexpr uint32_t kOnGround = 0x20000000, kAirborne = 0x800000;

/// <summary>True when the aircraft's flags carry the REMOTEOBJECT mask (read from the game; 0 = not read yet).</summary>
constexpr bool ground_state_needed(uint32_t flags, uint32_t remote_mask) {
    return remote_mask != 0 && (flags & remote_mask) != 0;
}

/// <summary>The state word the wheel step needs to look for the ground: on-ground set, airborne cleared.</summary>
constexpr uint32_t ground_state(uint32_t state) { return (state | kOnGround) & ~kAirborne; }

}  // namespace LazyWorks::SF2Patch::remote_wheels
