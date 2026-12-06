#include "hooks/lobby_splice.h"

#include "lobby_ini.h"

#include <cwchar>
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

std::wstring pos(int x, int y) { return std::to_wstring(x) + L"," + std::to_wstring(y); }

// Builders for the ini sections; every item section ends with a blank line.
struct Ini {
    std::wstring t;
    void line(const std::wstring& key, const std::wstring& value) { t += key + L"=" + value + L"\r\n"; }
    void screen(const wchar_t* name, const wchar_t* background, const std::vector<std::wstring>& items,
                const std::wstring& dll) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuType", L"NORMAL_MENU");
        line(L"BackgroundImage", background);
        int n = 0;
        wchar_t key[16];
        for (const std::wstring& item : items) {
            swprintf_s(key, L"MenuItem%03d", ++n);
            line(key, item);
        }
        line(L"MenuCodeDLL", dll);
        line(L"RememberMenu", L"TRUE");
        line(L"DefaultSelection", L"-1");
        line(L"MouseAnimation", L"MouseAnimation");
        line(L"BackgroundMusic", L"");
        line(L"TextFilename", L"NetworkConnectScreen.str");
        t += L"\r\n";
    }
    /// <summary>A POPUP_MENU screen over another (recon §42.1): `x,y,w,h` is its box; every item position in it is relative to the box.</summary>
    void popup(const wchar_t* name, const std::vector<std::wstring>& items, const std::wstring& dll, int x, int y, int w, int h) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuType", L"POPUP_MENU");
        line(L"HasBackground", L"TRUE");
        line(L"BackgroundImage", L"menuback1.tga");
        int n = 0;
        wchar_t key[16];
        for (const std::wstring& item : items) {
            swprintf_s(key, L"MenuItem%03d", ++n);
            line(key, item);
        }
        line(L"Position", pos(x, y));
        line(L"Width", std::to_wstring(w));
        line(L"Height", std::to_wstring(h));
        line(L"MenuCodeDLL", dll);
        line(L"MouseAnimation", L"MouseAnimation");
        line(L"TextFilename", L"NetworkConnectScreen.str");
        t += L"\r\n";
    }
    /// <summary>Hides the item just written (the menu code shows it when its screen needs it).</summary>
    void hide_last() { t.insert(t.size() - 2, L"Active=FALSE\r\n"); }
    void button(const wchar_t* name, const wchar_t* dest, const wchar_t* style, const wchar_t* id, int x, int y,
                const wchar_t* info) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"TEXTBUTTON");
        line(L"DestinationMenu", dest);
        line(L"TextSetting", style);
        line(L"ButtonSetting", L"MenuButtonSetting");
        line(L"TextStringID", id);
        line(L"TextPosition", pos(x, y));
        line(L"InfoTextSetting", L"InfoTextSetting");
        line(L"InfoTextStringID", info);
        t += L"\r\n";
    }
    void text(const wchar_t* name, const wchar_t* style, const wchar_t* id, int x, int y) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"TEXT");
        line(L"TextSetting", style);
        line(L"TextStringID", id);
        if (x >= 0) line(L"TextPosition", pos(x, y));
        t += L"\r\n";
    }
    void edit(const wchar_t* name, int x, int y, int chars, const wchar_t* info, int width = 280) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"EDIT");
        line(L"Position", pos(x, y));
        line(L"Width", std::to_wstring(width));
        line(L"Height", L"22");
        line(L"EditFieldSetting", L"EditFieldSetting");
        line(L"TextBufferSize", std::to_wstring(chars + 1));
        line(L"NumberOnly", L"FALSE");
        line(L"TabSelectable", L"TRUE");
        line(L"DefaultTextStringID", L"");
        line(L"InfoTextSetting", L"InfoTextSetting");
        line(L"InfoTextStringID", info);
        t += L"\r\n";
    }
    // A TEXTLIST whose selection stays (the menu code polls it: no event messages). Columns are anchors, left-aligned by
    // the menu code; a limit squeezes a column's text to that many pixels.
    void list(const wchar_t* name, int x, int y, int w, int h, const int* offsets, const int* limits, int columns,
              const wchar_t* info, int spacing = 2) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"TEXTLIST");
        line(L"TextSetting", L"MediumTextLeft");
        line(L"ScrollBarSetting", L"ScrollBarSetting");
        line(L"Position", pos(x, y));
        line(L"Width", std::to_wstring(w));
        line(L"Height", std::to_wstring(h));
        line(L"Spacing", std::to_wstring(spacing));
        wchar_t key[32];
        for (int c = 0; c < columns; ++c) {
            swprintf_s(key, L"ColumnOffset[%02d]", c + 1);
            line(key, std::to_wstring(offsets[c]));
        }
        for (int c = 0; c < columns; ++c) {
            if (!limits[c]) continue;
            swprintf_s(key, L"WidthLimit[%02d]", c + 1);
            line(key, std::to_wstring(limits[c]));
        }
        line(L"MouseDownColor", L"48,8,230");
        line(L"MouseOverColor", L"8,220,48");
        line(L"SelectedColor", L"48,8,220");
        line(L"DisabledColor", L"128,128,128");
        line(L"StickySelection", L"TRUE");
        line(L"GenerateEventMessage", L"FALSE");
        line(L"InfoTextSetting", L"InfoTextSetting");
        line(L"InfoTextStringID", info);
        t += L"\r\n";
    }
    /// <summary>An image button from the stock `menu_<name>_button.ini` pair of sections: `anim` is the section stem ("ZoomIn" for
    /// ZoomInAnimation, ZoomInOverAnimation, ZoomInDownAnimation and ZoomInDisabledAnimation). The position is the icon's top-left.</summary>
    void icon(const wchar_t* name, const wchar_t* anim, int x, int y, const wchar_t* info) {
        const std::wstring a = anim;
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"HOTSPOT");
        line(L"UseHotSpotImage", L"FALSE");
        line(L"GenerateEventMessage", L"TRUE");
        line(L"NormalAnimation", a + L"Animation");
        line(L"MouseOverAnimation", a + L"OverAnimation");
        line(L"MouseDownAnimation", a + L"DownAnimation");
        line(L"SelectedAnimation", a + L"DownAnimation");
        line(L"DisabledAnimation", a + L"DisabledAnimation");
        line(L"Position", pos(x, y));
        line(L"DestinationMenu", L"");
        line(L"ButtonSetting", L"MenuButtonSetting");
        line(L"InfoTextSetting", L"InfoTextSetting");
        line(L"InfoTextStringID", info);
        line(L"SelectionSound", L"click.wav");
        t += L"\r\n";
    }
    void area(const wchar_t* name, int x, int y, int w, int h, bool scroll) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"TEXTAREA");
        line(L"TextSetting", L"MediumTextLeft");
        line(L"ScrollBarSetting", scroll ? L"ScrollBarSetting" : L"");
        line(L"Position", pos(x, y));
        line(L"Width", std::to_wstring(w));
        line(L"Height", std::to_wstring(h));
        line(L"Spacing", L"2");
        t += L"\r\n";
    }
};

