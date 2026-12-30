#pragma once
// The player's own cockpit look (pilot_look.cpp): the accept rule and the freshness, no game memory. Unit tested in
// tests/net_tests.cpp. See lazy-sf2-recon: kb/netcode-dll-seams.md R2.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace LazyWorks::SF2Patch::hooks::pilot_look {

inline constexpr unsigned long kViewTimestamp = 0x51d21fa0, kViewImageSize = 0x3b000;  // ViewManager.dll
inline constexpr uintptr_t kViewVtableRva = 0x28e04;  // vmgFixedViewClass: the cockpit, snap, gunsight, padlock views
inline constexpr unsigned long long kFreshMs = 250;   // a missed read keeps the last good look this long
inline constexpr float kMaxAngle = 7.0f;              // rad; anything past it is not a head angle

/// <summary>`vtable` is the first word of the view object, `base` the ViewManager.dll image of the expected build.</summary>
inline bool view_vtable_ok(uintptr_t base, uintptr_t vtable) { return base != 0 && vtable == base + kViewVtableRva; }

/// <summary>True when the view applies (an inside view with a yaw control, not a snap view), shows the player's own
/// object (id from the aircraft; 0 is no object) and both angles are finite and under kMaxAngle.</summary>
inline bool look_accept(bool view_applies, uint32_t view_object, uint32_t player_object, float yaw, float pitch) {
    return view_applies && player_object != 0 && view_object == player_object && std::fabs(yaw) < kMaxAngle &&
           std::fabs(pitch) < kMaxAngle;
}

inline constexpr uintptr_t kViewObjectGetterRva = 0x13f0;  // in slot 6 of every view class
inline constexpr uint32_t kNoObject = 0xffffffffu;

/// <summary>The id of the object that the view manager's current view shows, of any view class; kNoObject without one. The
/// caller guards the reads.</summary>
inline uint32_t viewed_object(const void* manager, uintptr_t base) {
    const auto word = [](uintptr_t at) {
        uint32_t x = 0;
        std::memcpy(&x, reinterpret_cast<const void*>(at), 4);
        return x;
    };
    const uintptr_t view = word(reinterpret_cast<uintptr_t>(manager) + 0x20);
    if (!view || word(word(view) + 6 * 4) != base + kViewObjectGetterRva) return kNoObject;
    return word(view + 0x1c);
}

/// <summary>True if a look accepted at `at_ms` (0 = never) may still be given at `now_ms`.</summary>
inline bool cache_usable(unsigned long long now_ms, unsigned long long at_ms) {
    return at_ms != 0 && now_ms >= at_ms && now_ms - at_ms <= kFreshMs;
}

}  // namespace LazyWorks::SF2Patch::hooks::pilot_look
