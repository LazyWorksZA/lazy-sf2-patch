#pragma once
// The lobby archive's screens (connect, host, join): each screen file and its text file, written from the lobby layout (LazySF2Lobby.ini) and our own
// text table at build time (tools/lobbycat), packed into Menu\LazySF2PatchLobby.cat. Pure text work, no game calls, unit tested.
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

/// <summary>A screen the archive carries: its section in the lobby layout, its file name in the archive (the game finds a screen's file by
/// the screen's name) and its text file.</summary>
struct CatScreen {
    const wchar_t* screen;
    const wchar_t* ini_file;
    const wchar_t* text_file;
};
inline constexpr CatScreen kCatScreens[] = {
    {kLobbyScreen, L"NetworkConnectScreen.INI", kConnectTextFile},
    {kLobbyHostScreen, L"LazyLobbyHostScreen.INI", kHostTextFile},
    {kLobbyJoinScreen, L"LazyLobbyJoinScreen.INI", kJoinTextFile},
};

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
};

/// <summary>Keys the game answers from its global text table, so our text file leaves them out.</summary>
bool is_global_menu_key(const char* key);

/// <summary>A screen's ini for the archive, from the prepared layout text (lobby_ini_prepare): the screen's section with MenuCodeDLL and
/// `text_file` set, its items in their order, and the styles and animations they name. False, `*why` set, if a section is missing.</summary>
bool screen_ini(const std::wstring& layout, const wchar_t* screen, const wchar_t* text_file, std::wstring& out, std::wstring* why);

/// <summary>The text keys (TextStringID, InfoTextStringID, DefaultTextStringID) of the ini, each once, in file order.</summary>
std::vector<std::string> screen_keys(const std::wstring& ini);

/// <summary>The text file in stock form (u32 value bytes, u32 count, 32-byte key slots, NUL-ended 8-bit values) for the keys, minus the global ones.
/// False, `*why` set, if a key has no text, a key is over 31 characters or a text is not ASCII.</summary>
bool screen_str(const std::vector<std::string>& keys, std::string& out, std::wstring* why);

/// <summary>Removes the archive's screens (kCatScreens) and the items only they use from MenuSystem.ini text built from the layout.</summary>
void strip_archive_screens(std::wstring& text);

}  // namespace LazyWorks::SF2Patch::hooks
