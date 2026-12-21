// Options menu rows the mod adds: Display Mode and Screen (Graphics), Mouse Pointer and Pilot Twist (Controls), Tacview Recording
// (Gameplay). Splices menu text as the file service reads it; hooks the OptionsScreen sub-menu classes at fixed RVAs.
// Also splices the multiplayer lobby screen and button (lobby_splice.h, lobby_screen.cpp).
// See lazy-sf2-recon: option-trace.md, recon-notes §28.
#include <map>
#include "hooks/lobby_cat.h"
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "config.h"
#include "monitors.h"
#include "hooks/hook_util.h"
#include "hooks/draw_range_row.h"
#include "hooks/aircraft_range_row.h"
#include "hooks/hooks.h"
#include "hooks/lobby_geometry.h"
#include "hooks/lobby_splice.h"
#include "hooks/draw_range_menu_logic.h"
#include "hooks/mod_screen.h"
#include "hooks/options_gameplay_splice.h"
#include "hooks/options_pane.h"
#include "hooks/options_pane_logic.h"
#include "hooks/options_pane_splice.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

// Build stamps and RVAs.
constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
constexpr DWORD kFileOpenRva = 0x94e0;   // file service Open
constexpr DWORD kFileCloseRva = 0x9590;  // file service Close
constexpr DWORD kFileReadRva = 0x8270;   // file service Read

constexpr DWORD kOptsTimestamp = 0x51d220d6, kOptsImageSize = 0x2c000;
constexpr DWORD kGfxInitRva = 0x58f0;     // Graphics page Init
constexpr DWORD kGfxRefreshRva = 0x5dd0;  // Graphics page Refresh
constexpr DWORD kGfxChangedRva = 0x4e20;  // Graphics page Changed
constexpr DWORD kGfxExitRva = 0x5da0;     // Graphics page Exit
constexpr DWORD kGfxClickRva = 0x50a0;    // Graphics page click (vtable slot 5, void __thiscall(page, int item), RET 4)
// Controls sub-menu class (vtable +0x1e9a0).
constexpr DWORD kCtlInitRva = 0x3500;     // Controls page Init
constexpr DWORD kCtlExitRva = 0x1f40;     // Controls page Exit
constexpr DWORD kCtlRefreshRva = 0x1fa0;  // Controls page Refresh
constexpr DWORD kCtlChangedRva = 0x2010;  // Controls page Changed
constexpr DWORD kCtlClickRva = 0x3990;    // Controls page click (vtable slot 5, item number)
// Gameplay sub-menu class (vtable +0x1e934). Its methods use fixed control IDs 1..15 and 23..32, so our higher IDs
// are left alone.
constexpr DWORD kGplInitRva = 0x4540;     // Gameplay page Init
constexpr DWORD kGplExitRva = 0x4220;     // Gameplay page Exit (saves [GameplayOptions])
constexpr DWORD kGplRefreshRva = 0x4230;  // Gameplay page Refresh
constexpr DWORD kGplChangedRva = 0x3ab0;  // Gameplay page Changed
constexpr DWORD kIniReadIntRva = 0xa790;  // Options.ini ReadInt
constexpr DWORD kIniWriteIntRva = 0xa0e0; // Options.ini WriteInt
constexpr DWORD kIniGlobalRva = 0x26a90;  // Options.ini object used by the screen

// Menu and control interfaces (vtable byte offsets / 4).
constexpr int kMenuGetItem = 0x28 / 4;   // int GetItem(int id, int type, Control** out)
constexpr int kListAddItem = 0x20 / 4;   // void AddItem(const wchar_t* text, int value)
constexpr int kListSetSel = 0x30 / 4;    // void SetSelection(int index)
constexpr int kListGetSel = 0x34 / 4;    // int GetSelection()  (-1 = none)
constexpr int kItemTypeList = 8;

constexpr wchar_t kSection[] = L"GraphicsOptions";
constexpr wchar_t kKey[] = L"DisplayMode";

// Text service (Core\TextUSEnglish.dll, July 2013).
constexpr DWORD kTextTimestamp = 0x51d21fb5, kTextImageSize = 0x1e000;
constexpr DWORD kGetTextRva = 0x1f50;   // const wchar_t* GetText(file, key)   (returns key if unknown)
constexpr DWORD kCopyTextRva = 0x1ed0;  // int CopyText(file, key, wchar_t* buf, size_t n) (1 = found)
constexpr wchar_t kHintKey[] = L"TXT_LAZY_DISPLAYMODE_INFO";
// One line, at most 80 characters (the Graphics page cuts off longer hints).
constexpr wchar_t kHintText[] = L"Select fullscreen, or a borderless window for instant Alt-Tab.";

std::atomic<int> g_list_id{0};       // control ID assigned to our list (0 = not injected)
std::atomic<int> g_mouse_list_id{0}; // Controls page: Mouse Pointer list ID (0 = not injected)
std::atomic<int> g_hud_list_id{0};   // Gameplay page: HUD Clip list ID (0 = not injected)
std::atomic<int> g_draw_list_id{0};  // Graphics page: Draw Range list ID (0 = not injected)
std::atomic<int> g_air_list_id{0};   // Graphics page: Aircraft Draw Range list ID (0 = not injected)
std::atomic<int> g_smart_list_id{0}; // Gameplay page: Smart Scaling list ID (0 = not injected)
std::atomic<int> g_tac_list_id{0};   // Gameplay page: Tacview Recording list ID (0 = not injected)
std::atomic<bool> g_lobby_spliced{false};  // the last MenuSystem.ini read got the lobby screen
int g_selected = 0;                  // current selection on the Graphics page (UI thread)
int g_draw_selected = 0;             // Draw Range list index (UI thread)
bool g_draw_ready = false;           // Init filled the Draw Range list for this page instance; Exit writes only then
int g_air_selected = 0;              // Aircraft Draw Range list index (UI thread): 0 = Stock, 1 = Extended
bool g_smart_ready = false;          // Smart Scaling list filled at Gameplay Init; Exit writes only then
bool g_air_ready = false;            // as g_draw_ready, for the Aircraft Draw Range list
int g_smart_selected = 0;            // Smart Scaling list index (UI thread): 0 = Off, 1 = On, 2 = On, not up close

// Menu inis we edit as the file service reads them.
enum class MenuFile : int { None, Options, MenuSystem, MainScreen, SingleMission, Hangar, Debrief, MissionList };
std::atomic<int> g_debrief_return{0};  // the session Debrief's hidden way back while it is the open screen (0: none)
std::atomic<int> g_hangar_return{0};  // the Hangar's hidden back-to-lobby item in this menu session (0: none)

/// <summary>Dev only: LAZYSF2_MSN_WRAP=1 makes MAINSCREEN.INI load the Single Mission through the wrapper DLL LazySF2NetMsn.</summary>
bool msn_wrap_enabled() {
    wchar_t v[8];
    return GetEnvironmentVariableW(L"LAZYSF2_MSN_WRAP", v, 8) > 0 && v[0] == L'1';
}

bool ends_with_file(const wchar_t* name, const wchar_t* file) {
    const size_t n = wcslen(name), k = wcslen(file);
    if (n < k || _wcsicmp(name + n - k, file) != 0) return false;
    return n == k || name[n - k - 1] == L'\\' || name[n - k - 1] == L'/';
}

MenuFile menu_file(const wchar_t* name) {
    if (!name) return MenuFile::None;
    {
        // Another screen opens: the Debrief's way back no longer applies (its item numbers mean other buttons there).
        const size_t n = wcslen(name);
        if (n >= 10 && _wcsicmp(name + n - 10, L"Screen.ini") == 0 && !ends_with_file(name, L"DebriefScreen.ini"))
            g_debrief_return = 0;
    }
    // The host's briefing Hangar must not outlive its way back: the Single Mission screen and the main menu are stock.
    if (ends_with_file(name, L"SingleMissionScreen.ini") || ends_with_file(name, L"MainScreen.ini")) lobby_host_briefing_end();
    if (ends_with_file(name, L"OptionsScreen.ini")) return MenuFile::Options;
    if (ends_with_file(name, L"MenuSystem.ini")) return MenuFile::MenuSystem;
    if (ends_with_file(name, L"MainScreen.ini")) return MenuFile::MainScreen;
    if (ends_with_file(name, L"MissionControlList.ini") && msn_wrap_enabled()) return MenuFile::MissionList;
    // Only while a lobby session is open: otherwise these screens stay stock.
    if (net_session_role() != NetRole::None) {
        if (ends_with_file(name, L"SingleMissionScreen.ini") && net_session_role() == NetRole::Host)
            return MenuFile::SingleMission;
        if (ends_with_file(name, L"HangarScreen.ini")) return MenuFile::Hangar;
        if (ends_with_file(name, L"DebriefScreen.ini")) return MenuFile::Debrief;
    } else if (ends_with_file(name, L"HangarScreen.ini")) {
        g_hangar_return = 0;  // a stock Hangar: its Fly is the game's own
    } else if (ends_with_file(name, L"DebriefScreen.ini")) {
        g_debrief_return = 0;
    }
    return MenuFile::None;
}

constexpr int kMaxTracked = 8;
std::atomic<int> g_tracked[kMaxTracked] = {};       // open handles of those files (+1; 0 = free, -1 = being filled)
std::atomic<int> g_tracked_kind[kMaxTracked] = {};  // their MenuFile

void track(int handle, MenuFile kind) {
    for (int i = 0; i < kMaxTracked; ++i) {
        int expected = 0;
        if (g_tracked[i].compare_exchange_strong(expected, -1)) {
            g_tracked_kind[i] = static_cast<int>(kind);
            g_tracked[i] = handle + 1;
            return;
        }
    }
}

MenuFile untrack(int handle) {
    for (int i = 0; i < kMaxTracked; ++i) {
        if (g_tracked[i].load() != handle + 1) continue;
        const auto kind = static_cast<MenuFile>(g_tracked_kind[i].load());
        int expected = handle + 1;
        if (g_tracked[i].compare_exchange_strong(expected, 0)) return kind;
    }
    return MenuFile::None;
}

