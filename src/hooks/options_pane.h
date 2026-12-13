#pragma once
// Moves Options menu items after the page is built. See lazy-sf2-recon: recon-notes §48.
#include "hooks/options_pane_logic.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Moves a LIST or TEXT item down by dy pixels. Returns false (and does nothing) for Kind::Other, a null item or an unexpected MenuSystem build.</summary>
bool pane_move_item(void* item, pane::Kind kind, int dy);

/// <summary>Calls the item's vtable slot 3 (activate/deactivate).</summary>
void pane_set_item_active(void* item, bool on);

/// <summary>GetItem(id, 0) on the page's menu (page+4); null when absent.</summary>
void* pane_item_object(void* page, int id);

/// <summary>True when a LIST item's drop-down is open.</summary>
bool pane_list_open(void* item);

/// <summary>True when MenuSystem.dll is the expected build (the cached check the other pane_ functions use).</summary>
bool pane_menu_ok();

/// <summary>The Graphics page layout computed at splice time (menu_hooks.cpp). bar_id is 0 when the rows fit. Returns false when no layout is known.</summary>
bool pane_graphics_layout(int& bar_id, std::vector<pane::Line>& lines);

/// <summary>The TEXTLIST bar's own visible-row count (object +0x53c), or 0 when it looks wrong. `bar` is the type 14 interface.</summary>
int pane_bar_visible_rows(void* bar);

/// <summary>The page's Graphics Detail Level (field +0x24: 0 Low, 1 Normal, 2 High, 3 Max, 4 Customize). 4 for a null page or an out of range value, so nothing is locked by mistake.</summary>
int pane_detail_level(void* page);

/// <summary>Starts driving an open Options page, Graphics (`graphics_locks`) or Gameplay; each has its own driver, so both can be open at once (`window_h` is the row window height). `graphics_locks` is the Graphics page: its detail rows follow the Graphics Detail Level. Without it (Gameplay) the pane never forces an item active: a hidden line is saved and deactivated, and restored when shown again. Starts driving the open page: the layout is applied by the first frame that sees the page shown. Menu thread. A different page pointer replaces any earlier state.</summary>
void options_pane_open(void* page, int bar_id, int draw_list_id, std::vector<pane::Line> lines, int window_h, bool graphics_locks);

/// <summary>Re-sets the active state of the detail rows and the Draw Range row on the lines the pane shows (grey under a preset level). Lines scrolled out stay inactive. Graphics only: returns false when no Graphics pane is open, so the caller sets the state itself. Menu thread.</summary>
bool options_pane_reassert_locks();

/// <summary>Drops the driver of `page` (each page has its own) and all its state. Menu thread; first thing in the page's Exit.</summary>
void options_pane_close(void* page);

/// <summary>Mouse read feed: (x, y) in the 1024x768 menu space, raw wheel field (a running total). Called on every read so the running total stays current; queues scroll lines only when `ours` and the cursor is over the panel; the frame driver applies them. Any thread.</summary>
void options_pane_mouse(int x, int y, int wheel_field, bool ours);

/// <summary>Hooks MenuSystem's screen update (+0xc050) on this image of MenuSystem.dll, once per image. Menu thread.</summary>
void options_pane_install_frame_hook();

}  // namespace LazyWorks::SF2Patch::hooks
