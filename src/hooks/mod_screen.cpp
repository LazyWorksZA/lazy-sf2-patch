// Popup screens of the mod: this DLL is their menu code (MenuCodeDLL in the spliced MenuSystem.ini), so the menu
// system calls InitMenuCode/ExitMenuCode (menu_code.cpp routes them here) and drives our handler like a stock screen's.
// See lazy-sf2-recon: recon-notes §42.1-42.2.
#include "hooks/mod_screen.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>

#include "hooks/hook_util.h"
#include "hooks/menu_code_pin.h"
#include "hooks/mod_screen_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks::mod_screen {
namespace {

constexpr DWORD kMnuTimestamp = 0x51d21fc1, kMnuImageSize = 0x41000;  // Core\MenuSystem.dll
constexpr DWORD kMnuVtableRva = 0x30274;
constexpr int kSysGetService = 0x08 / 4;      // GetService(tag, void** out)
constexpr int kSysReleaseService = 0x0c / 4;  // ReleaseService(tag, void** p)
constexpr int kMnuPostCommand = 0x24 / 4;     // PostCommand(cmd, a, b)
constexpr int kMnuSetPending = 0x30 / 4;      // SetPendingDestination(name)
constexpr int kMnuItemUnderPointer = 0x10 / 4;
constexpr int kMnuGetItem = 0x50 / 4;         // int GetItem(item, type, void** iface)
constexpr int kCmdOpenOver = 2, kCmdPop = 1, kCmdArg = 10;
constexpr int kIfaceSelection = 2, kIfaceText = 4, kIfaceEdit = 7;
constexpr int kTextSet = 0x0c / 4;  // TEXT SetText(text)
constexpr int kEditSet = 0x18 / 4;  // EDIT SetText(text)
constexpr int kEditGet = 0x1c / 4;  // EDIT GetText(buf, n)
constexpr size_t kEditChars = 256;

using Service_t = int(__fastcall*)(void* sys, void* edx, const wchar_t* tag, void** p);
using PostCommand_t = void(__fastcall*)(void* mnu, void* edx, int cmd, int a, int b);
using GetItem_t = int(__fastcall*)(void* mnu, void* edx, int item, int type, void** iface);
using SetPending_t = void(__fastcall*)(void* mnu, void* edx, const wchar_t* name);
using ItemUnderPointer_t = int(__fastcall*)(void* mnu, void* edx);
using SetText_t = void(__fastcall*)(void* iface, void* edx, const wchar_t* text);
using GetText_t = void(__fastcall*)(void* iface, void* edx, wchar_t* buf, size_t n);

struct Entry {
    std::wstring section;
    std::wstring ini;
    Popup* popup;
    bool archive;  // its screen file comes from the lobby archive: no splice
};
std::vector<Entry> g_entries;  // filled at startup, read on the menu thread

// Menu thread only.
std::wstring g_pending;      // set by open(), taken by InitMenuCode
ULONGLONG g_pending_at = 0;  // GetTickCount64 when it was set; a request nobody took goes stale
constexpr ULONGLONG kPendingStaleMs = 2000;
Popup* g_live = nullptr;     // the open popup
void* g_sys = nullptr;
void* g_mnu = nullptr;
void* g_open_mnu = nullptr;  // the opener's menu service, for a screen below that holds the system's one
bool g_mnu_owned = false;    // g_mnu came from GetService, so exit releases it
bool g_closing = false;
bool g_spliced = false;      // the last MenuSystem.ini read took our sections
int g_build = 0;             // 0 = unchecked, 1 = MenuSystem is the analysed build, -1 = refused

bool build_ok() {
    if (g_build == 0) {
        HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
        g_build = m && is_expected_build(m, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll") ? 1 : -1;
        if (g_build < 0) LOG("mod screen: MenuSystem is not the analysed build; popups of the mod do not open");
    }
    return g_build > 0;
}

void post(int cmd, int a) {
    reinterpret_cast<PostCommand_t>(vtable_slot(g_mnu, kMnuPostCommand))(g_mnu, nullptr, cmd, a, kCmdArg);
}

void* item_iface(int item, int type) {
    void* iface = nullptr;
    if (g_mnu) reinterpret_cast<GetItem_t>(vtable_slot(g_mnu, kMnuGetItem))(g_mnu, nullptr, item, type, &iface);
    return iface;
}

bool is_esc(const int* ev) { return ev[0] == 1 && (ev[3] & 0xf) != 0 && ev[2] == 1; }

int clicked_item(const int* ev) {
    int item = 0;
    if (ev[0] == 3 && (ev[3] & 0xf) == 0 && ev[2] == 0)
        item = reinterpret_cast<ItemUnderPointer_t>(vtable_slot(g_mnu, kMnuItemUnderPointer))(g_mnu, nullptr);
    return item > 0 && item_iface(item, kIfaceSelection) ? item : 0;
}

/// <summary>The handler object the menu system calls (thiscall slots 0 frame(), 1 activate(int), 2 refresh(int item),
/// 3 handle_event(event*)). The signatures must match: thiscall pops the arguments.</summary>
class Handler {
public:
    virtual void frame() {
        if (g_mnu && g_live) g_live->frame();
    }
    virtual void activate(int /*on_top*/) {}
    virtual void refresh(int /*item*/) {}  // clicks come from handle_event only, or each would count twice
    virtual void handle_event(const int* ev) {
        if (!g_mnu || !g_live || !ev) return;
        g_live->event(ev);
        if (!g_mnu || !g_live || g_closing) return;  // the popup may have closed itself
        if (is_esc(ev)) {
            close();
            return;
        }
        const int item = clicked_item(ev);
        if (item > 0) g_live->clicked(item);
    }
};
Handler g_handler;

std::wstring dll_path() {
    HMODULE self = nullptr;
    wchar_t buf[MAX_PATH] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&dll_path), &self) ||
        GetModuleFileNameW(self, buf, MAX_PATH) >= MAX_PATH)
        return {};
    return buf;
}

