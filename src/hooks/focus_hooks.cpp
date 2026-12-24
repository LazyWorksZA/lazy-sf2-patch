// What the game does when its window loses focus ([OtherOptions] BackgroundMode). Pause is stock. Keep running (in
// Borderless): the focus loss leaves the game's APP active, so the flight keeps stepping and presenting; only input is
// released. While the kept-running window is minimised, our own frame limiter in the message pump stands in for the
// vsync wait. A network session is one more reason to keep running, whatever BackgroundMode says (sound still follows
// BackgroundMode). See lazy-sf2-recon: network-recon §8.1.
#include <windows.h>

#include <dxgi.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>

#include "config.h"
#include "hooks/focus_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/session_probe.h"
#include "hooks/modal_pump_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
constexpr DWORD kFocusHandlerRva = 0x16b0;  // __cdecl void(int on), called by the WndProc on (de)activation
constexpr DWORD kAppPumpRva = 0x5b20;       // APP vtable slot 0: the message pump, once per frame
constexpr DWORD kPacerRva = 0x7780;         // frame pacer (thiscall, no stack args), called every frame by every loop
constexpr DWORD kAppGlobalRva = 0x49cbc;    // APP service pointer
constexpr DWORD kSysGlobalRva = 0x49cc0;    // service registry pointer
constexpr DWORD kInpTagRva = 0x30284;       // L"INP", the tag the exe itself passes
constexpr size_t kAppActive = 0x1c, kAppBusy = 0x20;
constexpr int kSysGet = 0x08 / 4, kSysRelease = 0x0c / 4, kInpSetActive = 0x04 / 4;
constexpr UINT_PTR kReasonTimer = 0x4C5A4247;  // our timer on the game window while kept running
constexpr UINT kReasonPollMs = 250;

using FocusHandler_t = void(__cdecl*)(int on);
// __thiscall game calls through the repo's __fastcall pattern (ecx = this, edx unused).
using AppPump_t = int(__fastcall*)(void* self, void* edx);
using Pacer_t = void(__fastcall*)(void* self, void* edx);
using SysGet_t = int(__fastcall*)(void* self, void* edx, const wchar_t* tag, void** out);
using SysRelease_t = void(__fastcall*)(void* self, void* edx, const wchar_t* tag, void** p);
using InpSetActive_t = void(__fastcall*)(void* self, void* edx, int on);

HMODULE g_exe = nullptr;
FocusHandler_t o_FocusHandler = nullptr;
AppPump_t o_AppPump = nullptr;
Pacer_t o_Pacer = nullptr;
std::atomic<unsigned long long> g_last_pump{0};  // GetTickCount64 of the game's last main pump
unsigned long long g_last_ours = 0;              // game thread only
std::atomic<void*> g_app{nullptr};               // the APP object, seen by h_AppPump
ModalDefer g_deferred;                           // window thread only (the game thread)
constexpr size_t kAppQuitFlag = 0xa7c;
// Window (= game) thread only; atomic so the pump's check is a plain relaxed load.
std::atomic<bool> g_kept_running{false};
bool g_pump_hooked = false;  // set once in DllMain; without it a minimised window falls back to the stock pause

/// <summary>
/// Further reasons to keep running besides the player's BackgroundMode: a network session, unless LAZYSF2_BG_SIM=0
/// (window thread; must stay cheap). Outside a session no config is read and nothing is logged.
/// </summary>
bool focus_keep_running_reason() {
    if (!session_live()) return false;
    if (session_reason(true, config::background_sim())) return true;
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) LOG("focus: background simulation off (LAZYSF2_BG_SIM=0): no session reason");
    return false;
}

bool player_option() { return config::background_mode() != config::BackgroundMode::Pause; }

BgDecision decide() { return bg_decision(player_option(), focus_keep_running_reason(), config::display_mode()); }

void* read_ptr(DWORD rva) { return *static_cast<void**>(at_rva(g_exe, rva)); }

// APP is active and not inside SetActive: only then would the stock handler pause.
bool app_active_idle() {
    auto* app = static_cast<const BYTE*>(read_ptr(kAppGlobalRva));
    if (!app) return false;
    return *reinterpret_cast<const int*>(app + kAppActive) != 0 && *reinterpret_cast<const int*>(app + kAppBusy) == 0;
}

// What the stock handler does for input: INP slot 1 (DirectInput acquire / unacquire).
void inp_set_active(int on) {
    void* sys = read_ptr(kSysGlobalRva);
    if (!sys) return;
    const auto* tag = static_cast<const wchar_t*>(at_rva(g_exe, kInpTagRva));
    void* inp = nullptr;
    if (!reinterpret_cast<SysGet_t>(vtable_slot(sys, kSysGet))(sys, nullptr, tag, &inp) || !inp) return;
    reinterpret_cast<InpSetActive_t>(vtable_slot(inp, kInpSetActive))(inp, nullptr, on);
    reinterpret_cast<SysRelease_t>(vtable_slot(sys, kSysRelease))(sys, nullptr, tag, &inp);
}

