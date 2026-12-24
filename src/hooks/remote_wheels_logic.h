#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace LazyWorks::SF2Patch::remote_wheels {

inline constexpr uint32_t kOnGround = 0x20000000, kAirborne = 0x800000;

/// <summary>True when the aircraft's flags carry the REMOTEOBJECT mask (read from the game; 0 = not read yet).</summary>
constexpr bool ground_state_needed(uint32_t flags, uint32_t remote_mask) {
    return remote_mask != 0 && (flags & remote_mask) != 0;
}

inline constexpr size_t kContactCount = 0x8f8, kContactValues = 0x8fc;

/// <summary>Zeroes the wheel contact count (16 bits) and the four values after it, as the game does each step for a jet it takes as on the ground.</summary>
inline void reset_contacts(uint8_t* aircraft) {
    std::memset(aircraft + kContactCount, 0, 2);
    std::memset(aircraft + kContactValues, 0, 16);
}

/// <summary>The state word the wheel step needs to look for the ground: on-ground set, airborne cleared.</summary>
constexpr uint32_t ground_state(uint32_t state) { return (state | kOnGround) & ~kAirborne; }

}  // namespace LazyWorks::SF2Patch::remote_wheels
