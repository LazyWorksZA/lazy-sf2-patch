// Multiplayer lobby screens (connect, host, join): this DLL is their menu code (MenuCodeDLL in the spliced
// MenuSystem.ini), so the menu system calls InitMenuCode/ExitMenuCode here and drives our handler like a stock
// screen's. The last address is kept in Options.ini [OtherOptions] LobbyAddress, through the game's own Options.ini
// object. See lazy-sf2-recon: recon-notes §28.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "acmi/ini.h"
#include "config.h"
#include "hooks/hook_util.h"
#include "hooks/brief_v2_state.h"
#include "hooks/hooks.h"
#include "hooks/lobby_geometry.h"
#include "hooks/lobby_logic.h"
#include "hooks/lobby_menu.h"
#include "hooks/lobby_picker.h"
#include "hooks/lobby_splice.h"
#include "hooks/mission_content.h"
#include "hooks/popup_request.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
constexpr DWORD kOptObjectRva = 0x3ce28;     // the OPT service object (shared Options.ini)
constexpr DWORD kOptVtableRva = 0x31c1c;
constexpr DWORD kIniGetStringRva = 0x11d20;  // ini GetString(section, key, default, out, size, mode)
constexpr DWORD kIniSetStringRva = 0x117d0;  // ini SetString(section, key, value)
constexpr int kOptAcquire = 0x08 / 4;        // bool Acquire(ini** out)
constexpr int kOptRelease = 0x0c / 4;        // void Release(ini** p)
constexpr int kOptReleaseSave = 0x10 / 4;    // int Release(ini** p), writing Options.ini first

constexpr DWORD kMnuTimestamp = 0x51d21fc1, kMnuImageSize = 0x41000;  // Core\MenuSystem.dll
constexpr DWORD kMnuVtableRva = 0x30274;
constexpr int kSysGetService = 0x08 / 4;      // GetService(tag, void** out)
constexpr int kSysReleaseService = 0x0c / 4;  // ReleaseService(tag, void** p)
constexpr int kMnuItemUnderPointer = 0x10 / 4;
// The current screen object and its hover fields. See lazy-sf2-recon: recon-notes (MNU screen hover).
constexpr size_t kMnuScreenPtr = 0x15a4;     // MNU: pointer to the current screen (may be null)
constexpr size_t kScrHoverIndex = 0x24;      // screen: item-array index under the pointer, -1 none
constexpr size_t kScrNumbered = 0x68;        // screen: count of numbered items
constexpr size_t kScrNumberMap = 0x70;       // screen: int[]: item number k-1 -> item-array index
constexpr size_t kScrItemCount = 0x470;      // screen: item-array count
constexpr int kScrNumberMapMax = (0x46c - 0x70) / 4;
constexpr int kMnuPostCommand = 0x24 / 4;  // PostCommand(cmd, a, b)
constexpr int kMnuSetPending = 0x30 / 4;   // SetPendingDestination(name): the screen the next (2, -1) command opens (recon §42.1)
constexpr int kCmdOpenOver = 2;            // open a screen over the current one (the lower one is kept, frozen)
constexpr int kCmdPop = 1;                 // close the top screen
constexpr int kMnuIni = 0x5c / 4;       // void* Ini(which)
constexpr int kMnuGetItem = 0x50 / 4;      // int GetItem(item, type, void** iface)
constexpr int kIfaceSelection = 2, kIfaceText = 4, kIfaceEdit = 7, kIfaceList = 14;
// The TEXTLIST's list interface (MenuSystem; see lazy-sf2-recon: recon-notes §36.2).
constexpr DWORD kListVtableRva = 0x30a44;
constexpr int kListClear = 0x14 / 4;        // Clear()
constexpr int kListSetCell = 0x18 / 4;      // SetCell(row, col, text, flags, selectable): a row out of range appends one
constexpr int kListSetSelected = 0x20 / 4;  // SetSelected(row), -1 none
constexpr int kListGetSelected = 0x24 / 4;  // GetSelected(): the selected row, -1 none
constexpr int kListGetTop = 0x30 / 4;       // GetTopRow(): the scroll position
constexpr int kListSetTop = 0x34 / 4;       // SetTopRow(n)
constexpr int kCellLeft = 10;               // SetCell flags the stock name columns use: left-aligned at the column
constexpr int kTextSet = 0x0c / 4;  // TEXT SetText(text)
// The HOTSPOT item's interface (GetItem type 3); see lazy-sf2-recon: recon-notes sections 42.2 and 42.3.
constexpr int kIfaceHotspot = 3;
constexpr int kItemSetActive = 0x0c / 4;  // the item object's SetActive(bool) (GetItem type 0)
constexpr DWORD kHotspotVtableRva = 0x2fac4;  // MenuSystem.dll
constexpr int kHotspotSetEnabled = 0x10 / 4;  // SetEnabled(bool)
constexpr int kEditSet = 0x18 / 4;  // EDIT SetText(text)
constexpr int kEditGet = 0x1c / 4;  // EDIT GetText(buf, n)
constexpr int kCmdGoTo = 3;         // go to the item's DestinationMenu
constexpr int kCmdOpen = 2;         // open the item's DestinationMenu as a popup (the system-menu icon)
constexpr int kCmdBack = 4;         // go back (the stock Cancel buttons post (4,0))
constexpr int kCmdLeave = 0;        // leave the menus: (0,1) flies the selected mission
constexpr DWORD kMmgStamp = 0x51d21faa, kMmgSize = 0x25000;  // Core\MissionManager.dll
constexpr DWORD kMmgVtableRva = 0x1b2c4;
constexpr int kMmgSelectMission = 0x14 / 4;  // SelectMission(name): loads SingleMission, Campaign or InstantAction
constexpr int kHangarFly = 9;               // the Hangar's Fly button (HANGARSCREEN.INI MenuItem009)
constexpr DWORD kTerStamp = 0x51d21fa0, kTerSize = 0x46000;  // Core\TerrainEngine.dll
constexpr DWORD kTerVtableRva = 0x3543c;
constexpr int kTerSelect = 0x24 / 4;  // bool SelectTerrain(name): the theatre the next flight loads (the New page's choice)
constexpr int kCmdArg = 10;         // third PostCommand argument, as the stock screens pass it

constexpr wchar_t kAddressSection[] = L"OtherOptions";
constexpr wchar_t kAddressKey[] = L"LobbyAddress";

using Acquire_t = int(__fastcall*)(void* opt, void* edx, void** out);
using Release_t = void(__fastcall*)(void* opt, void* edx, void** p);
using ReleaseSave_t = int(__fastcall*)(void* opt, void* edx, void** p);
using IniGetString_t = void(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key,
                                         const wchar_t* def, wchar_t* out, size_t n, int mode);
using IniSetString_t = int(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key,
                                        const wchar_t* value);
using Service_t = int(__fastcall*)(void* sys, void* edx, const wchar_t* tag, void** p);
using ItemUnderPointer_t = int(__fastcall*)(void* mnu, void* edx);
using PostCommand_t = void(__fastcall*)(void* mnu, void* edx, int cmd, int a, int b);
using GetItem_t = int(__fastcall*)(void* mnu, void* edx, int item, int type, void** iface);
using SetPending_t = void(__fastcall*)(void* mnu, void* edx, const wchar_t* name);
using SetText_t = void(__fastcall*)(void* iface, void* edx, const wchar_t* text);
using SetEnabledFn = void(__fastcall*)(void* iface, void* edx, int enabled);
using GetText_t = void(__fastcall*)(void* iface, void* edx, wchar_t* buf, size_t n);
using ListSetCell_t = int(__fastcall*)(void* list, void* edx, int row, int col, const wchar_t* text, int flags, int selectable);
using ListGet_t = int(__fastcall*)(void* list, void* edx);
using ListSet_t = void(__fastcall*)(void* list, void* edx, int v);

// Menu thread only: the menu system calls InitMenuCode, the handler and ExitMenuCode on its own thread.
void* g_sys = nullptr;
void* g_mnu = nullptr;
std::wstring g_saved_address;  // what Options.ini holds (as last read or written)
std::wstring g_join_address;   // the address Join was clicked with
bool g_ready = false;          // join screen: this pilot's Ready (sent with every status)
uint32_t g_ready_mission = 0;  // ... and the host's mission it was pressed for
std::wstring g_pending_status; // a status line for the next session screen (set where no lobby screen is open)
int g_wished = -1;             // join screen: the seat asked for, until the roster answers
uint32_t g_launches = 0;       // host: Launches in this session
std::atomic<uint32_t> g_flown{0};         // client: the Launch it flew (or was told about), so each is taken once
uint32_t g_told = 0;           // client: the Launch it said "not ready" about
uint32_t g_trying = 0;         // client: the Launch it is loading the mission for (logged once)
uint32_t g_closed = 0;         // host: the Launch whose late joins were closed on the return to the menus
uint32_t g_session = 0;        // client: the host session the roster comes from (a new one resets the Launch state)
bool g_host_gone = false;      // client: "the host has gone" is shown
bool g_picked = false;         // the pilot clicked a flight in the picker (else its pane follows their own seat's flight)
enum class Screen { Connect, Host, Join, Brief };
Screen g_screen = Screen::Connect;
/// <summary>The item numbers of the open screen, from the lobby ini (the host and join screens may differ).</summary>
const LobbyItemNumbers::Connect& CN() { return lobby_items().connect; }
const LobbyItemNumbers::Session& SS() { return g_screen == Screen::Host ? lobby_items().host : lobby_items().join; }
PopupRequest g_popup_request;              // the popup open_popup asked for, until its InitMenuCode takes it
PopupKind g_popup_kind = PopupKind::None;  // which of the brief's popups is live
bool g_popup_closing = false;  // a pop is posted for the live popup and its ExitMenuCode has not run: a second pop would end the brief under it (live 2026-12-05)
bool g_popup_live = false;  // the brief's popup is the top screen: its InitMenuCode ran and its ExitMenuCode has not (they share this DLL and its state)
std::atomic<bool> g_host_briefing{false};  // the Hangar the host opened with Briefing... (read by the menu-file hook)

/// <summary>The OPT service object if the exe is the expected build and the object is as analysed, else nullptr.</summary>
void* opt_object() {
    static int state = 0;  // 0 = unchecked, 1 = ok, -1 = not usable
    HMODULE exe = GetModuleHandleW(nullptr);
    if (state == 0) {
        state = is_expected_build(exe, kExeTimestamp, kExeImageSize, "StrikeFighters2.exe") ? 1 : -1;
        if (state == 1 && *static_cast<void**>(at_rva(exe, kOptObjectRva)) != at_rva(exe, kOptVtableRva)) {
            LOG("lobby: Options.ini service not as expected; the address is not saved");
            state = -1;
        }
    }
    return state == 1 ? at_rva(exe, kOptObjectRva) : nullptr;
}

