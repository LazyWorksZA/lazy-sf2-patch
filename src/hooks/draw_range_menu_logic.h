#pragma once
// Pure rules tying the Draw Range row to the Graphics Detail Level. No game includes. Unit tested in tests/net_tests.cpp.

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The Draw Range list index a Graphics Detail Level sets: Low and Normal 0 (Stock), High 1 (Far), Max 2 (Max).
/// -1 (no change) for Customize (4) and anything else.</summary>
inline int draw_range_for_level(int level) {
    if (level == 0 || level == 1) return 0;
    if (level == 2) return 1;
    if (level == 3) return 2;
    return -1;
}

/// <summary>True when the detail rows are enabled: only under Customize (4). A preset level greys them.</summary>
inline bool detail_row_active(int level) { return level == 4; }

/// <summary>True for the items a preset level greys: the 12 detail rows (5..16), their labels (0x17..0x22) and, when
/// draw_list_id is not 0, the Draw Range list and its label (draw_list_id + 1).</summary>
inline bool level_locks_item(int id, int draw_list_id) {
    if (id >= 5 && id <= 16) return true;
    if (id >= 0x17 && id <= 0x22) return true;
    return draw_list_id > 0 && (id == draw_list_id || id == draw_list_id + 1);
}

/// <summary>Whether the scroll pane activates an item: shown lines only, and locked items only under Customize.</summary>
inline bool pane_item_active(bool line_shown, int id, int draw_list_id, int level) {
    return line_shown && (!level_locks_item(id, draw_list_id) || detail_row_active(level));
}

}  // namespace LazyWorks::SF2Patch::hooks
