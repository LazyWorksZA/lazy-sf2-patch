#pragma once
// Pure rule for pumping window messages from inside the game's modal loops (focus_hooks.cpp).

namespace LazyWorks::SF2Patch::hooks {

constexpr unsigned long long kModalIdleMs = 250;  // the game's own pump has been silent this long
constexpr unsigned long long kPumpEveryMs = 50;   // at most one pump of ours per this interval

/// <summary>The game's main pump has run before but not for kModalIdleMs: a modal loop is running.</summary>
inline bool main_pump_stale(unsigned long long now_ms, unsigned long long last_pump_ms) {
    return last_pump_ms != 0 && now_ms - last_pump_ms >= kModalIdleMs;
}

/// <summary>Close and focus messages held back while a modal loop runs; replayed when the main pump runs again.</summary>
struct ModalDefer {
    bool close = false;
    int activate = -1;  // -1 none, 0 inactive, 1 active
};

/// <summary>True when the message must be held back (stock defers these: its modal loops do not pump).</summary>
inline bool defer_message(unsigned int msg, unsigned long long wp, bool modal, ModalDefer& d) {
    if (!modal) return false;
    switch (msg) {
        case 0x0010: d.close = true; return true;  // WM_CLOSE
        case 0x0112:                                // WM_SYSCOMMAND
            if ((wp & 0xFFF0) != 0xF060) return false;  // SC_CLOSE
            d.close = true;
            return true;
        case 0x0006: d.activate = (wp & 0xFFFF) != 0 ? 1 : 0; return true;  // WM_ACTIVATE
        case 0x001C: d.activate = wp != 0 ? 1 : 0; return true;             // WM_ACTIVATEAPP
        case 0x0008: d.activate = 0; return true;                           // WM_KILLFOCUS
        default: return false;
    }
}

/// <summary>What to post when the main pump runs again: the activation first, then the close.</summary>
struct ReplayPlan {
    bool activate = false;
    bool active = false;
    bool close = false;
    bool any() const { return activate || close; }
};

inline ReplayPlan replay_plan(const ModalDefer& d) { return {d.activate >= 0, d.activate == 1, d.close}; }

/// <summary>Returns the held-back messages and clears them.</summary>
inline ModalDefer take_deferred(ModalDefer& d) {
    const ModalDefer t = d;
    d = ModalDefer{};
    return t;
}

/// <summary>True when the game's main pump has run before but not for kModalIdleMs, and we did not pump in the last kPumpEveryMs.</summary>
inline bool should_pump(unsigned long long now_ms, unsigned long long last_pump_ms, unsigned long long last_ours_ms) {
    return main_pump_stale(now_ms, last_pump_ms) && now_ms - last_ours_ms >= kPumpEveryMs;
}

}  // namespace LazyWorks::SF2Patch::hooks