/// <summary>Reads a string from the game's Options.ini object; false if it is not available.</summary>
bool read_option(const wchar_t* section, const wchar_t* key, wchar_t* out, size_t n) {
    out[0] = L'\0';
    void* opt = opt_object();
    if (!opt) return false;
    void* ini = nullptr;
    if (!reinterpret_cast<Acquire_t>(vtable_slot(opt, kOptAcquire))(opt, nullptr, &ini) || !ini) return false;
    HMODULE exe = GetModuleHandleW(nullptr);
    reinterpret_cast<IniGetString_t>(at_rva(exe, kIniGetStringRva))(ini, nullptr, section, key, L"", out, n, 0);
    reinterpret_cast<Release_t>(vtable_slot(opt, kOptRelease))(opt, nullptr, &ini);
    return true;
}

/// <summary>Writes a string to the game's Options.ini object, and the game writes the file.</summary>
bool write_option(const wchar_t* section, const wchar_t* key, const wchar_t* value) {
    void* opt = opt_object();
    if (!opt) return false;
    void* ini = nullptr;
    if (!reinterpret_cast<Acquire_t>(vtable_slot(opt, kOptAcquire))(opt, nullptr, &ini) || !ini) return false;
    HMODULE exe = GetModuleHandleW(nullptr);
    const int set = reinterpret_cast<IniSetString_t>(at_rva(exe, kIniSetStringRva))(ini, nullptr, section, key, value);
    reinterpret_cast<ReleaseSave_t>(vtable_slot(opt, kOptReleaseSave))(opt, nullptr, &ini);
    return set != 0;
}

void* item_iface(int item, int type) {
    void* iface = nullptr;
    if (!g_mnu) return nullptr;
    reinterpret_cast<GetItem_t>(vtable_slot(g_mnu, kMnuGetItem))(g_mnu, nullptr, item, type, &iface);
    return iface;
}

/// <summary>Sets a TEXT item's text. Never empty: an empty text drops the item's text node, and the next one would be
/// created hidden (see kLobbyBlankKey).</summary>
void set_text(int item, const wchar_t* text) {
    if (!text || !*text) text = L" ";
    if (void* t = item_iface(item, kIfaceText)) reinterpret_cast<SetText_t>(vtable_slot(t, kTextSet))(t, nullptr, text);
}

void set_status(const wchar_t* text) {
    set_text(g_screen == Screen::Connect ? CN().kStatus : SS().kStatus, text);
    static std::wstring last;  // a lasting status is set again every redraw: logged when it changes
    if (text && last != text) {
        last = text;
        LOG("lobby: status \"%ls\"", text);
    }
}

std::wstring read_address() {
    wchar_t buf[kLobbyAddressChars + 1] = {};
    if (void* e = item_iface(CN().kAddress, kIfaceEdit)) {
        reinterpret_cast<GetText_t>(vtable_slot(e, kEditGet))(e, nullptr, buf, _countof(buf));
    }
    buf[kLobbyAddressChars] = L'\0';
    std::wstring s = buf;
    const size_t first = s.find_first_not_of(L" \t");
    const size_t last = s.find_last_not_of(L" \t");
    return first == std::wstring::npos ? std::wstring() : s.substr(first, last - first + 1);
}

/// <summary>Reads the Address field, logs it, and saves it to Options.ini when it changed.</summary>
std::wstring take_address() {
    std::wstring a = read_address();
    LOG("lobby: address field reads \"%ls\"", a.c_str());
    if (a != g_saved_address) {
        if (write_option(kAddressSection, kAddressKey, a.c_str())) {
            g_saved_address = a;
            LOG("lobby: saved [%ls] %ls=%ls", kAddressSection, kAddressKey, a.c_str());
        } else {
            LOG("lobby: could not save the address");
        }
    }
    return a;
}

bool parse_int(const wchar_t* s, int* out) {
    wchar_t* end = nullptr;
    const long v = std::wcstol(s, &end, 10);
    if (!s[0] || !end || *end) return false;
    *out = static_cast<int>(v);
    return true;
}

/// <summary>Selects the Single Mission mission DLL through MMG, as the main menu's Single Mission button does.</summary>
bool select_single_mission() {
    HMODULE mm = GetModuleHandleW(L"MissionManager.dll");
    if (!g_sys || !mm || !is_expected_build(mm, kMmgStamp, kMmgSize, "MissionManager.dll")) return false;
    void* mmg = nullptr;
    reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysGetService))(g_sys, nullptr, L"MMG", &mmg);
    if (!mmg) return false;
    const bool ok = *static_cast<void**>(mmg) == at_rva(mm, kMmgVtableRva);
    if (ok) {
        using Select_t = int(__fastcall*)(void*, void*, const wchar_t*);
        reinterpret_cast<Select_t>(vtable_slot(mmg, kMmgSelectMission))(mmg, nullptr, L"SingleMission");
    }
    reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysReleaseService))(g_sys, nullptr, L"MMG", &mmg);
    return ok;
}

/// <summary>Makes theatre the terrain of the next flight, as the Single Mission New page's theatre list does.</summary>
bool select_terrain(const std::string& theatre) {
    HMODULE te = GetModuleHandleW(L"TerrainEngine.dll");
    if (!g_sys || !te || !is_expected_build(te, kTerStamp, kTerSize, "TerrainEngine.dll")) return false;
    void* ter = nullptr;
    reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysGetService))(g_sys, nullptr, L"TER", &ter);
    if (!ter) return false;
    bool ok = *static_cast<void**>(ter) == at_rva(te, kTerVtableRva);
    if (ok) {
        const std::wstring w = widen_ansi(theatre);
        using Select_t = bool(__fastcall*)(void*, void*, const wchar_t*);
        ok = reinterpret_cast<Select_t>(vtable_slot(ter, kTerSelect))(ter, nullptr, w.c_str());
    }
    reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysReleaseService))(g_sys, nullptr, L"TER", &ter);
    return ok;
}

/// <summary>Join screen, Briefing and Launch: the host's latest mission into the stock Single Mission (its theatre
/// selected first, as the New page would). False with a status line when it cannot.</summary>
/// <param name="want_id">The mission that must be the one loaded (0: any); another one counts as not arrived yet.</param>
/// <param name="not_yet">Set when it failed only because that mission has not arrived yet (worth retrying).</param>
bool load_host_mission(uint32_t want_id = 0, bool* not_yet = nullptr) {
    std::string theatre;
    int r = world_lobby_fetched(&theatre);
    if (r == 0 && want_id && world_lobby_fetched_id() != want_id) r = 1;
    if (not_yet) *not_yet = r == 1;
    // A Launch retries each round while the mission is on its way: said once per mission.
    static uint32_t told = 0;
    const bool quiet = r != 0 && want_id && told == want_id;
    told = r != 0 ? want_id : 0;
    if (r != 0 && quiet) return false;
    if (r != 0) {
        LOG("lobby: Briefing: %s", r == 1 ? "no mission from the host yet" : r == 2 ? "theatre not installed" : "unusable mission");
        set_status(r == 1 ? L"The host has not shared a mission yet."
                   : r == 2 ? (L"This mission's theatre (" + widen_ansi(theatre) + L") is not installed.").c_str()
                            : L"The host's mission cannot be used.");
        return false;
    }
    if (!select_single_mission() || !select_terrain(theatre)) {
        LOG("lobby: Briefing: could not select Single Mission or theatre %s", theatre.c_str());
        set_status(L"The mission's theatre could not be selected.");
        return false;
    }
    if (!world_lobby_load()) {
        set_status(L"The host's mission could not be loaded.");
        return false;
    }
    LOG("lobby: the host's mission is loaded (theatre %s)", theatre.c_str());
    return true;
}

void post(int cmd, int a) {
    reinterpret_cast<PostCommand_t>(vtable_slot(g_mnu, kMnuPostCommand))(g_mnu, nullptr, cmd, a, kCmdArg);
}

/// <summary>The stock screens' click test: a left-button release over a button, or Esc (reported as item 1).</summary>
bool is_esc(const int* ev) { return ev[0] == 1 && (ev[3] & 0xf) != 0 && ev[2] == 1; }

int clicked_item(const int* ev) {
    int item = 0;
    if (ev[0] == 3) {
        if ((ev[3] & 0xf) == 0 && ev[2] == 0) {
            item = reinterpret_cast<ItemUnderPointer_t>(vtable_slot(g_mnu, kMnuItemUnderPointer))(g_mnu, nullptr);
        }
    } else if (ev[0] == 1 && (ev[3] & 0xf) != 0 && ev[2] == 1) {
        item = CN().kBack;
    }
    return item > 0 && item_iface(item, kIfaceSelection) ? item : 0;
}

/// <summary>The active pilot's callsign for the wire (printable ASCII, 15 characters).</summary>
/// <summary>A small file's bytes (at most 1 MB); false if it cannot be read.</summary>
bool read_small_file(const std::wstring& path, std::vector<uint8_t>* out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart <= (1 << 20);
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) && got == out->size();
    }
    CloseHandle(h);
    return ok;
}

/// <summary>The active pilot's callsign, as the Pilot Record screen shows it: PilotData\PilotList.ini names the
/// current pilot and its record file, which holds the callsign. Falls back to Options.ini [Pilot] Callsign (the
/// game's default for a new pilot). Read again each time, so a change of pilot follows.</summary>
std::wstring active_callsign() {
    std::wstring callsign;
    const char* from = "the active pilot's record";
    const std::wstring data = config::game_data_dir();
    std::vector<uint8_t> bytes;
    if (!data.empty() && read_small_file(data + L"\\PilotData\\PilotList.ini", &bytes)) {
        const acmi::Ini list = acmi::parse_ini(bytes.data(), bytes.size());
        const std::string* id = list.get("CurrentPilot", "PilotID");
        const int n = id ? std::atoi(id->c_str()) : 0;
        char section[16];
        std::snprintf(section, sizeof(section), "Pilot%03d", n);
        const std::string* file = n > 0 && n < 1000 ? list.get(section, "Filename") : nullptr;
        // A plain file name in PilotData only.
        if (file && !file->empty() && file->size() < 64 && file->find_first_of("\\/:") == std::string::npos &&
            file->find("..") == std::string::npos &&
            read_small_file(data + L"\\PilotData\\" + widen_ansi(*file), &bytes))
            callsign = plt_callsign(bytes.data(), bytes.size());
    }
    if (callsign.empty()) {
        from = "Options.ini [Pilot] (no pilot record found)";
        wchar_t buf[64] = {};
        read_option(L"Pilot", L"Callsign", buf, _countof(buf));
        callsign = buf;
    }
    static std::wstring logged;
    if (callsign != logged) {
        logged = callsign;
        LOG("lobby: callsign \"%ls\" from %s", callsign.c_str(), from);
    }
    return callsign;
}

/// <summary>The active pilot's callsign for the wire (printable ASCII, 15 characters); empty if none is left, and
/// the host's roster then shows "PILOT n".</summary>
std::string wire_callsign() { return lobby_callsign(active_callsign(), ""); }

