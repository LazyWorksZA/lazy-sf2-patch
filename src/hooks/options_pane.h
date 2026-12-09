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

}  // namespace LazyWorks::SF2Patch::hooks
