#pragma once
// What the lobby's other menu code (the brief screen, lobby_brief_screen.cpp) uses of lobby_screen.cpp's menu access. All
// of it on the menu thread, while one of the lobby's screens is open.
#include <string>
#include <vector>

#include "hooks/lobby_picker.h"

namespace LazyWorks::SF2Patch::hooks::lobby_menu {

inline constexpr int kCmdGoTo = 3;  // go to the item's DestinationMenu
inline constexpr int kCmdBack = 4;  // go back (the stock Cancel buttons post it)

/// <summary>Sets a TEXT item's text (never empty: see kLobbyBlankKey).</summary>
void set_text(int item, const wchar_t* text);
std::wstring edit_text(int item);
void set_edit(int item, const wchar_t* text);
/// <summary>Enables or disables a HOTSPOT (icon button) item: disabled shows its disabled art and ignores clicks. False if the item or the
/// interface is not the analysed one (then the button simply stays as it is).</summary>
bool set_enabled(int item, bool enabled);
/// <summary>Shows or hides an item of any type (the item object's SetActive, slot 3; recon §42.2): a hidden item is not drawn, updated or
/// hit-tested. A TEXT item needs a non-empty text to hide. False if MenuSystem is not the analysed build.</summary>
bool set_active(int item, bool active);
/// <summary>Opens the screen `name` over the open one: MenuSystem slot 0x30 (SetPendingDestination) and the (2, -1) command; the lower
/// screen is frozen until it closes (recon §42.1). The popup exists a frame later. False if MenuSystem is not the analysed build.</summary>
bool open_popup(const wchar_t* name);
/// <summary>Closes the popup (the (1, 0) command). The lower screen reads what the popup left in its Activate(1). No-op if none is open.</summary>
void close_popup();
/// <summary>The item under the pointer (0: none), as the stock click test reads it; for the menu event hook.</summary>
int pointer_item();
/// <summary>The item number the pointer is over right now (0: none), from the screen's hover index: no press needed, unlike pointer_item.</summary>
int hovered_item();
/// <summary>The hovered item (hovered_item) if it is in 1..count and `has_info` accepts it (it has an info text), else 0.</summary>
int hovered_item_where(bool (*has_info)(int item), int count);
/// <summary>Posts a command to the menu system (go back, go to an item's screen...).</summary>
void post(int cmd, int arg);
/// <summary>Replaces the rows of the TEXTLIST `item` (the scroll position kept when keep_top) and selects `selected` (-1: none).
/// False if the list is not the one analysed.</summary>
bool list_fill(int item, const std::vector<picker::ListRow>& rows, bool keep_top, int selected, int visible_rows);
/// <summary>The top row of the TEXTLIST `item` (its scroll position); -1 when the item is not a list.</summary>
int list_top(int item);
/// <summary>Sets the top row of the TEXTLIST `item` (moves its scroll bar too); no-op when the item is not a list.</summary>
void list_set_top(int item, int top);
int list_selected(int item);  // -1: none
void list_select(int item, int row);

/// <summary>This pilot as the roster shows it: the host flag, its seat (-1: none) and every pilot's seat.</summary>
struct Who {
    bool host = false;
    int you = -1;
    std::vector<int> seats;
    std::vector<std::wstring> names;  // each pilot's callsign, in the order of `seats`
    bool ready = false;               // a joined pilot's Ready
};
/// <summary>A joined pilot's Ready on or off, as the join screen's button does it. True: Ready is on now. `message` says what happened.</summary>
bool toggle_ready(std::wstring* message);
Who who();
/// <summary>A joined pilot: the join screen would follow the host's Launch now (see launch_follow_due in lobby_logic.h).</summary>
bool launch_follow_due();

/// <summary>The system's GetService(tag) (null if none); give it back with release_service. Menu thread, a lobby screen open.</summary>
void* service(const wchar_t* tag);
void release_service(const wchar_t* tag, void* svc);
/// <summary>The open menu's ini (MenuSystem slot 0x5c: 1 = the screen's chain, 0 = the base ini); null if none.</summary>
void* menu_ini(int which);

}  // namespace LazyWorks::SF2Patch::hooks::lobby_menu

namespace LazyWorks::SF2Patch::hooks {
/// <summary>lobby_brief_screen.cpp: the brief screen's menu code, driven by lobby_screen.cpp's handler (frame, click, open, close).</summary>
void brief_screen_open();
void brief_screen_frame();
void brief_screen_click(int item);
/// <summary>Every menu event of the brief screen, before the click is read (the map pans and zooms from them).</summary>
void brief_screen_event(const int* ev);
void brief_screen_close();
/// <summary>The brief's handler was told a popup opened over it (on_top false) or closed (true): it stops refreshing and re-reads on return.</summary>
void brief_screen_activate(bool on_top);
/// <summary>The edit popup (a second live screen on this DLL, lobby_brief_screen.cpp): its open, per-frame, event, click and close calls.</summary>
void brief_popup_open();
void brief_popup_frame();
void brief_popup_event(const int* ev);
void brief_popup_click(int item);
void brief_popup_close();
/// <summary>The changes list (the brief's second popup, same plumbing): its open, per-frame, click and close calls.</summary>
void brief_changes_open();
void brief_changes_frame();
void brief_changes_click(int item);
void brief_changes_close();
/// <summary>A popup was refused as unidentified: forget that the brief opened one, so the next close is read right.</summary>
void brief_popup_refused();
}  // namespace LazyWorks::SF2Patch::hooks