/// <summary>The Session password field as UTF-8 (empty if none). Never logged, never stored: the session keeps what it
/// needs (the host a derived key, a client the password until it leaves), and every copy here is wiped after use.</summary>
std::string take_password() {
    wchar_t buf[kLobbyPasswordChars + 1] = {};
    if (void* e = item_iface(CN().kPassword, kIfaceEdit)) {
        reinterpret_cast<GetText_t>(vtable_slot(e, kEditGet))(e, nullptr, buf, _countof(buf));
    }
    buf[kLobbyPasswordChars] = L'\0';
    char utf8[4 * kLobbyPasswordChars + 1] = {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, utf8, sizeof(utf8), nullptr, nullptr);
    std::string s = n > 1 ? std::string(utf8, static_cast<size_t>(n - 1)) : std::string();
    net::auth_wipe(buf, sizeof(buf));
    net::auth_wipe(utf8, sizeof(utf8));
    return s;
}

/// <summary>Clears the Session password field (after a session started with it).</summary>
void clear_password_field() {
    if (void* e = item_iface(CN().kPassword, kIfaceEdit)) {
        reinterpret_cast<SetText_t>(vtable_slot(e, kEditSet))(e, nullptr, L"");
    }
}

/// <summary>Everything one lobby session keeps on this side, back to its start (a new session, host or join).</summary>
void reset_session_state() {
    g_picked = false;
    g_ready = false;
    g_ready_mission = 0;
    g_pending_status.clear();
    g_wished = -1;
    g_launches = g_closed = 0;
    g_flown = g_told = g_trying = 0;
    g_session = 0;
    g_host_gone = false;
}

void start_host() {
    take_address();
    std::string password = take_password();
    if (password.empty()) {
        LOG("lobby: Host refused: no session password");
        set_status(L"Type a session password first: players join with it.");
        return;
    }
    const std::string cs = wire_callsign();
    std::string why;
    const bool ok = net_session_host(kLobbyPort, cs.c_str(), password, &why);
    net::auth_wipe(password);
    if (ok) clear_password_field();
    if (!ok) {
        LOG("lobby: Host refused: %s", why.c_str());
        set_status((L"Could not host: " + widen_ansi(why) + L".").c_str());
        return;
    }
    LOG("lobby: hosting as \"%s\" on port %u", cs.c_str(), static_cast<unsigned>(kLobbyPort));
    reset_session_state();
    post(kCmdGoTo, CN().kHost);
}

bool g_joining = false;  // a join waits for the host's first roster
ULONGLONG g_join_deadline = 0;
constexpr ULONGLONG kJoinWaitMs = 10000;

void start_join() {
    const std::wstring a = take_address();
    char host[64] = {};
    uint16_t port = 0;
    if (a.empty()) {
        LOG("lobby: Join clicked with no address");
        set_status(L"Type the host's address first.");
        return;
    }
    if (!parse_lobby_address(a, host, sizeof(host), &port)) {
        LOG("lobby: Join refused: \"%ls\" is not an address", a.c_str());
        set_status(L"That is not an address: use a name or IP, with :port if not 7777.");
        return;
    }
    std::string password = take_password();
    if (password.empty()) {
        LOG("lobby: Join refused: no session password");
        set_status(L"Type the host's session password first.");
        return;
    }
    const std::string cs = wire_callsign();
    std::string why;
    const bool ok = net_session_join(host, port, cs.c_str(), password, &why);
    net::auth_wipe(password);
    if (ok) clear_password_field();
    if (!ok) {
        LOG("lobby: Join refused: %s", why.c_str());
        set_status((L"Could not join: " + widen_ansi(why) + L".").c_str());
        return;
    }
    g_join_address = widen_ansi(host) + L":" + std::to_wstring(port);
    reset_session_state();
    LOG("lobby: joining %s:%u as \"%s\"", host, static_cast<unsigned>(port), cs.c_str());
    // The join screen opens only once the host has proved the password (its first roster): see connect_frame.
    g_joining = true;
    g_join_deadline = GetTickCount64() + kJoinWaitMs;
    set_status(L"Connecting...");
}

/// <summary>Connect screen, while a join waits for the host: on its roster go to the join screen, on a refusal or
/// silence close the session and stay here with the reason.</summary>
void connect_frame() {
    if (!g_joining) return;
    const wchar_t* fail = nullptr;
    net::LobbyRosterMsg m;
    uint32_t rtt = 0;
    if (net_session_wrong_password()) {
        LOG("lobby: the host refused the session password");
        fail = L"Cannot connect: wrong password.";
    } else if (net_session_host_unknown()) {
        LOG("lobby: the host's name did not resolve");
        fail = L"Cannot connect: couldn't find the host. Check the address.";
    } else if (world_lobby_roster(&m, &rtt)) {
        g_joining = false;
        post(kCmdGoTo, CN().kJoin);
        return;
    } else if (GetTickCount64() > g_join_deadline) {
        LOG("lobby: no answer from the host; the join is abandoned");
        fail = L"Cannot connect: the host did not answer.";
    }
    if (!fail) return;
    g_joining = false;
    net_session_close();
    set_status(fail);
}

void connect_click(int item) {
    if (g_joining && item != CN().kBack) return;
    // The item numbers come from the ini at run time, so the switch is over which item it is.
    enum class Click { None, Back, Host, Join, SystemMenu };
    const Click which = item == CN().kBack ? Click::Back : item == CN().kHost ? Click::Host : item == CN().kJoin ? Click::Join
                        : item == CN().kSysMenu ? Click::SystemMenu : Click::None;
    switch (which) {
        case Click::SystemMenu:
            // The stock screens' own code does this for their icon: command 2 opens the item's DestinationMenu (SystemPopupMenu) as a popup.
            take_address();
            LOG("lobby: system menu");
            post(kCmdOpen, item);
            break;
        case Click::Back:
            take_address();
            if (g_joining) {
                g_joining = false;
                net_session_close();
            }
            LOG("lobby: Back");
            post(kCmdGoTo, item);
            break;
        case Click::Host:
            start_host();
            break;
        case Click::Join:
            start_join();
            break;
        default:
            break;
    }
}

// --- The host and join screens (L4): roster, seats, Ready. ---

std::wstring widen(const char* s) { return widen_ansi(s); }

namespace P = picker;

// What the picker shows, as of the last roster drawn (menu thread). A seat is named by its flight's callsign and member
// ("ASP 1-2"), from the mission file's flights.
P::Model g_model;
std::wstring seat_text(int seat) { return P::seat_text(g_model, seat); }

// What the screens show, from the host's own view or the client's latest roster.
struct Roster {
    bool have = false;
    int members = 0;
    int clients = 0;
    int you = -1;  // this pilot's seat
    uint8_t result = net::kLobbyOk;
    uint32_t launch_seq = 0;
    uint32_t mission_id = 0;
    uint32_t session = 0;
    uint32_t host_content = 0;
    uint32_t rtt_ms = 0;
    uint64_t age_ms = 0;
    std::wstring host_callsign;
    std::wstring summary[3];
    size_t count = 0;
    net::LobbyRow rows[net::kLobbyRows] = {};
    size_t flight_count = 0;
    net::LobbyFlight flights[net::kLobbyFlights] = {};
    std::vector<net::SeatFlight> facts;  // the flights' callsigns, aircraft, tasks and bases, from the mission file held here
};

constexpr uint64_t kHostGoneMs = 5000;

struct Roster;
std::wstring content_refusal_text(const Roster& r);
std::string mission_lacks(uint32_t mission_id);
std::wstring mission_lacks_text(const std::string& diff);

Roster read_roster(bool host) {
    Roster r;
    if (host) {
        net::HostCore::LobbyView v;
        if (!host_lobby_view(&v)) return r;
        r.have = true;
        r.members = v.members;
        r.clients = v.clients;
        r.you = v.host_seat;
        r.launch_seq = v.launch_seq;
        r.mission_id = v.mission_id;
        r.count = v.count;
        std::memcpy(r.rows, v.rows, sizeof(r.rows));
        r.flight_count = v.flight_count;
        std::memcpy(r.flights, v.flights, sizeof(r.flights));
        for (int i = 0; i < 3; ++i) r.summary[i] = widen(v.summary[i]);
        if (r.flight_count) world_lobby_flights(r.mission_id, &r.facts);
    } else {
        net::LobbyRosterMsg m;
        if (!world_lobby_roster(&m, &r.rtt_ms, &r.age_ms)) return r;
        r.have = true;
        r.members = m.members;
        r.you = m.your_seat == net::kNoSeat ? -1 : m.your_seat;
        r.result = m.result;
        r.launch_seq = m.launch_seq;
        r.mission_id = m.mission_id;
        r.session = m.session;
        r.host_content = m.content_hash;
        r.count = m.count;
        std::memcpy(r.rows, m.rows, sizeof(r.rows));
        r.flight_count = m.flight_count;
        std::memcpy(r.flights, m.flights, sizeof(r.flights));
        for (int i = 0; i < 3; ++i) r.summary[i] = widen(m.summary[i]);
        if (r.flight_count) world_lobby_flights(r.mission_id, &r.facts);
        for (size_t i = 0; i < r.count; ++i) {
            if (r.rows[i].flags & net::kLobbyRowHost) r.host_callsign = widen(r.rows[i].callsign);
            if (r.rows[i].callsign[0] && !(r.rows[i].flags & net::kLobbyRowHost)) ++r.clients;
        }
    }
    return r;
}

bool g_refusal_shown = false;
std::vector<std::string> g_lacking;  // host: callsigns of the pilots that cannot fly the armed mission
std::string g_lacking_shown;         // host: the warning last put on the status line (empty: none, or cleared)
ULONGLONG g_next_roster = 0;  // the roster is redrawn twice a second

// The picker: the Flights or Pilots list, the flight whose seats the pane shows, and what was last put on screen.
P::Tab g_tab = P::Tab::Flights;
int g_picked_index = -1;  // ... its index in the mission
std::vector<P::ListRow> g_listed;  // the rows the TEXTLIST holds
P::Tab g_listed_tab = P::Tab::Flights;
bool g_listed_valid = false;
int g_list_sel = -1;  // the row the list reports selected as of our last look or SetSelected
size_t g_logged_flights = ~size_t(0);
bool g_logged_named = false;

void* list_iface() {
    static bool bad = false;
    if (bad) return nullptr;
    void* l = item_iface(SS().kList, kIfaceList);
    if (!l) return nullptr;
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    if (!mnu_dll || *static_cast<void**>(l) != at_rva(mnu_dll, kListVtableRva)) {
        bad = true;
        LOG("lobby: the seat list is not as expected (interface %p); it stays empty", l);
        return nullptr;
    }
    return l;
}

