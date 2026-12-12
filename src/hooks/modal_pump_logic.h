#pragma once
// Pure rule for pumping window messages from inside the game's modal loops (focus_hooks.cpp).

namespace LazyWorks::SF2Patch::hooks {

constexpr unsigned long long kModalIdleMs = 250;  // the game's own pump has been silent this long
constexpr unsigned long long kPumpEveryMs = 50;   // at most one pump of ours per this interval

/// <summary>True when the game's main pump has run before but not for kModalIdleMs, and we did not pump in the last kPumpEveryMs.</summary>
inline bool should_pump(unsigned long long now_ms, unsigned long long last_pump_ms, unsigned long long last_ours_ms) {
    return last_pump_ms != 0 && now_ms - last_pump_ms >= kModalIdleMs && now_ms - last_ours_ms >= kPumpEveryMs;
}

}  // namespace LazyWorks::SF2Patch::hooks