// Our row goes where Detail is now (directly below Aspect Ratio); the top block uses 40-unit rows.
constexpr int kInsertY = 120;
constexpr int kRowStep = 80;  // two new rows (Display Mode, Screen) of 40 each

// Names listed as MenuItemNNN=<name> in the section body [body, end).
std::vector<std::wstring> item_names(const std::wstring& text, size_t body, size_t end) {
    std::vector<std::wstring> names;
    for (size_t p = body; p < end;) {
        size_t eol = text.find(L'\n', p);
        if (eol == std::wstring::npos || eol > end) eol = end;
        std::wstring line = text.substr(p, eol - p);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.rfind(L"MenuItem", 0) == 0 && line.find(L"MenuItemType") != 0) {
            if (size_t eq = line.find(L'='); eq != std::wstring::npos) names.push_back(line.substr(eq + 1));
        }
        p = eol + 1;
    }
    return names;
}

// Moves every listed item whose Position/TextPosition y is at or below kInsertY down by kRowStep.
void shift_rows(std::wstring& text, const std::vector<std::wstring>& names) {
    int moved = 0;
    for (const std::wstring& name : names) {
        size_t sec = text.find(L"[" + name + L"]");
        if (sec == std::wstring::npos) continue;
        size_t p = text.find(L'\n', sec);
        while (p != std::wstring::npos && p + 1 < text.size() && text[p + 1] != L'[') {
            const size_t line = p + 1;
            size_t eol = text.find(L'\n', line);
            if (eol == std::wstring::npos) eol = text.size();
            for (const wchar_t* key : {L"Position=", L"TextPosition="}) {
                const size_t klen = wcslen(key);
                if (text.compare(line, klen, key) != 0) continue;
                int x = 0, y = 0;
                if (swscanf_s(text.c_str() + line + klen, L"%d,%d", &x, &y) != 2 || y < kInsertY) break;
                size_t vend = text.find_first_of(L"\r\n", line + klen);
                if (vend == std::wstring::npos) vend = text.size();
                text.replace(line + klen, vend - (line + klen), std::to_wstring(x) + L"," + std::to_wstring(y + kRowStep));
                eol = text.find(L'\n', line);
                if (eol == std::wstring::npos) eol = text.size();
                ++moved;
                break;
            }
            p = eol;
        }
    }
    LOG("menu: moved %d Graphics page positions down one row", moved);
}

// Moves the stock Customize button from y=434 to y=444, only when its TextPosition is exactly 362,434.
void move_customize_button(std::wstring& text) {
    const size_t sec = text.find(L"[CustomizeButton]");
    if (sec != std::wstring::npos) {
        size_t end = text.find(L"\n[", sec);
        if (end == std::wstring::npos) end = text.size();
        constexpr wchar_t kOld[] = L"\nTextPosition=362,434";
        const size_t len = wcslen(kOld);
        const size_t at = text.find(kOld, sec);
        if (at != std::wstring::npos && at < end &&
            (at + len >= text.size() || text[at + len] == L'\r' || text[at + len] == L'\n')) {
            text.replace(at + 1, len - 1, L"TextPosition=362,444");
            return;
        }
    }
    LOG("menu: Customize button not where expected; not moved");
}

// Controls page: "Mouse Pointer" and "Pilot Twist" rows in the free slots below Keyboard Map (y=320), styled like it.
// Nothing moves. Returns the Mouse Pointer list's control ID (Pilot Twist's list is that + 2), or 0 if the page isn't
// as expected.
int splice_controls(std::wstring& text) {
    constexpr wchar_t kHeader[] = L"[ControlOptionsSubMenu]";
    size_t sec = text.find(kHeader);
    if (sec == std::wstring::npos || text.find(L"[MouseModeList]") != std::wstring::npos) return 0;
    size_t body = text.find(L'\n', sec);
    if (body == std::wstring::npos) return 0;
    ++body;
    size_t end = text.find(L"\n[", body);
    end = (end == std::wstring::npos) ? text.size() : end + 1;

    int max_id = 0;
    for (size_t p = text.find(L"MenuItem", body); p != std::wstring::npos && p < end; p = text.find(L"MenuItem", p + 8)) {
        if (p > 0 && text[p - 1] != L'\n') continue;
        int id = 0;
        if (swscanf_s(text.c_str() + p, L"MenuItem%d=", &id) == 1 && id > max_id) max_id = id;
    }
    if (max_id <= 0 || max_id > 997) return 0;
    const int id = max_id + 1;

    wchar_t items[256];
    swprintf_s(items,
               L"MenuItem%03d=MouseModeList\r\nMenuItem%03d=MouseModeText\r\n"
               L"MenuItem%03d=PilotTwistList\r\nMenuItem%03d=PilotTwistText\r\n"
               L"MenuItem%03d=HeadTrackingButton\r\n",
               id, id + 1, id + 2, id + 3, id + 4);
    text.insert(end, items);
    if (!text.empty() && text.back() != L'\n') text += L"\r\n";
    text +=
        L"\r\n"
        L"[MouseModeList]\r\n"
        L"MenuItemType=LIST\r\n"
        L"Position=200,360\r\n"
        L"Width=240\r\n"
        L"Height=22\r\n"
        L"ListFieldSetting=MediumListField\r\n"
        L"DropDownListSize=10\r\n"
        L"InfoTextSetting=InfoTextSetting\r\n"
        L"InfoTextStringID=TXT_LAZY_MOUSE_INFO\r\n"
        L"\r\n"
        L"[MouseModeText]\r\n"
        L"MenuItemType=TEXT\r\n"
        L"TextSetting=MediumTextLeft\r\n"
        L"TextStringID=Mouse Pointer\r\n"
        L"TextPosition=0,363\r\n"
        L"\r\n"
        L"[PilotTwistList]\r\n"
        L"MenuItemType=LIST\r\n"
        L"Position=200,400\r\n"
        L"Width=240\r\n"
        L"Height=22\r\n"
        L"ListFieldSetting=MediumListField\r\n"
        L"DropDownListSize=2\r\n"
        L"InfoTextSetting=InfoTextSetting\r\n"
        L"InfoTextStringID=TXT_LAZY_PILOT_TWIST_INFO\r\n"
        L"\r\n"
        L"[PilotTwistText]\r\n"
        L"MenuItemType=TEXT\r\n"
        L"TextSetting=MediumTextLeft\r\n"
        L"TextStringID=Pilot Twist\r\n"
        L"TextPosition=0,403\r\n"
        L"\r\n"
        L"[HeadTrackingButton]\r\n"
        L"MenuItemType=TEXTBUTTON\r\n"
        L"TextSetting=LargerTextCenter\r\n"
        L"ButtonSetting=MenuButtonSetting\r\n"
        L"TextStringID=Head Tracking...\r\n"
        L"TextPosition=120,444\r\n"
        L"GenerateEventMessage=TRUE\r\n"
        L"InfoTextSetting=InfoTextSetting\r\n"
        L"InfoTextStringID=TXT_LAZY_HEAD_TRACKING_INFO\r\n";
    move_customize_button(text);
    return id;
}

// Returns the spliced text, or an empty string if the text is not what we expect.
std::wstring splice(const std::wstring& text, int& list_id) {
    if (text.find(L"[DisplayModeList]") != std::wstring::npos) {
        LOG("menu: OptionsScreen.ini already defines [DisplayModeList]; leaving it unchanged");
        return {};
    }
    constexpr wchar_t kHeader[] = L"[GraphicsOptionsSubMenu]";
    size_t sec = text.find(kHeader);
    if (sec == std::wstring::npos) return {};
    size_t body = text.find(L'\n', sec);
    if (body == std::wstring::npos) return {};
    ++body;
    size_t end = text.find(L"\n[", body);  // start of the next section's line
    end = (end == std::wstring::npos) ? text.size() : end + 1;

    // Highest MenuItemNNN in the section.
    int max_id = 0;
    for (size_t p = text.find(L"MenuItem", body); p != std::wstring::npos && p < end; p = text.find(L"MenuItem", p + 8)) {
        if (p > 0 && text[p - 1] != L'\n') continue;
        int id = 0;
        if (swscanf_s(text.c_str() + p, L"MenuItem%d=", &id) == 1 && id > max_id) max_id = id;
    }
    if (max_id <= 0 || max_id > 997) return {};
    list_id = max_id + 1;

    wchar_t items[256];
    swprintf_s(items,
               L"MenuItem%03d=DisplayModeList\r\nMenuItem%03d=DisplayModeText\r\n"
               L"MenuItem%03d=ScreenList\r\nMenuItem%03d=ScreenText\r\n",
               list_id, list_id + 1, list_id + 2, list_id + 3);

    // Two new rows in the top block, directly below Aspect Ratio (y=80), styled like Aspect Ratio.
    // Everything on the Graphics page at or below them moves down two rows (see shift_rows).
    constexpr wchar_t kSections[] =
        L"\r\n"
        L"[DisplayModeList]\r\n"
        L"MenuItemType=LIST\r\n"
        L"Position=200,120\r\n"
        L"Width=240\r\n"
        L"Height=22\r\n"
        L"ListFieldSetting=MediumListField\r\n"
        L"DropDownListSize=10\r\n"
        L"InfoTextSetting=InfoTextSetting\r\n"
        // String IDs are cut to ~31 characters, so the hint uses a short key that our text hook
        // answers (see kHintKey); the label is short enough to be its own literal text.
        L"InfoTextStringID=TXT_LAZY_DISPLAYMODE_INFO\r\n"
        L"\r\n"
        L"[DisplayModeText]\r\n"
        L"MenuItemType=TEXT\r\n"
        L"TextSetting=MediumTextLeft\r\n"
        L"TextStringID=Display Mode\r\n"
        L"TextPosition=0,123\r\n"
        L"\r\n"
        L"[ScreenList]\r\n"
        L"MenuItemType=LIST\r\n"
        L"Position=200,160\r\n"
        L"Width=240\r\n"
        L"Height=22\r\n"
        L"ListFieldSetting=MediumListField\r\n"
        L"DropDownListSize=10\r\n"
        L"InfoTextSetting=InfoTextSetting\r\n"
        L"InfoTextStringID=TXT_LAZY_SCREEN_INFO\r\n"
        L"\r\n"
        L"[ScreenText]\r\n"
        L"MenuItemType=TEXT\r\n"
        L"TextSetting=MediumTextLeft\r\n"
        L"TextStringID=Screen\r\n"
        L"TextPosition=0,163\r\n";

    std::wstring out = text.substr(0, end);
    if (!out.empty() && out.back() != L'\n') out += L"\r\n";
    out += items;
    out += text.substr(end);
    shift_rows(out, item_names(out, body, end));
    if (!out.empty() && out.back() != L'\n') out += L"\r\n";
    out += kSections;
    return out;
}