void pin_this_module() {
    static bool done = false;
    if (done) return;
    done = true;
    if (!kPinMenuCodeModule) return;  // the netcode DLL unloads (menu_code_pin.h)
    const bool ok = pin_module_of(reinterpret_cast<const void*>(&pin_this_module));
    LOG("mod screen: mod DLL pinned as menu code: %s", ok ? "ok" : "FAILED");
}

}  // namespace

namespace {
/// <summary>The entry of that section, or null: a second registration (the netcode DLL's InitDLL again in the same image) replaces it.</summary>
Entry* entry_of(const wchar_t* section) {
    for (Entry& e : g_entries)
        if (e.section == section) return &e;
    return nullptr;
}
}  // namespace

void register_popup(const wchar_t* section, const wchar_t* ini_text, Popup* p) {
    if (!section || !p) return;
    if (Entry* e = entry_of(section)) {
        *e = Entry{section, ini_text ? ini_text : L"", p, false};
        return;
    }
    g_entries.push_back({section, ini_text ? ini_text : L"", p, false});
}

void register_archive_popup(const wchar_t* section, Popup* p) {
    if (!section || !p) return;
    if (Entry* e = entry_of(section)) {
        *e = Entry{section, L"", p, true};
        return;
    }
    g_entries.push_back({section, L"", p, true});
}

size_t popup_count() { return g_entries.size(); }

void end() {
    exit_menu_code();  // an open popup is closed and its menu service given back
    g_pending.clear();
    g_pending_at = 0;
    g_entries.clear();  // they point into this image
}

namespace {
ULONGLONG g_closed_at = 0;
}

bool recently_active() { return g_live || (g_closed_at && GetTickCount64() - g_closed_at < 500); }

bool has_popups() {
    return std::any_of(g_entries.begin(), g_entries.end(), [](const Entry& e) { return !e.archive; });
}

void splice_not_delivered() { g_spliced = false; }

bool splice_menu_system(std::wstring& text, bool wide) {
    if (!has_popups()) return false;
    static bool refusal_logged = false;  // MenuSystem.ini is read on every return to the menus
    auto refuse = [&](const std::wstring& why) {
        g_spliced = false;
        if (!refusal_logged) LOG("mod screen: popups not added: %ls", why.c_str());
        refusal_logged = true;
        return false;
    };
    HMODULE mnu = GetModuleHandleW(L"MenuSystem.dll");
    if (!mnu) return refuse(L"MenuSystem.dll is not loaded");
    if (!build_ok()) return refuse(L"unexpected MenuSystem build");
    const std::wstring dll = dll_path();
    if (dll.empty()) return refuse(L"the mod DLL path is unknown");
    // An 8-bit file can't carry a non-ASCII path: the truncated MenuCodeDLL would give a screen with no way out.
    if (!wide && std::any_of(dll.begin(), dll.end(), [](wchar_t ch) { return ch > 0x7f; }))
        return refuse(L"MenuSystem.ini is 8-bit and the mod path is not ASCII");
    std::vector<detail::PopupText> texts;
    for (const Entry& e : g_entries) texts.push_back({e.section, e.ini, e.archive});
    const std::wstring all = detail::splice_text(texts);
    std::wstring why;
    std::wstring t = text;
    if (!splice_popups(t, all, dll, &why)) return refuse(why);
    text = std::move(t);
    g_spliced = true;
    static bool logged = false;
    if (!logged) LOG("mod screen: %zu popup screen(s) added to MenuSystem.ini",
                    static_cast<size_t>(std::count_if(g_entries.begin(), g_entries.end(), [](const Entry& e) { return !e.archive; })));
    logged = true;
    return true;
}

