#include "hooks/options_pane.h"

#include <windows.h>

#include <atomic>

#include "hooks/hook_util.h"
#include "hooks/draw_range_menu_logic.h"
#include "hooks/hooks.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kMnuStamp = 0x51d21fc1, kMnuSize = 0x41000;
constexpr DWORD kRectDropdownCopyRva = 0x10130;  // ListField dropdown component: copy the item rect (this = item+0x77c)
constexpr int kMenuGetItem = 0x28 / 4;           // int GetItem(int id, int type, Control** out)
constexpr DWORD kScreenUpdateRva = 0xc050;       // MenuSystem top screen update, once per frame (recon-notes section 42.1)
constexpr int kBarIface = 14;                    // TEXTLIST interface type
constexpr int kBarGetTop = 0x30 / 4, kBarSetTop = 0x34 / 4;
constexpr int kPageDetailLevelOff = 0x24;         // Graphics page: the Graphics Detail Level (0..4), set by the stock click handler
constexpr int kMenuIsActive = 1;                 // SubMenu interface slot 1: the page's shown flag
constexpr int kBarObjectBias = 0x4d4;            // TEXTLIST interface = object + 0x4d4
constexpr int kBarVisibleRowsOff = 0x53c;        // TEXTLIST object: rows that fit (Height / row step)
constexpr int kBarScrollBarOff = 0x780;          // TEXTLIST object: scroll bar component
constexpr int kBarRectOff = 0x28;                // TEXTLIST object: item rect
constexpr DWORD kScrollBarShowRva = 0x106b0;     // scroll bar component: Show(on, rect*, top)

template <class T>
T& fld(void* obj, int off) { return *reinterpret_cast<T*>(static_cast<BYTE*>(obj) + off); }

using NodeSetPos_t = void(__thiscall*)(void* node, int x, int y);
using NodeSetClip_t = void(__thiscall*)(void* node, const int* rect);
using NodeGetSize_t = void(__thiscall*)(void* node, int* w, int* h);

/// <summary>The loaded MenuSystem.dll when it is the expected build, else null. MenuSystem is freed and loaded again around
/// every flight, possibly at another base, so the build check is repeated whenever the base changes.</summary>
HMODULE menu_system() {
    static HMODULE checked_base = nullptr;
    static bool checked_ok = false;
    HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
    if (!m) return nullptr;
    if (m != checked_base) {
        checked_base = m;
        checked_ok = is_expected_build(m, kMnuStamp, kMnuSize, "MenuSystem.dll");
    }
    return checked_ok ? m : nullptr;
}

// TEXT item: node at +0x28 (text iface: +0x10 SetPosition, +0x40 SetClip), stored position +0x25c/+0x260, clip +0x264/+0x268.
void move_text_item(void* item, int dy) {
    fld<int>(item, 0x260) += dy;
    if (fld<int>(item, 0x264) > 0) {
        fld<int>(item, 0x268 + 4) += dy;
        fld<int>(item, 0x268 + 12) += dy;
    }
    void* node = fld<void*>(item, 0x28);
    if (!node) return;
    reinterpret_cast<NodeSetPos_t>(vtable_slot(node, 0x10 / 4))(node, fld<int>(item, 0x25c), fld<int>(item, 0x260));
    if (fld<int>(item, 0x264) > 0) {
        reinterpret_cast<NodeSetClip_t>(vtable_slot(node, 0x40 / 4))(node, &fld<int>(item, 0x268));
    }
}