// Graphics and Gameplay page scroll panes (Options scroll pane plan). Written at splice time (file-read thread), read at
// page Init (menu thread), so they sit under a mutex.
constexpr int kPaneWindowH = 460;  // [GraphicsOptionsSubMenu] Height
constexpr int kPaneBarRowStep = 24;  // MediumTextLeft with Spacing 3 (measured in the spike)
constexpr int kBarIface = 14;        // TEXTLIST interface type
constexpr int kBarClear = 0x14 / 4;
constexpr int kBarSetCell = 0x18 / 4;
constexpr int kBarGetTop = 0x30 / 4, kBarSetTop = 0x34 / 4;

using pane::PaneState;
std::mutex g_pane_mutex;
PaneState g_pane;      // Graphics page
PaneState g_gpl_pane;  // Gameplay page

/// Adds the page's scroll bar to the spliced text when its rows overflow the window (see splice_options_pane), and logs a
/// MenuSystem build mismatch once.
PaneState splice_pane(std::wstring& out, const wchar_t* page, int window_h, const wchar_t* bar_section) {
    PaneState st = splice_options_pane(out, page, window_h, bar_section, pane_menu_ok());
    if (st.menu_mismatch) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG("options pane: MenuSystem build mismatch, no scroll bar");
        }
    }
    return st;
}

using FileOpen_t = int(__fastcall*)(void*, void*, const wchar_t*, int);
using FileClose_t = void(__fastcall*)(void*, void*, int);
using FileRead_t = int(__fastcall*)(void*, void*, int, char*, unsigned);
FileOpen_t o_FileOpen = nullptr;
FileClose_t o_FileClose = nullptr;
FileRead_t o_FileRead = nullptr;

int __fastcall h_FileOpen(void* svc, void* edx, const wchar_t* name, int mode) {
    int h = o_FileOpen(svc, edx, name, mode);
    if (h == -1) return h;
    if (const MenuFile kind = menu_file(name); kind != MenuFile::None) {
        LOG("menu: opened %ls (mode %d) as handle %d", name, mode, h);
        track(h, kind);
    }
    return h;
}

void __fastcall h_FileClose(void* svc, void* edx, int handle) {
    untrack(handle);
    o_FileClose(svc, edx, handle);
}

// UTF-16 LE with BOM (stock), or 8-bit text.
std::wstring decode_ini(const char* buf, int n, bool& wide) {
    wide = n >= 2 && static_cast<unsigned char>(buf[0]) == 0xFF && static_cast<unsigned char>(buf[1]) == 0xFE;
    std::wstring text;
    if (wide) {
        text.assign(reinterpret_cast<const wchar_t*>(buf + 2), (n - 2) / 2);
    } else {
        for (int i = 0; i < n; ++i) text += static_cast<wchar_t>(static_cast<unsigned char>(buf[i]));
    }
    return text;
}

// Writes `out` back in the read's encoding; returns the new byte count, or 0 if it does not fit.
size_t encode_ini(const std::wstring& out, bool wide, char* buf, unsigned bytes) {
    const size_t need = wide ? 2 + out.size() * 2 : out.size();
    if (need + 2 > bytes) return 0;  // keep room for a 2-byte terminator
    if (wide) {
        memcpy(buf + 2, out.data(), out.size() * 2);
    } else {
        for (size_t i = 0; i < out.size(); ++i) buf[i] = static_cast<char>(out[i]);
    }
    return need;
}

// Reads [LazySF2LobbyLayout] of the ini that was spliced; a key that is missing or bad keeps its default, logged once per key per process.
void set_lobby_geometry_from(const std::wstring& ini) {
    static std::set<std::wstring> logged;  // menu thread
    std::vector<std::wstring> defaulted;
    set_lobby_geometry(parse_lobby_geometry(ini, &defaulted));
    if (!lobby_geometry_has_section(ini)) {  // an override without the section: one line, not one per key
        static bool logged_section = false;
        if (!logged_section) LOG("menu: lobby layout section missing, built-in sizes used");
        logged_section = true;
        return;
    }
    for (const std::wstring& key : defaulted) {
        if (logged.insert(key).second) LOG("menu: lobby layout key %ls missing or bad, default used", key.c_str());
    }
}

// The player's lobby layout: LazySF2Lobby.ini in the mod's Menu folder, spliced into `text` when it is readable and complete.
// False (text untouched) when there is none or it is not usable; an unusable one is logged (once per reason).
bool splice_lobby_override(std::wstring& text, const std::wstring& dll, bool wide, LobbyItemNumbers& items, std::wstring& used_ini) {
    static std::wstring last_failure;  // menu thread; MenuSystem.ini is read on every return to the menus
    const std::wstring dir = config::game_data_dir();  // the shell: fine here, once per MenuSystem.ini read
    if (dir.empty()) return false;
    const HANDLE h = CreateFileW((dir + L"\\Menu\\LazySF2Lobby.ini").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::wstring why;
    std::vector<uint8_t> bytes;
    LARGE_INTEGER size{};
    DWORD got = 0;
    if (!GetFileSizeEx(h, &size) || size.QuadPart > (1 << 20)) {
        why = L"the file is too large or unreadable";
    } else {
        bytes.resize(static_cast<size_t>(size.QuadPart));
        if (!bytes.empty() && (!ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) || got != bytes.size())) {
            why = L"the file could not be read";
        }
    }
    CloseHandle(h);
    std::wstring raw;
    if (why.empty() && !lobby_ini_decode(bytes, raw)) why = L"the file is empty or not valid text";
    if (why.empty() && !wide &&
        std::any_of(raw.begin(), raw.end(), [](wchar_t ch) { return ch > 0xff; })) {
        why = L"the file has characters outside Latin-1, and MenuSystem.ini is 8-bit";
    }
    const std::wstring prepared = lobby_ini_prepare(raw);
    if (why.empty() && splice_lobby_screen(text, dll, prepared, &items, &why, false)) {
        used_ini = prepared;
        last_failure.clear();
        return true;
    }
    if (why != last_failure) LOG("menu: LazySF2Lobby.ini in the mod Menu folder not used: %ls; using the built-in layout", why.c_str());
    last_failure = why;
    return false;
}

// MenuSystem.ini: adds the lobby screens to `text`; false (text untouched) if they are not added, logged once.
bool splice_lobby_into(std::wstring& text, bool wide) {
    lobby_menus_entered();
    const std::wstring dll = lobby_menu_code_path();
    if (dll.empty()) return false;
    static bool refusal_logged = false;  // menu thread; MenuSystem.ini is read on every return to the menus
    // An 8-bit file can't carry a non-ASCII path: the truncated MenuCodeDLL would give a screen with no way out.
    if (!wide && std::any_of(dll.begin(), dll.end(), [](wchar_t ch) { return ch > 0x7f; })) {
        if (!refusal_logged) LOG("menu: MenuSystem.ini is 8-bit and the mod path is not ASCII; lobby not added");
        refusal_logged = true;
        return false;
    }
    LobbyItemNumbers items;
    std::wstring why;
    std::wstring used_ini;
    const bool from_file = splice_lobby_override(text, dll, wide, items, used_ini);
    if (!from_file) used_ini = lobby_ini_prepare(lobby_ini_default());
    if (!from_file && !splice_lobby_screen(text, dll, used_ini, &items, &why, false)) {
        if (!refusal_logged) {
            LOG("menu: lobby not added: %ls (built-in layout; a failed LazySF2Lobby.ini is logged separately)", why.c_str());
        }
        refusal_logged = true;
        return false;
    }
    set_lobby_items(items);
    set_lobby_geometry_from(used_ini);
    static int last_source = -1;  // menu thread
    if (last_source != (from_file ? 1 : 0)) {
        last_source = from_file ? 1 : 0;
        LOG("menu: lobby layout from %s", from_file ? "the mod Menu folder" : "the built-in default");
    }
    return true;
}

/// <summary>Dev only: LAZYSF2_LOBBY_SPLICE=0 keeps the lobby screens out of MenuSystem.ini (and shows the Multiplayer button anyway), so a screen
/// from an archive can be tried. Logged once.</summary>
bool lobby_splice_disabled() {
    static const bool off = [] {
        wchar_t v[8];
        const bool o = GetEnvironmentVariableW(L"LAZYSF2_LOBBY_SPLICE", v, 8) > 0 && v[0] == L'0';
        if (o) LOG("menu: LAZYSF2_LOBBY_SPLICE=0: lobby screens not added to MenuSystem.ini; Multiplayer button still shown");
        return o;
    }();
    return off;
}