/// <summary>The TEXTLIST item `item`, if it is the list interface the menu system has (else nullptr, logged once).</summary>
void* list_of(int item) {
    void* l = item_iface(item, kIfaceList);
    if (!l) return nullptr;
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    if (!mnu_dll || *static_cast<void**>(l) != at_rva(mnu_dll, kListVtableRva)) {
        static bool logged = false;
        if (!logged) LOG("lobby: the brief's list is not as expected (interface %p); it stays empty", l);
        logged = true;
        return nullptr;
    }
    return l;
}

/// <summary>The flight (index in g_model.flights) the pane shows: the picked one while it exists, else the pilot's own.</summary>
int current_flight() {
    int fi = g_picked ? P::find_flight(g_model, g_picked_index) : -1;
    if (fi < 0) {
        g_picked = false;
        fi = P::default_flight(g_model);
    }
    return fi;
}

/// <summary>Puts the Flights or Pilots tab in the TEXTLIST. The list is refilled only when its rows changed, with the
/// scroll position kept, so the twice-a-second redraw neither flickers nor scrolls back.</summary>
void render_list() {
    const std::vector<P::ListRow> rows = g_tab == P::Tab::Flights ? P::flight_rows(g_model) : P::pilot_rows(g_model);
    const wchar_t* const* heads = P::column_heads(g_tab);
    for (int c = 0; c < P::kColumns; ++c) set_text(SS().kColHead + c, heads[c]);
    void* l = list_iface();
    if (!l) return;
    const bool same = g_listed_valid && g_listed_tab == g_tab && rows == g_listed;
    if (!same) {
        const int top = g_listed_valid && g_listed_tab == g_tab
                            ? reinterpret_cast<ListGet_t>(vtable_slot(l, kListGetTop))(l, nullptr)
                            : 0;
        reinterpret_cast<ListGet_t>(vtable_slot(l, kListClear))(l, nullptr);
        for (size_t i = 0; i < rows.size(); ++i)
            for (int c = 0; c < P::kColumns; ++c)
                if (!rows[i].cell[c].empty())
                    reinterpret_cast<ListSetCell_t>(vtable_slot(l, kListSetCell))(l, nullptr, static_cast<int>(i), c,
                                                                                  rows[i].cell[c].c_str(), kCellLeft,
                                                                                  rows[i].selectable() ? 1 : 0);
        const int last = std::max(0, static_cast<int>(rows.size()) - lobby_geometry().session.kListRows());  // never scrolled past the end
        reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetTop))(l, nullptr, std::min(std::max(top, 0), last));
        g_listed = rows;
        g_listed_tab = g_tab;
        g_listed_valid = true;
        g_list_sel = -1;
    }
    // The picked flight stays highlighted on the Flights tab.
    const int want = g_tab == P::Tab::Flights ? P::row_of_flight(g_listed, current_flight()) : -1;
    if (g_tab == P::Tab::Flights && want != g_list_sel) {
        reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetSelected))(l, nullptr, want);
        g_list_sel = want;
    }
}

void blank_seat_row(int r) {
    for (int c = 0; c < 3; ++c) {
        set_text(SS().row_label(r, c), L" ");
        set_text(SS().row_status(r, c), L" ");
    }
}

/// <summary>The seats pane: the selected flight, its four seats, its extra aircraft and its loadout.</summary>
void render_pane() {
    const int fi = current_flight();
    if (fi < 0) {
        set_text(SS().kPaneTitle, L" ");
        set_text(SS().kPaneInfo, L" ");
        set_text(SS().kPaneNote, L" ");
        set_text(SS().kPaneLoadout, L" ");
        for (int r = 0; r < P::kSeatRows; ++r) blank_seat_row(r);
        return;
    }
    const P::FlightView& f = g_model.flights[static_cast<size_t>(fi)];
    const P::PaneText t = P::pane_text(f);
    set_text(SS().kPaneTitle, t.title.c_str());
    set_text(SS().kPaneInfo, t.info.c_str());
    set_text(SS().kPaneNote, t.note.c_str());
    set_text(SS().kPaneLoadout, t.loadout.c_str());
    const std::vector<P::SeatRow> seats = P::seat_rows(g_model, f);
    for (int r = 0; r < P::kSeatRows; ++r) {
        const P::SeatRow& row = seats[static_cast<size_t>(r)];
        if (row.kind == P::SeatKind::None) {
            blank_seat_row(r);
            continue;
        }
        const int colour = row.kind == P::SeatKind::Own     ? session_item::kRowOwn
                           : row.kind == P::SeatKind::Other ? session_item::kRowOther
                                                            : session_item::kRowOpen;
        // One colour's items carry the text; the other two hold a space.
        for (int c = 0; c < 3; ++c) {
            set_text(SS().row_label(r, c), c == colour ? row.label.c_str() : L" ");
            set_text(SS().row_status(r, c), c == colour ? row.status.c_str() : L" ");
        }
    }
    static int pane_logged = -1;  // logged when the pane changes flight, not at every redraw
    if (pane_logged != f.index) {
        pane_logged = f.index;
        LOG("lobby: seats pane: flight %d %s (%d of %d seats taken, %d open)", f.index, f.callsign.c_str(), f.taken, f.available, f.open);
    }
}

void render_picker() {
    render_list();
    render_pane();
}

void show_roster(const Roster& r) {
    const bool host = g_screen == Screen::Host;
    static uint32_t picked_mission = 0;  // a new mission: the pane follows the pilot's own seat again
    if (r.mission_id != picked_mission) {
        picked_mission = r.mission_id;
        g_picked = false;
    }
    g_model = P::build_model(r.flights, r.flight_count, r.facts, P::pilots_of(r.rows, r.count, g_lacking));
    if (g_logged_flights != g_model.flights.size() || g_logged_named != g_model.named) {
        g_logged_flights = g_model.flights.size();
        g_logged_named = g_model.named;
        std::vector<std::string> bases;
        for (const P::FlightView& f : g_model.flights)
            if (std::find(bases.begin(), bases.end(), f.base) == bases.end()) bases.push_back(f.base);
        LOG("lobby: %zu flights in %zu bases listed (%s), %zu pilots", g_model.flights.size(), bases.size(),
            g_model.named ? "named from the mission file" : "the mission file is not here yet", g_model.pilots.size());
    }
    render_picker();
    set_text(SS().kListHint,
             g_model.flights.empty() ? L" "
             : !g_model.named        ? L"Waiting for the host's mission file..."
             : g_tab == P::Tab::Flights ? L"Pick a flight, then a free seat on the left."
                                        : L"Click a pilot to open their flight.");
    const std::wstring players = std::to_wstring(r.clients) + (r.clients == 1 ? L" player joined" : L" players joined");
    if (host) {
        uint16_t port = 0;
        bool failed = false;
        host_session_port(&port, &failed);
        set_text(SS().kHeader, (L"Hosting on port " + std::to_wstring(port) + L" - " + players).c_str());
        for (int i = 0; i < 3; ++i) set_text(SS().kSummary + i, P::fit(r.summary[i], P::kPaneChars).c_str());
        if (r.summary[0].empty()) set_text(SS().kSummary, L"No mission yet: Set up mission...");
    } else {
        std::wstring h = L"Host " + (r.host_callsign.empty() ? std::wstring(L"?") : r.host_callsign) + L" - " +
                         g_join_address + L" - answers in " + std::to_wstring(r.rtt_ms) + L" ms";
        set_text(SS().kHeader, h.c_str());
        for (int i = 0; i < 3; ++i) set_text(SS().kSummary + i, P::fit(r.summary[i], P::kPaneChars).c_str());
        if (r.summary[0].empty()) set_text(SS().kSummary, L"The host has not set up a mission yet.");
    }
    if (r.members == 0) {
        set_text(SS().kYouFly, L"Seats appear once the host has set up the mission.");
    } else if (r.you < 0) {
        set_text(SS().kYouFly, L"No seat yet: pick a flight, then a free seat on the left.");
    } else {
        std::wstring y = L"You fly " + seat_text(r.you);
        if (!host) y += L" with the host's loadout";
        set_text(SS().kYouFly, P::fit(y + L".", P::kPaneChars).c_str());
    }
}

/// <summary>Host: warns on the status line, and marks in the roster, the joined pilots whose inventories say they
/// cannot fly the shared mission. Only a warning: the host can still launch.</summary>
void show_host_warning(uint32_t mission_id) {
    HostMissionReport rep;
    g_lacking.clear();
    const bool have = host_mission_lacks(mission_id, &rep);
    for (const HostPilotLack& l : rep.lacks) g_lacking.push_back(l.callsign);
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const HostPilotLack& l : rep.lacks) pairs.emplace_back(l.callsign, l.diff);
    // No line while nobody has joined or no mission is shared; "everyone is fine" only when every pilot was checked.
    std::string text = host_warning_text(pairs, rep.waiting);
    if (text.empty() && have && rep.pilots) text = "Every joined pilot has the content this mission uses.";
    if (text == g_lacking_shown) return;
    const bool cleared = text.empty();
    g_lacking_shown = text;
    set_status(cleared ? L"Waiting for players. Set up the mission when you are ready." : widen_ansi(text.c_str()).c_str());
}

int g_join_ready_shown = -1;  // join screen: what its Ready texts show (-1 unknown): the label, or the blue tick over it, as the briefing's

void show_join_ready() {
    const int now = g_ready ? 1 : 0;
    if (g_join_ready_shown == now) return;
    g_join_ready_shown = now;
    set_text(SS().kReadyLabel, g_ready ? L"" : brief::ready_label(false, false).c_str());
    set_text(SS().kReadyOn, brief::ready_label(false, g_ready).c_str());
}

