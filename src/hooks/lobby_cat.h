#pragma once
// The lobby archive's connect screen: the screen file and its text file, written from the lobby layout (LazySF2Lobby.ini) and our own
// text table at build time (tools/lobbycat), packed into Menu\LazySF2PatchLobby.cat. Pure text work, no game calls, unit tested.
// See lazy-sf2-recon: issues/netcode-dll/spec.md (our own archive).
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>MenuCodeDLL of the archive's screens until the menu code moves into the netcode DLL: the proxy, one level up from Menu.</summary>
inline constexpr wchar_t kConnectMenuCode[] = L"..\\winmm.dll";
/// <summary>The connect screen's own text file (not the stock NetworkConnectScreen.str, which the host and join screens still read).</summary>
inline constexpr wchar_t kConnectTextFile[] = L"LazySF2PatchConnect.str";

/// <summary>Keys the game answers from its global text table (every stock TXT_MENU_ key, as in 1.3, where only TXT_LAZY_ keys came from us), so our text file leaves them out.</summary>
bool is_global_menu_key(const char* key);

/// <summary>The game's own text file for the stock connect screen: the stock keys our text file leaves out are answered from it at run time, so the
/// wording is the game's and none of it is in this repository. Null unless `file` is our connect text file and `key` is a stock TXT_MENU_ key.</summary>
const wchar_t* connect_stock_text_file(const wchar_t* file, const wchar_t* key);

/// <summary>The connect screen's ini for the archive, from the prepared layout text (lobby_ini_prepare): the [NetworkConnectScreen] section
/// with MenuCodeDLL and TextFilename set, its items, and the styles and animations they name. False, `*why` set, if a section is missing.</summary>
bool connect_screen_ini(const std::wstring& layout, std::wstring& out, std::wstring* why);

/// <summary>The text keys (TextStringID, InfoTextStringID, DefaultTextStringID) of the ini, each once, in file order.</summary>
std::vector<std::string> connect_screen_keys(const std::wstring& ini);

/// <summary>The text file in stock form (u32 value bytes, u32 count, 32-byte key slots, NUL-ended 8-bit values) for the keys, minus the global ones.
/// False, `*why` set, if a key has no text, a key is over 31 characters or a text is not ASCII.</summary>
bool connect_screen_str(const std::vector<std::string>& keys, std::string& out, std::wstring* why);

/// <summary>Removes the connect screen and the items only it uses from MenuSystem.ini text built from the layout (the archive carries them).</summary>
void strip_connect_screen(std::wstring& text);

}  // namespace LazyWorks::SF2Patch::hooks