// MenuSystem.ini: the lobby screens and the popups of the mod (mod_screen) go in with one write.
int splice_menu_system_file(char* buf, int n, unsigned bytes) {
    g_lobby_spliced = false;
    bool wide = false;
    std::wstring text = decode_ini(buf, n, wide);
    const bool lobby = !lobby_splice_disabled() && splice_lobby_into(text, wide);
    const bool popups = mod_screen::has_popups() && mod_screen::splice_menu_system(text, wide);
    if (!lobby && !popups) return n;
    const size_t need = encode_ini(text, wide, buf, bytes);
    if (!need) {
        LOG("menu: no room to add the mod's screens to MenuSystem.ini (%u bytes)", bytes);
        if (popups) mod_screen::splice_not_delivered();
        return n;
    }
    g_lobby_spliced = lobby;
    LOG("menu: MenuSystem.ini %d -> %zu bytes (lobby screens %s, mod popups %s)", n, need, lobby ? "added" : "not added",
        popups ? "added" : "not added");
    return static_cast<int>(need);
}

// MenuSystem.ini: add the lobby screen. MAINSCREEN.INI (read after it): show the Multiplayer button, only while the
// MenuSystem.ini the menus are running on carries the screen.
int splice_lobby_file(MenuFile kind, char* buf, int n, unsigned bytes) {
    bool wide = false;
    std::wstring text = decode_ini(buf, n, wide);
    if ((kind == MenuFile::Debrief || kind == MenuFile::SingleMission || kind == MenuFile::Hangar) &&
        !g_lobby_spliced.load()) {
        // The lobby screens these point back to are not in this menu session's MenuSystem.ini.
        static bool logged = false;
        if (!logged) LOG("menu: no lobby screens in this menu session; Single Mission, Hangar and Debrief stay stock");
        logged = true;
        if (kind == MenuFile::Hangar) g_hangar_return = 0;
        return n;
    }
    if (kind == MenuFile::Debrief) {
        const bool host = net_session_role() == NetRole::Host;
        g_debrief_return = 0;
        const int exit_item = screen_item_number(text, L"DebriefScreen", L"ExitButton");
        const int item = exit_item ? splice_debrief_for_lobby(text, host) : 0;
        const size_t need = item ? encode_ini(text, wide, buf, bytes) : 0;
        if (!need) {
            LOG("menu: DEBRIEFSCREEN.INI left stock in the lobby session (not as expected, or no room)");
            return n;
        }
        g_debrief_return = item;
        LOG("menu: Debrief set for the lobby session (Exit returns to the %s screen, no Refly)", host ? "host" : "join");
        return static_cast<int>(need);
    }
    if (kind == MenuFile::SingleMission || kind == MenuFile::Hangar) {
        const bool host = net_session_role() == NetRole::Host;
        int item = 0;
        const bool ok = kind == MenuFile::SingleMission ? splice_single_mission_for_lobby(text)
                                                        : (item = splice_hangar_for_lobby(text, host)) != 0;
        const size_t need = ok ? encode_ini(text, wide, buf, bytes) : 0;
        if (!need) {
            LOG("menu: %s left stock in the lobby session (not as expected, or no room)",
                kind == MenuFile::SingleMission ? "SINGLEMISSIONSCREEN.INI" : "HANGARSCREEN.INI");
            if (kind == MenuFile::Hangar) g_hangar_return = 0;
            return n;
        }
        if (kind == MenuFile::Hangar) g_hangar_return = item;
        LOG("menu: %s set for the lobby session%s", kind == MenuFile::SingleMission ? "Single Mission" : "Hangar",
            kind == MenuFile::Hangar ? (host ? " (Fly reads Done)" : " (Fly reads Ready)") : " (Cancel returns to the lobby)");
        return static_cast<int>(need);
    }
    if (kind == MenuFile::MenuSystem) return splice_menu_system_file(buf, n, bytes);
    if (kind == MenuFile::MissionList) {
        if (!add_mission_control_entry(text, L"LazySF2NetMsn")) return n;
        const size_t need = encode_ini(text, wide, buf, bytes);
        if (!need) {
            LOG("menu: no room to add LazySF2NetMsn to MissionControlList.ini (%u bytes)", bytes);
            return n;
        }
        static bool logged = false;
        if (!logged) LOG("menu: LAZYSF2_MSN_WRAP=1: MissionControlList.ini gets an entry for LazySF2NetMsn");
        logged = true;
        return static_cast<int>(need);
    }
    const bool wrapped = msn_wrap_enabled() && wrap_main_screen_mission(text, L"LazySF2NetMsn");
    if (wrapped) {
        static bool logged = false;
        if (!logged) LOG("menu: LAZYSF2_MSN_WRAP=1: Single Mission runs through LazySF2NetMsn (MAINSCREEN.INI [MissionControl])");
        logged = true;
    }
    const bool button = g_lobby_spliced.load() || lobby_splice_disabled();
    if (!button) LOG("menu: no lobby screen in this menu session; Multiplayer button left hidden");
    const bool shown = button && splice_main_screen_button(text);
    if (button && !shown) LOG("menu: MAINSCREEN.INI has no usable [MultiplayerHotspot]; Multiplayer button left hidden");
    if (!shown && !wrapped) return n;
    const size_t need = encode_ini(text, wide, buf, bytes);
    if (!need) {
        LOG("menu: no room to edit MAINSCREEN.INI (%u bytes)", bytes);
        return n;
    }
    if (shown) LOG("menu: Multiplayer button shown on the main menu (%d -> %zu bytes)", n, need);
    return static_cast<int>(need);
}

int __fastcall h_FileRead(void* svc, void* edx, int handle, char* buf, unsigned bytes) {
    int n = o_FileRead(svc, edx, handle, buf, bytes);
    const MenuFile kind = untrack(handle);
    if (kind == MenuFile::None) return n;  // not ours, or already spliced
    if (kind == MenuFile::Options) {
        std::lock_guard<std::mutex> lock(g_pane_mutex);
        g_pane = PaneState{};  // stale state must not outlive an unspliced read
        g_gpl_pane = PaneState{};
    }
    if (n <= 0 || static_cast<unsigned>(n) >= bytes) {
        LOG("menu: menu ini read of %d/%u bytes is not a whole-file read; not modified", n, bytes);
        if (kind == MenuFile::MenuSystem) {
            g_lobby_spliced = false;
            mod_screen::splice_not_delivered();
        }
        return n;
    }
    if (kind != MenuFile::Options) return splice_lobby_file(kind, buf, n, bytes);

    bool wide = false;
    const std::wstring text = decode_ini(buf, n, wide);
    int list_id = 0;
    std::wstring out = splice(text, list_id);
    if (out.empty()) {
        LOG("menu: OptionsScreen.ini has no usable [GraphicsOptionsSubMenu]; Display Mode not added");
        return n;
    }
    const int mouse_id = splice_controls(out);
    const int tac_id = splice_gameplay_row(out);
    const int draw_id = splice_draw_range_row(out);
    const int air_id = splice_aircraft_range_row(out);
    PaneState pane_state = splice_pane(out, L"GraphicsOptionsSubMenu", kPaneWindowH, L"LazyPaneBar");
    int gpl_h = section_height(out, L"GameplayOptionsSubMenu", 0);
    if (!gpl_h) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG("options pane: [GameplayOptionsSubMenu] has no Height; assuming %d", kPaneWindowH);
        }
        gpl_h = kPaneWindowH;
    }
    PaneState gpl_state = splice_pane(out, L"GameplayOptionsSubMenu", gpl_h, L"LazyGameplayPaneBar");
    const size_t need = encode_ini(out, wide, buf, bytes);
    if (!need) {
        LOG("menu: no room to add Display Mode (%u bytes)", bytes);
        return n;
    }
    {
        std::lock_guard<std::mutex> lock(g_pane_mutex);
        g_pane = std::move(pane_state);
        g_gpl_pane = std::move(gpl_state);
    }
    g_list_id = list_id;
    g_draw_list_id = draw_id;
    g_air_list_id = air_id;
    g_mouse_list_id = mouse_id;
    g_tac_list_id = tac_id;
    g_hud_list_id = tac_id ? tac_id + 2 : 0;
    g_smart_list_id = tac_id ? tac_id + 4 : 0;
    LOG("menu: added Display Mode as MenuItem%03d, Mouse Pointer and Pilot Twist as Controls MenuItem%03d and %03d, "
        "Tacview Recording, HUD Clip and Smart Scaling as Gameplay MenuItem%03d, %03d and %03d, Draw Range and "
        "Aircraft Draw Range as MenuItem%03d and %03d (%d -> %zu bytes)",
        list_id, mouse_id, mouse_id ? mouse_id + 2 : 0, tac_id, tac_id ? tac_id + 2 : 0, tac_id ? tac_id + 4 : 0, draw_id,
        air_id, n, need);
    return static_cast<int>(need);
}

HMODULE g_opts = nullptr;
using Method_t = void(__fastcall*)(void* self, void* edx);
using Init_t = void(__fastcall*)(void* self, void* edx, int* a, int* b);
using IniReadInt_t = int(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key, int def);
using IniWriteInt_t = void(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key, int value);
Init_t o_Init = nullptr;
Method_t o_Refresh = nullptr;
Method_t o_Changed = nullptr;
Method_t o_Exit = nullptr;

void* options_ini() { return *static_cast<void**>(at_rva(g_opts, kIniGlobalRva)); }

// Screen list: one entry per monitor, as "Screen N (WxH)". Labels must outlive the list control,
// so they are kept here and rebuilt each time the page opens.
std::vector<int> g_screen_numbers;      // list index -> \\.\DISPLAYn number
std::vector<std::wstring> g_screen_labels;
int g_screen_selected = 0;              // list index

// A list control on the current Graphics page (offset 0 = Display Mode, 2 = Screen), or nullptr.
void* our_list(void* self, int offset = 0) {
    const int id = g_list_id.load();
    void* menu = *reinterpret_cast<void**>(static_cast<BYTE*>(self) + 4);
    if (!id || !menu) return nullptr;
    void* ctrl = nullptr;
    using GetItem_t = int(__fastcall*)(void*, void*, int, int, void**);
    reinterpret_cast<GetItem_t>(vtable_slot(menu, kMenuGetItem))(menu, nullptr, id + offset, kItemTypeList, &ctrl);
    return ctrl;
}
constexpr int kScreenOffset = 2;