// The host and join screens: the Roster background's wide panel (x 88-938, header rule at y 146), the mission and the
// selected flight's seats on the left, the Flights and Pilots lists (one TEXTLIST) on the right (one TEXT per cell of
// the seats pane: run-time text needs TEXT items, see kLobbyBlankKey), the session's own buttons in the bottom bar like
// Exit and Fly on the stock screens. Positions: session_layout in lobby_splice.h.
void session_screen(Ini& ini, bool host, const std::wstring& dll) {
    namespace L = session_layout;
    const std::wstring p = host ? L"LazyHost" : L"LazyJoin";
    auto n = [&](const std::wstring& s) { return p + s; };
    std::vector<std::wstring> names = {n(L"LeaveButton"),  n(L"ActionButton"), n(L"MissionButton"), n(L"Title"),
                                       n(L"Header"),       n(L"MissionLabel"), n(L"Summary1"),      n(L"Summary2"),
                                       n(L"Summary3"),     n(L"TabFlights"),   n(L"TabPilots"),     n(L"ListHint")};
    for (int c = 0; c < L::kColumns; ++c) names.push_back(n(L"ColHead" + std::to_wstring(c + 1)));
    for (const wchar_t* s : {L"List", L"Status", L"YouFly", L"PaneTitle", L"PaneInfo", L"PaneNote", L"PaneLoadout"})
        names.push_back(n(s));
    for (int r = 0; r < session_item::kSeatRows; ++r) {
        const std::wstring k = std::to_wstring(r + 1);
        for (const wchar_t* c : {L"Own", L"Other", L"Open"}) names.push_back(n(L"RowLabel" + k + c));
        names.push_back(n(L"RowButton" + k));
        for (const wchar_t* c : {L"Own", L"Other", L"Open"}) names.push_back(n(L"RowStatus" + k + c));
    }
    if (host) {
        names.push_back(n(L"BriefingButton"));
    } else {
        names.push_back(n(L"ReadyLabel"));  // the join screen's Ready: a blank click area with the label and the blue tick over it, as the brief's
        names.push_back(n(L"ReadyOn"));
    }
    ini.screen(host ? kLobbyHostScreen : kLobbyJoinScreen, L"RosterScreen.JPG", names, dll);
    auto at = [&](int item) { return names[item - 1].c_str(); };

    ini.button(at(session_item::kLeave), kLobbyScreen, L"LargerTextLeft",
               host ? L"TXT_LAZY_LOBBY_CLOSE" : L"TXT_LAZY_LOBBY_LEAVE", 48, 694,
               host ? L"TXT_LAZY_LOBBY_CLOSE_INFO" : L"TXT_LAZY_LOBBY_LEAVE_INFO");
    ini.button(at(session_item::kAction), L"", L"LargerTextRight",
               host ? L"TXT_LAZY_LOBBY_LAUNCH" : L"TXT_LAZY_BRIEF_B16", 976, 694,
               host ? L"TXT_LAZY_LOBBY_LAUNCH_INFO" : L"TXT_LAZY_LOBBY_READY_INFO");
    if (!host) {
        ini.text(at(session_item::kReadyLabel), L"LargerTextRight", L"TXT_LAZY_LOBBY_READY", 976, 694);
        ini.text(at(session_item::kReadyOn), L"LazyBriefReadyOn", kLobbyBlankKey, 976, 694);
    }
    ini.button(at(session_item::kMissionButton), host ? L"SingleMissionScreen" : kLobbyBriefScreen, L"LargerTextCenter",
               host ? L"TXT_LAZY_LOBBY_SETUP" : L"TXT_LAZY_LOBBY_BRIEFING", 298, 575,
               host ? L"TXT_LAZY_LOBBY_SETUP_INFO" : L"TXT_LAZY_LOBBY_BRIEFING_INFO");
    if (host) {
        ini.button(at(session_item::kHostBriefing), kLobbyBriefScreen, L"LargerTextCenter", L"TXT_LAZY_LOBBY_BRIEFING", 438, 575,
                   L"TXT_LAZY_LOBBY_HOSTBRIEF_INFO");
    }
    ini.text(at(4), L"LazyLobbyTitleText", L"TXT_MENU_MULTIPLAYER_TITLE", -1, -1);
    ini.text(at(session_item::kHeader), L"LargerTextCenter", kLobbyBlankKey, 513, 120);
    ini.text(at(6), L"LargerTextLeft", host ? L"TXT_LAZY_LOBBY_MISSION" : L"TXT_LAZY_LOBBY_HOST_MISSION", 108, 172);
    for (int i = 0; i < 3; ++i) ini.text(at(session_item::kSummary + i), L"MediumTextLeft", kLobbyBlankKey, 108, 200 + 22 * i);
    // The tabs: buttons that only change what the list shows (the menu code switches it).
    ini.button(at(session_item::kTabFlights), L"", L"LargerTextLeft", L"TXT_LAZY_LOBBY_FLIGHTS", L::kTabFlightsX, L::kTabY,
               L"TXT_LAZY_LOBBY_TAB_FLIGHTS_INFO");
    ini.button(at(session_item::kTabPilots), L"", L"LargerTextLeft", L"TXT_LAZY_LOBBY_PILOTS", L::kTabPilotsX, L::kTabY,
               L"TXT_LAZY_LOBBY_TAB_PILOTS_INFO");
    ini.text(at(session_item::kListHint), L"MediumTextLeft", kLobbyBlankKey, L::kHintX, L::kHintY);
    for (int c = 0; c < L::kColumns; ++c)
        ini.text(at(session_item::kColHead + c), L"MediumTextLeft", kLobbyBlankKey, L::kListX + L::kColOffset[c], L::kHeadY);
    ini.list(at(session_item::kList), L::kListX, L::kListY, L::kListW, L::kListH, L::kColOffset, L::kColLimit, L::kColumns,
             L"TXT_LAZY_LOBBY_LIST_INFO");
    ini.text(at(session_item::kStatus), L"MediumTextLeft", kLobbyBlankKey, 108, 612);
    ini.text(at(session_item::kYouFly), L"MediumTextLeft", kLobbyBlankKey, 108, 532);
    ini.text(at(session_item::kPaneTitle), L"LargerTextLeft", kLobbyBlankKey, L::kPaneX, L::kPaneTitleY);
    ini.text(at(session_item::kPaneInfo), L"MediumTextLeft", kLobbyBlankKey, L::kPaneX, L::kPaneInfoY);
    ini.text(at(session_item::kPaneNote), L"MediumTextLeft", kLobbyBlankKey, L::kPaneX, L::kPaneNoteY);
    ini.text(at(session_item::kPaneLoadout), L"MediumTextLeft", kLobbyBlankKey, L::kPaneX, L::kPaneLoadoutY);
    // Each seat's row is a button in the rows' own text style (it lights up under the pointer, as the stock buttons do);
    // the coloured TEXT items over it show the seat (lobby_screen.cpp).
    for (int r = 0; r < session_item::kSeatRows; ++r) {
        const int y = L::kSeatY + L::kSeatStep * r;
        static const wchar_t* const kStyles[3] = {L"LazyRowOwnText", L"LazyRowOtherText", L"LazyRowOpenText"};
        for (int c = 0; c < 3; ++c) ini.text(at(session_item::row_label(r, c)), kStyles[c], kLobbyBlankKey, L::kPaneX, y);
        ini.button(at(session_item::row_button(r)), L"", L"MediumTextLeft", session_item::kLobbyRowBlankKey, L::kPaneX, y, L"TXT_LAZY_LOBBY_ROW_INFO");
        for (int c = 0; c < 3; ++c) ini.text(at(session_item::row_status(r, c)), kStyles[c], kLobbyBlankKey, L::kSeatStatusX, y);
    }
}

