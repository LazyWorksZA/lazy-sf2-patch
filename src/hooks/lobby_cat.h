#pragma once
// The lobby archive's screens (connect, host, join, briefing and its two popups): each screen file and its text file, written from the lobby layout
// (LazySF2Lobby.ini), the popups' text (LazySF2LobbyPopups.ini) and our own text table at build time (tools/lobbycat), packed into Menu\LazySF2PatchLobby.cat. Pure text work, no game calls, unit tested.
// See lazy-sf2-recon: issues/netcode-dll/spec.md (our own archive).
#include <string>
#include <vector>

#include "hooks/lobby_splice.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>MenuCodeDLL of the archive's screens until the menu code moves into the netcode DLL: the proxy, one level up from Menu.</summary>
inline constexpr wchar_t kConnectMenuCode[] = L"..\\winmm.dll";
/// <summary>Each screen's own text file (a screen reads one text file; the stock NetworkConnectScreen.str is not used).</summary>
inline constexpr wchar_t kConnectTextFile[] = L"LazySF2PatchConnect.str";
inline constexpr wchar_t kHostTextFile[] = L"LazySF2PatchHost.str";
inline constexpr wchar_t kJoinTextFile[] = L"LazySF2PatchJoin.str";
inline constexpr wchar_t kBriefTextFile[] = L"LazySF2PatchBrief.str";
inline constexpr wchar_t kBriefHostTextFile[] = L"LazySF2PatchBriefHost.str";
inline constexpr wchar_t kBriefEditTextFile[] = L"LazySF2PatchBriefEdit.str";
inline constexpr wchar_t kBriefChangesTextFile[] = L"LazySF2PatchBriefChanges.str";
inline constexpr wchar_t kHangarTextFile[] = L"LazySF2PatchHangar.str";
inline constexpr wchar_t kHostDoneTextFile[] = L"LazySF2PatchHostDone.str";
inline constexpr wchar_t kDebriefHostTextFile[] = L"LazySF2PatchDebriefHost.str";
inline constexpr wchar_t kDebriefJoinTextFile[] = L"LazySF2PatchDebriefJoin.str";
/// <summary>MenuCodeDLL of the lobby's Debrief: the stock Debrief's own menu code (a stub that asks the mission control for the handler).</summary>
inline constexpr wchar_t kDebriefMenuCode[] = L"DebriefScreen";
/// <summary>MenuCodeDLL of the lobby's Hangar: the stock Hangar's own menu code (it fills the summary and starts or leaves by fixed item numbers).</summary>
inline constexpr wchar_t kHangarMenuCode[] = L"HangarScreen";
/// <summary>MenuCodeDLL, text file and screen file of the stock Loadout, which the lobby's Loadout uses by name (it has no text of its own).</summary>
inline constexpr wchar_t kLoadoutMenuCode[] = L"LoadoutScreen";
inline constexpr wchar_t kLoadoutTextFile[] = L"LoadoutScreen.str";
inline constexpr wchar_t kLoadoutStockIni[] = L"LoadoutScreen.ini";
/// <summary>The same for the host's Single Mission: the stock screen's menu code, text file and screen file.</summary>
inline constexpr wchar_t kSingleMissionMenuCode[] = L"SingleMissionScreen";
inline constexpr wchar_t kSingleMissionTextFile[] = L"SingleMissionScreen.str";
inline constexpr wchar_t kSingleMissionStockIni[] = L"SingleMissionScreen.ini";

