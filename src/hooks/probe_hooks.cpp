// Developer hotkeys (inert unless LAZYSF2_PROBE_DIR names a folder). One thread polls every Ctrl+Shift chord while the
// game is in front: the keys that need no tracker are handled here (W/H pilot twist, G HUD Clip glass mask, V Draw Range
// switch, S Smart Scaling switch); the tracker-based tools are behind probe_tracker_tools.cpp. Nothing is written to
// the game folder.
#include <windows.h>

#include "config.h"
#include "hooks/hooks.h"
#include "hooks/probe_keys_logic.h"
#include "hooks/probe_tracker_tools.h"
#include "hooks/smart_scale_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

bool game_in_front() {
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
}

DWORD WINAPI hotkey_thread(LPVOID) {
    ProbeKeyState state;
    for (;;) {
        Sleep(50);
        const uint32_t fired = probe_keys_poll(
            state, (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0,
            game_in_front(), [](char c) { return (GetAsyncKeyState(c) & 0x8000) != 0; });
        if (!fired) continue;
        if (probe_key_fired(fired, ProbeKey::PilotTwist)) pilot_twist_dev_toggle();
        if (probe_key_fired(fired, ProbeKey::TwistHold)) pilot_twist_dev_cycle_hold();
        if (probe_key_fired(fired, ProbeKey::HudMask)) hud_clip_probe_request();
        if (probe_key_fired(fired, ProbeKey::DrawRange)) {
            using config::DrawRange;
            const DrawRange cur = config::draw_range();
            config::set_draw_range_session(cur == DrawRange::Stock ? DrawRange::Far
                                           : cur == DrawRange::Far ? DrawRange::Max : DrawRange::Stock);
            draw_range_probe_reset_window();
        }
        if (probe_key_fired(fired, ProbeKey::SmartScale))
            config::set_smart_scaling_session(smart::next_mode(config::smart_scaling()));
        probe_tracker_tools_poll(fired);
    }
}

}  // namespace

void probe_shutdown() { probe_tracker_tools_shutdown(); }

void install_probe_hooks() {
    if (!probe_output_dir()) return;  // reads and logs the variable (shared with the netcode code)
    if (HANDLE t = CreateThread(nullptr, 0, hotkey_thread, nullptr, 0, nullptr)) {
        CloseHandle(t);
    } else {
        LOG("probe: could not start the hotkey thread (error %lu)", GetLastError());
    }
}

void probe_on_modules_loaded() { probe_tracker_tools_on_modules_loaded(); }

}  // namespace LazyWorks::SF2Patch::hooks