// LIST (ListField) item: rect left/top/right/bottom at +0x28/+0x2c/+0x30/+0x34, origin +0x1c/+0x20; nodes: selected-text
// +0x520 (text iface), background +0x524 (surface iface: +0x14 SetPosition), down arrow +0x52c (+0x10 SetPosition, +0x1c size).
void move_list_item(void* item, int dy, HMODULE mnu) {
    const int ox = fld<int>(item, 0x1c), oy = fld<int>(item, 0x20);
    fld<int>(item, 0x2c) += dy;
    fld<int>(item, 0x34) += dy;
    const int left = fld<int>(item, 0x28), top = fld<int>(item, 0x2c), right = fld<int>(item, 0x30),
              bottom = fld<int>(item, 0x34);
    if (void* text = fld<void*>(item, 0x520)) {
        const int x = fld<int>(item, 0x53c) + ox + left, y = fld<int>(item, 0x540) + top + oy;
        reinterpret_cast<NodeSetPos_t>(vtable_slot(text, 0x10 / 4))(text, x, y);
        const int clip[4] = {left + ox, top + oy, right - 1 + ox - fld<int>(item, 0x820), bottom + oy};
        reinterpret_cast<NodeSetClip_t>(vtable_slot(text, 0x40 / 4))(text, clip);
    }
    if (void* bg = fld<void*>(item, 0x524)) {
        reinterpret_cast<NodeSetPos_t>(vtable_slot(bg, 0x14 / 4))(bg, left + ox, top + oy);
    }
    // The open list's rect and background +0x528 are computed on open, only when the visible row count (+0x51c)
    // differs from the last open (+0x9c90). After a move that cache is stale: clear the count so the next open recomputes.
    fld<int>(item, 0x51c) = 0;
    if (void* dd = fld<void*>(item, 0x528)) {
        reinterpret_cast<NodeSetPos_t>(vtable_slot(dd, 0x14 / 4))(dd, left + ox, bottom + oy);
    }
    if (void* arrow = fld<void*>(item, 0x52c)) {
        int w = 0, h = 0;
        reinterpret_cast<NodeGetSize_t>(vtable_slot(arrow, 0x1c / 4))(arrow, &w, &h);
        const int x = (right - w) + ox, y = ((bottom - top) - h) / 2 + top + oy;
        reinterpret_cast<NodeSetPos_t>(vtable_slot(arrow, 0x10 / 4))(arrow, x, y);
    }
    using CopyRect_t = void(__thiscall*)(void* component, const int* rect);
    reinterpret_cast<CopyRect_t>(at_rva(mnu, kRectDropdownCopyRva))(static_cast<BYTE*>(item) + 0x77c, &fld<int>(item, 0x28));
}

}  // namespace

bool pane_move_item(void* item, pane::Kind kind, int dy) {
    if (!item || kind == pane::Kind::Other) return false;
    HMODULE mnu = menu_system();
    if (!mnu) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG("options pane: MenuSystem.dll missing or unexpected build; items are not moved");
        }
        return false;
    }
    if (kind == pane::Kind::List) move_list_item(item, dy, mnu);
    else move_text_item(item, dy);
    return true;
}

void pane_set_item_active(void* item, bool on) {
    if (!item) return;
    using SetActive_t = void(__fastcall*)(void*, void*, int);
    reinterpret_cast<SetActive_t>(vtable_slot(item, 3))(item, nullptr, on ? 1 : 0);
}

void* pane_item_object(void* page, int id) {
    if (!page) return nullptr;
    void* menu = fld<void*>(page, 4);
    if (!menu) return nullptr;
    void* obj = nullptr;
    using GetItem_t = int(__fastcall*)(void*, void*, int, int, void**);
    reinterpret_cast<GetItem_t>(vtable_slot(menu, kMenuGetItem))(menu, nullptr, id, 0, &obj);
    return obj;
}

int pane_detail_level(void* page) {
    if (!page) return 4;
    const int level = fld<int>(page, kPageDetailLevelOff);
    return level >= 0 && level <= 4 ? level : 4;
}

bool pane_list_open(void* item) { return item && fld<int>(item, 0x48) != 0; }

bool pane_menu_ok() { return menu_system() != nullptr; }

int pane_bar_visible_rows(void* bar) {
    if (!bar) return 0;
    const int n = fld<int>(static_cast<BYTE*>(bar) - kBarObjectBias, kBarVisibleRowsOff);
    return n > 0 && n <= 200 ? n : 0;
}

