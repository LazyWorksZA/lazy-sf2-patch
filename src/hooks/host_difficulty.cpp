// A joined pilot flies a lobby flight with the host's ten difficulty values: they go into the game's in-memory Options.ini for
// the flight and the pilot's own go back afterwards. Nothing here saves the file. See lazy-sf2-recon: recon-notes §47.
#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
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
std::atomic<DWORD> g_apply_tid{0};
std::atomic<DWORD> g_menu_tid{0};  // the menu thread, as seen by the screen open detour and the host refresh (a host has no g_apply_tid)
std::atomic<bool> g_active{false};  // mirrors g_swap.active(), readable from any thread
std::atomic<const char*> g_deferred{nullptr};  // a restore asked for off the menu thread, done at the next one

using Unload_t = void(__fastcall*)(void* self, void* edx);
Unload_t o_unload = nullptr;
using Save_t = int(__fastcall*)(void* opt, void* edx, void** p);
Save_t o_save = nullptr;
HMODULE g_base = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;

bool hook_present(const BYTE* target) {
    __try {
        return *target == 0xE9;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The numbers of an ini object the game handed out.</summary>
class GameValues final : public hd::Values {
public:
    explicit GameValues(void* ini) : ini_(ini) {}
    int get(const wchar_t* key, int def) override { return opt::ini_get_int(ini_, hd::kSection, key, def); }
    void set(const wchar_t* key, int value) override { opt::ini_set_int(ini_, hd::kSection, key, value); }  // Swap reads it back

private:
    void* ini_;
};

bool g_host_flag = true;  // the host's toggle as last read (menu thread)
uint8_t g_host_block[11] = {};  // Simulation, then the ten keys, as the host's tree held them at the last read

/// <summary>Reads the toggle, Simulation and the ten keys from an Options.ini object and hands them to the lobby host.</summary>
void refresh_host_from(void* ini) {
    wchar_t text[16] = {};
    opt::ini_get(ini, hd::kHostFlagSection, hd::kHostFlagKey, text, _countof(text));
    bool valid = false;
    g_host_flag = hd::parse_host_flag(text, &valid);
    static bool logged = false;
    if (!valid && !logged) {
        logged = true;
        LOG("lobby: %ls is %ls; pilots use the host's difficulty (On)", hd::kHostFlagKey, text[0] ? text : L"missing");
    }
    GameValues values(ini);
    const hd::Block b = hd::read_host(values);
    g_host_block[0] = b.simulation;
    std::memcpy(g_host_block + 1, b.v, sizeof(b.v));
    host_lobby_difficulty(g_host_flag, g_host_block);
}

/// <summary>OPT slot 4, Release and write the file: whoever saves, the pilot's own values go in first (menu thread only).</summary>
int __fastcall h_save(void* opt, void* edx, void** p) {
    DetourGuard guard;
    if (guard.closing()) return o_save(opt, edx, p);
    const hd::SaveAction act = hd::save_action(g_active.load(), host_lobby_on(), GetCurrentThreadId() == g_menu_tid.load());
    if (act.refresh_host && p && *p) refresh_host_from(*p);  // the values being saved reach the pilots (a host changed them in Options)
    if (act.restore_own) {
        if (GetCurrentThreadId() == g_apply_tid.load()) {
            GameValues values(p ? *p : nullptr);
            if (p && *p && g_swap.restore(values)) {
                g_active.store(false);
                g_deferred.store(nullptr);
                LOG("difficulty: own values back (save)");
            } else {
                LOG("difficulty: own values could not be written into the save; the host's values stay in");
            }
        } else {
            // The caller holds the acquired tree; the menu thread clears g_swap/g_active at its next restore point.
            GameValues values(p ? *p : nullptr);
            const bool wrote = p && *p && g_swap.write_own(values);
            static std::atomic<bool> logged{false};
            if (!logged.exchange(true))
                LOG("difficulty: Options.ini saved off the menu thread while the host's values are in; own values %s",
                    wrote ? "written into the save" : "could not be written, the host's stay in the save");
        }
    }
    return o_save(opt, edx, p);
}

int g_save_state = 0;  // 0 = not tried, 1 = hooked, -1 = not possible

/// <summary>Hooks the saving release once; false when it cannot be done (then no swap is made).</summary>
bool save_hook_ready() {
    int& state = g_save_state;
    if (state) return state > 0;
    HMODULE exe = GetModuleHandleW(nullptr);
    void* opt_obj = at_rva(exe, opt::kOptObjectRva);
    state = -1;
    if (!is_expected_build(exe, opt::kExeTimestamp, opt::kExeImageSize, "StrikeFighters2.exe") ||
        *static_cast<void**>(opt_obj) != at_rva(exe, opt::kOptVtableRva) ||
        vtable_slot(opt_obj, 0x10 / 4) != at_rva(exe, opt::kOptSaveRva)) {
        LOG("difficulty: Options.ini save function not as expected; host difficulty is off");
        return false;
    }
    if (mp_hook_create(L"StrikeFighters2.exe", exe, at_rva(exe, opt::kOptSaveRva), reinterpret_cast<void*>(&h_save),
                       reinterpret_cast<void**>(&o_save), "Options.ini save (own difficulty goes in first)"))
        state = 1;
    return state > 0;
}

/// <summary>" Key=value" for each of the ten values as read back, or only for those that did not take.</summary>
std::string key_list(const hd::Swapped& r, bool failed_only) {
    std::string out;
    char item[48];
    for (int i = 0; i < 10; ++i) {
        if (failed_only && !(r.failed & (1u << i))) continue;
        std::snprintf(item, sizeof(item), " %ls=%d", hd::kKeys[i], r.in_tree[i]);
        out += item;
    }
    return out;
}

void __fastcall h_unload(void* self, void* edx) {
    DetourGuard guard;
    o_unload(self, edx);
    if (guard.closing()) return;
    host_difficulty_restore("flight unload");
}

}  // namespace

void host_difficulty_screen_opening(const wchar_t* name) {
    g_menu_tid.store(GetCurrentThreadId());  // MenuSystem's screen open runs on the menu thread
    if (hd::options_open_restores(name, g_active.load())) host_difficulty_restore("options");
}

void host_difficulty_host_refresh() {
    g_menu_tid.store(GetCurrentThreadId());  // called from the lobby's menu code
    if (!host_lobby_on()) return;  // single-player and joined pilots: nothing to hand over, and no log
    save_hook_ready();             // a host's Options save hands its difficulty values to the pilots (h_save)
    opt::Tree t;
    if (!t.ok()) return;
    refresh_host_from(t.ini());
}

bool host_difficulty_host_flag() { return g_host_flag; }

bool host_difficulty_pilots_flag() { return g_have && g_flag; }

void host_difficulty_host_set_flag(bool on) {
    g_host_flag = on;
    host_lobby_difficulty(g_host_flag, g_host_block);
}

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
    if (!save_hook_ready()) return;
    opt::Tree t;
    if (!t.ok()) {
        LOG("difficulty: Options.ini not available; the pilot's own values stay");
        return;
    }
    GameValues values(t.ini());
    if (!g_swap.active()) {
        g_swap.keep_own(values);
        g_apply_tid.store(GetCurrentThreadId());
        g_active.store(true);
        g_deferred.store(nullptr);
    }
    const hd::Swapped r = g_swap.write_host(values, g_host);
    g_active.store(g_swap.active());
    if (r.ok()) {
        LOG("difficulty: host's values for this flight (Simulation=%d; in the tree:%s)", g_host.simulation, key_list(r, false).c_str());
        return;
    }
    LOG("difficulty: host's values not all written (still:%s); %s", key_list(r, true).c_str(),
        r.own_back ? "the pilot's own values are back for this flight" : "the pilot's own could not go back either, tried again at the next restore point");
}