// The briefing: one screen (board 20). Positions: brief_layout::v2, numbers: brief_item::v2 (lobby_splice.h). Items the menu code fills
// are TEXT; a click area is a TEXTBUTTON of spaces, as the seat rows are. The flat shapes (backdrop, panels, highlights, the route
// swatches) are not items: brief_deco.cpp draws them. The seven toolbar HOTSPOT items (numbers kNewWp..kZoomOut) are the stock icon
// buttons; the edit box (kLobbyBriefPopup) and the changes list (kLobbyBriefChanges) are screens of their own, spliced
// then too.
constexpr wchar_t kBlank44[] = L"TXT_LAZY_BRIEF_B44", kBlank66[] = L"TXT_LAZY_BRIEF_B66";
constexpr wchar_t kTxt[] = L"LazyBriefText", kMuted[] = L"LazyBriefMuted", kAmber[] = L"LazyBriefAmber", kWarn[] = L"LazyBriefWarn",
                  kSelected[] = L"LazyBriefSelected", kReadyOnStyle[] = L"LazyBriefReadyOn", kHintStyle[] = L"LazyBriefHint",
                  kPopupTitle[] = L"LazyBriefDialogTitle", kMutedRight[] = L"LazyBriefMutedRight";

/// <summary>Item names of the screen in order; add() returns the item's number.</summary>
struct Names {
    std::wstring prefix;
    std::vector<std::wstring> v;
    int add(const std::wstring& n) {
        v.push_back(prefix + n);
        return static_cast<int>(v.size());
    }
    const wchar_t* at(int item) const { return v[static_cast<size_t>(item - 1)].c_str(); }
};

void hidden_go(Ini& ini, const wchar_t* name, const wchar_t* dest) {
    ini.t += L"[" + std::wstring(name) + L"]\r\n";
    ini.line(L"MenuItemType", L"TEXTBUTTON");
    ini.line(L"DestinationMenu", dest);
    ini.line(L"TextSetting", L"LargerTextLeft");
    ini.line(L"ButtonSetting", L"MenuButtonSetting");
    ini.line(L"TextStringID", kLobbyBlankKey);
    ini.line(L"TextPosition", L"-200,-200");
    ini.line(L"Active", L"FALSE");
    ini.line(L"Enabled", L"FALSE");
    ini.t += L"\r\n";
}

/// <summary>A TEXTLIST off screen: the one item of its kind on the screen, so the menu code can tell which screen it is on.</summary>
void probe_list(Ini& ini, const wchar_t* name) {
    const int off[1] = {0}, lim[1] = {0};
    ini.list(name, -600, -600, 10, 22, off, lim, 1, L"TXT_LAZY_BRIEF_ROW_INFO");
}