using AddItem_t = void(__fastcall*)(void*, void*, const wchar_t*, int);
using SetSel_t = void(__fastcall*)(void*, void*, int);
using GetSel_t = int(__fastcall*)(void*, void*);

void fill_screen_list(void* list) {
    g_screen_numbers.clear();
    g_screen_labels.clear();
    for (const monitors::Monitor& m : monitors::list()) {
        wchar_t label[64];
        swprintf_s(label, L"Screen %d (%ldx%ld)", m.number, m.rect.right - m.rect.left, m.rect.bottom - m.rect.top);
        g_screen_numbers.push_back(m.number);
        g_screen_labels.emplace_back(label);
    }
    auto add = reinterpret_cast<AddItem_t>(vtable_slot(list, kListAddItem));
    for (size_t i = 0; i < g_screen_labels.size(); ++i) add(list, nullptr, g_screen_labels[i].c_str(), static_cast<int>(i));

    // Select the configured Screen, else the one the game is on now.
    int want = config::display_monitor();
    if (want <= 0 || std::find(g_screen_numbers.begin(), g_screen_numbers.end(), want) == g_screen_numbers.end()) {
        want = monitors::number_of_window(game_window());
    }
    auto it = std::find(g_screen_numbers.begin(), g_screen_numbers.end(), want);
    g_screen_selected = it == g_screen_numbers.end() ? 0 : static_cast<int>(it - g_screen_numbers.begin());
}

/// Fills the page's scroll bar and starts the pane driver. `gameplay` picks the Gameplay state (its own window height, no
/// Graphics detail locks); otherwise the Graphics state.
void fill_pane_bar(void* self, bool gameplay = false) {
    int bar_id = 0;
    std::vector<pane::Line> lines;
    int window_h = kPaneWindowH;
    {
        std::lock_guard<std::mutex> lock(g_pane_mutex);
        const PaneState& st = gameplay ? g_gpl_pane : g_pane;
        bar_id = st.bar_id;
        lines = st.lines;
        if (st.window_h > 0) window_h = st.window_h;
    }
    if (lines.empty() || !pane_menu_ok()) return;
    void* menu = *reinterpret_cast<void**>(static_cast<BYTE*>(self) + 4);
    if (!menu) return;
    using GetItem_t = int(__fastcall*)(void*, void*, int, int, void**);
    auto get = reinterpret_cast<GetItem_t>(vtable_slot(menu, kMenuGetItem));
    const int top = pane::max_top(lines, window_h);
    if (bar_id) {
        void* bar = nullptr;
        get(menu, nullptr, bar_id, kBarIface, &bar);
        if (bar) {
            using Void_t = void(__fastcall*)(void*, void*);
            using SetCell_t = void(__fastcall*)(void*, void*, int, int, const wchar_t*, int, int);
            reinterpret_cast<Void_t>(vtable_slot(bar, kBarClear))(bar, nullptr);
            const int fit = pane_bar_visible_rows(bar);
            const int rows = (fit ? fit : window_h / kPaneBarRowStep) + top;
            for (int i = 0; i < rows; ++i) {
                reinterpret_cast<SetCell_t>(vtable_slot(bar, kBarSetCell))(bar, nullptr, i, 0, L" ", 10, 0);
            }
            if (probe_output_dir()) LOG("options pane: bar visible %d, rows %d, wanted %d", fit, rows, top);
        } else {
            LOG("options pane: scroll bar item %d not found", bar_id);
        }
        if (bar) options_pane_open(self, bar_id, gameplay ? 0 : g_draw_list_id.load(), lines, window_h, !gameplay);
    }
    LOG("options pane: %s, %zu lines, %d fit, overflow %s", gameplay ? "Gameplay" : "Graphics", lines.size(),
        pane::fit_count(lines, window_h), top > 0 ? "yes" : "no");
}

/// Reads an Options.ini [GraphicsOptions] integer through the game's own ini object.
int ini_read(const wchar_t* key, int def) {
    void* ini = options_ini();
    return ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(ini, nullptr, kSection, key, def) : def;
}

void* list_by_id(void* self, int id);

void __fastcall h_Init(void* self, void* edx, int* a, int* b) {
    host_difficulty_restore("options");  // before the page loads and before the screen saves
    o_Init(self, edx, a, b);
    g_draw_ready = false;
    if (void* draw = list_by_id(self, g_draw_list_id.load())) {
        auto add_draw = reinterpret_cast<AddItem_t>(vtable_slot(draw, kListAddItem));
        add_draw(draw, nullptr, L"Stock", static_cast<int>(config::DrawRange::Stock));
        add_draw(draw, nullptr, L"Far", static_cast<int>(config::DrawRange::Far));
        add_draw(draw, nullptr, L"Max", static_cast<int>(config::DrawRange::Max));
        const int d = ini_read(L"DrawRange", static_cast<int>(config::DrawRange::Stock));
        g_draw_selected = d >= 0 && d <= 2 ? d : 0;
        g_draw_ready = true;
        LOG("menu: Graphics page: DrawRange=%d", d);
    }
    g_air_ready = false;
    if (void* air = list_by_id(self, g_air_list_id.load())) {
        auto add_air = reinterpret_cast<AddItem_t>(vtable_slot(air, kListAddItem));
        add_air(air, nullptr, L"Stock", 0);
        add_air(air, nullptr, L"Extended", 1);
        const int ar = ini_read(L"AircraftDrawRange", 0);
        g_air_selected = ar == 1 ? 1 : 0;
        g_air_ready = true;
        LOG("menu: Graphics page: AircraftDrawRange=%d", ar);
    }
    void* list = our_list(self);
    if (!list) {
        if (g_list_id.load()) LOG("menu: Display Mode list control %d not found", g_list_id.load());
        fill_pane_bar(self);
        return;
    }
    auto add = reinterpret_cast<AddItem_t>(vtable_slot(list, kListAddItem));
    add(list, nullptr, L"Fullscreen", static_cast<int>(config::DisplayMode::Fullscreen));
    add(list, nullptr, L"Borderless", static_cast<int>(config::DisplayMode::Borderless));

    void* ini = options_ini();
    const int v = ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(ini, nullptr, kSection, kKey, 0) : 0;
    g_selected = (v == static_cast<int>(config::DisplayMode::Borderless)) ? v : 0;

    if (void* screens = our_list(self, kScreenOffset)) fill_screen_list(screens);
    fill_pane_bar(self);
    LOG("menu: Graphics page opened, DisplayMode=%d, Screen=%d (%zu screens)", g_selected,
        g_screen_numbers.empty() ? 0 : g_screen_numbers[g_screen_selected], g_screen_numbers.size());
}

/// Greys the Draw Range list and label under a preset Graphics Detail Level, as the stock code does for its own rows
/// (its +0x4b10 does not know ours). The scroll pane sets them itself when it is open, so a row scrolled out stays inactive.
void apply_draw_lock(void* self) {
    const int draw = g_draw_list_id.load();
    if (!draw || options_pane_reassert_locks()) return;
    const bool on = detail_row_active(pane_detail_level(self));
    pane_set_item_active(pane_item_object(self, draw), on);
    pane_set_item_active(pane_item_object(self, draw + 1), on);
}

void __fastcall h_Refresh(void* self, void* edx) {
    o_Refresh(self, edx);
    if (void* list = our_list(self)) reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_selected);
    if (void* list = our_list(self, kScreenOffset)) {
        reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_screen_selected);
    }
    if (void* list = list_by_id(self, g_draw_list_id.load())) {
        reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_draw_selected);
    }
    if (void* list = list_by_id(self, g_air_list_id.load())) {
        reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_air_selected);
    }
    apply_draw_lock(self);
}

using GfxClick_t = void(__fastcall*)(void* page, void* edx, int item);
GfxClick_t o_GfxClick = nullptr;

/// A preset Graphics Detail Level sets Draw Range (Low and Normal Stock, High Far, Max Max). Customize leaves it as it is.
void __fastcall h_GfxClick(void* self, void* edx, int item) {
    o_GfxClick(self, edx, item);
    if (item != 4 || !g_draw_ready) return;
    const int level = pane_detail_level(self);
    const int want = draw_range_for_level(level);
    if (want >= 0) {
        if (void* list = list_by_id(self, g_draw_list_id.load())) {
            reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, want);
            if (g_draw_selected != want) {
                static const char* const kNames[] = {"Stock", "Far", "Max"};
                g_draw_selected = want;
                LOG("menu: detail level %d -> Draw Range %s", level, kNames[want]);
            }
        }
    }
    apply_draw_lock(self);
}

void __fastcall h_Changed(void* self, void* edx) {
    o_Changed(self, edx);
    if (void* list = our_list(self)) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel == 0 || sel == 1) g_selected = sel;
    }
    if (void* list = our_list(self, kScreenOffset)) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel >= 0 && sel < static_cast<int>(g_screen_numbers.size())) g_screen_selected = sel;
    }
    if (void* list = list_by_id(self, g_draw_list_id.load())) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel >= 0 && sel <= 2) g_draw_selected = sel;
    }
    if (void* list = list_by_id(self, g_air_list_id.load())) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel == 0 || sel == 1) g_air_selected = sel;
    }
}

// The page's resolution fields, saved by the stock Save as [GraphicsOptions] DisplayWidth/DisplayHeight. The exe
// reads them only at start-up, so a resolution change applies after a restart.
constexpr int kPageDisplayWidth = 0x10;
constexpr int kPageDisplayHeight = 0x14;

