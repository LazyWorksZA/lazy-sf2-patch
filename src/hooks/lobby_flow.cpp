// The lobby's way through the stock screens (L5, L6): while the Hangar carries the lobby's way back (it was opened in a
// session, even if the session has ended since), its Fly goes back to the lobby (Done for the host, Ready for a client)
// instead of starting the flight. Hooks HangarScreen.dll's event handler each
// time the screen's DLL is loaded (the menu system frees it when the screen closes). See lazy-sf2-recon: §28.5.
#include <windows.h>

#include <cstring>

#include "hooks/gen_filter.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/lobby_splice.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kHangarStamp = 0x51d220f0, kHangarSize = 0x23000;
constexpr DWORD kHangarEventRva = 0x1060;  // HangarScreenClass handler slot 3: HandleEvent(event*)
constexpr BYTE kPrologue[] = {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x56, 0x50, 0x8b, 0xf1};

using Event_t = void(__fastcall*)(void* self, void* edx, const int* ev);
Event_t o_event = nullptr;
HMODULE g_base = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;

void __fastcall h_event(void* self, void* edx, const int* ev) {
    if (lobby_hangar_return_item() > 0) {
        if (lobby_hangar_event(self, ev)) return;
        // Any other way the handler flies (a key) is caught at the menu system's command (lobby_screen.cpp).
        lobby_hangar_enter(self);
        o_event(self, edx, ev);
        lobby_hangar_leave();
        return;
    }
    o_event(self, edx, ev);
}

// MenuSystem's screen open (MNU +0xd9e0, thiscall (name, remember)): every way to another screen ends here. See
// lazy-sf2-recon: recon-notes §28.1.
constexpr DWORD kMnuStamp = 0x51d21fc1, kMnuSize = 0x41000;
constexpr DWORD kMnuOpenRva = 0xd9e0;
constexpr BYTE kOpenPrologue[] = {0x55, 0x8b, 0xec, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68};
using Open_t = int(__fastcall*)(void* mnu, void* edx, const wchar_t* name, int remember);
Open_t o_open = nullptr;

// The session Debrief's Accept: its screen code sends it to the screen the flight came from (Single Mission) or the
// main menu, never through a command we see; the open itself is turned to the host's or the pilot's lobby screen.
// Whether the Debrief is the open screen is our own record (its ini was read, no other screen's since): MNU's own
// current name still holds the screen before the flight then.
int __fastcall h_open(void* mnu, void* edx, const wchar_t* name, int remember) {
    static const bool log_names = [] {  // dev only: LAZYSF2_LOBBY_SPLICE=0, the cat spike
        wchar_t v[8];
        return GetEnvironmentVariableW(L"LAZYSF2_LOBBY_SPLICE", v, 8) > 0 && v[0] == L'0';
    }();
    if (log_names) LOG("menu: screen open: %ls (remember %d)", name ? name : L"(null)", remember);
    loadout_moment("a screen opens", false);  // edits that arrived while the pilot was in the stock screens are applied between them
    // The host's flight came from Single Mission; a pilot's from its join screen (perhaps by the Hangar): any stock
    // screen the Debrief returns to becomes the lobby.
    if (name && lobby_debrief_return_item() > 0 &&
        (_wcsicmp(name, L"SingleMissionScreen") == 0 || _wcsicmp(name, L"MainScreen") == 0 ||
         _wcsicmp(name, L"HangarScreen") == 0)) {
        const wchar_t* lobby = net_session_role() == NetRole::Host ? kLobbyHostScreen : kLobbyJoinScreen;
        LOG("lobby: Debrief Accept: %ls opens instead of %ls", lobby, name);
        lobby_debrief_closed();
        briefing_seat_screen(lobby);  // the lobby is no briefing screen: the mission's own player flight is back
        return o_open(mnu, edx, lobby, remember);
    }
    briefing_seat_screen(name);  // a briefing screen shows the pilot's seat; any other the mission's own player flight
    return o_open(mnu, edx, name, remember);
}

bool still_module(HMODULE base, const wchar_t* file);

HMODULE g_mnu_base = nullptr;

// MenuSystem's ini loader (MNU +0x170f0, thiscall (name, a, b, headroom)) sizes the read buffer as the file plus a fixed
// headroom of 0xf000 characters; the lobby screens spliced into MenuSystem.ini outgrew it. The headroom is raised for
// MenuSystem.ini only. See lazy-sf2-recon: recon-notes §28.1.
constexpr DWORD kMnuIniLoadRva = 0x170f0;
constexpr int kStockHeadroom = 0xf000;
constexpr BYTE kIniLoadPrologue[] = {0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68};  // then the handler address (relocated)
constexpr BYTE kIniLoadSeh[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00};       // at +10
using IniLoad_t = void*(__fastcall*)(void* self, void* edx, const wchar_t* name, int a, int b, int headroom);
IniLoad_t o_ini_load = nullptr;
HMODULE g_ini_base = nullptr;

void* __fastcall h_ini_load(void* self, void* edx, const wchar_t* name, int a, int b, int headroom) {
    if (headroom == kStockHeadroom && name) {
        const size_t n = wcslen(name), k = wcslen(L"MenuSystem.ini");
        if (n >= k && _wcsicmp(name + n - k, L"MenuSystem.ini") == 0 && (n == k || name[n - k - 1] == L'\\' || name[n - k - 1] == L'/')) {
            static bool logged = false;
            if (!logged) LOG("menu: MenuSystem.ini read buffer given %d characters of headroom (stock %d)", kLobbyIniHeadroom, kStockHeadroom);
            logged = true;
            headroom = kLobbyIniHeadroom;
        }
    }
    return o_ini_load(self, edx, name, a, b, headroom);
}