void host_difficulty_restore(const char* where) {
    if (!g_active.load()) return;
    const bool at_exit = std::strcmp(where, "exit") == 0;
    if (!at_exit && GetCurrentThreadId() != g_apply_tid.load()) {  // the OPT calls belong to the menu thread
        g_deferred.store(where);
        return;
    }
    if (const char* first = g_deferred.exchange(nullptr)) where = first;
    opt::Tree t;
    if (!t.ok()) {
        LOG("difficulty: own values not restored (%s): Options.ini not available", where);
        return;
    }
    GameValues values(t.ini());
    if (!g_swap.restore(values)) {
        LOG("difficulty: own values not fully restored (%s); tried again at the next restore point", where);
        return;
    }
    g_active.store(false);
    LOG("difficulty: own values back (%s)", where);
}

void host_difficulty_forget_hooks() {
    g_save_state = 0;  // the save hook on the exe and the unload hook are removed with the DLL's hooks: the next visit makes them again
    g_base = nullptr;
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
            mp_hook_remove(L"FlightEngine.dll", m, t);  // an entry left by an earlier image at this base
            if (mp_hook_create(L"FlightEngine.dll", m, t, reinterpret_cast<void*>(&h_unload),
                               reinterpret_cast<void**>(&o_unload), "FlightEngine flight unload"))
                g_base = m;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