void __fastcall h_Exit(void* self, void* edx) {
    options_pane_close(self);
    if (g_draw_ready) {
        g_draw_ready = false;
        if (void* ini = options_ini()) {
            reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, kSection, L"DrawRange",
                                                                              g_draw_selected);
            LOG("menu: saved [GraphicsOptions] DrawRange=%d", g_draw_selected);
        }
        config::set_draw_range(static_cast<config::DrawRange>(g_draw_selected));
    }
    if (g_air_ready) {
        g_air_ready = false;
        if (void* ini = options_ini()) {
            reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, kSection, L"AircraftDrawRange",
                                                                              g_air_selected);
            LOG("menu: saved [GraphicsOptions] AircraftDrawRange=%d", g_air_selected);
        }
        config::set_aircraft_draw_range_extended(g_air_selected == 1);
    }
    // Write before the stock Exit (which saves the stock keys and tears the page down).
    if (g_list_id.load()) {
        const int screen = g_screen_numbers.empty() ? 0 : g_screen_numbers[g_screen_selected];
        // New Screen: match the game resolution to it (sharp picture from the next start; until then
        // DXGI scales the current resolution to the new monitor).
        RECT r;
        if (screen > 0 && screen != monitors::number_of_window(game_window()) && monitors::rect_of(screen, &r)) {
            auto* page = static_cast<BYTE*>(self);
            *reinterpret_cast<int*>(page + kPageDisplayWidth) = r.right - r.left;
            *reinterpret_cast<int*>(page + kPageDisplayHeight) = r.bottom - r.top;
            LOG("menu: game resolution set to %ldx%ld for Screen %d (applies after a restart)", r.right - r.left,
                r.bottom - r.top, screen);
        }
        if (void* ini = options_ini()) {
            auto write = reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva));
            write(ini, nullptr, kSection, kKey, g_selected);
            if (screen > 0) write(ini, nullptr, kSection, L"DisplayMonitor", screen);
            LOG("menu: saved [GraphicsOptions] DisplayMode=%d DisplayMonitor=%d", g_selected, screen);
        }
        const auto chosen = static_cast<config::DisplayMode>(g_selected);
        bool changed = false;
        if (chosen != config::display_mode()) {
            config::set_display_mode(chosen);
            changed = true;
        }
        if (screen > 0 && screen != config::display_monitor()) {
            config::set_display_monitor(screen);
            changed = true;
        }
        if (changed) request_display_mode_apply();  // applied on the window thread once this page has closed
    }
    o_Exit(self, edx);
    host_difficulty_host_refresh();
    aircraft_track_reevaluate();  // leaving an Options page: no aircraft exist; apply a changed Tacview setting
    pilot_twist_apply_setting();
    hud_clip_apply_setting();
}

// --- Controls sub-menu: Mouse Pointer. Options.ini [ControlOptions] MouseMode: 1 = match the Windows cursor
// (default), 0 = stock. List index 0 = match, 1 = stock.
// Pilot Twist: [ControlOptions] PilotTwist: 0 = Off (default), 1 = On. List index = value.

Init_t o_CtlInit = nullptr;
Method_t o_CtlRefresh = nullptr;
Method_t o_CtlChanged = nullptr;
Method_t o_CtlExit = nullptr;
using Click_t = void(__fastcall*)(void* page, void* edx, int item);
Click_t o_CtlClick = nullptr;
int g_mouse_selected = 0;  // list index (UI thread)
int g_twist_selected = 0;  // list index (UI thread)
bool g_twist_ready = false;  // Init filled the Pilot Twist list for this page instance; Exit writes only then
constexpr int kTwistOffset = 2;  // Pilot Twist list ID = Mouse Pointer list ID + 2

void* list_by_id(void* self, int id) {
    void* menu = *reinterpret_cast<void**>(static_cast<BYTE*>(self) + 4);
    if (!id || !menu) return nullptr;
    void* ctrl = nullptr;
    using GetItem_t = int(__fastcall*)(void*, void*, int, int, void**);
    reinterpret_cast<GetItem_t>(vtable_slot(menu, kMenuGetItem))(menu, nullptr, id, kItemTypeList, &ctrl);
    return ctrl;
}

void* twist_list(void* self) {
    const int id = g_mouse_list_id.load();
    return id ? list_by_id(self, id + kTwistOffset) : nullptr;
}

void __fastcall h_CtlInit(void* self, void* edx, int* a, int* b) {
    host_difficulty_restore("options");  // before the page loads and before the screen saves
    o_CtlInit(self, edx, a, b);
    void* list = list_by_id(self, g_mouse_list_id.load());
    if (!list) return;
    auto add = reinterpret_cast<AddItem_t>(vtable_slot(list, kListAddItem));
    add(list, nullptr, L"Match Windows cursor", 0);
    add(list, nullptr, L"Stock game pointer", 1);
    void* ini = options_ini();
    const int v = ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(
                            ini, nullptr, L"ControlOptions", L"MouseMode", static_cast<int>(config::MouseMode::Cursor))
                      : static_cast<int>(config::MouseMode::Cursor);
    g_mouse_selected = v == static_cast<int>(config::MouseMode::Stock) ? 1 : 0;

    int t = 0;
    if (void* twist = twist_list(self)) {
        auto add_twist = reinterpret_cast<AddItem_t>(vtable_slot(twist, kListAddItem));
        add_twist(twist, nullptr, L"Off", 0);
        add_twist(twist, nullptr, L"On", 1);
        t = ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(ini, nullptr, L"ControlOptions",
                                                                                L"PilotTwist", 0)
                : 0;
        g_twist_selected = t == 1 ? 1 : 0;
        g_twist_ready = true;
    }
    LOG("menu: Controls page opened, MouseMode=%d, PilotTwist=%d", v, t);
}

void __fastcall h_CtlRefresh(void* self, void* edx) {
    o_CtlRefresh(self, edx);
    if (void* list = list_by_id(self, g_mouse_list_id.load())) {
        reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_mouse_selected);
    }
    if (void* list = twist_list(self)) reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_twist_selected);
}

void __fastcall h_CtlChanged(void* self, void* edx) {
    o_CtlChanged(self, edx);
    if (void* list = list_by_id(self, g_mouse_list_id.load())) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel == 0 || sel == 1) g_mouse_selected = sel;
    }
    if (void* list = twist_list(self)) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel == 0 || sel == 1) g_twist_selected = sel;
    }
}

void __fastcall h_CtlClick(void* self, void* edx, int item) {
    const int mouse_id = g_mouse_list_id.load();
    if (mouse_id && item == mouse_id + 4) {
        if (mod_screen::recently_active()) return;
        if (head_tracking_open(self)) return;
    }
    o_CtlClick(self, edx, item);
}

void write_head_tracking(void* ini) {
    const auto write = reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva));
    const auto fov = config::head_fov();
    if (fov) {
        write(ini, nullptr, L"ControlOptions", L"HeadFovMin", fov->min_deg);
        write(ini, nullptr, L"ControlOptions", L"HeadFovDefault", fov->default_deg);
        write(ini, nullptr, L"ControlOptions", L"HeadFovMax", fov->max_deg);
        write(ini, nullptr, L"ControlOptions", L"HeadFovSpeed", fov->speed);
        write(ini, nullptr, L"ControlOptions", L"HeadFovDeadZone", fov->dead_zone);
    }
    const int angle = static_cast<int>(std::lround(config::pilot_twist_angle_peek()));
    const int lean = static_cast<int>(std::lround(config::pilot_twist_lean_peek()));
    write(ini, nullptr, L"ControlOptions", L"PilotTwistAngle", angle);
    write(ini, nullptr, L"ControlOptions", L"PilotTwistLean", lean);
    LOG("menu: saved head tracking settings (twist angle %d, lean %d%ls)", angle, lean, fov ? L", FOV" : L"");
}

void __fastcall h_CtlExit(void* self, void* edx) {
    if (g_mouse_list_id.load() && config::head_tracking_dirty()) {
        if (void* ini = options_ini()) {
            write_head_tracking(ini);
            config::clear_head_tracking_dirty();
        }
    }
    if (g_mouse_list_id.load()) {
        const auto mode = g_mouse_selected == 1 ? config::MouseMode::Stock : config::MouseMode::Cursor;
        if (void* ini = options_ini()) {
            reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, L"ControlOptions",
                                                                              L"MouseMode", static_cast<int>(mode));
            LOG("menu: saved [ControlOptions] MouseMode=%d", static_cast<int>(mode));
        }
        if (mode != config::mouse_mode()) {
            config::set_mouse_mode(mode);
            request_display_mode_apply();  // re-applies the mouse's cooperative level on the window thread
        }
    }
    if (g_twist_ready) {
        g_twist_ready = false;
        const bool on = g_twist_selected == 1;
        if (void* ini = options_ini()) {
            reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, L"ControlOptions",
                                                                              L"PilotTwist", on ? 1 : 0);
        }
        config::set_pilot_twist(on);  // logs a change
    }
    o_CtlExit(self, edx);
    host_difficulty_host_refresh();
    aircraft_track_reevaluate();  // as in h_Exit
    pilot_twist_apply_setting();  // in the menus: no view update is running
    hud_clip_apply_setting();
}

// --- Gameplay sub-menu: Tacview Recording. Options.ini [OtherOptions] TacviewRecording: 0 = Off (default), 1 = On.
// The key keeps its section from the earlier Other page, so saved settings carry over. List index = value.

Init_t o_GplInit = nullptr;
Method_t o_GplRefresh = nullptr;
Method_t o_GplChanged = nullptr;
Method_t o_GplExit = nullptr;
int g_tac_selected = 0;     // list index (UI thread)
int g_clip_selected = 1;    // HUD Clip list index (UI thread): 0 = Off, 1 = On
bool g_tac_ready = false;   // Init ran for this page instance; Exit writes only then