bool brief_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::v2;
    namespace I = brief_item::v2;
    Names n{L"LazyBriefV2"};
    bool ok = true;
    // Adds a name and checks it lands on the number the menu code uses.
    auto num = [&](const std::wstring& name, int want) {
        if (n.add(name) != want) ok = false;
    };
    auto numbered = [&](const wchar_t* base, int idx) { return std::wstring(base) + std::to_wstring(idx); };
    num(L"Back", I::kBack);
    num(L"Ready", I::kReady);
    num(L"ReadyLabel", I::kReadyLabel);
    num(L"ReadyOn", I::kReadyOn);
    num(L"Title", I::kTitle);
    num(L"Mission", I::kMission);
    for (int t = 0; t < I::kTabs; ++t) num(numbered(L"Tab", t), I::kTab + t);
    for (int t = 0; t < I::kTabs; ++t) num(numbered(L"TabText", t), I::kTabText + t);
    for (int t = 0; t < I::kTabs; ++t) num(numbered(L"TabSel", t), I::kTabSel + t);
    static const wchar_t* const kFlightCells[I::kFlightItems] = {L"Btn", L"Name", L"NameSel", L"Takeoff", L"TakeoffAmber", L"Tot", L"TotAmber", L"TotWarn"};
    for (int r = 0; r < I::kFlightRows; ++r)
        for (int c = 0; c < I::kFlightItems; ++c) num(L"Flight" + std::to_wstring(r) + kFlightCells[c], I::flight_item(r, c));
    for (int c = 0; c < 3; ++c) num(numbered(L"FlightHead", c), I::kFlightHead + c);
    num(L"Perf", I::kPerf);
    for (int c = 0; c < 4; ++c) num(numbered(L"LegHead", c), I::kLegHead + c);
    static const wchar_t* const kLegCells[I::kLegItems] = {L"Btn",  L"Name",    L"Speed",    L"Alt",     L"Arrive",      L"NameSel",
                                                           L"SpeedSel", L"AltSel", L"ArriveSel", L"SpeedAmber", L"AltAmber", L"ArriveWarn"};
    for (int r = 0; r < I::kLegRows; ++r)
        for (int c = 0; c < I::kLegItems; ++c) num(L"Leg" + std::to_wstring(r) + kLegCells[c], I::leg_item(r, c));
    num(L"ScrollBar", I::kScrollBar);
    num(L"Spare", I::kSpare);
    num(L"Range", I::kRange);
    for (int i = 0; i < L::kReasonLines; ++i) num(numbered(L"Reason", i), I::kReason + i);
    num(L"Loadout", I::kLoadout);
    num(L"Changes", I::kChanges);
    num(L"Hint", I::kHint);
    num(L"MapNote", I::kMapNote);
    num(L"Probe", I::kProbe);
    num(L"ToHost", I::kToHost);
    num(L"ToJoin", I::kToJoin);
    if (static_cast<int>(n.v.size()) != I::kSplicedCount) ok = false;
    // The toolbar's seven stock icon buttons, after the other items (numbers reserved in brief_item::v2).
    struct Tool {
        int item;
        const wchar_t* name;
        const wchar_t* file;  // the stock button ini that holds its animation sections
        const wchar_t* anim;  // the stem of the section names: <anim>Animation, <anim>OverAnimation, ...
        const wchar_t* info;
    };
    static const Tool kTools[7] = {
        {I::kNewWp, L"NewWp", L"menu_new_wp_button.ini", L"NewWp", L"TXT_LAZY_BRIEF_T_NEWWP_INFO"},
        {I::kTrash, L"Trash", L"menu_delete_button.ini", L"Delete", L"TXT_LAZY_BRIEF_T_TRASH_INFO"},
        {I::kEdit, L"Edit", L"menu_edit_button.ini", L"Edit", L"TXT_LAZY_BRIEF_T_EDIT_INFO"},
        {I::kPrev, L"Prev", L"menu_prev_button.ini", L"Prev", L"TXT_LAZY_BRIEF_T_PREV_INFO"},
        {I::kNext, L"Next", L"menu_next_button.ini", L"Next", L"TXT_LAZY_BRIEF_T_NEXT_INFO"},
        {I::kZoomIn, L"ZoomIn", L"menu_zoom_in_button.ini", L"ZoomIn", L"TXT_LAZY_BRIEF_T_ZOOMIN_INFO"},
        {I::kZoomOut, L"ZoomOut", L"menu_zoom_out_button.ini", L"ZoomOut", L"TXT_LAZY_BRIEF_T_ZOOMOUT_INFO"},
    };
    for (const Tool& k : kTools) num(k.name, k.item);
    // MenuSystem.ini does not include the stock button inis; the loader follows an #include line in the text it is given.
    for (const Tool& k : kTools) ini.t += L"#include \"" + std::wstring(k.file) + L"\"\r\n";
    ini.t += L"\r\n";
    ini.screen(kLobbyBriefScreen, L"RosterScreen.JPG", n.v, dll);

    // The stock frame: the top bar's mission line (the title is the style's own place), the grey bar's two buttons, the hint strip.
    ini.button(n.at(I::kBack), L"", L"LargerTextLeft", L"TXT_LAZY_BRIEF_BACK", L::kBackX, L::kBarTextY, L"TXT_LAZY_BRIEF_BACK_INFO");
    // Ready: a blank click area, then the label in the normal colour and the blue "Ready (tick)" over it: the menu code fills one at a time.
    ini.button(n.at(I::kReady), L"", L"LargerTextRight", L"TXT_LAZY_BRIEF_B16", L::kRightX, L::kBarTextY, L"TXT_LAZY_BRIEF_READY_INFO");
    ini.text(n.at(I::kReadyLabel), L"LargerTextRight", L"TXT_LAZY_LOBBY_READY", L::kRightX, L::kBarTextY);
    ini.text(n.at(I::kReadyOn), kReadyOnStyle, kLobbyBlankKey, L::kRightX, L::kBarTextY);
    ini.text(n.at(I::kTitle), L"LazyLobbyTitleText", L"TXT_LAZY_BRIEF_TITLE", -1, -1);
    ini.text(n.at(I::kMission), kMuted, kLobbyBlankKey, L::kMissionX, L::kMissionY);
    ini.text(n.at(I::kHint), kHintStyle, L"TXT_LAZY_BRIEF_HINT", L::kHintTextX, L::kHintTextY);

    for (int t = 0; t < I::kTabs; ++t) {
        const int x = L::kTabX + L::kTabStep * t, y = L::kTabY + L::kTabTextDy;
        ini.button(n.at(I::kTab + t), L"", L"MediumTextLeft", kBlank44, x, y, L"TXT_LAZY_BRIEF_TAB_INFO");
        ini.text(n.at(I::kTabText + t), kMuted, kLobbyBlankKey, x + L::kTabTextDx, y);
        ini.text(n.at(I::kTabSel + t), kSelected, kLobbyBlankKey, x + L::kTabTextDx, y);
    }

    // The flight table: headings, one row per flight (a click area, then the cells in their colours), the performance line.
    static const wchar_t* const kFlightHeads[3] = {L"TXT_LAZY_BRIEF_H_FLIGHT", L"TXT_LAZY_BRIEF_H_TAKEOFF", L"TXT_LAZY_BRIEF_H_TOT"};
    const int fhx[3] = {L::kFlightNameX, L::kFlightTakeoffX, L::kFlightTotX};
    for (int c = 0; c < 3; ++c) ini.text(n.at(I::kFlightHead + c), kMuted, kFlightHeads[c], fhx[c], L::kFlightHeadY);
    for (int r = 0; r < I::kFlightRows; ++r) {
        const int y = L::kFlightY + L::kFlightStep * r + L::kFlightTextDy;
        ini.button(n.at(I::flight_item(r, I::kFlBtn)), L"", L"MediumTextLeft", kBlank66, L::kFlightClickX, y, L"TXT_LAZY_BRIEF_FLIGHT_INFO");
        const struct {
            int what, x;
            const wchar_t* style;
        } cells[] = {{I::kFlName, L::kFlightNameX, kTxt},        {I::kFlNameSel, L::kFlightNameX, kSelected},    {I::kFlTakeoff, L::kFlightTakeoffX, kTxt},
                     {I::kFlTakeoffAmber, L::kFlightTakeoffX, kAmber}, {I::kFlTot, L::kFlightTotX, kTxt},       {I::kFlTotAmber, L::kFlightTotX, kAmber},
                     {I::kFlTotWarn, L::kFlightTotX, kWarn}};
        for (const auto& c : cells) ini.text(n.at(I::flight_item(r, c.what)), c.style, kLobbyBlankKey, c.x, y);
    }
    ini.text(n.at(I::kPerf), kMuted, kLobbyBlankKey, L::kLegNameX, L::kPerfY);

    // The legs list: headings, seven rows, the game's scroll bar with "n-m of N", the reason box.
    static const wchar_t* const kLegHeads[4] = {L"TXT_LAZY_BRIEF_H_WAYPOINT", L"TXT_LAZY_BRIEF_H_SPEED", L"TXT_LAZY_BRIEF_H_ALT", L"TXT_LAZY_BRIEF_H_ARRIVE"};
    const int lhx[4] = {L::kLegNameX, L::kLegSpeedX, L::kLegAltX, L::kLegArriveX};
    for (int c = 0; c < 4; ++c) ini.text(n.at(I::kLegHead + c), kMuted, kLegHeads[c], lhx[c], L::kLegHeadY);
    for (int r = 0; r < I::kLegRows; ++r) {
        const int y = L::kLegY + L::kLegStep * r + L::kLegTextDy;
        ini.button(n.at(I::leg_item(r, I::kLgBtn)), L"", L"MediumTextLeft", kBlank66, L::kLegClickX, y, L"TXT_LAZY_BRIEF_LEG_INFO");
        const struct {
            int what, x;
            const wchar_t* style;
        } cells[] = {{I::kLgName, L::kLegNameX, kTxt},          {I::kLgSpeed, L::kLegSpeedX, kTxt},           {I::kLgAlt, L::kLegAltX, kTxt},
                     {I::kLgArrive, L::kLegArriveX, kTxt},      {I::kLgNameSel, L::kLegNameX, kSelected},     {I::kLgSpeedSel, L::kLegSpeedX, kSelected},
                     {I::kLgAltSel, L::kLegAltX, kSelected},    {I::kLgArriveSel, L::kLegArriveX, kSelected}, {I::kLgSpeedAmber, L::kLegSpeedX, kAmber},
                     {I::kLgAltAmber, L::kLegAltX, kAmber},     {I::kLgArriveWarn, L::kLegArriveX, kWarn}};
        for (const auto& c : cells) ini.text(n.at(I::leg_item(r, c.what)), c.style, kLobbyBlankKey, c.x, y);
    }
    {
        const int off[1] = {0}, lim[1] = {0};
        ini.list(n.at(I::kScrollBar), L::kLegRowsBox.x + L::kLegRowsBox.w - L::kScrollBarW, L::kLegRowsBox.y, L::kScrollBarW, L::kLegRowsBox.h, off, lim, 1,
                 L"TXT_LAZY_BRIEF_SCROLL_INFO", L::kBarSpacing);
    }
    ini.text(n.at(I::kSpare), kMuted, kLobbyBlankKey, -600, -600);
    ini.text(n.at(I::kRange), kMuted, kLobbyBlankKey, L::kRangeX, L::kScrollY);
    for (int i = 0; i < L::kReasonLines; ++i) ini.text(n.at(I::kReason + i), kWarn, kLobbyBlankKey, L::kReasonX, L::kReasonY + L::kReasonStep * i);

    // Loadout... goes to the stock Loadout screen (the menu code posts the command, Back returns here); Changes... opens the changes list.
    ini.button(n.at(I::kLoadout), L"LoadoutScreen", L"LargerTextCenter", L"TXT_LAZY_BRIEF_LOADOUT", L::kLoadoutBox.x + L::kLoadoutBox.w / 2,
               L::kLoadoutBox.y + L::kLoadoutBox.h / 2, L"TXT_LAZY_BRIEF_LOADOUT_INFO");
    ini.button(n.at(I::kChanges), L"", L"LargerTextCenter", L"TXT_LAZY_BRIEF_CHANGES", L::kChangesBox.x + L::kChangesBox.w / 2,
               L::kChangesBox.y + L::kChangesBox.h / 2, L"TXT_LAZY_BRIEF_CHANGES_INFO");
    for (int i = 0; i < 7; ++i)
        ini.icon(n.at(kTools[i].item), kTools[i].anim, L::kToolX[i] + (L::kToolSize - L::kToolIcon) / 2, L::kToolY + (L::kToolSize - L::kToolIcon) / 2,
                 kTools[i].info);
    ini.text(n.at(I::kMapNote), kMuted, kLobbyBlankKey, L::kMap.x + 16, L::kMap.y + L::kMap.h / 2 - 10);
    probe_list(ini, n.at(I::kProbe));
    hidden_go(ini, n.at(I::kToHost), kLobbyHostScreen);
    hidden_go(ini, n.at(I::kToJoin), kLobbyJoinScreen);
    return ok;
}