/// <summary>Detours the ini loader of each MenuSystem.dll image, as hook_screen_open does for the screen open.</summary>
void hook_ini_headroom() {
    HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
    if (!m) return;
    const auto* target = static_cast<const BYTE*>(at_rva(m, kMnuIniLoadRva));
    if (m == g_ini_base && *target == 0xE9) return;
    static HMODULE bad = nullptr;
    if (m == bad) return;
    if (g_ini_base && g_ini_base != m && still_module(g_ini_base, L"\\MenuSystem.dll"))
        (void)MH_RemoveHook(at_rva(g_ini_base, kMnuIniLoadRva));
    g_ini_base = nullptr;
    if (!is_expected_build(m, kMnuStamp, kMnuSize, "MenuSystem.dll") ||
        std::memcmp(target, kIniLoadPrologue, sizeof(kIniLoadPrologue)) != 0 ||
        std::memcmp(target + 10, kIniLoadSeh, sizeof(kIniLoadSeh)) != 0) {
        bad = m;
        LOG("lobby: MenuSystem ini loader not hooked (build or prologue); the lobby may not fit in MenuSystem.ini");
        return;
    }
    (void)MH_RemoveHook(at_rva(m, kMnuIniLoadRva));
    if (create_and_enable(at_rva(m, kMnuIniLoadRva), reinterpret_cast<void*>(&h_ini_load), reinterpret_cast<void**>(&o_ini_load),
                          "MenuSystem ini loader"))
        g_ini_base = m;
}

// The game frees MenuSystem.dll for the flight and loads it again for the menus after it (live: no screen open was
// seen after a flight), so the detour is made again for each image, as for HangarScreen.dll.
void hook_screen_open() {
    HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
    if (!m) return;
    const auto* target = static_cast<const BYTE*>(at_rva(m, kMnuOpenRva));
    if (m == g_mnu_base && *target == 0xE9) return;  // hooked (MinHook writes a JMP rel32)
    static HMODULE bad = nullptr;
    if (m == bad) return;
    if (g_mnu_base && g_mnu_base != m && still_module(g_mnu_base, L"\\MenuSystem.dll"))
        (void)MH_RemoveHook(at_rva(g_mnu_base, kMnuOpenRva));
    const bool again = g_mnu_base != nullptr;
    g_mnu_base = nullptr;
    if (!is_expected_build(m, kMnuStamp, kMnuSize, "MenuSystem.dll") ||
        std::memcmp(target, kOpenPrologue, sizeof(kOpenPrologue)) != 0) {
        bad = m;
        LOG("lobby: MenuSystem screen open not hooked (build or prologue); the debrief's Accept stays stock");
        return;
    }
    (void)MH_RemoveHook(at_rva(m, kMnuOpenRva));  // an entry left by an earlier image at this base
    if (again) LOG("lobby: MenuSystem.dll was loaded again (at %p); its screen open is hooked again", static_cast<void*>(m));
    if (create_and_enable(at_rva(m, kMnuOpenRva), reinterpret_cast<void*>(&h_open), reinterpret_cast<void**>(&o_open),
                          "MenuSystem screen open"))
        g_mnu_base = m;
}

bool still_module(HMODULE base, const wchar_t* file) {
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(base), &h) ||
        h != base)
        return false;
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(base, path, MAX_PATH);
    const DWORD kLen = static_cast<DWORD>(wcslen(file));
    return n >= kLen && n < MAX_PATH &&
           CompareStringOrdinal(path + n - kLen, static_cast<int>(kLen), file, static_cast<int>(kLen), TRUE) == CSTR_EQUAL;
}

}  // namespace

void lobby_flow_on_modules_loaded() {
    if (!lobby_menu_code_path().empty()) {  // only where the lobby can exist at all
        hook_ini_headroom();
        hook_screen_open();
        gen_filter_on_modules_loaded();
    }
    HMODULE m = GetModuleHandleW(L"HangarScreen.dll");
    if (!m) return;
    auto* target = static_cast<const BYTE*>(at_rva(m, kHangarEventRva));
    if (m == g_base && *target == 0xE9) return;  // hooked (MinHook writes a JMP rel32)
    AcquireSRWLockExclusive(&g_lock);
    if (!(m == g_base && *target == 0xE9)) {
        static HMODULE bad = nullptr;
        if (m != bad) {
            if (g_base && g_base != m && still_module(g_base, L"\\HangarScreen.dll")) (void)MH_RemoveHook(at_rva(g_base, kHangarEventRva));
            g_base = nullptr;
            if (!is_expected_build(m, kHangarStamp, kHangarSize, "HangarScreen.dll") ||
                std::memcmp(target, kPrologue, sizeof(kPrologue)) != 0) {
                bad = m;
                LOG("lobby: HangarScreen.dll not hooked (build or prologue); in a session its Fly starts the flight");
            } else {
                (void)MH_RemoveHook(at_rva(m, kHangarEventRva));  // an entry left by an earlier image at this base
                if (create_and_enable(at_rva(m, kHangarEventRva), reinterpret_cast<void*>(&h_event),
                                      reinterpret_cast<void**>(&o_event), "HangarScreen event handler"))
                    g_base = m;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
