// The lobby's way through the stock screens: the menu system's screen open detour, and the turn of the stock
// Debrief's open into the lobby's own Debrief. See lazy-sf2-recon: §28.5 and kb/lobby-debrief.md.
#include <windows.h>

#include <atomic>
#include <cstring>

#include "hooks/gen_filter.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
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
    DetourGuard guard;
    if (guard.closing()) return o_open(mnu, edx, name, remember);
    host_difficulty_screen_opening(name);  // the Options screen must never see the host's borrowed difficulty
    lobby_screen_opening(name);  // the lobby's menu code reads it on the screen's first frame: it tells an alias from the screen it stands for
    loadout_moment("a screen opens", false);  // edits that arrived while the pilot was in the stock screens are applied between them
    if (const unsigned image = g_open_image.load(); g_open_entered != image) {
        g_open_entered = image;
        lobby_menus_entered();  // the host's flight is over once the menus start again
    }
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
        mp_hook_remove(L"MenuSystem.dll", g_mnu_base, at_rva(g_mnu_base, kMnuOpenRva));
    const bool again = g_mnu_base != nullptr;
    g_mnu_base = nullptr;
    if (!is_expected_build(m, kMnuStamp, kMnuSize, "MenuSystem.dll") ||
        std::memcmp(target, kOpenPrologue, sizeof(kOpenPrologue)) != 0) {
        bad = m;
        LOG("lobby: MenuSystem screen open not hooked (build or prologue); the flight's Debrief and the host's Single Mission stay stock");
        return;
    }
    mp_hook_remove(L"MenuSystem.dll", m, at_rva(m, kMnuOpenRva));  // an entry left by an earlier image at this base
    if (again) LOG("lobby: MenuSystem.dll was loaded again (at %p); its screen open is hooked again", static_cast<void*>(m));
    if (mp_hook_create(L"MenuSystem.dll", m, at_rva(m, kMnuOpenRva), reinterpret_cast<void*>(&h_open),
                       reinterpret_cast<void**>(&o_open), "MenuSystem screen open")) {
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
    if (!lobby_build_ok()) return;  // only where the lobby can exist at all
    hook_screen_open();
    gen_filter_on_modules_loaded();
}

}  // namespace LazyWorks::SF2Patch::hooks
