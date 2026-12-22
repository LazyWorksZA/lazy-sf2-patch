#include "hooks/lobby_cat.h"

#include <cstdint>
#include <cstring>
#include <cwctype>

#include "hooks/lobby_splice.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

struct Section {
    std::wstring name;
    std::wstring text;  // header line to the end of the body, every line ending in CRLF
};

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::vector<std::wstring> split_lines(const std::wstring& t) {
    std::vector<std::wstring> out;
    size_t p = 0;
    while (p < t.size()) {
        const size_t e = t.find(L'\n', p);
        std::wstring line = t.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        out.push_back(line);
        if (e == std::wstring::npos) break;
        p = e + 1;
    }
    return out;
}

/// <summary>The text before the first section and the sections, in order.</summary>
std::vector<Section> parse_sections(const std::wstring& t, std::wstring* head = nullptr) {
    std::vector<Section> out;
    for (const std::wstring& line : split_lines(t)) {
        if (!line.empty() && line.front() == L'[' && line.find(L']') != std::wstring::npos) {
            out.push_back({line.substr(1, line.find(L']') - 1), line + L"\r\n"});
        } else if (out.empty()) {
            if (head) *head += line + L"\r\n";
        } else {
            out.back().text += line + L"\r\n";
        }
    }
    return out;
}

const Section* find_section(const std::vector<Section>& v, const std::wstring& name) {
    for (const Section& s : v) {
        if (lower(s.name) == lower(name)) return &s;
    }
    return nullptr;
}

/// <summary>Key and value of a "key=value" line; false for any other line.</summary>
bool key_value(const std::wstring& line, std::wstring& key, std::wstring& value) {
    const size_t eq = line.find(L'=');
    if (eq == std::wstring::npos || eq == 0 || line.front() == L'[') return false;
    key = line.substr(0, eq);
    value = line.substr(eq + 1);
    return true;
}

std::vector<std::wstring> menu_items(const Section& s) {
    std::vector<std::wstring> items;
    for (const std::wstring& line : split_lines(s.text)) {
        std::wstring k, v;
        if (key_value(line, k, v) && lower(k).rfind(L"menuitem", 0) == 0 && !v.empty()) items.push_back(v);
    }
    return items;
}

/// <summary>Sets key=value in the section's text, replacing the line or adding it after the last key.</summary>
void set_value(Section& s, const std::wstring& key, const std::wstring& value) {
    std::wstring out;
    bool done = false;
    std::vector<std::wstring> lines = split_lines(s.text);
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    for (const std::wstring& line : lines) {
        std::wstring k, v;
        if (key_value(line, k, v) && lower(k) == lower(key)) {
            out += key + L"=" + value + L"\r\n";
            done = true;
        } else {
            out += line + L"\r\n";
        }
    }
    if (!done) out += key + L"=" + value + L"\r\n";
    s.text = out + L"\r\n";
}

bool names_a_section_key(const std::wstring& key) {
    static const wchar_t* const kKeys[] = {L"textsetting",  L"buttonsetting",         L"editfieldsetting",   L"infotextsetting", L"normalanimation",
                                           L"mouseoveranimation", L"mousedownanimation", L"disabledanimation"};
    const std::wstring k = lower(key);
    for (const wchar_t* c : kKeys) {
        if (k == c) return true;
    }
    return false;
}

std::string narrow_ascii(const std::wstring& w) {
    std::string out;
    for (wchar_t c : w) out += c < 0x80 ? static_cast<char>(c) : '?';
    return out;
}

}  // namespace

bool is_global_menu_key(const char* key) {
    return std::strcmp(key, "TXT_MENU_BACK") == 0 || std::strcmp(key, "TXT_MENU_BACK_MAIN_INFO") == 0 ||
           std::strcmp(key, "TXT_MENU_SYSTEMMENU_INFO") == 0;
}