void __fastcall h_GplInit(void* self, void* edx, int* a, int* b) {
    host_difficulty_restore("options");  // before the page loads and before the screen saves
    o_GplInit(self, edx, a, b);
    g_smart_ready = false;
    void* list = list_by_id(self, g_tac_list_id.load());
    if (!list) return;
    auto add = reinterpret_cast<AddItem_t>(vtable_slot(list, kListAddItem));
    add(list, nullptr, L"Off", 0);
    add(list, nullptr, L"On", 1);
    void* ini = options_ini();
    const int v = ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(ini, nullptr, L"OtherOptions",
                                                                                      L"TacviewRecording", 0)
                      : 0;
    g_tac_selected = v == 1 ? 1 : 0;
    if (void* clip = g_hud_list_id.load() ? list_by_id(self, g_hud_list_id.load()) : nullptr) {
        add(clip, nullptr, L"Off", 0);
        add(clip, nullptr, L"On", 1);
    }
    const int c = ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(ini, nullptr, L"OtherOptions",
                                                                                      L"HudClip", 1)
                      : 1;
    g_clip_selected = c == 0 ? 0 : 1;
    int smart = 0;
    if (void* sl = g_smart_list_id.load() ? list_by_id(self, g_smart_list_id.load()) : nullptr) {
        add(sl, nullptr, L"Off", 0);
        add(sl, nullptr, L"On", 1);
        add(sl, nullptr, L"On, not up close", 2);
        smart = ini ? reinterpret_cast<IniReadInt_t>(at_rva(g_opts, kIniReadIntRva))(ini, nullptr, L"OtherOptions",
                                                                                     L"SmartScaling", 0)
                    : 0;
        g_smart_selected = smart >= 0 && smart <= 2 ? smart : 0;
        g_smart_ready = true;
    }
    g_tac_ready = true;
    fill_pane_bar(self, true);
    LOG("menu: Gameplay page opened, TacviewRecording=%d HudClip=%d SmartScaling=%d", v, c, smart);
}

void __fastcall h_GplRefresh(void* self, void* edx) {
    o_GplRefresh(self, edx);
    if (void* list = list_by_id(self, g_tac_list_id.load())) {
        reinterpret_cast<SetSel_t>(vtable_slot(list, kListSetSel))(list, nullptr, g_tac_selected);
    }
    if (void* clip = g_hud_list_id.load() ? list_by_id(self, g_hud_list_id.load()) : nullptr) {
        reinterpret_cast<SetSel_t>(vtable_slot(clip, kListSetSel))(clip, nullptr, g_clip_selected);
    }
    if (void* sl = g_smart_list_id.load() ? list_by_id(self, g_smart_list_id.load()) : nullptr) {
        reinterpret_cast<SetSel_t>(vtable_slot(sl, kListSetSel))(sl, nullptr, g_smart_selected);
    }
}

void __fastcall h_GplChanged(void* self, void* edx) {
    o_GplChanged(self, edx);
    if (void* list = list_by_id(self, g_tac_list_id.load())) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(list, kListGetSel))(list, nullptr);
        if (sel == 0 || sel == 1) g_tac_selected = sel;
    }
    if (void* clip = g_hud_list_id.load() ? list_by_id(self, g_hud_list_id.load()) : nullptr) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(clip, kListGetSel))(clip, nullptr);
        if (sel == 0 || sel == 1) g_clip_selected = sel;
    }
    if (void* sl = g_smart_list_id.load() ? list_by_id(self, g_smart_list_id.load()) : nullptr) {
        const int sel = reinterpret_cast<GetSel_t>(vtable_slot(sl, kListGetSel))(sl, nullptr);
        if (sel >= 0 && sel <= 2) g_smart_selected = sel;
    }
}

void __fastcall h_GplExit(void* self, void* edx) {
    options_pane_close(self);
    if (g_tac_list_id.load() && g_tac_ready) {
        g_tac_ready = false;
        const bool on = g_tac_selected == 1;
        if (void* ini = options_ini()) {
            reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, L"OtherOptions",
                                                                              L"TacviewRecording", on ? 1 : 0);
        }
        if ((on ? 1 : 0) != config::tacview_recording_peek()) LOG("menu: Tacview Recording set to %s", on ? "On" : "Off");
        config::set_tacview_recording(on);

        const bool clip_on = g_clip_selected == 1;
        if (void* ini = options_ini()) {
            reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, L"OtherOptions", L"HudClip",
                                                                              clip_on ? 1 : 0);
        }
        if ((clip_on ? 1 : 0) != config::hud_clip_peek()) LOG("menu: HUD Clip set to %s", clip_on ? "On" : "Off");
        config::set_hud_clip(clip_on);

        if (g_smart_ready) {
            g_smart_ready = false;
            if (void* ini = options_ini()) {
                reinterpret_cast<IniWriteInt_t>(at_rva(g_opts, kIniWriteIntRva))(ini, nullptr, L"OtherOptions",
                                                                                  L"SmartScaling", g_smart_selected);
            }
            config::set_smart_scaling(static_cast<hooks::smart::Mode>(g_smart_selected));
        }
    }
    o_GplExit(self, edx);
    host_difficulty_host_refresh();  // the host's difficulty keys were just saved
    aircraft_track_reevaluate();  // after config is updated: installs or removes the aircraft/weapon hooks
    pilot_twist_apply_setting();
    hud_clip_apply_setting();
}

SRWLOCK g_opts_lock = SRWLOCK_INIT;

using GetText_t = const wchar_t*(__fastcall*)(void*, void*, const wchar_t*, const wchar_t*);
using CopyText_t = int(__fastcall*)(void*, void*, const wchar_t*, const wchar_t*, wchar_t*, size_t);
GetText_t o_GetText = nullptr;
CopyText_t o_CopyText = nullptr;
std::atomic<bool> g_text_done{false};

const wchar_t* our_text(const wchar_t* key) {
    if (!key) return nullptr;
    if (wcscmp(key, kHintKey) == 0) return kHintText;
    if (wcscmp(key, kDrawRangeHintKey) == 0) return L"Stock, Far or Max: towns, trees and objects stay visible further. Applies from the next flight.";
    if (wcscmp(key, kTacviewLabelKey) == 0) return L"Tacview Recording";
    if (wcscmp(key, kTacviewInfoKey) == 0) return L"Record every flight to a Tacview file in Saved Games.";
    if (wcscmp(key, kHudClipLabelKey) == 0) return L"HUD Clip";
    if (wcscmp(key, kHudClipInfoKey) == 0) return L"Show HUD symbols and the gunsight only on the HUD glass.";
    if (wcscmp(key, kAircraftRangeHintKey) == 0) {
        return L"Extended: other aircraft are drawn out to 40 km, at their true size. Works best with Smart Scaling. Applies when you leave Options.";
    }
    if (wcscmp(key, kSmartScalingLabelKey) == 0) return L"Smart Scaling";
    if (wcscmp(key, kSmartScalingInfoKey) == 0) {
        return L"Distant aircraft are drawn larger, as easy to see as in real life (Sanpat v2, from Serfoss 2003). Not up close: no change inside 1 km. Works best with Aircraft Draw Range Extended.";
    }
    if (const wchar_t* t = head_tracking_text(key)) return t;
    if (wcscmp(key, L"TXT_LAZY_SCREEN_INFO") == 0) return L"Select the monitor to display the game on.";
    // The host's Done button on the brief shares the Ready button's items: its tooltip is the hangar Done one.
    if (wcscmp(key, L"TXT_LAZY_BRIEF_READY_INFO") == 0 && net_session_role() == NetRole::Host) return lobby_text(L"TXT_LAZY_LOBBY_DONE_INFO");
    if (wcsncmp(key, L"TXT_LAZY_LOBBY_", 15) == 0 || wcsncmp(key, L"TXT_LAZY_BRIEF_", 15) == 0) {
        for (const LobbyText& t : kLobbyTexts) {
            if (wcscmp(key, t.key) == 0) return t.text;
        }
    }
    if (wcscmp(key, L"TXT_LAZY_PILOT_TWIST_INFO") == 0) return L"Looking far behind turns the view further and leans a little.";
    // ~70 characters, like the longer stock hints; one line.
    if (wcscmp(key, L"TXT_LAZY_MOUSE_INFO") == 0) return L"Match Windows puts the game's pointer exactly on the Windows cursor.";
    return nullptr;
}

void* g_text_self = nullptr;  // the text service object the game last called GetText on (menu thread)

/// <summary>The stock connect screen's text for a stock key our connect text file leaves out: read from the game's own file, copied (the file is
/// released at once) and kept, so the pointer stays valid. Null if the game has no such text.</summary>
const wchar_t* connect_stock_text(void* self, void* edx, const wchar_t* stock_file, const wchar_t* key) {
    static std::map<std::wstring, std::wstring> cache;
    if (auto it = cache.find(key); it != cache.end()) return it->second.c_str();
    const bool loaded = game_text_file(stock_file, true);
    const wchar_t* t = o_GetText(self, edx, stock_file, key);
    if (t && wcscmp(t, key) != 0 && *t) t = cache.emplace(key, t).first->second.c_str();
    else t = nullptr;
    if (loaded) game_text_file(stock_file, false);
    return t;
}

const wchar_t* __fastcall h_GetText(void* self, void* edx, const wchar_t* file, const wchar_t* key) {
    g_text_self = self;
    if (const wchar_t* t = our_text(key)) return t;
    if (const wchar_t* stock = connect_stock_text_file(file, key)) {
        if (const wchar_t* t = connect_stock_text(self, edx, stock, key)) return t;
    }
    return o_GetText(self, edx, file, key);
}

int __fastcall h_CopyText(void* self, void* edx, const wchar_t* file, const wchar_t* key, wchar_t* buf, size_t n) {
    if (const wchar_t* t = our_text(key); t && buf && n) {
        wcsncpy_s(buf, n, t, _TRUNCATE);
        return 1;
    }
    if (const wchar_t* stock = connect_stock_text_file(file, key); stock && buf && n) {
        if (const wchar_t* t = connect_stock_text(self, edx, stock, key)) {
            wcsncpy_s(buf, n, t, _TRUNCATE);
            return 1;
        }
    }
    return o_CopyText(self, edx, file, key, buf, n);
}

