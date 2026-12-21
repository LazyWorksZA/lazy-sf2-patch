#include "hooks/lobby_splice.h"

#include "hooks/lobby_cat.h"

#include "lobby_ini.h"
#include "lobby_popups_ini.h"

#include <cwchar>
#include <cstdint>
#include <cwctype>
#include <initializer_list>
#include <utility>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {
namespace {

std::wstring lower(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

// [begin, end) of a section's body: after its header line, up to the start of the next section's line.
bool section_range(const std::wstring& t, const std::wstring& name, size_t& begin, size_t& end) {
    const std::wstring header = L"[" + name + L"]";
    size_t p = 0;
    for (p = t.find(header); p != std::wstring::npos && p > 0 && t[p - 1] != L'\n'; p = t.find(header, p + 1)) {
    }
    if (p == std::wstring::npos) return false;
    begin = t.find(L'\n', p);
    if (begin == std::wstring::npos) return false;
    ++begin;
    end = t.find(L"\n[", begin);
    end = (end == std::wstring::npos) ? t.size() : end + 1;
    return true;
}

// Sets key=value in the section body [begin, end): replaces an existing value, else adds the line at the end.
void set_key(std::wstring& t, size_t begin, size_t& end, const std::wstring& key, const std::wstring& value) {
    const std::wstring prefix = lower(key) + L"=";
    for (size_t p = begin; p < end;) {
        size_t eol = t.find(L'\n', p);
        if (eol == std::wstring::npos || eol > end) eol = end;
        if (lower(t.substr(p, prefix.size())) == prefix) {
            const size_t v = p + prefix.size();
            size_t vend = t.find_first_of(L"\r\n", v);
            if (vend == std::wstring::npos || vend > end) vend = end;
            t.replace(v, vend - v, value);
            end = end - (vend - v) + value.size();
            return;
        }
        p = eol + 1;
    }
    std::wstring line = key + L"=" + value + L"\r\n";
    if (end > 0 && t[end - 1] != L'\n') line.insert(0, L"\r\n");
    t.insert(end, line);
    end += line.size();
}

}  // namespace

bool splice_main_screen_button(std::wstring& text) {
    std::wstring t = text;
    size_t b = 0, e = 0;
    if (!section_range(t, L"MultiplayerHotspot", b, e)) return false;
    if (lower(t.substr(b, e - b)).find(L"destinationmenu=" + lower(kLobbyScreen)) == std::wstring::npos) return false;
    set_key(t, b, e, L"Active", L"TRUE");
    set_key(t, b, e, L"Enabled", L"TRUE");
    // In the large style of the three above it, one more of their steps (74) below Campaign (790,404); Pilot Record
    // and Options move down so their spacing stays even above EXIT, which stays at (894,654).
    set_key(t, b, e, L"TextSetting", L"MainMenuText");
    set_key(t, b, e, L"TextPosition", L"790,478");
    for (const auto& [name, pos] : {std::pair{L"PilotRecordHotspot", L"790,545"}, std::pair{L"OptionsHotspot", L"790,600"}}) {
        if (section_range(t, name, b, e)) set_key(t, b, e, L"TextPosition", pos);
    }
    text = std::move(t);
    return true;
}

bool wrap_main_screen_mission(std::wstring& text, const std::wstring& replacement) {
    std::wstring t = text;
    size_t b = 0, e = 0;
    if (!section_range(t, L"MissionControl", b, e)) return false;
    for (size_t p = b; p < e;) {
        size_t eol = t.find(L'\n', p);
        if (eol == std::wstring::npos || eol > e) eol = e;
        const std::wstring line = lower(t.substr(p, eol - p));
        const size_t eq = line.find(L'=');
        if (line.rfind(L"singlemission", 0) == 0 && eq != std::wstring::npos &&
            line.find_first_not_of(L" \t", 13) == eq) {
            const size_t vb = line.find_first_not_of(L" \t", eq + 1);
            const size_t last = line.find_last_not_of(L" \t\r\n");
            if (vb == std::wstring::npos || last == std::wstring::npos || line.substr(vb, last + 1 - vb) != L"singlemission")
                return false;
            t.replace(p + vb, last + 1 - vb, replacement);
            text = std::move(t);
            return true;
        }
        p = eol + 1;
    }
    return false;
}

bool add_mission_control_entry(std::wstring& text, const std::wstring& dll) {
    const std::wstring low = lower(text);
    if (low.find(L"dllname=" + lower(dll)) != std::wstring::npos) return false;
    int top = 0;
    for (size_t p = low.find(L"[missioncontrol"); p != std::wstring::npos; p = low.find(L"[missioncontrol", p + 1)) {
        int n = 0;
        for (size_t i = p + 15; i < low.size() && low[i] >= L'0' && low[i] <= L'9'; ++i) n = n * 10 + (low[i] - L'0');
        if (n > top) top = n;
    }
    wchar_t head[32];
    swprintf_s(head, L"[MissionControl%03d]", top + 1);
    std::wstring t = text;
    if (!t.empty() && t.back() != L'\n') t += L"\r\n";
    t += std::wstring(head) + L"\r\nDLLName=" + dll + L"\r\n";
    text = std::move(t);
    return true;
}

bool splice_single_mission_for_lobby(std::wstring& text) {
    std::wstring t = text;
    size_t b = 0, e = 0;
    if (!section_range(t, L"CancelButton", b, e)) return false;
    set_key(t, b, e, L"DestinationMenu", kLobbyHostScreen);
    text = std::move(t);
    return true;
}

namespace {
int add_return_item(std::wstring& t, const wchar_t* screen, bool host);  // below
}  // namespace

int splice_debrief_for_lobby(std::wstring& text, bool host) {
    std::wstring t = text;
    size_t b = 0, e = 0;
    if (!section_range(t, L"ExitButton", b, e) || !section_range(t, L"ReflyButton", b, e)) return 0;  // Refly must hide
    const int id = add_return_item(t, L"DebriefScreen", host);
    if (!id || !section_range(t, L"ExitButton", b, e)) return 0;
    set_key(t, b, e, L"DestinationMenu", host ? kLobbyHostScreen : kLobbyJoinScreen);
    section_range(t, L"ReflyButton", b, e);
    set_key(t, b, e, L"Active", L"FALSE");
    set_key(t, b, e, L"Enabled", L"FALSE");
    set_key(t, b, e, L"TextPosition", L"4000,4000");
    if (section_range(t, L"MissionEditorButton", b, e)) {
        set_key(t, b, e, L"Active", L"FALSE");
        set_key(t, b, e, L"Enabled", L"FALSE");
        set_key(t, b, e, L"Position", L"4000,4000");
        set_key(t, b, e, L"DestinationMenu", L"DebriefScreen");
    }
    text = std::move(t);
    return id;
}

int screen_item_number(const std::wstring& text, const wchar_t* screen, const wchar_t* item) {
    size_t b = 0, e = 0;
    if (!section_range(text, screen, b, e)) return 0;
    const std::wstring want = lower(item);
    for (size_t p = text.find(L"MenuItem", b); p != std::wstring::npos && p < e; p = text.find(L"MenuItem", p + 8)) {
        if (p > 0 && text[p - 1] != L'\n') continue;
        int id = 0;
        if (swscanf_s(text.c_str() + p, L"MenuItem%d=", &id) != 1) continue;
        const size_t v = text.find(L'=', p) + 1;
        size_t eol = text.find_first_of(L"\r\n", v);
        if (eol == std::wstring::npos) eol = text.size();
        if (lower(text.substr(v, eol - v)) == want) return id;
    }
    return 0;
}

namespace {

// Adds the hidden [LazyLobbyReturn] TEXTBUTTON (to the host or join screen) as the screen's next MenuItem; returns
// its number, or 0 (t untouched) if the screen section is not as expected.
int add_return_item(std::wstring& t, const wchar_t* screen, bool host) {
    size_t b = 0, e = 0;
    if (!section_range(t, screen, b, e) || lower(t).find(L"[lazylobbyreturn]") != std::wstring::npos) return 0;
    // The next free MenuItem number of the screen, and the line after its last MenuItem line.
    int max_id = 0;
    size_t ins = b;
    for (size_t p = t.find(L"MenuItem", b); p != std::wstring::npos && p < e; p = t.find(L"MenuItem", p + 8)) {
        if (p > 0 && t[p - 1] != L'\n') continue;
        int id = 0;
        if (swscanf_s(t.c_str() + p, L"MenuItem%d=", &id) != 1) continue;
        if (id > max_id) max_id = id;
        const size_t eol = t.find(L'\n', p);
        ins = (eol == std::wstring::npos) ? t.size() : eol + 1;
    }
    if (max_id <= 0 || max_id > 998) return 0;
    const int id = max_id + 1;
    wchar_t line[64];
    swprintf_s(line, L"MenuItem%03d=LazyLobbyReturn\r\n", id);
    t.insert(ins, line);
    if (!t.empty() && t.back() != L'\n') t += L"\r\n";
    t += L"\r\n[LazyLobbyReturn]\r\n"
         L"MenuItemType=TEXTBUTTON\r\n"
         L"DestinationMenu=";
    t += host ? kLobbyHostScreen : kLobbyJoinScreen;
    t += L"\r\n"
         L"TextSetting=LargerTextLeft\r\n"
         L"ButtonSetting=MenuButtonSetting\r\n"
         L"TextStringID=TXT_LAZY_LOBBY_BLANK\r\n"
         L"TextPosition=-200,-200\r\n"
         L"Active=FALSE\r\n"
         L"Enabled=FALSE\r\n";
    return id;
}

}  // namespace

int splice_hangar_for_lobby(std::wstring& text, bool host) {
    std::wstring t = text;
    size_t b = 0, e = 0;
    const int id = add_return_item(t, L"HangarScreen", host);
    if (!id) return 0;
    if (section_range(t, L"FlyButton", b, e)) {
        set_key(t, b, e, L"TextStringID", host ? L"TXT_LAZY_LOBBY_DONE" : L"TXT_LAZY_LOBBY_READY");
        set_key(t, b, e, L"InfoTextStringID", host ? L"TXT_LAZY_LOBBY_DONE_INFO" : L"TXT_LAZY_LOBBY_HANGAR_READY");
    }
    text = std::move(t);
    return id;
}

static std::wstring widen_crlf(const char* text) {
    std::wstring out;
    for (const char* c = text; *c; ++c) {
        if (*c == '\r') continue;  // the generated header's line ends may be either; the text is CRLF
        if (*c == '\n') out += L'\r';
        out += static_cast<wchar_t>(static_cast<unsigned char>(*c));
    }
    return out;
}

std::wstring lobby_ini_default() { return widen_crlf(kLobbyIniDefault); }

std::wstring lobby_popups_ini() { return lobby_ini_prepare(widen_crlf(kLobbyPopupsIniDefault)); }

static LobbyItemNumbers& items_store() {
    static LobbyItemNumbers v = [] {
        LobbyItemNumbers r;
        resolve_lobby_items(lobby_ini_default(), r, nullptr);
        return r;
    }();
    return v;
}

namespace {

using Names = std::vector<std::wstring>;

/// <summary>base+from, base+from+1, ... (count names).</summary>
Names numbered(const std::wstring& base, int from, int count) {
    Names v;
    for (int i = 0; i < count; ++i) v.push_back(base + std::to_wstring(from + i));
    return v;
}
void append(Names& to, const Names& more) { to.insert(to.end(), more.begin(), more.end()); }

/// <summary>Finds a screen's items by name: a range's first name gives its number, and the names after it must follow in order.</summary>
struct Resolver {
    const std::wstring& ini;
    std::wstring missing;
    bool ok = true;
    void get(const wchar_t* screen, int& out, const Names& names) {
        if (!ok) return;
        out = screen_item_number(ini, screen, names[0].c_str());
        if (out <= 0) {
            ok = false;
            missing = names[0];
            return;
        }
        for (size_t k = 1; k < names.size(); ++k) {
            if (screen_item_number(ini, screen, names[k].c_str()) != out + static_cast<int>(k)) {
                ok = false;
                missing = names[k];
                return;
            }
        }
    }
    void get(const wchar_t* screen, int& out, const std::wstring& name) { get(screen, out, Names{name}); }
};

void resolve_session(Resolver& r, const wchar_t* screen, bool host, LobbyItemNumbers::Session& s) {
    const std::wstring p = host ? L"LazyHost" : L"LazyJoin";
    r.get(screen, s.kLeave, p + L"LeaveButton");
    r.get(screen, s.kAction, p + L"ActionButton");
    r.get(screen, s.kMissionButton, p + L"MissionButton");
    r.get(screen, s.kHeader, p + L"Header");
    r.get(screen, s.kSummary, numbered(p + L"Summary", 1, 3));
    r.get(screen, s.kTabFlights, p + L"TabFlights");
    r.get(screen, s.kTabPilots, p + L"TabPilots");
    r.get(screen, s.kListHint, p + L"ListHint");
    r.get(screen, s.kColHead, numbered(p + L"ColHead", 1, session_layout::kColumns));
    r.get(screen, s.kList, p + L"List");
    r.get(screen, s.kStatus, p + L"Status");
    r.get(screen, s.kYouFly, p + L"YouFly");
    r.get(screen, s.kPaneTitle, p + L"PaneTitle");
    r.get(screen, s.kPaneInfo, p + L"PaneInfo");
    r.get(screen, s.kPaneNote, p + L"PaneNote");
    r.get(screen, s.kPaneLoadout, p + L"PaneLoadout");
    s.kSysMenu = screen_item_number(r.ini, screen, kLobbySystemMenuItem);
    Names rows;
    for (int i = 1; i <= session_item::kSeatRows; ++i) {
        const std::wstring k = std::to_wstring(i);
        for (const wchar_t* c : {L"Own", L"Other", L"Open"}) rows.push_back(p + L"RowLabel" + k + c);
        rows.push_back(p + L"RowButton" + k);
        for (const wchar_t* c : {L"Own", L"Other", L"Open"}) rows.push_back(p + L"RowStatus" + k + c);
    }
    r.get(screen, s.kRowFirst, rows);
    if (host) {
        r.get(screen, s.kHostBriefing, p + L"BriefingButton");
        r.get(screen, s.kDiffButton, p + L"DiffButton");
        r.get(screen, s.kDiffLabel, p + L"DiffLabel");
        r.get(screen, s.kDiffOn, p + L"DiffOn");
    } else {
        r.get(screen, s.kReadyLabel, p + L"ReadyLabel");
        r.get(screen, s.kReadyOn, p + L"ReadyOn");
        r.get(screen, s.kDiffLine, p + L"DiffLine");
    }
}

void resolve_brief(Resolver& r, LobbyItemNumbers::Brief& b) {
    namespace I = brief_item::v2;
    const wchar_t* s = kLobbyBriefScreen;
    const std::wstring p = L"LazyBriefV2";
    r.get(s, b.kBack, p + L"Back");
    r.get(s, b.kReady, p + L"Ready");
    r.get(s, b.kReadyLabel, p + L"ReadyLabel");
    r.get(s, b.kReadyOn, p + L"ReadyOn");
    r.get(s, b.kTitle, p + L"Title");
    r.get(s, b.kMission, p + L"Mission");
    r.get(s, b.kTab, numbered(p + L"Tab", 0, I::kTabs));
    r.get(s, b.kTabText, numbered(p + L"TabText", 0, I::kTabs));
    r.get(s, b.kTabSel, numbered(p + L"TabSel", 0, I::kTabs));
    static const wchar_t* const kFlightCells[I::kFlightItems] = {L"Btn", L"Name", L"NameSel", L"Takeoff", L"TakeoffAmber", L"Tot", L"TotAmber", L"TotWarn"};
    Names flights;
    for (int row = 0; row < I::kFlightRows; ++row)
        for (const wchar_t* c : kFlightCells) flights.push_back(p + L"Flight" + std::to_wstring(row) + c);
    r.get(s, b.kFlight, flights);
    r.get(s, b.kFlightHead, numbered(p + L"FlightHead", 0, 3));
    r.get(s, b.kPerf, p + L"Perf");
    r.get(s, b.kLegHead, numbered(p + L"LegHead", 0, 4));
    static const wchar_t* const kLegCells[I::kLegItems] = {L"Btn",  L"Name",    L"Speed",    L"Alt",     L"Arrive",      L"NameSel",
                                                           L"SpeedSel", L"AltSel", L"ArriveSel", L"SpeedAmber", L"AltAmber", L"ArriveWarn"};
    Names legs;
    for (int row = 0; row < I::kLegRows; ++row)
        for (const wchar_t* c : kLegCells) legs.push_back(p + L"Leg" + std::to_wstring(row) + c);
    r.get(s, b.kLeg, legs);
    r.get(s, b.kScrollBar, p + L"ScrollBar");
    r.get(s, b.kSpare, p + L"Spare");
    r.get(s, b.kRange, p + L"Range");
    r.get(s, b.kReason, numbered(p + L"Reason", 0, brief_layout::v2::kReasonLines));
    r.get(s, b.kLoadout, p + L"Loadout");
    r.get(s, b.kChanges, p + L"Changes");
    r.get(s, b.kHint, p + L"Hint");
    r.get(s, b.kMapNote, p + L"MapNote");
    r.get(s, b.kProbe, p + L"Probe");
    r.get(s, b.kToHost, p + L"ToHost");
    r.get(s, b.kToJoin, p + L"ToJoin");
    r.get(s, b.kNewWp, p + L"NewWp");
    r.get(s, b.kTrash, p + L"Trash");
    r.get(s, b.kEdit, p + L"Edit");
    r.get(s, b.kPrev, p + L"Prev");
    r.get(s, b.kNext, p + L"Next");
    r.get(s, b.kZoomIn, p + L"ZoomIn");
    r.get(s, b.kZoomOut, p + L"ZoomOut");
    b.kSysMenu = screen_item_number(r.ini, s, kLobbySystemMenuItem);
}

void resolve_popup(Resolver& r, LobbyItemNumbers::Popup& u) {
    namespace L = brief_layout::v2;
    const wchar_t* s = kLobbyBriefPopup;
    const std::wstring p = L"LazyBriefPopup";
    r.get(s, u.kTitle, p + L"Title");
    r.get(s, u.kSub, p + L"Sub");
    r.get(s, u.kSpeedLabel, p + L"SpeedLabel");
    r.get(s, u.kSpeed, p + L"Speed");
    r.get(s, u.kSpeedUnit, p + L"SpeedUnit");
    r.get(s, u.kAltLabel, p + L"AltLabel");
    r.get(s, u.kAlt, p + L"Alt");
    r.get(s, u.kAltUnit, p + L"AltUnit");
    r.get(s, u.kHoldLabel, p + L"HoldLabel");
    r.get(s, u.kHold, p + L"Hold");
    r.get(s, u.kHoldUnit, p + L"HoldUnit");
    r.get(s, u.kUseCruise, p + L"UseCruise");
    r.get(s, u.kUseCruiseTick, p + L"UseCruiseTick");
    r.get(s, u.kApplyAlt, p + L"ApplyAlt");
    r.get(s, u.kApplyAltTick, p + L"ApplyAltTick");
    r.get(s, u.kTakeoffLabel, p + L"TakeoffLabel");
    r.get(s, u.kTakeoff, p + L"Takeoff");
    r.get(s, u.kTakeoffUnit, p + L"TakeoffUnit");
    r.get(s, u.kTotLabel, p + L"TotLabel");
    r.get(s, u.kTot, p + L"Tot");
    r.get(s, u.kTotUnit, p + L"TotUnit");
    r.get(s, u.kEffect, numbered(p + L"Effect", 0, L::kModalEffects));
    r.get(s, u.kEffectValue, numbered(p + L"EffectValue", 0, L::kModalEffects));
    r.get(s, u.kNote, numbered(p + L"Note", 0, L::kModalNoteLines));
    r.get(s, u.kError, p + L"Error");
    r.get(s, u.kReset, p + L"Reset");
    r.get(s, u.kClose, p + L"Close");
    r.get(s, u.kAccept, p + L"Accept");
}

void resolve_changes(Resolver& r, LobbyItemNumbers::Changes& c) {
    const wchar_t* s = kLobbyBriefChanges;
    const std::wstring p = L"LazyChg";
    r.get(s, c.kTitle, p + L"Title");
    r.get(s, c.kSub, p + L"Sub");
    Names rows;
    for (int i = 0; i < brief_item::changes::kRows; ++i)
        for (const wchar_t* k : {L"Text", L"Muted", L"Undo"}) rows.push_back(p + L"Row" + std::to_wstring(i) + k);
    r.get(s, c.kRow, rows);
    r.get(s, c.kUp, p + L"Up");
    r.get(s, c.kDown, p + L"Down");
    r.get(s, c.kRange, p + L"Range");
    r.get(s, c.kEmpty, p + L"Empty");
    r.get(s, c.kError, p + L"Error");
    r.get(s, c.kProbe, p + L"Probe");
    r.get(s, c.kClose, p + L"Close");
}

bool utf8_decode(const std::vector<uint8_t>& b, size_t from, std::wstring& out) {
    out.clear();
    for (size_t i = from; i < b.size();) {
        const uint32_t c = b[i];
        uint32_t cp = c;
        size_t more = 0;
        if (c < 0x80) {
        } else if (c >= 0xc2 && c <= 0xdf) {
            more = 1, cp = c & 0x1f;
        } else if (c >= 0xe0 && c <= 0xef) {
            more = 2, cp = c & 0x0f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            more = 3, cp = c & 0x07;
        } else {
            return false;
        }
        if (more > 0 && i + more >= b.size()) return false;
        for (size_t k = 1; k <= more; ++k) {
            if ((b[i + k] & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (b[i + k] & 0x3f);
        }
        if ((more == 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (more == 3 && (cp < 0x10000 || cp > 0x10ffff))) return false;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += static_cast<wchar_t>(0xd800 + (cp >> 10));
            out += static_cast<wchar_t>(0xdc00 + (cp & 0x3ff));
        } else {
            out += static_cast<wchar_t>(cp);
        }
        i += more + 1;
    }
    return true;
}

}  // namespace

bool resolve_lobby_items(const std::wstring& ini, LobbyItemNumbers& out, std::wstring* missing) {
    LobbyItemNumbers r;
    Resolver rs{ini};
    const wchar_t* c = kLobbyScreen;
    rs.get(c, r.connect.kBack, L"LazyLobbyBackButton");
    rs.get(c, r.connect.kHost, L"LazyLobbyHostButton");
    rs.get(c, r.connect.kJoin, L"LazyLobbyJoinButton");
    rs.get(c, r.connect.kCallsign, L"LazyLobbyCallsign");
    rs.get(c, r.connect.kAddress, L"LazyLobbyAddress");
    rs.get(c, r.connect.kStatus, L"LazyLobbyStatus");
    rs.get(c, r.connect.kPassword, L"LazyLobbyPassword");
    r.connect.kSysMenu = screen_item_number(ini, c, kLobbySystemMenuItem);
    resolve_session(rs, kLobbyHostScreen, true, r.host);
    resolve_session(rs, kLobbyJoinScreen, false, r.join);
    resolve_brief(rs, r.brief);
    const std::wstring popups = lobby_popups_ini();
    Resolver ps{popups};
    resolve_popup(ps, r.popup);
    resolve_changes(ps, r.changes);
    if (!rs.ok || !ps.ok) {
        if (missing) *missing = rs.ok ? ps.missing : rs.missing;
        return false;
    }
    out = r;
    return true;
}

std::wstring lobby_ini_prepare(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size() + 2);
    size_t p = 0;
    while (p < raw.size()) {
        size_t e = raw.find_first_of(L"\r\n", p);
        const size_t end = e == std::wstring::npos ? raw.size() : e;
        const size_t first = raw.find_first_not_of(L" \t", p);
        const bool comment = first != std::wstring::npos && first < end && raw[first] == L';';
        if (!comment) {
            out.append(raw, p, end - p);
            out += L"\r\n";
        }
        if (e == std::wstring::npos) break;
        p = (raw[e] == L'\r' && e + 1 < raw.size() && raw[e + 1] == L'\n') ? e + 2 : e + 1;
    }
    return out;
}

bool lobby_ini_decode(const std::vector<uint8_t>& bytes, std::wstring& out) {
    out.clear();
    if (bytes.empty()) return false;
    if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
        if (bytes.size() % 2 != 0) return false;
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) out += static_cast<wchar_t>(bytes[i] | (bytes[i + 1] << 8));
    } else if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
        if (!utf8_decode(bytes, 3, out)) return false;
    } else if (!utf8_decode(bytes, 0, out)) {
        out.clear();
        for (uint8_t b : bytes) out += static_cast<wchar_t>(b);
    }
    return !out.empty();
}

