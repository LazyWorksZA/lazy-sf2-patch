// The lobby host's Esc asks twice while other pilots fly: it ends the mission for everyone. Detours the EXIT_FLIGHT
// command callback in FlightEngine.dll (not FLT slot +8, which QUIT_GAME shares). See lazy-sf2-recon: recon-notes §43.
#include <windows.h>

#include <MinHook.h>

#include "hooks/esc_gate.h"
#include "hooks/flight_msg.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "log.h"
#include "net/host_core.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kFeStamp = 0x51d22073, kFeSize = 0x34000;
constexpr size_t kRvaExitFlight = 0x2c60;

using ExitFlight_t = void(__stdcall*)(int command, int flags, void* ctx);
ExitFlight_t o_exit = nullptr;
HMODULE g_base = nullptr;

/// <summary>The target still carries MinHook's JMP rel32 (readable: false when the image is gone).</summary>
bool hook_present(const BYTE* target) {
    __try {
        return *target == 0xE9;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool still_flight_engine(HMODULE base) {
    HMODULE h = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(base), &h) &&
           h == base;
}
SRWLOCK g_lock = SRWLOCK_INIT;
EscGate g_gate;  // the game thread only

void __stdcall h_exit(int command, int flags, void* ctx) {
    net::HostCore::LobbyView v;
    const bool armed = host_lobby_on() && host_has_clients() && host_lobby_view(&v);
    const double now = static_cast<double>(GetTickCount64()) / 1000.0;
    if (g_gate.press(now, armed)) {
        o_exit(command, flags, ctx);
        return;
    }
    LOG("host exit: Esc held (%d pilot(s) flying)", armed ? v.clients : 0);
    flight_message(L"Pilots still flying: press Esc again to end the mission for everyone.");
}

}  // namespace

void host_exit_on_modules_loaded() {
    HMODULE m = GetModuleHandleW(L"FlightEngine.dll");
    if (!m) return;
    auto* target = static_cast<const BYTE*>(at_rva(m, kRvaExitFlight));
    if (m == g_base && hook_present(target)) return;  // hooked (MinHook writes a JMP rel32)
    AcquireSRWLockExclusive(&g_lock);
    static HMODULE bad = nullptr;
    if (!(m == g_base && hook_present(target)) && m != bad) {
        if (g_base && g_base != m && still_flight_engine(g_base)) (void)MH_RemoveHook(at_rva(g_base, kRvaExitFlight));  // the old image's entry
        if (!is_expected_build(m, kFeStamp, kFeSize, "FlightEngine.dll")) {
            bad = m;
            g_base = nullptr;
            LOG("host exit: FlightEngine.dll not hooked (build); the host's Esc ends the flight at once");
        } else {
            if (g_base) LOG("host exit: FlightEngine.dll was reloaded%s; hooking the Esc callback again", m == g_base ? " at the same base" : "");
            g_base = nullptr;
            void* t = at_rva(m, kRvaExitFlight);
            (void)MH_RemoveHook(t);  // an entry left by an earlier image at this base
            if (create_and_enable(t, reinterpret_cast<void*>(&h_exit), reinterpret_cast<void**>(&o_exit),
                                  "FlightEngine EXIT_FLIGHT callback"))
                g_base = m;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