void hook_text_service() {
    if (g_text_done.load()) return;
    HMODULE text = GetModuleHandleW(L"TextUSEnglish.dll");
    if (!text || g_text_done.exchange(true)) return;
    if (!is_expected_build(text, kTextTimestamp, kTextImageSize, "TextUSEnglish.dll")) {
        LOG("menu: Display Mode hint will show its key (text DLL not recognised)");
        return;
    }
    create_and_enable(at_rva(text, kGetTextRva), reinterpret_cast<void*>(&h_GetText), reinterpret_cast<void**>(&o_GetText),
                      "TextUSEnglish GetText");
    create_and_enable(at_rva(text, kCopyTextRva), reinterpret_cast<void*>(&h_CopyText),
                      reinterpret_cast<void**>(&o_CopyText), "TextUSEnglish CopyText");
}

void hook_options_screen(HMODULE opts) {
    options_pane_install_frame_hook();
    create_and_enable(at_rva(opts, kGfxInitRva), reinterpret_cast<void*>(&h_Init), reinterpret_cast<void**>(&o_Init),
                      "OptionsScreen Graphics Init");
    create_and_enable(at_rva(opts, kGfxRefreshRva), reinterpret_cast<void*>(&h_Refresh),
                      reinterpret_cast<void**>(&o_Refresh), "OptionsScreen Graphics Refresh");
    create_and_enable(at_rva(opts, kGfxChangedRva), reinterpret_cast<void*>(&h_Changed),
                      reinterpret_cast<void**>(&o_Changed), "OptionsScreen Graphics Changed");
    create_and_enable(at_rva(opts, kGfxExitRva), reinterpret_cast<void*>(&h_Exit), reinterpret_cast<void**>(&o_Exit),
                      "OptionsScreen Graphics Exit");
    create_and_enable(at_rva(opts, kGfxClickRva), reinterpret_cast<void*>(&h_GfxClick),
                      reinterpret_cast<void**>(&o_GfxClick), "OptionsScreen Graphics Click");
    create_and_enable(at_rva(opts, kCtlInitRva), reinterpret_cast<void*>(&h_CtlInit),
                      reinterpret_cast<void**>(&o_CtlInit), "OptionsScreen Controls Init");
    create_and_enable(at_rva(opts, kCtlRefreshRva), reinterpret_cast<void*>(&h_CtlRefresh),
                      reinterpret_cast<void**>(&o_CtlRefresh), "OptionsScreen Controls Refresh");
    create_and_enable(at_rva(opts, kCtlChangedRva), reinterpret_cast<void*>(&h_CtlChanged),
                      reinterpret_cast<void**>(&o_CtlChanged), "OptionsScreen Controls Changed");
    create_and_enable(at_rva(opts, kCtlExitRva), reinterpret_cast<void*>(&h_CtlExit),
                      reinterpret_cast<void**>(&o_CtlExit), "OptionsScreen Controls Exit");
    create_and_enable(at_rva(opts, kCtlClickRva), reinterpret_cast<void*>(&h_CtlClick),
                      reinterpret_cast<void**>(&o_CtlClick), "OptionsScreen Controls Click");
    create_and_enable(at_rva(opts, kGplInitRva), reinterpret_cast<void*>(&h_GplInit),
                      reinterpret_cast<void**>(&o_GplInit), "OptionsScreen Gameplay Init");
    create_and_enable(at_rva(opts, kGplRefreshRva), reinterpret_cast<void*>(&h_GplRefresh),
                      reinterpret_cast<void**>(&o_GplRefresh), "OptionsScreen Gameplay Refresh");
    create_and_enable(at_rva(opts, kGplChangedRva), reinterpret_cast<void*>(&h_GplChanged),
                      reinterpret_cast<void**>(&o_GplChanged), "OptionsScreen Gameplay Changed");
    create_and_enable(at_rva(opts, kGplExitRva), reinterpret_cast<void*>(&h_GplExit),
                      reinterpret_cast<void**>(&o_GplExit), "OptionsScreen Gameplay Exit");
}

// Removes the 14 OptionsScreen hooks at this base; entries that don't exist are fine.
void remove_options_hooks(HMODULE base) {
    for (DWORD rva : {kGfxInitRva, kGfxRefreshRva, kGfxChangedRva, kGfxExitRva, kGfxClickRva, kCtlInitRva, kCtlRefreshRva,
                      kCtlChangedRva, kCtlExitRva, kCtlClickRva, kGplInitRva, kGplRefreshRva, kGplChangedRva, kGplExitRva}) {
        MH_STATUS s = MH_RemoveHook(at_rva(base, rva));
        (void)s;  // MH_ERROR_NOT_CREATED is expected
    }
}

bool g_path_too_long = false;  // set by old_opts_still_loaded when the module path was truncated

// True if base is still the loaded OptionsScreen.dll image (not freed, not replaced by another DLL).
bool old_opts_still_loaded(HMODULE base) {
    g_path_too_long = false;
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(base), &h) ||
        h != base) {
        return false;
    }
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(base, path, MAX_PATH);
    static constexpr wchar_t kName[] = L"\\OptionsScreen.dll";
    constexpr DWORD kLen = static_cast<DWORD>(_countof(kName) - 1);
    if (n >= MAX_PATH) {
        // Truncated: the name can't be verified, so don't touch that image.
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG("menu: OptionsScreen.dll path too long to verify; dropping its hooks without restoring");
        }
        g_path_too_long = true;
        return false;
    }
    if (n < kLen) return false;
    return CompareStringOrdinal(path + n - kLen, static_cast<int>(kLen), kName, static_cast<int>(kLen), TRUE) ==
           CSTR_EQUAL;
}

}  // namespace

bool game_text_file(const wchar_t* file, bool load) {
    if (!g_text_self || !file) return false;
    using File_t = int(__fastcall*)(void*, void*, const wchar_t*);
    __try {
        void* const* vt = *static_cast<void* const* const*>(g_text_self);
        reinterpret_cast<File_t>(vt[load ? 0 : 1])(g_text_self, nullptr, file);  // slot 0 loads a .str, slot 1 (+0x04) releases it
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const wchar_t* game_text(const wchar_t* file, const wchar_t* key) {
    if (!o_GetText || !g_text_self || !file || !key) return nullptr;
    const wchar_t* t = o_GetText(g_text_self, nullptr, file, key);
    return !t || wcscmp(t, key) == 0 ? nullptr : t;
}

int lobby_hangar_return_item() { return g_hangar_return.load(); }
int lobby_debrief_return_item() { return g_debrief_return.load(); }
void lobby_debrief_closed() { g_debrief_return = 0; }

bool pane_graphics_layout(int& bar_id, std::vector<pane::Line>& lines) {
    std::lock_guard<std::mutex> lock(g_pane_mutex);
    bar_id = g_pane.bar_id;
    lines = g_pane.lines;
    return !lines.empty();
}

bool install_menu_hooks() {
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!is_expected_build(exe, kExeTimestamp, kExeImageSize, "StrikeFighters2.exe")) return false;
    // Created here, enabled with MH_ALL_HOOKS by DllMain.
    bool ok = MH_CreateHook(at_rva(exe, kFileOpenRva), reinterpret_cast<void*>(&h_FileOpen),
                            reinterpret_cast<void**>(&o_FileOpen)) == MH_OK;
    ok &= MH_CreateHook(at_rva(exe, kFileCloseRva), reinterpret_cast<void*>(&h_FileClose),
                        reinterpret_cast<void**>(&o_FileClose)) == MH_OK;
    ok &= MH_CreateHook(at_rva(exe, kFileReadRva), reinterpret_cast<void*>(&h_FileRead),
                        reinterpret_cast<void**>(&o_FileRead)) == MH_OK;
    LOG("menu: file service hooks %s", ok ? "created" : "FAILED");
    install_head_tracking_popup();
    install_lobby_popups();
    return ok;
}

void menu_on_modules_loaded() {
    // MenuSystem loads OptionsScreen.dll when the Options screen opens and frees it when it closes,
    // so every load is a fresh, unpatched image (possibly at the same address). Re-hook whenever
    // the loaded image does not carry our patch.
    hook_text_service();  // TextUSEnglish.dll stays loaded; hooked once
    HMODULE opts = GetModuleHandleW(L"OptionsScreen.dll");
    if (!opts) return;
    auto* init = static_cast<const BYTE*>(at_rva(opts, kGfxInitRva));
    if (opts == g_opts && *init == 0xE9) return;  // already hooked (MinHook writes a JMP rel32)

    AcquireSRWLockExclusive(&g_opts_lock);
    if (!(opts == g_opts && *init == 0xE9)) {
        // Verify the new image first: every MH_RemoveHook below restores original bytes, which is
        // only safe on an OptionsScreen.dll of the build we analysed.
        const bool build_ok = is_expected_build(opts, kOptsTimestamp, kOptsImageSize, "OptionsScreen.dll");
        if (g_opts) {
            // Forget the hooks on the previous image. MinHook restores the original bytes on removal,
            // so only do that while the old base is still our OptionsScreen.dll; otherwise those
            // bytes would be written into whatever is mapped there now.
            if (build_ok && old_opts_still_loaded(g_opts)) {
                remove_options_hooks(g_opts);
            } else if (!build_ok) {
                LOG("menu: new OptionsScreen.dll image unverified; not removing any hooks");
            } else if (!g_path_too_long) {
                LOG("menu: old OptionsScreen.dll image gone, dropping its hooks without restoring");
            }
            g_opts = nullptr;
        }
        if (build_ok) {
            // A previous load at this base may have left entries in MinHook (its image was freed while
            // they were registered); remove them so MH_CreateHook doesn't fail with ALREADY_CREATED.
            // Safe: this is a verified OptionsScreen.dll, so the restored bytes are identical.
            remove_options_hooks(opts);
            g_opts = opts;
            hook_options_screen(opts);
        }
    }
    ReleaseSRWLockExclusive(&g_opts_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