namespace {

// Menu thread only.
struct PaneDriver {
    void* page = nullptr;
    int bar_id = 0;
    int draw_id = 0;  // the Draw Range list id (its label is draw_id + 1), 0 = none
    std::vector<pane::Line> lines;
    std::vector<int> applied_dy;  // per line, from the built position
    std::vector<char> shown;      // per line, from the last apply
    int window_h = 460;           // the page's row window height
    bool graphics_locks = true;   // Graphics page: item active state follows the detail level
    std::vector<std::vector<signed char>> saved;  // unlocked mode: per line and item, the active state saved while hidden, -1 = none
    int applied_top = -1;         // -1: nothing applied yet
    bool bar_drawn = true;        // the scroll bar's nodes may be visible (unknown at open)
};

PaneDriver g_drvs[2];  // [0] Graphics page, [1] Gameplay page: both are Init'ed at Options open and each keeps its own state

using BarGet_t = int(__fastcall*)(void*, void*);
using BarSet_t = void(__fastcall*)(void*, void*, int);

void* bar_object(PaneDriver& d) {
    if (!d.page) return nullptr;
    void* menu = fld<void*>(d.page, 4);
    if (!menu) return nullptr;
    void* bar = nullptr;
    using GetItem_t = int(__fastcall*)(void*, void*, int, int, void**);
    reinterpret_cast<GetItem_t>(vtable_slot(menu, kMenuGetItem))(menu, nullptr, d.bar_id, kBarIface, &bar);
    return bar;
}

bool any_list_open(PaneDriver& d) {
    for (const pane::Line& l : d.lines) {
        for (size_t k = 0; k < l.ids.size(); ++k) {
            if (l.kinds[k] != pane::Kind::List) continue;
            if (pane_list_open(pane_item_object(d.page, l.ids[k]))) return true;
        }
    }
    return false;
}

void apply_top(PaneDriver& d, int top) {
    const int level = pane_detail_level(d.page);
    const std::vector<pane::LineState> st = pane::layout(d.lines, top, d.window_h);
    using IsActive_t = int(__fastcall*)(void*, void*);
    for (size_t i = 0; i < d.lines.size() && i < st.size(); ++i) {
        const pane::Line& l = d.lines[i];
        const int delta = st[i].dy - d.applied_dy[i];
        for (size_t k = 0; k < l.ids.size(); ++k) {
            void* item = pane_item_object(d.page, l.ids[k]);
            if (!item) continue;
            if (delta) pane_move_item(item, l.kinds[k], delta);
            if (d.graphics_locks) {
                pane_set_item_active(item, pane_item_active(st[i].shown, l.ids[k], d.draw_id, level));
                continue;
            }
            signed char& saved = d.saved[i][k];
            switch (pane::hide_action(st[i].shown, saved)) {
                case pane::HideAction::SaveAndDeactivate:
                    saved = reinterpret_cast<IsActive_t>(vtable_slot(item, 2))(item, nullptr) ? 1 : 0;
                    pane_set_item_active(item, false);
                    break;
                case pane::HideAction::Restore:
                    pane_set_item_active(item, saved == 1);
                    saved = -1;
                    break;
                case pane::HideAction::None:
                    break;
            }
        }
        d.applied_dy[i] = st[i].dy;
        d.shown[i] = st[i].shown;
    }
    d.applied_top = top;
}

/// <summary>True while the driver's page is the shown page. Showing a page activates every child item, hiding it
/// deactivates them (MenuSystem +0xbd00). See lazy-sf2-recon: recon-notes options pane.</summary>
bool page_shown(PaneDriver& d) {
    void* menu = fld<void*>(d.page, 4);
    if (!menu) return false;
    return reinterpret_cast<int(__fastcall*)(void*, void*)>(vtable_slot(menu, kMenuIsActive))(menu, nullptr) != 0;
}

/// <summary>Showing the page re-activates every item, so deactivate again the rows the layout hides.</summary>
void keep_hidden_rows_hidden(PaneDriver& d) {
    using IsActive_t = int(__fastcall*)(void*, void*);
    for (size_t i = 0; i < d.lines.size() && i < d.shown.size(); ++i) {
        if (d.shown[i]) continue;
        const pane::Line& l = d.lines[i];
        for (size_t k = 0; k < l.ids.size(); ++k) {
            void* item = pane_item_object(d.page, l.ids[k]);
            if (item && reinterpret_cast<IsActive_t>(vtable_slot(item, 2))(item, nullptr)) pane_set_item_active(item, false);
        }
    }
}

/// <summary>Hides the TEXTLIST's scroll bar nodes. A deactivated TEXTLIST stops updating, so its bar stays drawn.
/// Showing the page marks the item dirty and its next update shows the bar again.</summary>
void hide_bar_nodes(void* bar) {
    HMODULE mnu = menu_system();
    if (!mnu || !bar) return;
    using Show_t = void(__thiscall*)(void* comp, int on, const int* rect, int top);
    BYTE* obj = static_cast<BYTE*>(bar) - kBarObjectBias;
    reinterpret_cast<Show_t>(at_rva(mnu, kScrollBarShowRva))(obj + kBarScrollBarOff, 0,
                                                              &fld<int>(obj, kBarRectOff), 0);
}

std::atomic<int> g_wheel_pending{0};  // whole lines queued by the mouse read, taken by the menu thread

bool key_pressed_edge(int vk, bool& prev) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !prev;
    prev = down;
    return edge;
}

