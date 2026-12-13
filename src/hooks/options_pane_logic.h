#pragma once
// Pure line layout for the scrolling Options pane. No game or Windows includes.
// Unit tested in tests/net_tests.cpp.
#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::hooks::pane {

enum class Kind { List, Text, Other };

/// One menu item of a page. `id` is the MenuItemNNN number. TEXT items carry y = TextPosition y - 3 and w = h = 0.
struct Item {
    int id;
    Kind kind;
    int x, y, w, h;
};

/// Items sharing a row. `h` is the tallest item height (22 when only TEXT).
struct Line {
    int y;
    int h;
    std::vector<int> ids;
    std::vector<Kind> kinds;  // parallel to ids
};

struct LineState {
    int dy;
    bool shown;
};

namespace detail {

inline std::wstring trim(std::wstring s) {
    while (!s.empty() && (s.back() == L'\r' || s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    size_t b = 0;
    while (b < s.size() && (s[b] == L' ' || s[b] == L'\t')) ++b;
    return s.substr(b);
}

/// Body lines of `[name]` (up to the next section), or empty when the section is missing.
inline std::vector<std::wstring> section_lines(const std::wstring& ini, const std::wstring& name) {
    std::vector<std::wstring> out;
    const std::wstring tag = L"[" + name + L"]";
    bool in = false;
    for (size_t p = 0; p < ini.size();) {
        size_t eol = ini.find(L'\n', p);
        if (eol == std::wstring::npos) eol = ini.size();
        const std::wstring line = trim(ini.substr(p, eol - p));
        p = eol + 1;
        if (!line.empty() && line[0] == L'[') {
            in = line == tag;
            continue;
        }
        if (in) out.push_back(line);
    }
    return out;
}

inline bool find_value(const std::vector<std::wstring>& lines, const wchar_t* key, std::wstring& value) {
    const size_t klen = std::wcslen(key);
    for (const std::wstring& l : lines) {
        if (l.size() > klen && l.compare(0, klen, key) == 0 && l[klen] == L'=') {
            value = trim(l.substr(klen + 1));
            return true;
        }
    }
    return false;
}

inline bool read_pair(const std::wstring& v, int& a, int& b) {
    wchar_t* end = nullptr;
    a = static_cast<int>(std::wcstol(v.c_str(), &end, 10));
    if (end == v.c_str() || *end != L',') return false;
    const wchar_t* q = end + 1;
    b = static_cast<int>(std::wcstol(q, &end, 10));
    return end != q;
}

inline bool read_int(const std::wstring& v, int& a) {
    wchar_t* end = nullptr;
    a = static_cast<int>(std::wcstol(v.c_str(), &end, 10));
    return end != v.c_str();
}

}  // namespace detail

/// Reads the page's MenuItemNNN=Name entries and each named section. INACTIVE items and items without a position
/// are left out.
inline std::vector<Item> items_from_ini(const std::wstring& ini, const std::wstring& page_section) {
    using namespace detail;
    std::vector<Item> items;
    for (const std::wstring& l : section_lines(ini, page_section)) {
        if (l.rfind(L"MenuItem", 0) != 0 || l.rfind(L"MenuItemType", 0) == 0) continue;
        const size_t eq = l.find(L'=');
        if (eq == std::wstring::npos) continue;
        int id = 0;
        if (!read_int(l.substr(8, eq - 8), id)) continue;
        const std::wstring name = trim(l.substr(eq + 1));
        const std::vector<std::wstring> body = section_lines(ini, name);
        std::wstring type, v;
        if (!find_value(body, L"MenuItemType", type) || type == L"INACTIVE") continue;
        Item it{id, Kind::Other, 0, 0, 0, 0};
        if (type == L"TEXT") {
            int x = 0, y = 0;
            if (!find_value(body, L"TextPosition", v) || !read_pair(v, x, y)) continue;
            it.kind = Kind::Text;
            it.x = x;
            it.y = y - 3;
        } else {
            if (!find_value(body, L"Position", v) || !read_pair(v, it.x, it.y)) continue;
            if (type == L"LIST") it.kind = Kind::List;
            if (find_value(body, L"Width", v)) read_int(v, it.w);
            if (find_value(body, L"Height", v)) read_int(v, it.h);
        }
        items.push_back(it);
    }
    return items;
}

/// Groups items into lines: sorted by y; an item joins the current line when y <= line y + 10.
inline std::vector<Line> lines_of(std::vector<Item> items) {
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.y < b.y; });
    std::vector<Line> lines;
    for (const Item& it : items) {
        if (lines.empty() || it.y > lines.back().y + 10) lines.push_back({it.y, 22, {}, {}});
        lines.back().ids.push_back(it.id);
        lines.back().kinds.push_back(it.kind);
        lines.back().h = (std::max)(lines.back().h, it.h);
    }
    return lines;
}