/// <summary>The edit popup (board 21): the leg's three fields with their units and the two toggles, the flight's two fields (hidden until
/// the menu code needs them), the preview lines, the red note, the error line, Reset route and the stock CLOSE and ACCEPT icons.</summary>
bool popup_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::v2;
    namespace P = brief_item::popup;
    Names n{L"LazyBriefPopup"};
    bool ok = true;
    auto num = [&](const std::wstring& name, int want) {
        if (n.add(name) != want) ok = false;
    };
    auto numbered = [&](const wchar_t* base, int idx) { return std::wstring(base) + std::to_wstring(idx); };
    num(L"Title", P::kTitle);
    num(L"Sub", P::kSub);
    struct Field {
        int label, edit, unit;
        const wchar_t* name;
        const wchar_t* label_id;
        const wchar_t* unit_id;
        int chars;
        bool leg;
    };
    static const Field kFields[5] = {
        {P::kSpeedLabel, P::kSpeed, P::kSpeedUnit, L"Speed", L"TXT_LAZY_BRIEF_P_SPEED", L"TXT_LAZY_BRIEF_P_KT", 7, true},
        {P::kAltLabel, P::kAlt, P::kAltUnit, L"Alt", L"TXT_LAZY_BRIEF_P_ALT", L"TXT_LAZY_BRIEF_P_FT", 7, true},
        {P::kHoldLabel, P::kHold, P::kHoldUnit, L"Hold", L"TXT_LAZY_BRIEF_P_HOLD", L"TXT_LAZY_BRIEF_P_MSS", 7, true},
        {P::kTakeoffLabel, P::kTakeoff, P::kTakeoffUnit, L"Takeoff", L"TXT_LAZY_BRIEF_P_TAKEOFF", L"TXT_LAZY_BRIEF_P_CLOCK", 9, false},
        {P::kTotLabel, P::kTot, P::kTotUnit, L"Tot", L"TXT_LAZY_BRIEF_P_TOT", L"TXT_LAZY_BRIEF_P_CLOCK", 9, false},
    };
    // Items are numbered in kGroups order: the leg's three rows, the toggles, the flight's two rows, then the rest.
    for (int f = 0; f < 3; ++f) {
        num(std::wstring(kFields[f].name) + L"Label", kFields[f].label);
        num(std::wstring(kFields[f].name), kFields[f].edit);
        num(std::wstring(kFields[f].name) + L"Unit", kFields[f].unit);
    }
    num(L"UseCruise", P::kUseCruise);
    num(L"UseCruiseTick", P::kUseCruiseTick);
    num(L"ApplyAlt", P::kApplyAlt);
    num(L"ApplyAltTick", P::kApplyAltTick);
    for (int f = 3; f < 5; ++f) {
        num(std::wstring(kFields[f].name) + L"Label", kFields[f].label);
        num(std::wstring(kFields[f].name), kFields[f].edit);
        num(std::wstring(kFields[f].name) + L"Unit", kFields[f].unit);
    }
    for (int i = 0; i < L::kModalEffects; ++i) num(numbered(L"Effect", i), P::kEffect + i);
    for (int i = 0; i < L::kModalEffects; ++i) num(numbered(L"EffectValue", i), P::kEffectValue + i);
    for (int i = 0; i < L::kModalNoteLines; ++i) num(numbered(L"Note", i), P::kNote + i);
    num(L"Error", P::kError);
    num(L"Reset", P::kReset);
    num(L"Close", P::kClose);
    num(L"Accept", P::kAccept);
    // The stock CLOSE and ACCEPT button inis (24 px and 32 px icons), included once.
    ini.t += L"#include \"menu_close_button.ini\"\r\n#include \"menu_accept_button.ini\"\r\n\r\n";
    ini.popup(kLobbyBriefPopup, n.v, dll, L::kModal.x, L::kModal.y, L::kModal.w, L::kModal.h);

    const int ox = L::kModal.x, oy = L::kModal.y;  // items are relative to the box
    ini.text(n.at(P::kTitle), kPopupTitle, kLobbyBlankKey, L::kModalTitleX - ox, L::kModalTitleY - oy);
    ini.text(n.at(P::kSub), kMutedRight, kLobbyBlankKey, L::kModalSubX - ox, L::kModalTitleY + L::kModalSubDy - oy);
    for (int f = 0; f < 5; ++f) {
        const Field& fd = kFields[f];
        const int row = f < 3 ? f : f - 3;
        const int y = L::kModalFieldY + L::kModalFieldStep * row - oy;
        ini.text(n.at(fd.label), kTxt, fd.label_id, L::kModalLabelX - ox, y + L::kModalLabelDy);
        if (!fd.leg) ini.hide_last();
        ini.edit(n.at(fd.edit), L::kModalInputX - ox, y + L::kModalInputDy, fd.chars, L"TXT_LAZY_BRIEF_P_FIELD_INFO", L::kModalInputW);
        if (!fd.leg) ini.hide_last();
        ini.text(n.at(fd.unit), kMuted, fd.unit_id, L::kModalUnitX - ox, y + L::kModalLabelDy);
        if (!fd.leg) ini.hide_last();
    }
    // The toggles: the button's own label, and a tick text ("[x]" or "[ ]") the menu code fills before it.
    const int cruise_y = L::kModalFieldY - oy + L::kModalLabelDy;  // on the Speed row, after its unit
    ini.button(n.at(P::kUseCruise), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_P_CRUISE", L::kModalUnitX + L::kModalTickDx + L::kModalCruiseDx - ox, cruise_y,
               L"TXT_LAZY_BRIEF_P_CRUISE_INFO");
    ini.text(n.at(P::kUseCruiseTick), kTxt, kLobbyBlankKey, L::kModalUnitX + L::kModalTickDx - ox, cruise_y);
    ini.button(n.at(P::kApplyAlt), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_P_APPLY", L::kModalLabelX + L::kModalTickDx - ox, L::kModalApplyY - oy,
               L"TXT_LAZY_BRIEF_P_APPLY_INFO");
    ini.text(n.at(P::kApplyAltTick), kTxt, kLobbyBlankKey, L::kModalLabelX - ox, L::kModalApplyY - oy);
    for (int i = 0; i < L::kModalEffects; ++i) {
        const int y = L::kModalEffectY + L::kModalEffectStep * i - oy;
        ini.text(n.at(P::kEffect + i), kTxt, kLobbyBlankKey, L::kModalLabelX - ox, y);
        ini.text(n.at(P::kEffectValue + i), kTxt, kLobbyBlankKey, L::kModalInputX - ox, y);
    }
    for (int i = 0; i < L::kModalNoteLines; ++i)
        ini.text(n.at(P::kNote + i), kWarn, kLobbyBlankKey, L::kModalLabelX - ox, L::kModalNoteY + L::kModalNoteStep * i - oy);
    ini.text(n.at(P::kError), kWarn, kLobbyBlankKey, L::kModalErrorX - ox, L::kModalLineY - oy);
    ini.button(n.at(P::kReset), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_P_RESET", L::kModalResetX - ox, L::kModalLineY - oy,
               L"TXT_LAZY_BRIEF_P_RESET_INFO");
    ini.icon(n.at(P::kClose), L"Close", L::kModalCloseX - ox + (L::kModalButton - L::kModalCloseIcon) / 2, L::kModalButtonY - oy + (L::kModalButton - L::kModalCloseIcon) / 2,
             L"TXT_LAZY_BRIEF_P_CLOSE_INFO");
    ini.icon(n.at(P::kAccept), L"Accept", L::kModalAcceptX - ox + (L::kModalButton - L::kModalAcceptIcon) / 2, L::kModalButtonY - oy + (L::kModalButton - L::kModalAcceptIcon) / 2,
             L"TXT_LAZY_BRIEF_P_ACCEPT_INFO");
    return ok;
}

