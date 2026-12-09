// A joined pilot flies a lobby flight with the host's ten difficulty values: they go into the game's in-memory Options.ini for
// the flight and the pilot's own go back afterwards. Nothing here saves the file. See lazy-sf2-recon: host-difficulty-recon.md.
#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <cwchar>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/host_difficulty.h"
#include "hooks/opt_ini.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace hd = hostdiff;

constexpr DWORD kFeStamp = 0x51d22073, kFeSize = 0x34000;
constexpr size_t kRvaUnload = 0x59b0;  // FLT slot +0x40: the flight unload, called once after a flight that loaded

// Menu thread only, except g_deferred.
bool g_flag = false;  // the newest roster: pilots use the host's difficulty
bool g_have = false;
hd::Block g_host;
hd::Swap g_swap;
wchar_t g_own[10][16];  // the pilot's own values as the tree held them (text)
bool g_missing[10];
DWORD g_apply_tid = 0;
std::atomic<const char*> g_deferred{nullptr};  // a restore asked for off the menu thread, done at the next one

using Unload_t = void(__fastcall*)(void* self, void* edx);
Unload_t o_unload = nullptr;
HMODULE g_base = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;

bool hook_present(const BYTE* target) {
    __try {
        return *target == 0xE9;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall h_unload(void* self, void* edx) {
    o_unload(self, edx);
    host_difficulty_restore("flight unload");
}

}  // namespace

void host_difficulty_note_roster(const net::LobbyRosterMsg& m) {
    g_flag = (m.difficulty_flags & 1) != 0;
    g_have = true;
    g_host.simulation = m.difficulty[0];
    std::memcpy(g_host.v, m.difficulty + 1, sizeof(g_host.v));
}

void host_difficulty_apply_for_flight() {
    if (!g_have || !g_flag) return;
    int bad = 0;
    if (!hd::valid(g_host, &bad)) {
        LOG("difficulty: host's values refused (%ls=%d)", bad < 0 ? L"Simulation" : hd::kKeys[bad],
            bad < 0 ? g_host.simulation : g_host.v[bad]);
        return;
    }
    opt::Tree t;
    if (!t.ok()) {
        LOG("difficulty: Options.ini not available; the pilot's own values stay");
        return;
    }
    if (!g_swap.active()) {
        hd::Block own;
        for (int i = 0; i < 10; ++i) {
            t.get(hd::kSection, hd::kKeys[i], g_own[i], _countof(g_own[i]));
            g_missing[i] = g_own[i][0] == L'\0';
            wchar_t* end = nullptr;
            const long v = g_missing[i] ? 0 : std::wcstol(g_own[i], &end, 10);
            own.v[i] = static_cast<uint8_t>(v < 0 ? 0 : v > 2 ? 2 : v);
        }
        g_swap.apply(own, g_host);
        g_apply_tid = GetCurrentThreadId();
        g_deferred.store(nullptr);
    }
    for (int i = 0; i < 10; ++i) {
        const wchar_t text[2] = {static_cast<wchar_t>(L'0' + g_host.v[i]), L'\0'};
        t.set(hd::kSection, hd::kKeys[i], text);
    }
    LOG("difficulty: host's values for this flight (Simulation=%d)", g_host.simulation);
}

void host_difficulty_restore(const char* where) {
    if (!g_swap.active()) return;
    const bool at_exit = std::strcmp(where, "exit") == 0;
    if (!at_exit && GetCurrentThreadId() != g_apply_tid) {  // the OPT calls belong to the menu thread
        g_deferred.store(where);
        return;
    }
    if (const char* first = g_deferred.exchange(nullptr)) where = first;
    hd::Block own;
    if (!g_swap.restore(&own)) return;
    opt::Tree t;
    if (!t.ok()) {
        LOG("difficulty: own values not restored (%s): Options.ini not available", where);
        return;
    }
    for (int i = 0; i < 10; ++i) t.set(hd::kSection, hd::kKeys[i], g_missing[i] ? L"0" : g_own[i]);  // a missing key reads as 0
    LOG("difficulty: own values back (%s)", where);
}

void host_difficulty_on_modules_loaded() {
    HMODULE m = GetModuleHandleW(L"FlightEngine.dll");
    if (!m) return;
    auto* target = static_cast<const BYTE*>(at_rva(m, kRvaUnload));
    if (m == g_base && hook_present(target)) return;
    AcquireSRWLockExclusive(&g_lock);
    static HMODULE bad = nullptr;
    if (!(m == g_base && hook_present(target)) && m != bad) {
        if (!is_expected_build(m, kFeStamp, kFeSize, "FlightEngine.dll")) {
            bad = m;
            g_base = nullptr;
            LOG("difficulty: FlightEngine.dll not hooked (build); the pilot's own values come back at the next menu");
        } else {
            g_base = nullptr;
            void* t = at_rva(m, kRvaUnload);
            (void)MH_RemoveHook(t);  // an entry left by an earlier image at this base
            if (create_and_enable(t, reinterpret_cast<void*>(&h_unload), reinterpret_cast<void**>(&o_unload),
                                  "FlightEngine flight unload"))
                g_base = m;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