bool brief_has_info_text(int item) {
    const auto& b = lobby_items().brief;
    if (item == b.kBack || item == b.kReady || item == b.kScrollBar || item == b.kLoadout || item == b.kChanges) return true;
    if (item >= b.kTab && item < b.kTab + brief_item::v2::kTabs) return true;
    if (item >= b.kFlight && item < b.kFlightHead) return (item - b.kFlight) % brief_item::v2::kFlightItems == brief_item::v2::kFlBtn;
    if (item >= b.kLeg && item < b.kScrollBar) return (item - b.kLeg) % brief_item::v2::kLegItems == brief_item::v2::kLgBtn;
    return item >= b.kNewWp && item <= b.kZoomOut;
}

const LobbyItemNumbers& lobby_items() { return items_store(); }
void set_lobby_items(const LobbyItemNumbers& items) { items_store() = items; }

bool splice_lobby_screen(std::wstring& text, const std::wstring& menu_code_dll, const std::wstring& lobby_ini, LobbyItemNumbers* items,
                         std::wstring* why, bool archive_screens) {
    auto fail = [&](const std::wstring& reason) {
        if (why) *why = reason;
        return false;
    };
    static const wchar_t* const kScreens[] = {kLobbyScreen, kLobbyHostScreen, kLobbyJoinScreen, kLobbyBriefScreen};
    const std::wstring low = lower(text);
    for (const wchar_t* s : kScreens) {
        if (low.find(L"[" + lower(s) + L"]") != std::wstring::npos) return fail(L"MenuSystem.ini already defines [" + std::wstring(s) + L"]");
    }
    // The ini value runs to the end of the line, and MenuSystem treats a name with ':' as an absolute path.
    if (menu_code_dll.size() < 4 || menu_code_dll.size() > 200 || menu_code_dll[1] != L':' ||
        menu_code_dll.find_first_of(L"\r\n;[]") != std::wstring::npos) {
        return fail(L"the mod path is unusable in an ini value");
    }
    if (lobby_ini.size() > static_cast<size_t>(kLobbySpliceBudget)) return fail(L"the text is over the size budget");
    const std::wstring low_ini = lower(lobby_ini);
    {
        // Any section the built-in popups define would make mod_screen refuse its whole splice (the Head Tracking popup with it).
        const std::wstring popups = lobby_popups_ini();
        for (size_t p = popups.find(L'['); p != std::wstring::npos; p = popups.find(L'[', p + 1)) {
            if (p > 0 && popups[p - 1] != L'\n') continue;
            const size_t e = popups.find(L']', p);
            if (e == std::wstring::npos) break;
            const std::wstring name = popups.substr(p + 1, e - p - 1);
            if (low_ini.find(L"[" + lower(name.c_str()) + L"]") != std::wstring::npos) {
                return fail(L"the briefing popups are built in now; remove [" + name + L"] and the other popup sections from the file");
            }
        }
    }
    std::wstring add = lobby_ini;
    if (!add.empty() && add.back() != L'\n') add += L"\r\n";
    for (const wchar_t* s : kScreens) {
        size_t b = 0, e = 0;
        if (!section_range(add, s, b, e)) return fail(L"the screen [" + std::wstring(s) + L"] is missing");
        set_key(add, b, e, L"MenuCodeDLL", menu_code_dll);
    }
    // The system-menu icon opens the stock SystemPopupMenu: without that section in the text being read, its MenuItem lines go.
    if (low.find(L"[systempopupmenu]") == std::wstring::npos) {
        for (const wchar_t* s : kScreens) {
            const int n = screen_item_number(add, s, kLobbySystemMenuItem);
            size_t b = 0, e = 0;
            if (n <= 0 || !section_range(add, s, b, e)) continue;
            wchar_t line[40];
            swprintf_s(line, L"MenuItem%03d=", n);
            const size_t at = add.find(std::wstring(line) + kLobbySystemMenuItem, b);
            if (at != std::wstring::npos && at < e) add.erase(at, add.find(L'\n', at) + 1 - at);
        }
    }
    LobbyItemNumbers found;
    std::wstring missing;
    if (!resolve_lobby_items(add, found, &missing)) return fail(L"item " + missing + L" is missing or out of order");
    // A MenuItem line naming no section may break the game's loader.
    for (const wchar_t* s : kScreens) {
        size_t b = 0, e = 0;
        section_range(add, s, b, e);
        for (size_t p = add.find(L"MenuItem", b); p != std::wstring::npos && p < e; p = add.find(L"MenuItem", p + 8)) {
            if (p > 0 && add[p - 1] != L'\n') continue;
            int id = 0;
            if (swscanf_s(add.c_str() + p, L"MenuItem%d=", &id) != 1) continue;
            const size_t v = add.find(L'=', p) + 1;
            size_t eol = add.find_first_of(L"\r\n", v);
            if (eol == std::wstring::npos) eol = add.size();
            const std::wstring name = add.substr(v, eol - v);
            size_t sb = 0, se = 0;
            if (name.empty() || !section_range(add, name, sb, se)) {
                return fail(L"item " + name + L" of [" + std::wstring(s) + L"] has no section");
            }
        }
    }
    if (add.size() > static_cast<size_t>(kLobbySpliceBudget)) return fail(L"the text is over the size budget");
    if (!archive_screens) strip_archive_screens(add);
    if (!text.empty() && text.back() != L'\n') text += L"\r\n";
    text += add;
    if (items) *items = found;
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