void session_frame() {
    if (g_screen == Screen::Join) show_join_ready();
    if (std::string failed; g_screen == Screen::Join && world_take_seat_failure(&failed))
        set_status(widen_ansi(failed.c_str()).c_str());
    if (g_screen == Screen::Host) {
        uint16_t port = 0;
        bool failed = false;
        if (!host_session_port(&port, &failed) && failed) {
            LOG("lobby: the host could not open its port; closing the session");
            net_session_close();
            set_text(SS().kHeader, L"Not hosting");
            set_status(L"Could not open UDP port 7777: is another game or program using it?");
            return;
        }
    } else if (!g_refusal_shown) {
        if (net_session_wrong_password()) {
            g_refusal_shown = true;
            LOG("lobby: the host refused the session password");
            set_status(L"Wrong session password. Leave, and type the host's password.");
        } else if (net_session_host_unknown()) {
            g_refusal_shown = true;
            LOG("lobby: the host's name did not resolve");
            set_status(L"Couldn't find the host. Leave, and check the address.");
        }
    }
    const ULONGLONG now = GetTickCount64();
    if (now < g_next_roster || net_session_role() == NetRole::None) return;
    g_next_roster = now + 500;
    loadout_moment("lobby tick", false);  // edits that arrived are applied
    const Roster r = read_roster(g_screen == Screen::Host);
    if (!r.have) return;
    if (g_screen == Screen::Host) show_host_warning(r.mission_id);
    // Before the roster is drawn: a stale one keeps "not answering" in the header instead of its old answer time.
    if (g_screen == Screen::Join && r.age_ms > kHostGoneMs) {  // the fetch asks every second: the host is gone
        if (!g_host_gone) {
            g_host_gone = true;
            LOG("lobby: no roster from the host for %llu s; the host has gone", static_cast<unsigned long long>(r.age_ms / 1000));
            set_text(SS().kHeader, (L"Host at " + g_join_address + L" - not answering").c_str());
            set_status(L"The host has gone. Leave, or wait for it to host again.");
        }
        return;
    }
    show_roster(r);
    if (g_screen == Screen::Join) {
        if (g_host_gone) {
            g_host_gone = false;
            set_status(L"The host is back.");
        }
        if (r.session != g_session) {  // the host closed and hosted again: its Launch count starts again
            if (g_session) {
                LOG("lobby: the host started a new session; Launch and Ready start again");
                set_status(L"The host started a new session. Pick a seat, then Ready.");
            }
            g_session = r.session;
            g_flown = g_told = g_trying = 0;
            if (g_ready) world_lobby_ready(false, 0);
            g_ready = false;
            g_ready_mission = 0;
        }
        if (r.result == net::kLobbyFull && !g_refusal_shown) {
            g_refusal_shown = true;
            LOG("lobby: the host's lobby is full");
            set_status(L"The session is full (16 pilots).");
        }
        if (g_ready && r.mission_id != g_ready_mission) {  // Ready was for a mission the host has replaced
            g_ready = false;
            g_ready_mission = 0;
            world_lobby_ready(false, 0);
            LOG("lobby: the host changed the mission; Ready off");
            set_status(L"The host changed the mission: check the briefing, then press Ready again.");
        }
        // The host's Launch: a ready pilot loads the latest mission and flies; one that is not ready is told, and flies
        // as soon as it is (late join) while the host's flight runs.
        const uint32_t launch = r.launch_seq & ~net::kLaunchFlying;
        if ((r.launch_seq & net::kLaunchFlying) && launch != g_flown) {
            if (launch_follow_due(r.launch_seq, g_flown, g_ready, r.you, g_ready_mission, r.mission_id)) {
                if (g_trying != launch) LOG("lobby: the host launched (Launch %u); joining the flight", launch);
                g_trying = launch;
                bool not_yet = false;
                const bool loaded = load_host_mission(r.mission_id, &not_yet);
                if (loaded || !not_yet) g_flown = launch;  // a mission still on its way is tried again next round
                if (loaded) {
                    g_ready = false;
                    g_ready_mission = 0;
                    world_lobby_ready(false, 0);
                    set_status(L"Launching...");
                    post(kCmdLeave, 1);
                    return;
                }
            } else if (g_told != launch) {
                g_told = launch;
                set_status(L"The host has launched: press Ready to join the flight.");
            }
        }
        const std::string lacks = r.result == net::kLobbyContent ? std::string() : mission_lacks(r.mission_id);
        if (r.result == net::kLobbyContent) {
            // Kept on the status line for as long as the host keeps us out (the host sends no mission meanwhile).
            if (!g_refusal_shown)
                LOG("lobby: the host's build check 0x%08lx differs from ours 0x%08lx; not in its lobby",
                    static_cast<unsigned long>(r.host_content), static_cast<unsigned long>(world_lobby_hash()));
            g_refusal_shown = true;
            set_status(content_refusal_text(r).c_str());
        } else if (!lacks.empty()) {
            // Kept on the status line while the host's mission needs what this PC lacks; Ready is refused meanwhile.
            if (g_ready) {
                g_ready = false;
                g_ready_mission = 0;
                world_lobby_ready(false, 0);
            }
            set_status(mission_lacks_text(lacks).c_str());
        } else {
            int seat = -1;
            uint8_t res = 0;
            if (world_lobby_wish_answer(&seat, &res) && seat == g_wished) {
                g_wished = -1;
                set_status(res == net::kLobbyOk
                               ? (L"You took seat " + seat_text(seat) + L".").c_str()
                               : (L"Seat " + seat_text(seat) + (res == net::kLobbySeatDead ? L" is lost" : L" was taken") +
                                  L"; you keep " + seat_text(r.you) + L".").c_str());
            }
        }
    }
}

std::wstring content_refusal_text(const Roster& r) {
    wchar_t b[200];
    swprintf_s(b, L"Your game build or Lazy SF2 Patch version differs from the host's (yours %08lX, the host's %08lX).",
               static_cast<unsigned long>(world_lobby_hash()), static_cast<unsigned long>(r.host_content));
    return b;
}

/// <summary>Client: why this pilot cannot take part in the host's current mission yet, as a status line: its content
/// not checked yet, not checkable, or lacking. Empty once the check has passed (or with no mission).</summary>
std::string mission_lacks(uint32_t mission_id) {
    if (!mission_id) return {};
    std::string text;
    switch (world_lobby_content(mission_id, &text)) {
        case ContentCheck::Passed: return {};
        case ContentCheck::Pending: return "\x01";  // shown as "checking"
        case ContentCheck::Failed: return "\x02" + text;
        case ContentCheck::Lacks: return text;
    }
    return {};
}

std::wstring mission_lacks_text(const std::string& lacks) {
    if (!lacks.empty() && lacks[0] == '\x01') return L"Checking the host's mission against your game files...";
    if (!lacks.empty() && lacks[0] == '\x02')
        return L"The host's mission could not be checked here (" + widen_ansi(lacks.substr(1)) + L"); asking again.";
    return L"The host's mission uses content you lack or have otherwise - " + widen_ansi(lacks) + L".";
}

/// <summary>Client: Ready for the host's current mission, if this pilot has a seat in it. Returns nullptr, or why
/// not (a status line).</summary>
const wchar_t* try_ready() {
    const Roster r = read_roster(false);
    if (!r.have || r.result == net::kLobbyContent) return L"Not in the host's lobby.";
    if (r.mission_id == 0) return L"The host has not set up a mission yet.";
    if (const std::string lacks = mission_lacks(r.mission_id); !lacks.empty()) {
        static std::wstring text;  // the status line keeps a pointer to it
        text = mission_lacks_text(lacks);
        return text.c_str();
    }
    if (r.you < 0) return L"Pick a seat first.";
    g_ready = true;
    g_ready_mission = r.mission_id;
    world_lobby_ready(true, r.mission_id);
    LOG("lobby: Ready on (mission 0x%08lx, seat %d)", static_cast<unsigned long>(r.mission_id), r.you);
    return nullptr;
}

/// <summary>A click on row `row` of the seats pane (the shown flight's member): a free seat is asked for (the host
/// decides); this pilot's own seat and other pilots' seats only say so; an unused row does nothing.</summary>
void take_seat_row(int row) {
    const int fi = current_flight();
    if (row < 0 || fi < 0) return;
    const P::SeatRow pick = P::seat_rows(g_model, g_model.flights[static_cast<size_t>(fi)])[static_cast<size_t>(row)];
    if (pick.kind == P::SeatKind::None || pick.kind == P::SeatKind::Own || pick.seat < 0) return;
    if (pick.kind == P::SeatKind::Other) {
        const P::FlightView& f = g_model.flights[static_cast<size_t>(fi)];
        set_status((L"Seat " + seat_text(pick.seat) + L" is " + P::wide(g_model.pilots[static_cast<size_t>(f.holder[row])].callsign) + L"'s.").c_str());
        return;
    }
    if (pick.kind == P::SeatKind::Lost) {
        set_status((L"Seat " + seat_text(pick.seat) + L" is lost: its aircraft is destroyed.").c_str());
        return;
    }
    const Roster r = read_roster(g_screen == Screen::Host);
    if (g_screen == Screen::Join && r.result == net::kLobbyContent) {
        set_status(content_refusal_text(r).c_str());
        return;
    }
    if (g_screen == Screen::Join) {
        if (const std::string lacks = mission_lacks(r.mission_id); !lacks.empty()) {
            set_status(mission_lacks_text(lacks).c_str());
            return;
        }
    }
    const int seat = pick.seat;
    LOG("lobby: seat %d asked for", seat);
    if (g_screen == Screen::Host) {
        const uint8_t res = host_lobby_seat(seat);
        set_status(res == net::kLobbyOk       ? (L"You took seat " + seat_text(seat) + L".").c_str()
                   : res == net::kLobbySeatDead ? (L"Seat " + seat_text(seat) + L" is lost.").c_str()
                                                : (L"Seat " + seat_text(seat) + L" is not free.").c_str());
    } else {
        g_wished = seat;
        g_ready = false;  // a new seat clears Ready (the host clears it too)
        g_ready_mission = 0;
        world_lobby_ready(false, 0);
        world_lobby_want_seat(seat);
        set_status((L"Asking the host for seat " + seat_text(seat) + L"...").c_str());
    }
    g_next_roster = 0;
}

/// <summary>Host screen, Briefing...: opens the brief screen for the mission already armed or shared. Nothing is armed, published
/// or loaded here.</summary>
void host_briefing(int item) {
    if (world_host_mission_theatre().empty()) {
        set_status(L"Set up the mission first.");
        return;
    }
    LOG("lobby: host Briefing: opening the brief screen");
    world_host_reload_routes("host Briefing");  // the brief shows the routes the pilots have agreed
    post(kCmdGoTo, item);  // its DestinationMenu: LazyLobbyBriefScreen
}

