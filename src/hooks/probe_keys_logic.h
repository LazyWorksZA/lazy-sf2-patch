#pragma once
// The developer hotkeys' table and edge detection (probe_hooks.cpp), free of Windows headers so the tests can use them.
// A chord is Ctrl+Shift+<letter> with the game window in front; an action fires once per press.
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

enum class ProbeKey : int {
    PilotTwist, TwistHold, HudMask, DrawRange, SmartScale,
    Count
};

/// <summary>The letter of an action's chord (upper case).</summary>
inline char probe_key_letter(ProbeKey k) {
    switch (k) {
        case ProbeKey::PilotTwist: return 'W';
        case ProbeKey::TwistHold: return 'H';
        case ProbeKey::HudMask: return 'G';
        case ProbeKey::DrawRange: return 'V';
        case ProbeKey::SmartScale: return 'S';
        default: return 0;
    }
}

struct ProbeKeyState {
    bool was_down[static_cast<int>(ProbeKey::Count)] = {};
};

/// <summary>
/// One poll of the hotkeys. Returns a bit mask (bit = the action's number) of the actions whose chord went down since
/// the last poll. Nothing fires unless Ctrl, Shift and the game window are all in front; a held chord fires once. key_down(letter)
/// says whether that letter is down; it is asked only while the modifiers hold.
/// </summary>
template <class KeyDown>
uint32_t probe_keys_poll(ProbeKeyState& state, bool ctrl, bool shift, bool game_in_front, KeyDown key_down) {
    const bool mods = ctrl && shift && game_in_front;
    uint32_t fired = 0;
    for (int i = 0; i < static_cast<int>(ProbeKey::Count); ++i) {
        const bool down = mods && key_down(probe_key_letter(static_cast<ProbeKey>(i)));
        if (down && !state.was_down[i]) fired |= 1u << i;
        state.was_down[i] = down;
    }
    return fired;
}

inline bool probe_key_fired(uint32_t mask, ProbeKey k) { return (mask >> static_cast<int>(k)) & 1u; }

}  // namespace LazyWorks::SF2Patch::hooks