/// <summary>One screen's file: the layout's `source` section and its items, written under the section name `header`, with `menu_code`, plus
/// the plain `sections` and the includes.</summary>
static bool build_screen(const std::wstring& layout, const wchar_t* source, const wchar_t* header, const wchar_t* text_file, const wchar_t* menu_code,
                  const wchar_t* const* extra_includes, const wchar_t* const* sections, const wchar_t* stock_ini, std::wstring& out, std::wstring* why) {
    const wchar_t* screen_name = source;
    auto fail = [&](const std::wstring& reason) {
        if (why) *why = reason;
        return false;
    };
    const std::vector<Section> all = parse_sections(layout);
    const Section* screen = find_section(all, screen_name);
    if (!screen) return fail(L"the layout has no [" + std::wstring(screen_name) + L"]");
    std::vector<std::wstring> wanted = {screen_name};
    std::vector<std::wstring> plain;
    for (; sections && *sections; ++sections) {
        if (!find_section(all, *sections)) return fail(L"the layout has no [" + std::wstring(*sections) + L"]");
        plain.push_back(*sections);
    }
    auto add = [&](const std::wstring& name) {
        for (const std::wstring& w : wanted) {
            if (lower(w) == lower(name)) return;
        }
        wanted.push_back(name);
    };
    for (const std::wstring& item : menu_items(*screen)) {
        if (!find_section(all, item)) {
            if (stock_ini) continue;  // the stock screen file's own item
            return fail(L"item " + item + L" has no section");
        }
        add(item);
    }
    for (const std::wstring& p : plain) add(p);
    for (size_t i = 1; i < wanted.size(); ++i) {  // the styles and animations the items name (the list grows while it is read)
        for (const std::wstring& line : split_lines(find_section(all, wanted[i])->text)) {
            std::wstring k, v;
            if (key_value(line, k, v) && names_a_section_key(k) && find_section(all, v)) add(v);
        }
    }
    std::wstring text;
    for (const Section& s : all) {
        bool in = false;
        for (const std::wstring& w : wanted) in = in || lower(w) == lower(s.name);
        if (!in) continue;
        Section c = s;
        if (lower(s.name) == lower(screen_name)) {
            set_value(c, L"MenuCodeDLL", menu_code);
            set_value(c, L"TextFilename", text_file);
            if (lower(header) != lower(screen_name)) c.text = L"[" + std::wstring(header) + L"]" + c.text.substr(c.text.find(L"\r\n"));
        }
        for (const std::wstring& pl : plain) {  // "Navigation.Host": the section's file name has a suffix so one layout holds both variants
            const size_t dot = pl.find(L'.');
            if (dot != std::wstring::npos && lower(pl) == lower(s.name))
                c.text = L"[" + pl.substr(0, dot) + L"]" + c.text.substr(c.text.find(L"\r\n"));
        }
        text += c.text;
    }
    // A screen file sees only its own sections (a MenuSystem.ini section sees that file's includes), so it includes the shared styles itself.
    for (const wchar_t* inc : {L"MenuSetting.ini", L"InfoTextSetting.ini", L"MouseAnimation.ini"}) text += std::wstring(L"#include \"") + inc + L"\"\r\n";
    for (; extra_includes && *extra_includes; ++extra_includes) text += std::wstring(L"#include \"") + *extra_includes + L"\"\r\n";
    if (stock_ini) text += std::wstring(L"#include \"") + stock_ini + L"\"\r\n";
    out = text;
    return true;
}

bool screen_ini(const std::wstring& layout, const wchar_t* screen_name, const wchar_t* text_file, std::wstring& out, std::wstring* why,
                const wchar_t* const* extra_includes) {
    return build_screen(layout, screen_name, screen_name, text_file, kConnectMenuCode, extra_includes, nullptr, nullptr, out, why);
}

bool cat_screen_ini(const std::wstring& layout, const CatScreen& screen, std::wstring& out, std::wstring* why) {
    return build_screen(screen.popup ? lobby_popups_ini() : layout, screen.source ? screen.source : screen.screen, screen.screen, screen.text_file,
                        screen.menu_code ? screen.menu_code : kConnectMenuCode, screen.includes, screen.sections, screen.stock_ini, out, why);
}

LobbyAlias lobby_alias_of(const wchar_t* name) {
    return name && lower(name) == lower(kLobbyHostDoneScreen) ? LobbyAlias::HostDone : LobbyAlias::None;
}