void session_click(int item) {
    const bool host = g_screen == Screen::Host;
    // The item numbers come from the ini at run time, so the switch is over which item it is.
    enum class Click { None, Seat, Leave, Action, Mission, HostBriefing, TabFlights, TabPilots };
    const auto& ss = SS();
    const Click which = item == ss.kLeave          ? Click::Leave
                        : item == ss.kAction       ? Click::Action
                        : item == ss.kMissionButton ? Click::Mission
                        : item == ss.kHostBriefing ? Click::HostBriefing
                        : item == ss.kTabFlights   ? Click::TabFlights
                        : item == ss.kTabPilots    ? Click::TabPilots
                        : ss.row_of_button(item) >= 0 ? Click::Seat
                                                   : Click::None;  // the system-menu icon (disabled here) and any unknown item
    switch (which) {
        case Click::Leave:
            LOG("lobby: %s", host ? "Close session" : "Leave");
            net_session_close();
            post(kCmdGoTo, item);
            break;
        case Click::Action:
            if (host) {
                if (!world_host_armed()) {
                    set_status(L"Set up the mission first.");
                    break;
                }
                briefing_seat_restore("host Launch");  // the start reads the mission's own player flight
                route_host_lineup();  // the last line-up, before the routes are fixed
                loadout_moment("host Launch");  // the flight is built from the aircraft's records: the latest edits go in first
                ++g_launches;
                host_lobby_launch(g_launches | net::kLaunchFlying);  // from here the host's table takes no route edit
                world_host_reload_routes("host Launch");  // the flight is built from the mission as loaded: exactly the table every follower applies
                LOG("lobby: Launch %u: the host flies; ready pilots follow, the others may join late", g_launches);
                set_status(L"Launching...");
                post(kCmdLeave, 1);
            } else {
                if (g_ready) {
                    g_ready = false;
                    g_ready_mission = 0;
                    world_lobby_ready(false, 0);
                    LOG("lobby: Ready off");
                    set_status(L"Not ready.");
                } else {
                    const wchar_t* why = try_ready();
                    set_status(why ? why : L"Ready: the host can launch the mission.");
                }
                g_next_roster = 0;
            }
            break;
        case Click::Mission:
            if (host) {
                g_host_briefing = false;
                if (!select_single_mission()) {
                    LOG("lobby: Set up mission: the mission manager is not as expected");
                    set_status(L"The Single Mission screen cannot be opened from here.");
                    break;
                }
                LOG("lobby: Set up mission: opening Single Mission");
                post(kCmdGoTo, item);  // its DestinationMenu: SingleMissionScreen
            } else if (load_host_mission()) {
                LOG("lobby: Briefing: opening the brief screen");
                post(kCmdGoTo, item);  // its DestinationMenu: LazyLobbyBriefScreen
            }
            break;
        case Click::HostBriefing:
            if (host) host_briefing(item);
            break;
        case Click::TabFlights:
        case Click::TabPilots: {
            const P::Tab t = which == Click::TabFlights ? P::Tab::Flights : P::Tab::Pilots;
            if (t != g_tab) {
                g_tab = t;
                LOG("lobby: the %s tab", t == P::Tab::Flights ? "Flights" : "Pilots");
                render_picker();
            }
            break;
        }
        case Click::Seat:
            take_seat_row(ss.row_of_button(item));
            break;
        case Click::None:
            break;
    }
}

/// <summary>Every frame: the list's selection, polled (StickySelection keeps it; no event message is used). A click on a
/// flight shows its seats; a click on a pilot opens their flight on the Flights tab.</summary>
void poll_list() {
    void* l = list_iface();
    if (!l) return;
    const int sel = reinterpret_cast<ListGet_t>(vtable_slot(l, kListGetSelected))(l, nullptr);
    if (sel == g_list_sel) return;
    g_list_sel = sel;
    if (sel < 0 || static_cast<size_t>(sel) >= g_listed.size()) return;
    const int fi = P::flight_of_row(g_model, g_listed, sel);
    if (g_tab == P::Tab::Pilots) {
        const P::Pilot& p = g_model.pilots[static_cast<size_t>(g_listed[static_cast<size_t>(sel)].pilot)];
        if (fi < 0) {
            set_status((P::wide(p.callsign) + L" has no seat yet.").c_str());
            reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetSelected))(l, nullptr, -1);  // so the next click on the row counts
            g_list_sel = -1;
            return;
        }
        g_tab = P::Tab::Flights;
        LOG("lobby: a pilot's row opened its flight %d on the Flights tab", g_model.flights[static_cast<size_t>(fi)].index);
    } else if (fi < 0) {
        return;
    }
    g_picked = true;
    g_picked_index = g_model.flights[static_cast<size_t>(fi)].index;
    if (g_tab == P::Tab::Flights) LOG("lobby: flight %d picked", g_picked_index);
    render_picker();
}

/// <summary>The handler object the menu system calls (thiscall slots: 0 frame(), 1 activate(int), 2 refresh(int item) (command 5 from an item with GenerateEventMessage: the item number, so thiscall `ret 4`),
/// 3 handle_event(event*); MenuSystem calls no other slot). The signatures must match: thiscall pops the arguments.</summary>
class LobbyHandler {
public:
    virtual void frame() {
        if (g_mnu) {
            if (g_screen == Screen::Connect) {
                connect_frame();
            } else if (g_screen == Screen::Brief) {
                brief_screen_frame();
            } else {
                poll_list();
                session_frame();
            }
        }
    }
    // 0 when a popup or another screen opens over this one (MenuSystem +0xbde0), 1 when it is on top again (+0xbe70).
    virtual void activate(int on_top) {
        if (g_screen == Screen::Brief) brief_screen_activate(on_top != 0);
    }
    virtual void refresh(int /*item*/) {}
    virtual void handle_event(const int* ev) {
        if (!g_mnu || !ev) return;
        if ((g_screen == Screen::Host || g_screen == Screen::Join) && is_esc(ev)) {
            // The game has no yes/no box we can use here: Esc does not end a session (the Close / Leave button does).
            set_status(g_screen == Screen::Host ? L"Esc does not close the session: use Close session."
                                                : L"Esc does not leave the session: use Leave.");
            return;
        }
        if (g_screen == Screen::Brief) brief_screen_event(ev);
        const int item = clicked_item(ev);
        if (item <= 0) return;
        if (g_screen == Screen::Connect) {
            connect_click(item);
        } else if (g_screen == Screen::Brief) {
            brief_screen_click(item);
        } else {
            session_click(item);
        }
    }
};
LobbyHandler g_handler;

/// <summary>Posts the live popup's pop once; further calls do nothing until its ExitMenuCode ran.</summary>
void close_popup_screen() {
    if (!g_mnu || !g_popup_live || g_popup_closing) return;
    g_popup_closing = true;
    post(kCmdPop, 0);
}

/// <summary>The brief's popup is a second live screen on this DLL, so it gets a handler of its own (the brief's stays as it is).</summary>
class PopupHandler {
public:
    virtual void frame() {
        if (!g_mnu) return;
        if (g_popup_kind == PopupKind::Changes) brief_changes_frame();
        else brief_popup_frame();
    }
    virtual void activate(int /*on_top*/) {}
    virtual void refresh(int /*item*/) {}
    virtual void handle_event(const int* ev) {
        if (!g_mnu || !ev) return;
        if (g_popup_kind == PopupKind::Edit) brief_popup_event(ev);
        if (is_esc(ev)) {  // Esc is the same as CLOSE
            close_popup_screen();
            return;
        }
        const int item = clicked_item(ev);
        if (item <= 0) return;
        if (g_popup_kind == PopupKind::Changes) brief_changes_click(item);
        else brief_popup_click(item);
    }
};
PopupHandler g_popup_handler;

/// <summary>Which lobby screen is open: only the connect screen has an EDIT field; the host and join screens share
/// their items, so the session's role tells them apart (none: the join screen's wording).</summary>
Screen identify_screen() {
    // The brief screen has the one TEXTLIST the host and join screens do not have at its probe number.
    if (list_of(lobby_items().brief.kProbe)) return Screen::Brief;
    if (item_iface(CN().kAddress, kIfaceEdit)) return Screen::Connect;
    return net_session_role() == NetRole::Host ? Screen::Host : Screen::Join;
}

void init_connect_screen() {
    g_joining = false;
    // The connect screen is outside any session: one still open (a way out we did not see) closes here.
    if (net_session_role() != NetRole::None) {
        LOG("lobby: a session was still open on the connect screen; closing it");
        net_session_close();
    }
    const std::wstring callsign = active_callsign();
    set_text(CN().kCallsign, callsign.empty() ? L"(no callsign)" : callsign.c_str());
    wchar_t address[kLobbyAddressChars + 1] = {};
    const bool have_options = read_option(kAddressSection, kAddressKey, address, _countof(address));
    g_saved_address = address;
    if (void* e = item_iface(CN().kAddress, kIfaceEdit)) {
        reinterpret_cast<SetText_t>(vtable_slot(e, kEditSet))(e, nullptr, address);
    }
    set_text(CN().kStatus, L"Not connected.");
    LOG("lobby: connect screen opened (callsign \"%ls\", saved address \"%ls\"%s)", callsign.c_str(), address,
        have_options ? "" : ", Options.ini not available");
}

void init_session_screen() {
    g_join_ready_shown = -1;
    const bool host = g_screen == Screen::Host;
    const NetRole role = net_session_role();
    g_next_roster = 0;
    g_refusal_shown = false;
    g_lacking_shown.clear();
    g_lacking.clear();
    g_tab = P::Tab::Flights;
    g_listed_valid = false;
    g_list_sel = -1;
    g_model = P::Model();
    g_logged_flights = ~size_t(0);
    if (g_host_briefing.exchange(false)) LOG("lobby: host Briefing: back on the host screen");
    lobby_briefing_closed();
    if (role != (host ? NetRole::Host : NetRole::Client)) {
        set_text(SS().kHeader, L"Not in a session");
        set_status(L"The session has ended. Go back to start a new one.");
    } else if (host) {
        if (g_launches) host_lobby_launch(g_launches);  // back from the flight: no longer flying, no late joins
        set_text(SS().kHeader, L"Starting the host...");
        set_status(g_launches ? L"Set up the next mission, then Launch." : L"Waiting for players. Set up the mission when you are ready.");
    } else {
        set_text(SS().kHeader, (L"Host at " + g_join_address).c_str());
        set_status(g_ready ? L"Ready." : L"Pick a seat, then Ready.");
    }
    if (!g_pending_status.empty() && role != NetRole::None) set_status(g_pending_status.c_str());
    g_pending_status.clear();
    // A popup route out would leave the session open without net_session_close: the icon stays disabled here.
    if (SS().kSysMenu > 0) lobby_menu::set_enabled(SS().kSysMenu, false);
    session_tab_rules_open();
    LOG("lobby: %s screen opened", host ? "host" : "join");
}

/// <summary>Logs loose screen files our MenuSystem.ini sections override (MenuSystem.ini is looked up first).</summary>
void log_overridden_screen_files() {
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring game = (n && n < MAX_PATH) ? exe : L"";
    game = game.substr(0, game.find_last_of(L'\\') + 1);
    const std::wstring data = config::game_data_dir();
    for (const wchar_t* screen : {kLobbyScreen, kLobbyHostScreen, kLobbyJoinScreen, kLobbyBriefScreen}) {
        for (const std::wstring& dir : {game, game + L"Menu\\", data.empty() ? data : data + L"\\Menu\\"}) {
            if (dir.empty()) continue;
            const std::wstring file = dir + screen + L".ini";
            if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES) {
                LOG("lobby: %ls exists; the lobby's own [%ls] is used instead", file.c_str(), screen);
            }
        }
    }
}

void pin_this_module() {
    static bool done = false;
    if (done) return;
    done = true;
    log_overridden_screen_files();  // here, not in the file-read hook: a shell call, outside the file service's lock
    HMODULE self = nullptr;
    const BOOL ok = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                       reinterpret_cast<LPCWSTR>(&pin_this_module), &self);
    LOG("lobby: mod DLL pinned as menu code: %s", ok ? "ok" : "FAILED");
}

}  // namespace

bool lobby_select_theatre(const std::string& theatre) { return select_terrain(theatre); }

