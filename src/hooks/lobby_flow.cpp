// The lobby's way through the stock screens: the menu system's screen open and ini loader detours, and the turn of the stock
// Debrief's open into the lobby's own Debrief. See lazy-sf2-recon: §28.5 and kb/lobby-debrief.md.
#include <windows.h>

#include <atomic>
#include <cstring>

#include "hooks/gen_filter.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/lobby_cat.h"
#include "hooks/lobby_splice.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

// MenuSystem's screen open (MNU +0xd9e0, thiscall (name, remember)): every way to another screen ends here. See
// lazy-sf2-recon: recon-notes §28.1.
constexpr DWORD kMnuStamp = 0x51d21fc1, kMnuSize = 0x41000;
constexpr DWORD kMnuOpenRva = 0xd9e0;
constexpr BYTE kOpenPrologue[] = {0x55, 0x8b, 0xec, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68};
using Open_t = int(__fastcall*)(void* mnu, void* edx, const wchar_t* name, int remember);
Open_t o_open = nullptr;
std::atomic<unsigned> g_open_image{0};    // counts the MenuSystem images whose screen open was hooked (set by the module watch)
unsigned g_open_entered = 0;              // the image count the menus-entered step ran for (menu thread)

// After a flight the exe opens the stock Debrief by a name from the game's data; in a lobby session that open becomes the
// lobby's own Debrief (host or pilot), whose [Navigation] sends Exit, Refly and the Award screen back to the lobby. While a lobby is hosted the
// stock Single Mission's open becomes ours (Cancel to the host screen, Accept to the lobby's Hangar). The menus start by opening a screen through
// here, right after MenuSystem.ini was read, so the first open of each image is the moment the menus are entered.
int __fastcall h_open(void* mnu, void* edx, const wchar_t* name, int remember) {
    static const bool log_names = [] {  // dev only: LAZYSF2_LOBBY_SPLICE=0, the cat spike
        wchar_t v[8];
        return GetEnvironmentVariableW(L"LAZYSF2_LOBBY_SPLICE", v, 8) > 0 && v[0] == L'0';
    }();
    if (log_names) LOG("menu: screen open: %ls (remember %d)", name ? name : L"(null)", remember);
    lobby_screen_opening(name);  // the lobby's menu code reads it on the screen's first frame: it tells an alias from the screen it stands for
    loadout_moment("a screen opens", false);  // edits that arrived while the pilot was in the stock screens are applied between them
    if (const unsigned image = g_open_image.load(); g_open_entered != image) {
        g_open_entered = image;
        lobby_menus_entered();  // the host's flight is over once the menus start again
    }
    if (lobby_name_ends_host_briefing(name)) lobby_host_briefing_end();  // the briefing Hangar must not outlive its way back
    const NetRole role = net_session_role();
    if (const wchar_t* single_mission = lobby_single_mission_screen(name, role != NetRole::None, role == NetRole::Host)) {
        LOG("lobby: Single Mission: %ls opens instead of %ls", single_mission, name);
        briefing_seat_screen(single_mission);
        return o_open(mnu, edx, single_mission, remember);
    }
    if (const wchar_t* debrief = lobby_debrief_screen(name, role != NetRole::None, role == NetRole::Host)) {
        LOG("lobby: Debrief: %ls opens instead of %ls", debrief, name);
        briefing_seat_screen(debrief);  // no briefing screen: the mission's own player flight
        return o_open(mnu, edx, debrief, remember);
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
        LOG("lobby: MenuSystem screen open not hooked (build or prologue); the flight's Debrief and the host's Single Mission stay stock");
        return;
    }
    (void)MH_RemoveHook(at_rva(m, kMnuOpenRva));  // an entry left by an earlier image at this base
    if (again) LOG("lobby: MenuSystem.dll was loaded again (at %p); its screen open is hooked again", static_cast<void*>(m));
    if (create_and_enable(at_rva(m, kMnuOpenRva), reinterpret_cast<void*>(&h_open), reinterpret_cast<void**>(&o_open),
                          "MenuSystem screen open")) {
        g_mnu_base = m;
        ++g_open_image;
    }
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
    if (lobby_menu_code_path().empty()) return;  // only where the lobby can exist at all
    hook_ini_headroom();
    hook_screen_open();
    gen_filter_on_modules_loaded();
}

}  // namespace LazyWorks::SF2Patch::hooks