// The stock pause is about to run. Buffers made with GLOBALFOCUS would keep looping through it (the stock focus path
// never tells SND), so stop the game's channels first; the game starts its looped sounds again when it resumes.
// APP busy (inside SetActive): the stock handler does nothing then either, so there is no pause to silence.
void before_stock_pause() {
    if (sound_global_focus_active() && app_active_idle()) sound_stop_all_channels("stock pause");
}

void stop_reason_timer() {
    if (HWND hwnd = game_window()) KillTimer(hwnd, kReasonTimer);
}

// Window thread, dispatched by the game's pump like a WndProc message. When no reason to keep running is left (a
// network session ended), or the window is minimised and cannot be paced, hand the focus loss to the stock handler,
// which pauses. Called directly rather than posted, so a click back in between can't pause a foreground game.
void CALLBACK reason_timer(HWND hwnd, UINT, UINT_PTR, DWORD) {
    if (!g_kept_running.load()) return;
    const bool unpaced = !g_pump_hooked && (IsIconic(hwnd) || dxgi_last_present_result() == DXGI_STATUS_OCCLUDED);
    if (decide() == BgDecision::KeepRunning && !unpaced) return;
    if (GetForegroundWindow() == hwnd) return;  // the player is back; the activation clears the state
    KillTimer(hwnd, kReasonTimer);
    g_kept_running = false;
    LOG("focus: %s while unfocused: stock pause re-applied", unpaced ? "minimised without frame pacing" : "no reason left");
    before_stock_pause();
    o_FocusHandler(0);
}

void log_decision_once(BgDecision d) {
    static std::atomic<bool> fullscreen{false};
    if (d == BgDecision::Fullscreen && !fullscreen.exchange(true)) {
        LOG("focus: keep running is Borderless only: stock pause in Fullscreen");
    }
}

void __cdecl h_FocusHandler(int on) {
    if (on == 0) {
        HWND hwnd = game_window();
        // WM_DESTROY also arrives here with 0; DestroyWindow has hidden the window by then.
        const bool closing = !hwnd || !IsWindowVisible(hwnd);
        const BgDecision d = decide();
        if (d == BgDecision::KeepRunning && closing) {
            if (g_kept_running.exchange(false)) stop_reason_timer();
            if (!hwnd) {
                static std::atomic<bool> logged{false};
                if (!logged.exchange(true)) LOG("focus: no game window known: stock pause");
            }
        } else if (d == BgDecision::KeepRunning) {
            // WM_KILLFOCUS and WM_ACTIVATEAPP(0) both arrive: act on the first only.
            if (g_kept_running.load()) return;
            if (app_active_idle()) {
                g_kept_running = true;
                inp_set_active(0);
                cursor_clip_update("focus lost, game kept running");
                SetTimer(hwnd, kReasonTimer, kReasonPollMs, &reason_timer);
                LOG("focus lost: game kept running (input released)");
                return;
            }
        } else {
            log_decision_once(d);
            if (g_kept_running.exchange(false)) {
                stop_reason_timer();
                LOG("focus: keep running ended (no reason left): stock pause");
            }
        }
        before_stock_pause();
    } else if (g_kept_running.exchange(false)) {
        stop_reason_timer();
        inp_set_active(1);  // the stock handler does nothing now (APP never went inactive), so re-acquire ourselves
        cursor_clip_update("focus back");
        LOG("focus back: input re-acquired (game never paused)");
    }
    // For on == 1 this returns at once (APP is still active); a click activation passes 2, which re-runs SetActive and
    // the notifications with 2, exactly as stock does after WM_ACTIVATEAPP(1).
    o_FocusHandler(on);
}

// --- Frame limiter while minimised. A minimised window's Present returns at once (no vsync wait), so the loop would
// spin. The pump runs once per frame on the game thread; sleeping before it paces the whole frame.

