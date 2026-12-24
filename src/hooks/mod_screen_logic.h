#pragma once
// Pure text edit of MenuSystem.ini for the mod's popup screens (no game calls, unit tested).
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::hooks::mod_screen {
namespace detail {

inline std::wstring lower(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

inline std::wstring trim(const std::wstring& s) {
    const size_t a = s.find_first_not_of(L" \t\r");
    if (a == std::wstring::npos) return {};
    return s.substr(a, s.find_last_not_of(L" \t\r") + 1 - a);
}

/// Names of the [sections] that start a line in `t`.
inline std::vector<std::wstring> section_names(const std::wstring& t) {
    std::vector<std::wstring> names;
    for (size_t p = 0; p < t.size();) {
        size_t eol = t.find(L'\n', p);
        if (eol == std::wstring::npos) eol = t.size();
        if (t[p] == L'[') {
            const size_t close = t.find(L']', p);
            if (close != std::wstring::npos && close < eol) names.push_back(t.substr(p + 1, close - p - 1));
        }
        p = eol + 1;
    }
    return names;
}

/// [begin, end) of a section's body in `low` (already lower-cased), `name` lower-case.
inline bool section_range(const std::wstring& low, const std::wstring& name, size_t& begin, size_t& end) {
    const std::wstring header = L"[" + name + L"]";
    size_t p = low.find(header);
    while (p != std::wstring::npos && p > 0 && low[p - 1] != L'\n') p = low.find(header, p + 1);
    if (p == std::wstring::npos) return false;
    begin = low.find(L'\n', p);
    if (begin == std::wstring::npos) return false;
    ++begin;
    end = low.find(L"\n[", begin);
    end = (end == std::wstring::npos) ? low.size() : end + 1;
    return true;
}

/// Value of `key` in the body [begin, end) of `t` (empty if absent).
inline std::wstring get_key(const std::wstring& t, size_t begin, size_t end, const std::wstring& key) {
    const std::wstring prefix = lower(key) + L"=";
    for (size_t p = begin; p < end;) {
        size_t eol = t.find(L'\n', p);
        if (eol == std::wstring::npos || eol > end) eol = end;
        if (lower(t.substr(p, prefix.size())) == prefix) return trim(t.substr(p + prefix.size(), eol - p - prefix.size()));
        p = eol + 1;
    }
    return {};
}

/// Sets key=value in the body [begin, end): replaces an existing value, else adds the line at the end.
inline void set_key(std::wstring& t, size_t begin, size_t end, const std::wstring& key, const std::wstring& value) {
    const std::wstring prefix = lower(key) + L"=";
    for (size_t p = begin; p < end;) {
        size_t eol = t.find(L'\n', p);
        if (eol == std::wstring::npos || eol > end) eol = end;
        if (lower(t.substr(p, prefix.size())) == prefix) {
            const size_t v = p + prefix.size();
            size_t vend = t.find_first_of(L"\r\n", v);
            if (vend == std::wstring::npos || vend > end) vend = end;
            t.replace(v, vend - v, value);
            return;
        }
        p = eol + 1;
    }
    std::wstring line = key + L"=" + value + L"\r\n";
    if (end > 0 && t[end - 1] != L'\n') line.insert(0, L"\r\n");
    t.insert(end, line);
}

/// <summary>A registered popup: its section, its ini text for the MenuSystem.ini splice, and whether it comes from an archive instead
/// (the lobby cat serves its file, so it adds nothing to the splice).</summary>
struct PopupText {
    std::wstring section;
    std::wstring ini;
    bool archive;
};

/// <summary>The text mod_screen splices into MenuSystem.ini: the ini of every registered popup that is not an archive's, in order.</summary>
inline std::wstring splice_text(const std::vector<PopupText>& entries) {
    std::wstring all;
    for (const PopupText& e : entries) {
        if (e.archive || e.ini.empty()) continue;
        all += e.ini;
        if (all.back() != L'\n') all += L"\r\n";
    }
    return all;
}

}  // namespace detail

/// <summary>
/// Appends the popup screens of `popups_ini` to the MenuSystem.ini text and points each POPUP_MENU section at the
/// mod DLL (MenuCodeDLL). Refuses, with `why` set and the text untouched, if a section already exists, the DLL path is
/// not an absolute drive path usable in an ini value, or a MenuItemNNN line names a section `popups_ini` lacks.
/// </summary>
inline bool splice_popups(std::wstring& menu_system_ini, const std::wstring& popups_ini, const std::wstring& dll_path, std::wstring* why) {
    using namespace detail;
    auto fail = [&](const std::wstring& reason) {
        if (why) *why = reason;
        return false;
    };
    // The value runs to the end of the line, and MenuSystem treats a name with ':' as an absolute path.
    if (dll_path.size() < 4 || dll_path.size() > 200 || dll_path[1] != L':' || dll_path[2] != L'\\' ||
        dll_path.find_first_of(L"\r\n;[]") != std::wstring::npos) {
        return fail(L"the mod path is unusable in an ini value");
    }
    const std::vector<std::wstring> names = section_names(popups_ini);
    if (names.empty()) return fail(L"the popup text has no section");
    const std::wstring low_menu = lower(menu_system_ini);
    std::vector<std::wstring> lows;
    for (const std::wstring& n : names) {
        lows.push_back(lower(n));
        size_t b = 0, e = 0;
        if (section_range(low_menu, lows.back(), b, e) || low_menu.find(L"[" + lows.back() + L"]") == 0)
            return fail(L"MenuSystem.ini already defines [" + n + L"]");
    }
    std::wstring add = popups_ini;
    if (add.back() != L'\n') add += L"\r\n";
    // A MenuItem line naming no section may break the game's loader.
    for (size_t p = 0; p < add.size();) {
        size_t eol = add.find(L'\n', p);
        if (eol == std::wstring::npos) eol = add.size();
        if (add.compare(p, 8, L"MenuItem") == 0 && p + 8 < eol && std::iswdigit(add[p + 8])) {
            const size_t eq = add.find(L'=', p);
            if (eq != std::wstring::npos && eq < eol) {
                const std::wstring name = lower(trim(add.substr(eq + 1, eol - eq - 1)));
                bool found = false;
                for (const std::wstring& l : lows) found = found || l == name;
                if (!found) return fail(L"item " + name + L" has no section");
            }
        }
        p = eol + 1;
    }
    for (const std::wstring& l : lows) {
        const std::wstring low = lower(add);
        size_t b = 0, e = 0;
        if (!section_range(low, l, b, e)) return fail(L"a popup section could not be read");
        if (lower(get_key(add, b, e, L"MenuType")) == L"popup_menu") set_key(add, b, e, L"MenuCodeDLL", dll_path);
    }
    if (!menu_system_ini.empty() && menu_system_ini.back() != L'\n') menu_system_ini += L"\r\n";
    menu_system_ini += add;
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks::mod_screen