/// <summary>The changes list: a title and count, eight rows (the text, the same text muted for an undone change, a hidden Undo button), the
/// scroll pair with its range, an empty-list line, the error line, the TEXTLIST probe that identifies this popup and the stock CLOSE.</summary>
bool changes_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::v2;
    namespace C = brief_item::changes;
    Names n{L"LazyChg"};
    bool ok = true;
    auto num = [&](const std::wstring& name, int want) {
        if (n.add(name) != want) ok = false;
    };
    num(L"Title", C::kTitle);
    num(L"Sub", C::kSub);
    for (int r = 0; r < C::kRows; ++r) {
        const std::wstring row = L"Row" + std::to_wstring(r);
        num(row + L"Text", C::row_item(r, C::kText));
        num(row + L"Muted", C::row_item(r, C::kMuted));
        num(row + L"Undo", C::row_item(r, C::kUndo));
    }
    num(L"Up", C::kUp);
    num(L"Down", C::kDown);
    num(L"Range", C::kRange);
    num(L"Empty", C::kEmpty);
    num(L"Error", C::kError);
    num(L"Probe", C::kProbe);
    num(L"Close", C::kClose);
    ini.popup(kLobbyBriefChanges, n.v, dll, L::kChangesModal.x, L::kChangesModal.y, L::kChangesModal.w, L::kChangesModal.h);

    const int ox = L::kChangesModal.x, oy = L::kChangesModal.y;  // items are relative to the box
    ini.text(n.at(C::kTitle), kPopupTitle, L"TXT_LAZY_BRIEF_C_TITLE", L::kChangesTitleX - ox, L::kChangesTitleY - oy);
    ini.text(n.at(C::kSub), kMutedRight, kLobbyBlankKey, L::kChangesSubX - ox, L::kChangesTitleY + L::kModalSubDy - oy);
    for (int r = 0; r < C::kRows; ++r) {
        const int y = L::kChangesRowY + L::kChangesRowStep * r + L::kChangesRowDy - oy;
        ini.text(n.at(C::row_item(r, C::kText)), kTxt, kLobbyBlankKey, L::kChangesTextX - ox, y);
        ini.text(n.at(C::row_item(r, C::kMuted)), kMuted, kLobbyBlankKey, L::kChangesTextX - ox, y);
        ini.button(n.at(C::row_item(r, C::kUndo)), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_C_UNDO", L::kChangesUndoX - ox, y, L"TXT_LAZY_BRIEF_C_UNDO_INFO");
        ini.hide_last();
    }
    const int sy = L::kChangesScrollY - oy;
    ini.button(n.at(C::kUp), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_UP", L::kChangesUpX - ox, sy, L"TXT_LAZY_BRIEF_SCROLL_INFO");
    ini.button(n.at(C::kDown), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_DOWN", L::kChangesDownX - ox, sy, L"TXT_LAZY_BRIEF_SCROLL_INFO");
    ini.text(n.at(C::kRange), kMuted, kLobbyBlankKey, L::kChangesRangeX - ox, sy);
    ini.text(n.at(C::kEmpty), kMuted, kLobbyBlankKey, L::kChangesTextX - ox, L::kChangesRowY + L::kChangesRowDy - oy);
    ini.text(n.at(C::kError), kWarn, kLobbyBlankKey, L::kChangesErrorX - ox, L::kModalLineY - oy);
    probe_list(ini, n.at(C::kProbe));
    ini.icon(n.at(C::kClose), L"Close", L::kChangesCloseX - ox + (L::kModalButton - L::kModalCloseIcon) / 2,
             L::kModalButtonY - oy + (L::kModalButton - L::kModalCloseIcon) / 2, L"TXT_LAZY_BRIEF_P_CLOSE_INFO");
    return ok;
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

std::wstring lobby_ini_default() {
    std::wstring out;
    for (const char* c = kLobbyIniDefault; *c; ++c) {
        if (*c == '\r') continue;  // the generated header's line ends may be either; the text is CRLF
        if (*c == '\n') out += L'\r';
        out += static_cast<wchar_t>(static_cast<unsigned char>(*c));
    }
    return out;
}

std::wstring lobby_ini_build(const std::wstring& menu_code_dll) {
    Ini ini;
    ini.t = L"\r\n";
    // Connect screen on the Hangar background: its left panel (x 20-490, header rule at y 146) holds the form; Back
    // where the stock screens put Exit.
    ini.screen(kLobbyScreen, L"DefaultHangarScreen.JPG",
               {L"LazyLobbyBackButton", L"LazyLobbyHostButton", L"LazyLobbyJoinButton", L"LazyLobbyTitle",
                L"LazyLobbyPanelTitle", L"LazyLobbyCallsignLabel", L"LazyLobbyCallsign", L"LazyLobbyAddressLabel",
                L"LazyLobbyAddress", L"LazyLobbyAddressHint", L"LazyLobbyStatus", L"LazyLobbyNetHint1",
                L"LazyLobbyNetHint2", L"LazyLobbyPasswordLabel", L"LazyLobbyPassword", L"LazyLobbyPasswordHint"},
               menu_code_dll);
    ini.button(L"LazyLobbyBackButton", L"MainScreen", L"LargerTextLeft", L"TXT_MENU_BACK", 48, 694,
               L"TXT_MENU_BACK_MAIN_INFO");
    ini.button(L"LazyLobbyHostButton", kLobbyHostScreen, L"LargerTextCenter", L"TXT_MENU_HOST", 112, 350,
               L"TXT_MENU_HOST_INFO");
    ini.button(L"LazyLobbyJoinButton", kLobbyJoinScreen, L"LargerTextCenter", L"TXT_MENU_JOIN", 257, 350,
               L"TXT_LAZY_LOBBY_JOIN_INFO");
    ini.text(L"LazyLobbyTitle", L"LazyLobbyTitleText", L"TXT_MENU_MULTIPLAYER_TITLE", -1, -1);
    ini.text(L"LazyLobbyPanelTitle", L"LargerTextCenter", L"TXT_MENU_TYPE_MISSION", 257, 120);
    ini.text(L"LazyLobbyCallsignLabel", L"MediumTextLeft", L"TXT_MENU_CALLSIGNTEXT", 46, 172);
    ini.text(L"LazyLobbyCallsign", L"MediumTextLeft", kLobbyBlankKey, 180, 172);
    ini.text(L"LazyLobbyAddressLabel", L"MediumTextLeft", L"TXT_MENU_ADDRESS_TEXT", 46, 209);
    ini.edit(L"LazyLobbyAddress", 180, 206, kLobbyAddressChars, L"TXT_MENU_TCPIP_INFO");
    ini.text(L"LazyLobbyAddressHint", L"MediumTextLeft", L"TXT_MENU_TCPIP_INFO", 46, 240);
    ini.text(L"LazyLobbyStatus", L"MediumTextLeft", L"TXT_LAZY_LOBBY_STATUS", 46, 400);
    ini.text(L"LazyLobbyNetHint1", L"MediumTextLeft", L"TXT_LAZY_LOBBY_NET_HINT1", 46, 432);
    ini.text(L"LazyLobbyNetHint2", L"MediumTextLeft", L"TXT_LAZY_LOBBY_NET_HINT2", 46, 452);
    // Under the Address and its hint: the label, the field and its hint line (the field's info text).
    ini.text(L"LazyLobbyPasswordLabel", L"MediumTextLeft", L"TXT_LAZY_LOBBY_PASSWORD", 46, 275);
    ini.edit(L"LazyLobbyPassword", 180, 272, kLobbyPasswordChars, L"TXT_LAZY_LOBBY_PASS_HINT");
    ini.text(L"LazyLobbyPasswordHint", L"MediumTextLeft", L"TXT_LAZY_LOBBY_PASS_HINT", 46, 304);

    session_screen(ini, true, menu_code_dll);
    session_screen(ini, false, menu_code_dll);
    if (!brief_screen(ini, menu_code_dll)) return {};
    if (!popup_screen(ini, menu_code_dll)) return {};
    if (!changes_screen(ini, menu_code_dll)) return {};

    // The stock screen title style lives in TitleTextSetting.ini, which MenuSystem.ini does not include.
    ini.t += L"[LazyLobbyTitleText]\r\n"
             L"TextFontName=Impact\r\n"
             L"TextSize=32\r\n"
             L"TextBold=FALSE\r\n"
             L"TextItalic=FALSE\r\n"
             L"TextUnderline=FALSE\r\n"
             L"TextStrikeOut=FALSE\r\n"
             L"TextShadow=FALSE\r\n"
             L"HorizontalAlignment=RIGHT\r\n"
             L"VerticalAlignment=CENTER\r\n"
             L"ForegroundColor=250,250,250\r\n"
             L"TransparentBackground=FALSE\r\n"
             L"BackgroundColor=0,0,0\r\n"
             L"Position=999,25\r\n";
    // The seat rows' colours (MediumTextLeft otherwise): your seat green, another pilot's blue, a free one yellow, all light enough
    // for the dark panel. The briefing's styles follow board 20's palette: text, muted, amber (set by hand), warning, greyed, the
    // game's own selected blue, the Ready button once pressed, and the hint strip's centred white.
    struct Style {
        const wchar_t* name;
        const wchar_t* colour;
        int size = 16;
        bool bold = false, right = false, centre = false, mid = false;  // centre: vertically; mid: horizontally
    };
    const Style styles[] = {{L"LazyRowOwnText", L"110,230,110"},   {L"LazyRowOtherText", L"130,180,255"}, {L"LazyRowOpenText", L"235,215,90"},
                            {L"LazyBriefGreyText", L"150,150,150"}, {L"LazyBriefText", L"230,232,235"},   {L"LazyBriefMuted", L"184,192,201"},
                            {L"LazyBriefAmber", L"232,176,74"},    {L"LazyBriefWarn", L"240,168,160"},   {L"LazyBriefSelected", L"48,8,220"},
                            {L"LazyBriefReadyOn", L"48,8,220", 20, true, true, true}, {L"LazyBriefDialogTitle", L"230,232,235", 24, true},
                            {L"LazyBriefMutedRight", L"184,192,201", 16, false, true},
                            {L"LazyBriefHint", L"255,255,255", 16, false, false, true, true}};
    for (const Style& st : styles) {
        ini.t += L"[" + std::wstring(st.name) + L"]\r\n"
                 L"TextFontName=Arial\r\n"
                 L"TextSize=" + std::to_wstring(st.size) + L"\r\n"
                 L"TextBold=" + (st.bold ? L"TRUE" : L"FALSE") + L"\r\n"
                 L"TextItalic=FALSE\r\n"
                 L"TextUnderline=FALSE\r\n"
                 L"TextStrikeOut=FALSE\r\n"
                 L"TextShadow=FALSE\r\n"
                 L"HorizontalAlignment=" + (st.right ? L"RIGHT" : st.mid ? L"CENTER" : L"LEFT") + L"\r\n"
                 L"VerticalAlignment=" + (st.centre ? L"CENTER" : L"TOP") + L"\r\n"
                 L"ForegroundColor=" + std::wstring(st.colour) + L"\r\n"
                 L"TransparentBackground=TRUE\r\n\r\n";
    }
    return std::move(ini.t);
}

bool splice_lobby_screen(std::wstring& text, const std::wstring& menu_code_dll) {
    const std::wstring low = lower(text);
    for (const wchar_t* s : {kLobbyScreen, kLobbyHostScreen, kLobbyJoinScreen, kLobbyBriefScreen, kLobbyBriefPopup, kLobbyBriefChanges}) {
        if (low.find(L"[" + lower(s) + L"]") != std::wstring::npos) return false;
    }
    // The ini value runs to the end of the line, and MenuSystem treats a name with ':' as an absolute path.
    if (menu_code_dll.size() < 4 || menu_code_dll.size() > 200 || menu_code_dll[1] != L':' ||
        menu_code_dll.find_first_of(L"\r\n;[]") != std::wstring::npos) {
        return false;
    }
    const std::wstring add = lobby_ini_build(menu_code_dll);
    if (add.empty()) return false;
    if (!text.empty() && text.back() != L'\n') text += L"\r\n";
    text += add;
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
