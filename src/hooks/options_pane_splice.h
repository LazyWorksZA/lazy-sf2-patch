#pragma once
// Pure text edit of OptionsScreen.ini: the scroll bar for an Options page whose rows overflow its window (no game calls,
// unit tested).
#include <cwchar>
#include <string>
#include <vector>

#include "hooks/options_pane_logic.h"

namespace LazyWorks::SF2Patch::hooks {

inline constexpr int kPaneBarX = 434, kPaneBarW = 16;
inline constexpr int kPaneGap = 8;  // free space between the rows and the bar

namespace pane {

/// The page layout computed at splice time. bar_id is 0 when the rows fit.
struct PaneState {
    int bar_id = 0;
    std::vector<Line> lines;
    int window_h = 0;            // the window height the layout was computed for
    bool menu_mismatch = false;  // the page overflows but MenuSystem is not the expected build: no bar
};

}  // namespace pane

/// Replaces the value of `key` in section [name]; false when the section or key is missing.
inline bool set_section_value(std::wstring& text, const std::wstring& name, const std::wstring& key, const std::wstring& value) {
    const std::wstring tag = L"[" + name + L"]";
    size_t sec = std::wstring::npos;
    for (size_t p = text.find(tag); p != std::wstring::npos; p = text.find(tag, p + 1)) {
        if (p == 0 || text[p - 1] == L'\n') { sec = p; break; }
    }
    if (sec == std::wstring::npos) return false;
    const size_t body = text.find(L'\n', sec);
    if (body == std::wstring::npos) return false;
    size_t end = text.find(L"\n[", body);
    if (end == std::wstring::npos) end = text.size();
    const std::wstring needle = L"\n" + key + L"=";
    const size_t k = text.find(needle, body);
    if (k == std::wstring::npos || k >= end) return false;
    const size_t vstart = k + needle.size();
    size_t vend = text.find(L'\n', vstart);
    if (vend == std::wstring::npos) vend = text.size();
    const bool cr = vend > vstart && text[vend - 1] == L'\r';
    text.replace(vstart, (cr ? vend - 1 : vend) - vstart, value);
    return true;
}

/// The `Height=` of section [page], or `fallback` when the section or the key is missing.
inline int section_height(const std::wstring& text, const std::wstring& page, int fallback) {
    std::wstring v;
    int h = 0;
    if (pane::detail::find_value(pane::detail::section_lines(text, page), L"Height", v) && pane::detail::read_int(v, h) && h > 0) {
        return h;
    }
    return fallback;
}

/// Adds a scroll bar (section `bar_section`) to [page] when its rows overflow `window_h`, and only when `menu_ok` (MenuSystem
/// is the expected build, so the page overflows as the layout says). Narrows the lists that reach under the bar. Without
/// overflow, or when the page already has the bar, the text is left unchanged and bar_id is 0.
inline pane::PaneState splice_options_pane(std::wstring& out, const wchar_t* page, int window_h, const wchar_t* bar_section,
                                           bool menu_ok) {
    pane::PaneState st;
    st.window_h = window_h;
    const std::wstring header = std::wstring(L"[") + page + L"]";
    const size_t sec = out.find(header);
    const size_t body = sec == std::wstring::npos ? std::wstring::npos : out.find(L'\n', sec);
    if (body == std::wstring::npos) return st;
    if (out.find(std::wstring(L"[") + bar_section + L"]") != std::wstring::npos) return st;
    auto section_end = [&] {
        const size_t e = out.find(L"\n[", body + 1);
        return e == std::wstring::npos ? out.size() : e + 1;
    };
    size_t end = section_end();
    if (end == out.size() && out.back() != L'\n') {
        out += L"\r\n";
        end = out.size();
    }
    int max_id = 0;
    for (size_t p = out.find(L"MenuItem", body); p != std::wstring::npos && p < end; p = out.find(L"MenuItem", p + 8)) {
        if (p > 0 && out[p - 1] != L'\n') continue;
        int id = 0;
        if (swscanf_s(out.c_str() + p, L"MenuItem%d=", &id) == 1 && id > max_id) max_id = id;
    }
    if (max_id <= 0 || max_id > 994) return st;

    const std::vector<pane::Item> items = pane::items_from_ini(out, page);
    st.lines = pane::lines_of(items);
    if (pane::max_top(st.lines, window_h) > 0 && !menu_ok) {
        st.menu_mismatch = true;
        st.lines.clear();
    } else if (pane::max_top(st.lines, window_h) > 0) {
        // Narrow every LIST that reaches under the bar. Item names come from the page's MenuItemNNN=Name lines.
        for (const std::wstring& line : [&] {
                 std::vector<std::wstring> v;
                 for (size_t p = body + 1; p < end;) {
                     size_t eol = out.find(L'\n', p);
                     if (eol == std::wstring::npos || eol > end) eol = end;
                     v.push_back(out.substr(p, eol - p));
                     p = eol + 1;
                 }
                 return v;
             }()) {
            int id = 0;
            const size_t eq = line.find(L'=');
            if (line.rfind(L"MenuItem", 0) != 0 || line.rfind(L"MenuItemType", 0) == 0 || eq == std::wstring::npos ||
                swscanf_s(line.c_str(), L"MenuItem%d=", &id) != 1) {
                continue;
            }
            std::wstring name = line.substr(eq + 1);
            while (!name.empty() && (name.back() == L'\r' || name.back() == L' ')) name.pop_back();
            for (const pane::Item& it : items) {
                if (it.id != id || it.kind != pane::Kind::List || it.x + it.w <= kPaneBarX - kPaneGap) continue;
                set_section_value(out, name, L"Width", std::to_wstring(pane::narrowed_width(it.x, it.w, kPaneBarX - kPaneGap)));
            }
        }
        end = section_end();
        st.bar_id = max_id + 1;
        wchar_t item[96];
        swprintf_s(item, L"MenuItem%03d=%ls\r\n", st.bar_id, bar_section);
        out.insert(end, item);
        if (out.back() != L'\n') out += L"\r\n";
        wchar_t bar[400];
        swprintf_s(bar,
                   L"\r\n[%ls]\r\nMenuItemType=TEXTLIST\r\nPosition=%d,0\r\nWidth=%d\r\nHeight=%d\r\n"
                   L"TextSetting=MediumTextLeft\r\nScrollBarSetting=ScrollBarSetting\r\nColumnOffset01=0\r\nSpacing=3\r\n",
                   bar_section, kPaneBarX, kPaneBarW, window_h);
        out += bar;
    }
    return st;
}

}  // namespace LazyWorks::SF2Patch::hooks