/// <summary>A screen the archive carries: its section in the lobby layout (or, for a popup, in the popups' text), its file name in the archive
/// (the game finds a screen's file by the screen's name), its text file, and the stock include files besides the shared styles that its
/// items' animations come from (null-ended). `source` is the layout section the screen is written from when that is not its own name (an
/// alias of another screen), `menu_code` replaces the default MenuCodeDLL, and `sections` are plain layout sections (no items) the
/// screen's file carries besides its items (null-ended). A section named "Header.Suffix" is written as [Header]. `stock_ini` names a stock
/// screen file the screen includes (after its own sections): items whose section the layout lacks are that file's own, the text file is the
/// stock one and the archive carries no .STR for it.</summary>
struct CatScreen {
    const wchar_t* screen;
    const wchar_t* ini_file;
    const wchar_t* text_file;
    bool popup;
    const wchar_t* includes[8];
    const wchar_t* source;
    const wchar_t* menu_code;
    const wchar_t* sections[4];
    const wchar_t* stock_ini = nullptr;
    /// <summary>When set, every `=key_from` value in the generated file reads `key_to` instead (the host's brief names its own tooltip key).</summary>
    const wchar_t* key_from = nullptr;
    const wchar_t* key_to = nullptr;
};
inline constexpr CatScreen kCatScreens[] = {
    {kLobbyScreen, L"NetworkConnectScreen.INI", kConnectTextFile, false, {}},
    {kLobbyHostScreen, L"LazyLobbyHostScreen.INI", kHostTextFile, false, {}},
    {kLobbyJoinScreen, L"LazyLobbyJoinScreen.INI", kJoinTextFile, false, {}},
    {kLobbyBriefScreen,
     L"LazyLobbyBriefScreen.INI",
     kBriefTextFile,
     false,
     {L"menu_new_wp_button.ini", L"menu_delete_button.ini", L"menu_edit_button.ini", L"menu_prev_button.ini", L"menu_next_button.ini",
      L"menu_zoom_in_button.ini", L"menu_zoom_out_button.ini"}},
    {kLobbyBriefPopup, L"LazyLobbyBriefPopup.INI", kBriefEditTextFile, true, {L"menu_close_button.ini", L"menu_accept_button.ini"}},
    {kLobbyBriefChanges, L"LazyLobbyBriefChanges.INI", kBriefChangesTextFile, true, {L"menu_close_button.ini"}},
    {kLobbyHangarScreen, L"LazyLobbyHangarScreen.INI", kHangarTextFile, false, {L"TitleTextSetting.ini"}, nullptr, kHangarMenuCode, {L"SummaryText"}},
    {kLobbyHostDoneScreen, L"LazyLobbyHostDoneScreen.INI", kHostDoneTextFile, false, {}, kLobbyHostScreen},
    {kLobbyDebriefHostScreen, L"LazyLobbyDebriefHostScreen.INI", kDebriefHostTextFile, false,
     {L"TitleTextSetting.ini", L"menu_save_button.ini", L"menu_delete_button.ini"}, nullptr, kDebriefMenuCode,
     {L"DebriefText", L"RosterText", L"Navigation.Host"}},
    {kLobbyDebriefJoinScreen, L"LazyLobbyDebriefJoinScreen.INI", kDebriefJoinTextFile, false,
     {L"TitleTextSetting.ini", L"menu_save_button.ini", L"menu_delete_button.ini"}, kLobbyDebriefHostScreen, kDebriefMenuCode,
     {L"DebriefText", L"RosterText", L"Navigation.Join"}},
    {kLobbyLoadoutScreen, L"LazyLobbyLoadoutScreen.INI", kLoadoutTextFile, false, {}, nullptr, kLoadoutMenuCode, {}, kLoadoutStockIni},
    {kLobbySingleMissionScreen, L"LazyLobbySingleMissionScreen.INI", kSingleMissionTextFile, false, {}, nullptr, kSingleMissionMenuCode, {},
     kSingleMissionStockIni},
    {kLobbyBriefHostScreen,
     L"LazyLobbyBriefHostScreen.INI",
     kBriefHostTextFile,
     false,
     {L"menu_new_wp_button.ini", L"menu_delete_button.ini", L"menu_edit_button.ini", L"menu_prev_button.ini", L"menu_next_button.ini",
      L"menu_zoom_in_button.ini", L"menu_zoom_out_button.ini"},
     kLobbyBriefScreen,
     nullptr,
     {},
     nullptr,
     L"TXT_LAZY_BRIEF_READY_INFO",
     L"TXT_LAZY_BRIEF_DONE_INFO"},
};