namespace lobby_menu {

void set_text(int item, const wchar_t* text) { hooks::set_text(item, text); }

std::wstring edit_text(int item) {
    wchar_t buf[64] = {};
    if (void* e = item_iface(item, kIfaceEdit)) reinterpret_cast<GetText_t>(vtable_slot(e, kEditGet))(e, nullptr, buf, _countof(buf));
    buf[_countof(buf) - 1] = L'\0';
    return buf;
}

void set_edit(int item, const wchar_t* text) {
    if (void* e = item_iface(item, kIfaceEdit)) reinterpret_cast<SetText_t>(vtable_slot(e, kEditSet))(e, nullptr, text ? text : L"");
}

bool set_enabled(int item, bool enabled) {
    static int state = 0;  // 0 = unchecked, 1 = the interface is the analysed one, -1 = refused
    void* hs = state < 0 ? nullptr : item_iface(item, kIfaceHotspot);
    if (!hs) return false;
    if (state == 0) {
        HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
        const bool ok = mnu_dll && is_expected_build(mnu_dll, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll") &&
                        *static_cast<void**>(hs) == at_rva(mnu_dll, kHotspotVtableRva);
        state = ok ? 1 : -1;
        LOG(ok ? "lobby: toolbar buttons are enabled and disabled through the HOTSPOT interface (slot 4)"
               : "lobby: the toolbar's HOTSPOT interface is not as analysed; the buttons stay enabled");
        if (!ok) return false;
    }
    reinterpret_cast<SetEnabledFn>(vtable_slot(hs, kHotspotSetEnabled))(hs, nullptr, enabled ? 1 : 0);
    return true;
}

bool set_active(int item, bool active) {
    static int state = 0;  // 0 = unchecked, 1 = MenuSystem is the analysed build, -1 = refused
    if (state == 0) {
        HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
        state = mnu_dll && is_expected_build(mnu_dll, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll") ? 1 : -1;
        LOG(state > 0 ? "lobby: popup items are shown and hidden through the item's SetActive (slot 3)" : "lobby: MenuSystem is not the analysed build; popup items cannot be hidden");
    }
    void* it = state < 0 ? nullptr : item_iface(item, 0);
    if (!it) return false;
    reinterpret_cast<SetEnabledFn>(vtable_slot(it, kItemSetActive))(it, nullptr, active ? 1 : 0);
    return true;
}

bool open_popup(const wchar_t* name) {
    static int state = 0;  // 0 = unchecked, 1 = MenuSystem is the analysed build, -1 = refused
    if (!g_mnu || !name || !*name) return false;
    if (state == 0) {
        HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
        state = mnu_dll && is_expected_build(mnu_dll, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll") ? 1 : -1;
        LOG(state > 0 ? "lobby: popups open through MenuSystem slot 0x30 and the (2, -1) command, close with (1, 0)"
                      : "lobby: MenuSystem is not the analysed build; the briefing's popup does not open");
    }
    if (state < 0) return false;
    g_popup_request.request(name);
    reinterpret_cast<SetPending_t>(vtable_slot(g_mnu, kMnuSetPending))(g_mnu, nullptr, name);
    hooks::post(kCmdOpenOver, -1);
    return true;
}

void close_popup() { close_popup_screen(); }

int pointer_item() {
    return g_mnu ? reinterpret_cast<ItemUnderPointer_t>(vtable_slot(g_mnu, kMnuItemUnderPointer))(g_mnu, nullptr) : 0;
}

int hovered_item() {
    if (!g_mnu) return 0;
    const auto screen = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(g_mnu) + kMnuScreenPtr);
    if (!screen) return 0;
    const int idx = *reinterpret_cast<const int*>(screen + kScrHoverIndex);
    if (idx < 0 || idx >= *reinterpret_cast<const int*>(screen + kScrItemCount)) return 0;
    const int n = std::min(*reinterpret_cast<const int*>(screen + kScrNumbered), kScrNumberMapMax);
    const int* map = reinterpret_cast<const int*>(screen + kScrNumberMap);
    for (int k = 1; k <= n; ++k)
        if (map[k - 1] == idx) return k;
    return 0;
}

int hovered_item_where(bool (*has_info)(int item), int count) {
    const int item = hovered_item();
    return item >= 1 && item <= count && has_info(item) ? item : 0;
}

void post(int cmd, int arg) {
    if (g_mnu) hooks::post(cmd, arg);
}

bool list_fill(int item, const std::vector<picker::ListRow>& rows, bool keep_top, int selected, int visible_rows) {
    void* l = list_of(item);
    if (!l) return false;
    const int top = keep_top ? reinterpret_cast<ListGet_t>(vtable_slot(l, kListGetTop))(l, nullptr) : 0;
    reinterpret_cast<ListGet_t>(vtable_slot(l, kListClear))(l, nullptr);
    for (size_t i = 0; i < rows.size(); ++i)
        for (int c = 0; c < picker::kColumns; ++c)
            if (!rows[i].cell[c].empty())
                reinterpret_cast<ListSetCell_t>(vtable_slot(l, kListSetCell))(l, nullptr, static_cast<int>(i), c, rows[i].cell[c].c_str(),
                                                                              kCellLeft, rows[i].selectable() ? 1 : 0);
    const int last = std::max(0, static_cast<int>(rows.size()) - visible_rows);
    reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetTop))(l, nullptr, std::min(std::max(top, 0), last));
    reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetSelected))(l, nullptr, selected);
    return true;
}

int list_top(int item) {
    void* l = list_of(item);
    return l ? reinterpret_cast<ListGet_t>(vtable_slot(l, kListGetTop))(l, nullptr) : -1;
}

void list_set_top(int item, int top) {
    if (void* l = list_of(item)) reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetTop))(l, nullptr, (std::max)(top, 0));
}

int list_selected(int item) {
    void* l = list_of(item);
    return l ? reinterpret_cast<ListGet_t>(vtable_slot(l, kListGetSelected))(l, nullptr) : -1;
}

void list_select(int item, int row) {
    if (void* l = list_of(item)) reinterpret_cast<ListSet_t>(vtable_slot(l, kListSetSelected))(l, nullptr, row);
}

bool launch_follow_due() {
    const Roster r = read_roster(false);
    return r.have && hooks::launch_follow_due(r.launch_seq, g_flown, g_ready, r.you, g_ready_mission, r.mission_id);
}

void* service(const wchar_t* tag) {
    void* p = nullptr;
    if (g_sys) reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysGetService))(g_sys, nullptr, tag, &p);
    return p;
}

void release_service(const wchar_t* tag, void* svc) {
    if (g_sys && svc) reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysReleaseService))(g_sys, nullptr, tag, &svc);
}

void* menu_ini(int which) {
    using Ini_t = void*(__fastcall*)(void*, void*, int);
    return g_mnu ? reinterpret_cast<Ini_t>(vtable_slot(g_mnu, kMnuIni))(g_mnu, nullptr, which) : nullptr;
}

Who who() {
    Who w;
    w.host = net_session_role() == NetRole::Host;
    w.ready = g_ready;
    const Roster r = read_roster(w.host);
    if (!r.have) return w;
    w.you = r.you;
    for (size_t i = 0; i < r.count; ++i)
        if (r.rows[i].callsign[0] && r.rows[i].seat != net::kNoSeat) {
            w.seats.push_back(r.rows[i].seat);
            w.names.push_back(widen(r.rows[i].callsign));
        }
    return w;
}

bool toggle_ready(std::wstring* message) {
    if (g_ready) {
        g_ready = false;
        g_ready_mission = 0;
        world_lobby_ready(false, 0);
        LOG("lobby: Ready off (brief screen)");
        *message = L"Not ready.";
        g_next_roster = 0;
        return true;
    }
    const wchar_t* why = try_ready();
    *message = why ? why : L"Ready: the host can launch the mission.";
    g_next_roster = 0;
    return why == nullptr;
}

}  // namespace lobby_menu

bool lobby_host_briefing() { return g_host_briefing.load(); }

void lobby_host_briefing_end() {
    if (g_host_briefing.exchange(false)) LOG("lobby: host Briefing: ended on another screen");
}

namespace {
bool g_in_briefing = false;  // menu thread: a briefing screen is open (the roster says so)
}

void lobby_briefing_opened() {
    const NetRole role = net_session_role();
    if (role == NetRole::None) return;
    if (g_in_briefing) return;
    g_in_briefing = true;
    if (role == NetRole::Host)
        host_lobby_briefing(true);
    else
        world_lobby_briefing(true);
    LOG("lobby: in the briefing (the roster says so)");
}

void lobby_briefing_closed() {
    if (!g_in_briefing) return;
    g_in_briefing = false;
    const NetRole role = net_session_role();
    if (role == NetRole::Host)
        host_lobby_briefing(false);
    else if (role == NetRole::Client)
        world_lobby_briefing(false);
    LOG("lobby: back from the briefing");
}

bool game_option_int(const wchar_t* section, const wchar_t* key, int* out) {
    wchar_t buf[32] = {};
    return read_option(section, key, buf, _countof(buf)) && parse_int(buf, out);
}