/// <summary>True when the game window is the foreground window.</summary>
bool game_in_front() {
    HWND w = game_window();
    return w && GetForegroundWindow() == w;
}

void scroll_driver(PaneDriver& d, int lines) {
    void* bar = bar_object(d);
    if (!bar) return;
    const int cur = reinterpret_cast<BarGet_t>(vtable_slot(bar, kBarGetTop))(bar, nullptr);
    const int want = (std::clamp)(cur + lines, 0, pane::max_top(d.lines, d.window_h));
    if (want != cur) reinterpret_cast<BarSet_t>(vtable_slot(bar, kBarSetTop))(bar, nullptr, want);
}

/// <summary>Up/Down one line, PageUp/PageDown a window, Home/End to the ends, for the shown page's driver `d` (null when no
/// pane page is shown). Runs only while the game is in front and no list is open; key state is tracked every frame so a held
/// key does not fire late.</summary>
void pane_keys(PaneDriver* d) {
    static bool prev[6] = {};
    static const int vks[6] = {VK_UP, VK_DOWN, VK_PRIOR, VK_NEXT, VK_HOME, VK_END};
    const bool active = d && game_in_front() && !any_list_open(*d);
    int delta = 0;
    const int page = d ? (std::max)(1, pane::fit_count(d->lines, d->window_h)) : 1;
    const int amounts[6] = {-1, 1, -page, page, -100000, 100000};
    for (int i = 0; i < 6; ++i) {
        if (key_pressed_edge(vks[i], prev[i]) && active) delta += amounts[i];
    }
    if (delta) scroll_driver(*d, delta);
}

/// <summary>Applies the scroll position of one open driver, or hides its bar when its page is not shown.</summary>
void pane_apply(PaneDriver& d, void* bar, bool shown) {
    if (!shown) {
        if (d.bar_drawn) {
            hide_bar_nodes(bar);
            d.bar_drawn = false;
        }
        return;
    }
    d.bar_drawn = true;
    const int top = reinterpret_cast<BarGet_t>(vtable_slot(bar, kBarGetTop))(bar, nullptr);
    if (top >= 0 && top != d.applied_top && !any_list_open(d)) {
        apply_top(d, top);
        if (probe_output_dir()) LOG("options pane: top %d", top);
        return;
    }
    keep_hidden_rows_hidden(d);
}

void pane_frame() {
    const int wheel = g_wheel_pending.exchange(0);  // always taken, so stale lines never wait
    if (!pane_menu_ok()) return;
    void* bars[2] = {};
    bool shown[2] = {};
    for (int i = 0; i < 2; ++i) {
        if (!g_drvs[i].page) continue;
        bars[i] = bar_object(g_drvs[i]);
        shown[i] = bars[i] && page_shown(g_drvs[i]);
    }
    if (!bars[0] && !bars[1]) return;
    const int target = pane::input_target(shown[0], shown[1]);
    pane_keys(target >= 0 ? &g_drvs[target] : nullptr);
    if (target >= 0 && wheel != 0 && !any_list_open(g_drvs[target])) scroll_driver(g_drvs[target], wheel);
    for (int i = 0; i < 2; ++i) {
        if (bars[i]) pane_apply(g_drvs[i], bars[i], shown[i]);
    }
}