/// <summary>The screens that are another screen's alias: the lobby menu code runs the step the alias stands for when it opens under that name.</summary>
enum class LobbyAlias { None, HostDone };
/// <summary>Which alias a screen name (as the menu system opened it, any case) is; None for any other name or null.</summary>
LobbyAlias lobby_alias_of(const wchar_t* name);

/// <summary>The screen the lobby's flight Debrief opens as: our host or pilot Debrief when `name` (any case) is the stock "DebriefScreen" and a
/// lobby session is open; null for any other name or outside a session (the stock Debrief stays).</summary>
const wchar_t* lobby_debrief_screen(const wchar_t* name, bool in_session, bool host);

/// <summary>The host's Single Mission as the stock "SingleMissionScreen" open turns into it: our screen when `name` (any case) is the stock name and
/// this process hosts a lobby; null for any other name, a joined pilot, no session or our own name (the stock screen stays).</summary>
const wchar_t* lobby_single_mission_screen(const wchar_t* name, bool in_session, bool host);

/// <summary>Our wording for the stock-named keys the archive's screens use. Keys that live in the game's global text table are not listed.</summary>
struct ConnectStockText {
    const char* key;
    const char* text;
};
inline constexpr ConnectStockText kConnectStockTexts[] = {
    {"TXT_MENU_MULTIPLAYER_TITLE", "MULTIPLAYER"},
    {"TXT_MENU_HOST", "Host"},
    {"TXT_MENU_HOST_INFO", "Host a game for other pilots."},
    {"TXT_MENU_JOIN", "Join"},
    {"TXT_MENU_TYPE_MISSION", "Co-op Mission"},
    {"TXT_MENU_CALLSIGNTEXT", "Callsign"},
    {"TXT_MENU_ADDRESS_TEXT", "Address"},
    {"TXT_MENU_TCPIP_INFO", "Type in the TCP/IP address of the host."},
    {"TXT_MENU_LOADOUT", "Loadout"},
    {"TXT_MENU_LOADOUT_INFO", "Change the aircraft's loadout."},
    {"TXT_MENU_PLANNINGMAP", "Map"},
    {"TXT_MENU_PLANNINGMAP_INFO", "Look at the mission's planning map."},
    {"TXT_MENU_PILOTROSTER", "Roster"},
    {"TXT_MENU_PILOTROSTER_INFO", "Look at the pilot roster."},
    {"TXT_MENU_EXIT", "Exit"},
};

/// <summary>Keys the game answers from its global text table, so our text file leaves them out.</summary>
bool is_global_menu_key(const char* key);

/// <summary>A screen's ini for the archive, from the prepared layout text (lobby_ini_prepare): the screen's section with MenuCodeDLL and
/// `text_file` set, its items in their order, and the styles and animations they name. False, `*why` set, if a section is missing.</summary>
bool screen_ini(const std::wstring& layout, const wchar_t* screen, const wchar_t* text_file, std::wstring& out, std::wstring* why,
                const wchar_t* const* extra_includes = nullptr);

/// <summary>The archive's file of one screen: screen_ini from the layout, or from the popups' text (lobby_popups_ini) for a popup, with the
/// screen's own extra includes.</summary>
bool cat_screen_ini(const std::wstring& layout, const CatScreen& screen, std::wstring& out, std::wstring* why);

/// <summary>The text keys (TextStringID, InfoTextStringID, DefaultTextStringID) of the ini, each once, in file order.</summary>
std::vector<std::string> screen_keys(const std::wstring& ini);

/// <summary>The text file in stock form (u32 value bytes, u32 count, 32-byte key slots, NUL-ended 8-bit values) for the keys, minus the global ones.
/// False, `*why` set, if a key has no text, a key is over 31 characters or a text is not ASCII.</summary>
bool screen_str(const std::vector<std::string>& keys, std::string& out, std::wstring* why);

}  // namespace LazyWorks::SF2Patch::hooks
