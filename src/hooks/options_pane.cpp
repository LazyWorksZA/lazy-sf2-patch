#include "hooks/options_pane.h"

#include <windows.h>

#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kMnuStamp = 0x51d21fc1, kMnuSize = 0x41000;
constexpr DWORD kRectDropdownCopyRva = 0x10130;  // ListField dropdown component: copy the item rect (this = item+0x77c)
constexpr int kMenuGetItem = 0x28 / 4;           // int GetItem(int id, int type, Control** out)

template <class T>
T& fld(void* obj, int off) { return *reinterpret_cast<T*>(static_cast<BYTE*>(obj) + off); }

using NodeSetPos_t = void(__thiscall*)(void* node, int x, int y);
using NodeSetClip_t = void(__thiscall*)(void* node, const int* rect);
using NodeGetSize_t = void(__thiscall*)(void* node, int* w, int* h);

/// <summary>MenuSystem.dll when it is the expected build, else null. Checked once; the module stays loaded while menus exist.</summary>
HMODULE menu_system() {
    static HMODULE mnu = nullptr;
    static bool checked = false;
    if (!checked) {
        HMODULE m = GetModuleHandleW(L"MenuSystem.dll");
        if (!m) return nullptr;
        checked = true;
        if (is_expected_build(m, kMnuStamp, kMnuSize, "MenuSystem.dll")) mnu = m;
    }
    return mnu;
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

bool pane_list_open(void* item) { return item && fld<int>(item, 0x48) != 0; }

bool pane_menu_ok() { return menu_system() != nullptr; }

}  // namespace LazyWorks::SF2Patch::hooks