/// Smallest top line index such that everything from it to the last line fits in window_h; 0 when all fits.
inline int max_top(const std::vector<Line>& lines, int window_h) {
    if (lines.empty()) return 0;
    const int bottom = lines.back().y + lines.back().h;
    for (size_t t = 0; t < lines.size(); ++t)
        if (bottom - lines[t].y <= window_h) return static_cast<int>(t);
    return static_cast<int>(lines.size()) - 1;
}

/// Lines fully inside [0, window_h] with the first line at top.
inline int fit_count(const std::vector<Line>& lines, int window_h) {
    int n = 0;
    for (const Line& l : lines)
        if (l.y + l.h <= window_h) ++n;
    return n;
}

/// Per-line shift and visibility for the given top line (clamped to [0, max_top]).
inline std::vector<LineState> layout(const std::vector<Line>& lines, int top, int window_h) {
    std::vector<LineState> out;
    if (lines.empty()) return out;
    top = (std::clamp)(top, 0, max_top(lines, window_h));
    const int dy = -(lines[top].y - lines[0].y);
    for (const Line& l : lines) {
        const int ny = l.y + dy;
        out.push_back({dy, ny >= lines[0].y && ny + l.h <= window_h});
    }
    return out;
}

/// What the unlocked pane (Gameplay) does to one item when its line is shown or hidden. `saved` is the active state saved
/// when the line was hidden (1 or 0), -1 when it never was.
enum class HideAction { None, SaveAndDeactivate, Restore };

inline HideAction hide_action(bool line_shown, int saved) {
    if (!line_shown) return saved < 0 ? HideAction::SaveAndDeactivate : HideAction::None;
    return saved >= 0 ? HideAction::Restore : HideAction::None;
}

/// Which of two open pane drivers (0 = Graphics, 1 = Gameplay) gets the wheel and key input: the first whose page is shown,
/// -1 when neither is.
inline int input_target(bool shown0, bool shown1) { return shown0 ? 0 : shown1 ? 1 : -1; }

/// Width reduced so x + w <= limit, never below 0.
inline int narrowed_width(int x, int w, int limit) {
    return (std::max)(0, (std::min)(w, limit - x));
}

/// Wheel field change to scroll lines (positive result = toward the bottom). 120 per notch; a field going down (negative)
/// means wheel down. A partial notch still counts as one line. If live logs show other units, change only this.
inline int wheel_to_lines(int delta) {
    if (delta == 0) return 0;
    int n = delta / 120;
    if (n == 0) n = delta > 0 ? 1 : -1;
    return -n;
}

/// The game's wheel field is a running total. Remembers the last value and turns each read into lines; the first read gives 0.
struct WheelTracker {
    int last = 0;
    bool have = false;
    int step(int field) {
        const int d = have ? field - last : 0;
        last = field;
        have = true;
        return wheel_to_lines(d);
    }
};

/// True when a point in the 1024x768 menu space is inside the Graphics page's row panel (including the scroll bar strip).
inline bool in_wheel_panel(int mx, int my) { return mx >= 550 && mx < 1024 && my >= 180 && my < 640; }

/// A virtual-space coordinate (range starts at lo, spans extent) in a menu space of menu_extent.
inline int to_menu_space(int v, int lo, int extent, int menu_extent) {
    if (extent <= 0) return 0;
    return static_cast<int>(static_cast<long long>(v - lo) * menu_extent / extent);
}

}  // namespace LazyWorks::SF2Patch::hooks::pane