using ScreenUpdate_t = void(__fastcall*)(void*, void*, int);
ScreenUpdate_t o_ScreenUpdate = nullptr;
HMODULE g_frame_base = nullptr;

void __fastcall h_ScreenUpdate(void* self, void* edx, int a) {
    o_ScreenUpdate(self, edx, a);
    if (g_drvs[0].page || g_drvs[1].page) pane_frame();
}

}  // namespace

void options_pane_open(void* page, int bar_id, int draw_list_id, std::vector<pane::Line> lines, int window_h, bool graphics_locks) {
    PaneDriver& d = g_drvs[graphics_locks ? 0 : 1];
    d = PaneDriver{};
    g_wheel_pending = 0;
    if (!page || !bar_id || lines.empty() || !pane_menu_ok()) return;
    d.page = page;
    d.bar_id = bar_id;
    d.draw_id = draw_list_id;
    d.applied_dy.assign(lines.size(), 0);
    d.shown.assign(lines.size(), 1);
    d.window_h = window_h;
    d.graphics_locks = graphics_locks;
    d.saved.assign(lines.size(), {});
    for (size_t i = 0; i < lines.size(); ++i) d.saved[i].assign(lines[i].ids.size(), -1);
    d.lines = std::move(lines);
}

bool options_pane_reassert_locks() {
    PaneDriver& d = g_drvs[0];
    if (!d.page || !pane_menu_ok()) return false;
    const int level = pane_detail_level(d.page);
    for (size_t i = 0; i < d.lines.size() && i < d.shown.size(); ++i) {
        if (!d.shown[i]) continue;
        const pane::Line& l = d.lines[i];
        for (size_t k = 0; k < l.ids.size(); ++k) {
            if (!level_locks_item(l.ids[k], d.draw_id)) continue;
            pane_set_item_active(pane_item_object(d.page, l.ids[k]), detail_row_active(level));
        }
    }
    return true;
}

void options_pane_close(void* page) {
    for (PaneDriver& d : g_drvs) {
        if (d.page && d.page == page) d = PaneDriver{};
    }
    g_wheel_pending = 0;
}

void options_pane_mouse(int x, int y, int wheel_field, bool ours) {
    // Mouse read thread: touches no pane or menu state, only queues lines for pane_frame.
    static pane::WheelTracker tracker;
    const int lines = tracker.step(wheel_field);
    if (probe_output_dir() && ours && lines != 0) LOG("options pane: wheel field %d -> %d lines at (%d,%d)", wheel_field, lines, x, y);
    if (ours && lines != 0 && pane::in_wheel_panel(x, y)) g_wheel_pending += lines;
}

void options_pane_install_frame_hook() {
    HMODULE mnu = menu_system();
    if (!mnu) return;
    void* target = at_rva(mnu, kScreenUpdateRva);
    if (mnu == g_frame_base && *static_cast<const BYTE*>(target) == 0xE9) return;  // MinHook's JMP rel32: still hooked
    // A previous image at this base may have left an entry in MinHook; remove it so MH_CreateHook doesn't fail with
    // ALREADY_CREATED. Safe: mnu is a verified image, so the restored bytes are identical. An entry at an older,
    // different base is left alone (its image is freed; writing there is not safe), as OptionsScreen does.
    MH_STATUS s = MH_RemoveHook(target);
    (void)s;  // MH_ERROR_NOT_CREATED is expected
    g_frame_base = mnu;
    if (!create_and_enable(target, reinterpret_cast<void*>(&h_ScreenUpdate), reinterpret_cast<void**>(&o_ScreenUpdate),
                           "MenuSystem screen update (options pane)")) {
        LOG("options pane: screen update hook failed; the Graphics bar will not scroll the page");
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