namespace {

int g_in_hangar = 0;  // menu thread: inside the Hangar's event handler with the lobby's way back in it
int g_in_loadout = 0;  // menu thread: inside the Loadout screen's event handler
PostCommand_t g_post = nullptr;  // MNU's own PostCommand, once guard_fly has replaced its vtable slot

// The Hangar's Fly, from the lobby: back to the lobby screen instead (a client's Ready through the lobby's checks).
bool hangar_back(void* mnu, const char* how) {
    const int back = lobby_hangar_return_item();
    void* sel = nullptr;
    if (back <= 0) return false;
    reinterpret_cast<GetItem_t>(vtable_slot(mnu, kMnuGetItem))(mnu, nullptr, back, kIfaceSelection, &sel);
    if (!sel) {
        LOG("lobby: the Hangar's way back to the lobby is missing; Fly starts the flight");
        return false;
    }
    const NetRole role = net_session_role();
    lobby_briefing_closed();  // before Ready: closing the briefing never clears it
    if (role == NetRole::Client && !g_ready) {
        const wchar_t* why = try_ready();
        g_pending_status = why ? why : L"Ready: the host can launch the mission.";
    }
    LOG("lobby: Hangar %s (%s): back to the lobby", role == NetRole::Host ? "Done" : role == NetRole::Client ? "Ready" : "Fly after the session ended", how);
    const PostCommand_t post_cmd = g_post ? g_post : reinterpret_cast<PostCommand_t>(vtable_slot(mnu, kMnuPostCommand));
    post_cmd(mnu, nullptr, kCmdGoTo, back, kCmdArg);
    return true;
}

// The menu system's command, while the Hangar's handler runs: its fly command goes back to the lobby. (The Debrief's
// Accept posts nothing here: lobby_flow.cpp turns the screen it opens instead.)
void __fastcall guarded_post(void* mnu, void* edx, int cmd, int a, int b) {
    if (g_in_hangar > 0 && cmd == kCmdLeave && a == 1 && lobby_hangar_return_item() > 0 && hangar_back(mnu, "fly command"))
        return;
    if (g_in_loadout > 0 && cmd == kCmdLeave && a == 1 && net_session_role() != NetRole::None) {
        static bool logged = false;  // the Loadout screen's Fly starts the flight at once: here it is Back
        if (!logged) LOG("lobby: the Loadout screen's Fly goes back to the briefing instead of starting the flight");
        logged = true;
        g_post(mnu, edx, kCmdBack, 0, kCmdArg);
        return;
    }
    g_post(mnu, edx, cmd, a, b);
}

/// <summary>Replaces MNU's PostCommand vtable slot with guarded_post, once per MenuSystem.dll image.</summary>
void guard_fly(void* mnu) {
    // Once per MenuSystem.dll image: the game loads it again after each flight, with a stock vtable.
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    static HMODULE bad = nullptr;
    if (!mnu_dll || mnu_dll == bad) return;
    if (!is_expected_build(mnu_dll, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll")) {
        bad = mnu_dll;
        return;
    }
    void** slot = static_cast<void**>(at_rva(mnu_dll, kMnuVtableRva)) + kMnuPostCommand;
    if (*slot == reinterpret_cast<void*>(&guarded_post)) return;
    DWORD old = 0;
    if (*static_cast<void**>(mnu) != at_rva(mnu_dll, kMnuVtableRva) ||
        !VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        LOG("lobby: the Hangar's fly command is not guarded (menu system not as expected)");
        return;
    }
    g_post = reinterpret_cast<PostCommand_t>(*slot);
    *slot = reinterpret_cast<void*>(&guarded_post);
    VirtualProtect(slot, sizeof(void*), old, &old);
    LOG("lobby: the Hangar's fly command is guarded (MenuSystem PostCommand slot)");
}

}  // namespace

void lobby_menus_entered() {
    // The host's flight is over once the menus start again (the debrief comes first): no late joins into it.
    if (!g_launches || g_closed == g_launches || net_session_role() != NetRole::Host) return;
    g_closed = g_launches;
    host_lobby_launch(g_launches);
    LOG("lobby: the host is back in the menus after Launch %u; late joins closed", g_launches);
    if (host_has_clients()) {  // tell the clients the flight is over, so they take their world back
        net::HostCore::LobbyView v;
        const bool have = host_lobby_view(&v);
        net::WorldEndMsg m{};
        m.mission_id = have ? v.mission_id : 0;  // the mission published for this Launch: the host cannot change it from the flight
        if (!m.mission_id) LOG("lobby: WARNING: no published mission for the WorldEnd of Launch %u; clients will ignore it", g_launches);
        m.launch_seq = g_launches;
        m.reason = 1;
        uint8_t buf[sizeof(net::WorldEndMsg)];
        const size_t n = net::encode(m, buf, sizeof(buf));
        if (n && host_world_send_all(buf, n, true))
            LOG("lobby: the host left the flight; WorldEnd sent to %d client(s)", have ? static_cast<int>(v.clients) : -1);
        else
            LOG("lobby: the host left the flight; WorldEnd could not be sent to every client");
    }
}

uint32_t lobby_flown_launch() { return g_flown.load(); }

bool lobby_hangar_event(void* self, const int* ev) {
    if (!self || !ev) return false;
    void* mnu = *reinterpret_cast<void**>(static_cast<BYTE*>(self) + 4);  // the menu-code base class keeps MNU there
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    if (!mnu || !mnu_dll || *static_cast<void**>(mnu) != at_rva(mnu_dll, kMnuVtableRva)) return false;
    if (ev[0] != 3 || (ev[3] & 0xf) != 0 || ev[2] != 0) return false;  // a left-button release
    const int item = reinterpret_cast<ItemUnderPointer_t>(vtable_slot(mnu, kMnuItemUnderPointer))(mnu, nullptr);
    if (item != kHangarFly) return false;
    return hangar_back(mnu, "Fly");
}

void lobby_hangar_enter(void* self) {
    void* mnu = self ? *reinterpret_cast<void**>(static_cast<BYTE*>(self) + 4) : nullptr;
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    if (mnu && mnu_dll && *static_cast<void**>(mnu) == at_rva(mnu_dll, kMnuVtableRva)) guard_fly(mnu);
    ++g_in_hangar;
}

void lobby_loadout_event_enter(void* self) {
    void* mnu = self ? *reinterpret_cast<void**>(static_cast<BYTE*>(self) + 4) : nullptr;  // the menu-code base class keeps MNU there
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    if (mnu && mnu_dll && *static_cast<void**>(mnu) == at_rva(mnu_dll, kMnuVtableRva)) guard_fly(mnu);
    ++g_in_loadout;
}

void lobby_loadout_event_leave() {
    if (g_in_loadout > 0) --g_in_loadout;
}

void lobby_hangar_leave() {
    if (g_in_hangar > 0) --g_in_hangar;
}

std::wstring lobby_menu_code_path() {
    // Asked from the loading thread (module watch) and the menu thread: decided once, under a lock, as soon as
    // MenuSystem.dll is loaded (the decision holds for its later images: same build).
    static SRWLOCK lock = SRWLOCK_INIT;
    static int state = 0;  // 0 = undecided, 1 = ok, -1 = not available
    static std::wstring path;
    AcquireSRWLockExclusive(&lock);
    struct Unlock {
        ~Unlock() { ReleaseSRWLockExclusive(&lock); }
    } unlock;
    if (state != 0) return path;
    HMODULE mnu = GetModuleHandleW(L"MenuSystem.dll");
    if (!mnu) return {};  // not loaded yet: decide on a later read
    state = -1;
    if (!is_expected_build(GetModuleHandleW(nullptr), kExeTimestamp, kExeImageSize, "StrikeFighters2.exe") ||
        !is_expected_build(mnu, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll")) {
        LOG("lobby: not available (unexpected build); the Multiplayer button stays hidden");
        return path;
    }
    HMODULE self = nullptr;
    wchar_t buf[MAX_PATH] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&lobby_menu_code_path), &self) ||
        GetModuleFileNameW(self, buf, MAX_PATH) >= MAX_PATH) {
        LOG("lobby: not available (mod DLL path unknown); the Multiplayer button stays hidden");
        return path;
    }
    path = buf;
    state = 1;
    LOG("lobby: available, menu code %ls", path.c_str());
    return path;
}

}  // namespace LazyWorks::SF2Patch::hooks

using namespace LazyWorks::SF2Patch::hooks;

/// <summary>Menu-code entry point: the menu system calls it on the lobby screen's first frame.</summary>
extern "C" __declspec(dllexport) void __cdecl InitMenuCode(void* sys, void** handler) {
    if (handler) *handler = nullptr;
    if (!sys || !handler) return;
    if (g_screen == Screen::Brief && g_mnu && g_sys == sys && !g_popup_live) {
        // A second screen of ours over the live brief (its popup): the brief's state and service stay as they are. See lazy-sf2-recon: recon-notes §42.1.
        void* again = nullptr;
        reinterpret_cast<Service_t>(vtable_slot(sys, kSysGetService))(sys, nullptr, L"MNU", &again);
        if (again) reinterpret_cast<Service_t>(vtable_slot(sys, kSysReleaseService))(sys, nullptr, L"MNU", &again);
        g_popup_live = true;
        g_popup_closing = false;
        // The kind is what the brief asked for; the probe items only confirm it (they are logged, not trusted: live 2026-12-05 the changes
        // probe did not resolve at Init, so the popup was taken for a stray screen).
        const PopupKind asked = g_popup_request.take();
        LOG("lobby: popup init: MNU service again=%p brief's=%p, asked kind %d", again, g_mnu, static_cast<int>(asked));
        // Identified by the request (same sys as the live brief), not by the service pointer: live 2026-12-05 `again != g_mnu` rejected every popup.
        if (asked != PopupKind::None) {
            const bool confirmed = asked == PopupKind::Edit ? item_iface(lobby_items().popup.kSpeed, kIfaceEdit) != nullptr
                                                           : list_of(lobby_items().changes.kProbe) != nullptr;
            LOG("lobby: the briefing's %s popup opened (its probe item %s at Init)", asked == PopupKind::Edit ? "edit" : "changes",
                confirmed ? "resolves" : "does not resolve");
            g_popup_kind = asked;
            if (asked == PopupKind::Edit) brief_popup_open();
            else brief_changes_open();
            *handler = &g_popup_handler;
        } else {
            LOG("lobby: a second screen opened over the brief that is not its popup; closing it");
            post(kCmdPop, 0);  // no handler to close it: pop it so the brief comes back
            g_popup_kind = PopupKind::None;
            g_popup_request.clear();
            brief_popup_refused();
        }
        return;
    }
    g_popup_request.clear();  // a fresh screen: no popup request or popup state survives from an earlier one
    g_popup_live = false;
    g_popup_closing = false;
    g_popup_kind = PopupKind::None;
    g_sys = sys;
    g_mnu = nullptr;
    reinterpret_cast<Service_t>(vtable_slot(sys, kSysGetService))(sys, nullptr, L"MNU", &g_mnu);
    HMODULE mnu_dll = GetModuleHandleW(L"MenuSystem.dll");
    if (!g_mnu || !mnu_dll || *static_cast<void**>(g_mnu) != at_rva(mnu_dll, kMnuVtableRva)) {
        LOG("lobby: menu service not as expected; the lobby screen is inert");
        if (g_mnu) reinterpret_cast<Service_t>(vtable_slot(sys, kSysReleaseService))(sys, nullptr, L"MNU", &g_mnu);
        g_mnu = nullptr;
        return;
    }
    pin_this_module();
    guard_fly(g_mnu);  // before any session
    lobby_debrief_closed();
    g_screen = identify_screen();
    if (g_screen == Screen::Connect) {
        init_connect_screen();
    } else if (g_screen == Screen::Brief) {
        brief_screen_open();
    } else {
        init_session_screen();
    }
    *handler = &g_handler;
}

/// <summary>Menu-code exit: the menu system calls it when the lobby screen closes, before it frees the DLL reference.</summary>
extern "C" __declspec(dllexport) void __cdecl ExitMenuCode() {
    if (g_popup_live) {  // the popup closed: the brief under it lives on
        g_popup_live = false;
        g_popup_closing = false;
        if (g_popup_kind == PopupKind::Changes) brief_changes_close();
        else if (g_popup_kind == PopupKind::Edit) brief_popup_close();
        else {  // a popup we did not recognise was closed at once: nothing stays marked as open
            brief_popup_close();
            brief_changes_close();
        }
        g_popup_kind = PopupKind::None;
        return;
    }
    if (g_screen == Screen::Brief) brief_screen_close();
    session_tab_rules_close();
    if (g_sys && g_mnu) reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysReleaseService))(g_sys, nullptr, L"MNU", &g_mnu);
    g_mnu = nullptr;
    g_sys = nullptr;
    LOG("lobby: screen closed");
}