bool open(void* mnu, const wchar_t* section) {
    if (!mnu || !section || !*section || g_live || !build_ok()) return false;
    if (!g_pending.empty()) {
        if (GetTickCount64() - g_pending_at < kPendingStaleMs) return false;
        static bool stale_logged = false;
        if (!stale_logged) LOG("mod screen: a popup request was never taken; replaced by the new one");
        stale_logged = true;
        g_pending.clear();
    }
    const Entry* entry = nullptr;
    for (const Entry& e : g_entries)
        if (_wcsicmp(e.section.c_str(), section) == 0) entry = &e;
    if (!entry) return false;
    if (!entry->archive && !g_spliced) {
        static bool unspliced_logged = false;
        if (!unspliced_logged) LOG("mod screen: popup %ls is not in MenuSystem.ini; it does not open", section);
        unspliced_logged = true;
        return false;
    }
    HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
    if (!m || *static_cast<void**>(mnu) != at_rva(m, kMnuVtableRva)) {
        LOG("mod screen: the menu service is not as expected; popup %ls does not open", section);
        return false;
    }
    g_pending = section;
    g_open_mnu = mnu;
    g_pending_at = GetTickCount64();
    reinterpret_cast<SetPending_t>(vtable_slot(mnu, kMnuSetPending))(mnu, nullptr, section);
    reinterpret_cast<PostCommand_t>(vtable_slot(mnu, kMnuPostCommand))(mnu, nullptr, kCmdOpenOver, -1, kCmdArg);
    LOG("mod screen: opening popup %ls", section);
    return true;
}

void close() {
    if (!g_mnu || !g_live || g_closing) return;
    g_closing = true;
    post(kCmdPop, 0);
}

bool edit_get(int item, std::wstring& out) {
    void* e = item_iface(item, kIfaceEdit);
    if (!e) return false;
    wchar_t buf[kEditChars] = {};
    reinterpret_cast<GetText_t>(vtable_slot(e, kEditGet))(e, nullptr, buf, kEditChars);
    buf[kEditChars - 1] = L'\0';
    out = buf;
    return true;
}

bool edit_set(int item, const std::wstring& text) {
    void* e = item_iface(item, kIfaceEdit);
    if (!e) return false;
    reinterpret_cast<SetText_t>(vtable_slot(e, kEditSet))(e, nullptr, text.c_str());
    return true;
}

/// An empty text drops the item's text node, so it is set to a space instead.
bool text_set(int item, const std::wstring& text) {
    void* t = item_iface(item, kIfaceText);
    if (!t) return false;
    reinterpret_cast<SetText_t>(vtable_slot(t, kTextSet))(t, nullptr, text.empty() ? L" " : text.c_str());
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks::mod_screen

using namespace LazyWorks::SF2Patch::hooks;
using namespace LazyWorks::SF2Patch::hooks::mod_screen;

bool LazyWorks::SF2Patch::hooks::mod_screen::claims_init() {
    return !g_pending.empty() && GetTickCount64() - g_pending_at < kPendingStaleMs;
}

void LazyWorks::SF2Patch::hooks::mod_screen::init_menu_code(void* sys, void** handler) {
    if (handler) *handler = nullptr;
    if (!sys || !handler) return;
    std::wstring asked;
    asked.swap(g_pending);
    void* mnu = nullptr;
    reinterpret_cast<Service_t>(vtable_slot(sys, kSysGetService))(sys, nullptr, L"MNU", &mnu);
    void* const opener = g_open_mnu;
    g_open_mnu = nullptr;
    const bool owned = mnu != nullptr;
    if (!mnu && opener) {
        mnu = opener;
        static bool borrowed_logged = false;
        if (!borrowed_logged) LOG("mod screen: the menu service is held by the screen below; the popup uses the one it was opened with");
        borrowed_logged = true;
    }
    HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
    const bool service_ok = mnu && m && *static_cast<void**>(mnu) == at_rva(m, kMnuVtableRva);
    Popup* popup = nullptr;
    for (const Entry& e : g_entries)
        if (!asked.empty() && _wcsicmp(e.section.c_str(), asked.c_str()) == 0) popup = e.popup;
    if (!service_ok || !popup) {
        LOG("mod screen: a screen of ours opened without a usable request (%ls); closing it", asked.empty() ? L"none" : asked.c_str());
        if (mnu) {
            // No handler to close it: pop it so the screen below comes back, but only through a service we recognise.
            if (service_ok) {
                reinterpret_cast<PostCommand_t>(vtable_slot(mnu, kMnuPostCommand))(mnu, nullptr, kCmdPop, 0, kCmdArg);
            } else {
                static bool unknown_logged = false;
                if (!unknown_logged) LOG("mod screen: the menu service is not as expected; not posting a pop");
                unknown_logged = true;
            }
            if (owned) reinterpret_cast<Service_t>(vtable_slot(sys, kSysReleaseService))(sys, nullptr, L"MNU", &mnu);
        }
        return;
    }
    pin_this_module();
    g_sys = sys;
    g_mnu = mnu;
    g_mnu_owned = owned;
    g_live = popup;
    g_closing = false;
    LOG("mod screen: popup %ls opened", asked.c_str());
    popup->opened();
    *handler = &g_handler;
}

void LazyWorks::SF2Patch::hooks::mod_screen::exit_menu_code() {
    if (g_live) g_live->closed();
    g_live = nullptr;
    g_closed_at = GetTickCount64();
    g_closing = false;
    if (g_sys && g_mnu && g_mnu_owned)
        reinterpret_cast<Service_t>(vtable_slot(g_sys, kSysReleaseService))(g_sys, nullptr, L"MNU", &g_mnu);
    g_mnu_owned = false;
    g_mnu = nullptr;
    g_sys = nullptr;
}