const wchar_t* lobby_debrief_screen(const wchar_t* name, bool in_session, bool host) {
    if (!in_session || !name || lower(name) != L"debriefscreen") return nullptr;
    return host ? kLobbyDebriefHostScreen : kLobbyDebriefJoinScreen;
}

const wchar_t* lobby_single_mission_screen(const wchar_t* name, bool in_session, bool host) {
    if (!in_session || !host || !name || lower(name) != L"singlemissionscreen") return nullptr;
    return kLobbySingleMissionScreen;
}

bool lobby_name_ends_host_briefing(const wchar_t* name) {
    if (!name) return false;
    const std::wstring n = lower(name);
    return n == L"singlemissionscreen" || n == lower(kLobbySingleMissionScreen) || n == L"mainscreen";
}

std::vector<std::string> screen_keys(const std::wstring& ini) {
    std::vector<std::string> keys;
    for (const std::wstring& line : split_lines(ini)) {
        std::wstring k, v;
        if (!key_value(line, k, v)) continue;
        k = lower(k);
        if ((k != L"textstringid" && k != L"infotextstringid" && k != L"defaulttextstringid") || v.empty()) continue;
        const std::string key = narrow_ascii(v);
        bool seen = false;
        for (const std::string& s : keys) seen = seen || s == key;
        if (!seen) keys.push_back(key);
    }
    return keys;
}

bool screen_str(const std::vector<std::string>& keys, std::string& out, std::wstring* why) {
    auto fail = [&](const std::string& key, const wchar_t* reason) {
        if (why) *why = std::wstring(key.begin(), key.end()) + L": " + reason;
        return false;
    };
    std::vector<std::pair<std::string, std::string>> rows;
    for (const std::string& key : keys) {
        if (is_global_menu_key(key.c_str())) continue;
        if (key.size() > 31) return fail(key, L"the key is over 31 characters");
        const char* found = nullptr;
        std::string own;
        for (const ConnectStockText& t : kConnectStockTexts) {
            if (key == t.key) found = t.text;
        }
        if (!found) {
            for (const LobbyText& t : kLobbyTexts) {
                if (key == narrow_ascii(t.key)) {
                    own = narrow_ascii(t.text);
                    for (const wchar_t* c = t.text; *c; ++c) {
                        if (*c >= 0x80) return fail(key, L"the text is not ASCII");
                    }
                    found = own.c_str();
                }
            }
        }
        if (!found || !*found) return fail(key, L"no text for this key");
        rows.emplace_back(key, found);
    }
    std::string values;
    for (const auto& r : rows) values.append(r.second).push_back('\0');
    const uint32_t value_bytes = static_cast<uint32_t>(values.size()), count = static_cast<uint32_t>(rows.size());
    out.assign(reinterpret_cast<const char*>(&value_bytes), 4);
    out.append(reinterpret_cast<const char*>(&count), 4);
    for (const auto& r : rows) {
        std::string slot = r.first;
        slot.resize(32, '\0');
        out += slot;
    }
    out += values;
    return true;
}

void strip_archive_screens(std::wstring& text) {
    std::wstring head;
    const std::vector<Section> all = parse_sections(text, &head);
    auto archived = [](const std::wstring& name) {
        for (const CatScreen& c : kCatScreens) {
            if (lower(c.screen) == lower(name)) return true;
            for (const wchar_t* const* x = c.sections; *x; ++x) {
                if (lower(*x) == lower(name)) return true;
            }
        }
        return false;
    };
    std::vector<std::wstring> drop;
    for (const Section& s : all) {
        if (archived(s.name)) drop.push_back(s.name);
    }
    for (const Section& s : all) {
        if (!archived(s.name)) continue;
        for (const std::wstring& item : menu_items(s)) {
            bool shared = false;
            for (const Section& o : all) {
                if (archived(o.name)) continue;
                for (const std::wstring& other : menu_items(o)) shared = shared || lower(other) == lower(item);
            }
            if (!shared) drop.push_back(item);
        }
    }
    std::wstring out = head;
    for (const Section& s : all) {
        bool gone = false;
        for (const std::wstring& d : drop) gone = gone || lower(d) == lower(s.name);
        if (!gone) out += s.text;
    }
    text = out;
}

}  // namespace LazyWorks::SF2Patch::hooks