int64_t now_us() {
    static const int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<int64_t>(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<int64_t>(c.QuadPart) * 1000000 / freq;
}

int64_t g_period_us = kPaceDefaultPeriodUs;  // game thread only
int64_t g_last_us = 0;
int64_t g_deadline_us = 0;
bool g_pacing = false;

void pace_frame() {
    const int64_t now = now_us();
    HWND hwnd = game_window();
    const bool iconic = hwnd && IsIconic(hwnd);
    const long present = dxgi_last_present_result();
    if (hwnd && needs_pacing(g_kept_running.load(std::memory_order_relaxed), iconic, present == DXGI_STATUS_OCCLUDED)) {
        const int64_t period = pace_paced_period(g_period_us);
        if (!g_pacing) {
            g_pacing = true;
            g_deadline_us = 0;
            RECT rc = {};
            GetClientRect(hwnd, &rc);
            LOG("focus: %s while kept running: frames paced at %.1f Hz (client %ldx%ld, last Present 0x%08lx)",
                iconic ? "minimised" : "occluded", 1e6 / static_cast<double>(period), rc.right - rc.left,
                rc.bottom - rc.top, static_cast<unsigned long>(present));
        }
        const PaceStep s = pace_step(now, g_deadline_us, period);
        g_deadline_us = s.deadline_us;
        if (s.wait_us > 0) Sleep(static_cast<DWORD>((s.wait_us + 999) / 1000));
        g_last_us = 0;  // paced frames are not measured
        return;
    }
    if (g_pacing) {
        g_pacing = false;
        LOG("focus: no longer minimised or occluded: frame pacing off (last Present 0x%08lx)",
            static_cast<unsigned long>(present));
    }
    if (g_last_us) g_period_us = pace_update_period(g_period_us, now - g_last_us);
    g_last_us = now;
}

int __fastcall h_AppPump(void* self, void* edx) {
    g_last_pump.store(GetTickCount64(), std::memory_order_relaxed);
    g_app.store(self, std::memory_order_relaxed);
    if (g_deferred.activate >= 0 || g_deferred.close) {
        // Held until the window is known, so nothing is lost.
        if (HWND hwnd = game_window()) {
            const ModalDefer held = take_deferred(g_deferred);
            const ReplayPlan plan = replay_plan(held);
            // The game's own activation retry loop posts WM_ACTIVATE the same way.
            if (plan.activate) PostMessageW(hwnd, WM_ACTIVATE, plan.active ? WA_ACTIVE : WA_INACTIVE, 0);
            if (plan.close) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            LOG("modal pump: replayed held-back messages (activate %d, close %d)", held.activate, held.close ? 1 : 0);
        }
    }
    // Mode Pause with no other reason: one call and a relaxed load per frame, then stock.
    static const bool enabled = player_option();  // first pump call: game thread, outside the loader lock
    if (enabled || g_kept_running.load(std::memory_order_relaxed)) pace_frame();
    return o_AppPump(self, edx);
}

// The game's modal loops (menu boxes, long create steps) never run the main pump, so Windows would mark the window as
// not responding and the click on the box would be lost. They all call the frame pacer, so process messages from there.
// See lazy-sf2-recon: recon-notes §38.8 and campaign-hang-recon.
void __fastcall h_Pacer(void* self, void* edx) {
    HWND hwnd = game_window();
    if (hwnd && config::borderless() && GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
        const unsigned long long now = GetTickCount64();
        const unsigned long long last = g_last_pump.load(std::memory_order_relaxed);
        void* app = g_app.load(std::memory_order_relaxed);
        if (app && should_pump(now, last, g_last_ours)) {
            g_last_ours = now;
            static std::atomic<int> idle_logged{0};
            if (idle_logged.fetch_add(1) < 5) LOG("modal pump: game pump idle %llu ms, pumping", now - last);
            static std::atomic<bool> logged{false};
            if (!logged.exchange(true)) LOG("modal pump: processing window messages during a game modal loop");
            // The game's own pump: it also feeds its input list. It returns false after taking a WM_QUIT.
            const bool more = (o_AppPump(app, nullptr) & 0xFF) != 0;
            if (!more && *reinterpret_cast<const int*>(static_cast<const BYTE*>(app) + kAppQuitFlag) == 0) {
                PostQuitMessage(0);
            }
        }
    }
    o_Pacer(self, edx);
}

}  // namespace

bool modal_pump_defer(unsigned int msg, unsigned long long wp) {
    if (!config::borderless()) return false;
    const bool modal = main_pump_stale(GetTickCount64(), g_last_pump.load(std::memory_order_relaxed));
    return defer_message(msg, wp, modal, g_deferred);
}

bool install_focus_hooks() {
    g_exe = GetModuleHandleW(nullptr);
    if (!is_expected_build(g_exe, kExeTimestamp, kExeImageSize, "StrikeFighters2.exe")) return false;
    // Created here, enabled with MH_ALL_HOOKS by DllMain.
    MH_STATUS s = MH_CreateHook(at_rva(g_exe, kFocusHandlerRva), reinterpret_cast<void*>(&h_FocusHandler),
                                reinterpret_cast<void**>(&o_FocusHandler));
    LOG("focus: handler hook %s", s == MH_OK ? "created" : MH_StatusToString(s));
    if (s != MH_OK) return false;
    s = MH_CreateHook(at_rva(g_exe, kAppPumpRva), reinterpret_cast<void*>(&h_AppPump),
                      reinterpret_cast<void**>(&o_AppPump));
    g_pump_hooked = s == MH_OK;
    LOG("focus: pump hook %s", g_pump_hooked ? "created" : MH_StatusToString(s));
    if (!g_pump_hooked) return false;
    static const BYTE kPacerPrologue[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x18, 0x56, 0x8b,
                                          0xf1, 0x83, 0x7e, 0x28, 0x00, 0xc7, 0x46, 0x18};
    void* pacer = at_rva(g_exe, kPacerRva);
    if (memcmp(pacer, kPacerPrologue, sizeof kPacerPrologue) != 0) {
        LOG("modal pump: frame pacer prologue differs: hook skipped");
        return true;
    }
    s = MH_CreateHook(pacer, reinterpret_cast<void*>(&h_Pacer), reinterpret_cast<void**>(&o_Pacer));
    LOG("modal pump: pacer hook %s", s == MH_OK ? "created" : MH_StatusToString(s));
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
