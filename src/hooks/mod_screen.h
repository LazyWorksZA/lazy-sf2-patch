#pragma once
// Popup screens of the mod over stock menu screens. All calls on the menu thread.
// See lazy-sf2-recon: recon-notes §42.1-42.2.
#include <cstddef>
#include <string>

namespace LazyWorks::SF2Patch::hooks::mod_screen {

/// <summary>One popup screen of ours.</summary>
struct Popup {
    virtual void opened() = 0;
    virtual void clicked(int item) = 0;
    virtual void closed() = 0;
    /// <summary>Called once per frame while this is the open popup.</summary>
    virtual void frame() {}
    /// <summary>Every menu event, before Esc and the click are read.</summary>
    virtual void event(const int* /*ev*/) {}
};

/// <summary>Registers a popup at startup; `ini_text` holds the [section] and its item sections.
/// A null `ini_text` means the sections are in the text of an earlier entry (one text, two popups).</summary>
void register_popup(const wchar_t* section, const wchar_t* ini_text, Popup* p);

/// <summary>Registers a popup whose screen file the lobby archive serves (LazySF2PatchLobby.cat): it adds nothing to MenuSystem.ini and opens
/// without that splice.</summary>
void register_archive_popup(const wchar_t* section, Popup* p);

/// <summary>The registered popups. A section registered twice counts once.</summary>
size_t popup_count();
/// <summary>The end of the DLL that owns the registry (the netcode DLL's ExitDLL; menu thread): closes an open popup, gives back its menu
/// service and forgets every registration, which point into that image. The next InitDLL registers them again.</summary>
void end();

/// <summary>True once a popup that needs the MenuSystem.ini splice is registered (MenuSystem.ini reads then need the splice).</summary>
bool has_popups();

/// <summary>Splices the registered popups into a MenuSystem.ini text; false (text untouched) if refused. Logs once.</summary>
bool splice_menu_system(std::wstring& text, bool wide);
/// <summary>Records that the spliced text never reached the game, so open() refuses.</summary>
void splice_not_delivered();

/// <summary>Opens the popup over the current screen; `mnu` is that screen's MNU service pointer. False if refused.</summary>
bool open(void* mnu, const wchar_t* section);

/// <summary>True when the next InitMenuCode is for a popup open() asked for (menu_code.cpp routes it here).</summary>
bool claims_init();
/// <summary>InitMenuCode and ExitMenuCode of the popups; see menu_code.cpp.</summary>
void init_menu_code(void* sys, void** handler);
void exit_menu_code();

/// <summary>Posts the pop once for the open popup.</summary>
void close();

/// True while a popup is open and for 500 ms after it closed (a click that outlives it must not reach the screen below).
bool recently_active();

bool edit_get(int item, std::wstring& out);
bool edit_set(int item, const std::wstring& text);
bool text_set(int item, const std::wstring& text);

}  // namespace LazyWorks::SF2Patch::hooks::mod_screen
