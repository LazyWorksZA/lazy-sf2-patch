#include "hooks/lobby_splice.h"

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
              const wchar_t* info) {
        t += L"[" + std::wstring(name) + L"]\r\n";
        line(L"MenuItemType", L"TEXTLIST");
        line(L"TextSetting", L"MediumTextLeft");
        line(L"ScrollBarSetting", L"ScrollBarSetting");
        line(L"Position", pos(x, y));
        line(L"Width", std::to_wstring(w));
        line(L"Height", std::to_wstring(h));
        line(L"Spacing", L"2");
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
    names.push_back(n(L"BriefButton"));
    if (host) names.push_back(n(L"BriefingButton"));
    ini.screen(host ? kLobbyHostScreen : kLobbyJoinScreen, L"RosterScreen.JPG", names, dll);
    auto at = [&](int item) { return names[item - 1].c_str(); };

    ini.button(at(session_item::kLeave), kLobbyScreen, L"LargerTextLeft",
               host ? L"TXT_LAZY_LOBBY_CLOSE" : L"TXT_LAZY_LOBBY_LEAVE", 48, 694,
               host ? L"TXT_LAZY_LOBBY_CLOSE_INFO" : L"TXT_LAZY_LOBBY_LEAVE_INFO");
    ini.button(at(session_item::kAction), L"", L"LargerTextRight",
               host ? L"TXT_LAZY_LOBBY_LAUNCH" : L"TXT_LAZY_LOBBY_READY", 976, 694,
               host ? L"TXT_LAZY_LOBBY_LAUNCH_INFO" : L"TXT_LAZY_LOBBY_READY_INFO");
    ini.button(at(session_item::kMissionButton), host ? L"SingleMissionScreen" : L"HangarScreen", L"LargerTextCenter",
               host ? L"TXT_LAZY_LOBBY_SETUP" : L"TXT_LAZY_LOBBY_BRIEFING", 298, 575,
               host ? L"TXT_LAZY_LOBBY_SETUP_INFO" : L"TXT_LAZY_LOBBY_BRIEFING_INFO");
    ini.button(at(session_item::kBrief), kLobbyBriefScreen, L"LargerTextCenter", L"TXT_LAZY_LOBBY_BRIEF", host ? 578 : 438, 575,
               L"TXT_LAZY_LOBBY_BRIEF_INFO");
    if (host) {
        ini.button(at(session_item::kHostBriefing), L"HangarScreen", L"LargerTextCenter", L"TXT_LAZY_LOBBY_BRIEFING", 438, 575,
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

// The brief's four screens (board 12 overview, 16 route editor, 17 absorb prompt, 18 changes). Positions: brief_layout, numbers:
// brief_item (lobby_splice.h). Items the menu code fills are TEXT; a click area is a TEXTBUTTON of spaces, as the seat rows are. The
// flat shapes (backdrop, panels, highlights) are not items: brief_deco.cpp draws them.
constexpr wchar_t kBlank20[] = L"TXT_LAZY_BRIEF_B20", kBlank30[] = L"TXT_LAZY_BRIEF_B30", kBlank40[] = L"TXT_LAZY_LOBBY_ROW_BLANK",
                  kBlank80[] = L"TXT_LAZY_BRIEF_B80", kBlank190[] = L"TXT_LAZY_BRIEF_B190";
constexpr wchar_t kTxt[] = L"LazyBriefText", kMuted[] = L"LazyBriefMuted", kAmber[] = L"LazyBriefAmber", kGood[] = L"LazyBriefGood",
                  kWarn[] = L"LazyBriefWarn", kValue[] = L"LazyBriefValue", kMutedRight[] = L"LazyBriefMutedRight",
                  kTitleStyle[] = L"LazyBriefTitle", kHeadStyle[] = L"LazyBriefHead", kGrey[] = L"LazyBriefGreyText",
                  kOverRight[] = L"LazyBriefOverRight";

/// <summary>Item names of one screen in order; add() gives the item's number.</summary>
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

void probe_list(Ini& ini, const wchar_t* name) {
    const int off[1] = {0}, lim[1] = {0};
    ini.list(name, -600, -600, 10, 22, off, lim, 1, L"TXT_LAZY_BRIEF_ROW_INFO");
}

bool overview_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::ov;
    namespace I = brief_item::ov;
    Names n{L"LazyBriefOv"};
    bool ok = true;
    auto num = [&](const wchar_t* base, int idx, int want) {
        if (n.add(idx < 0 ? std::wstring(base) : std::wstring(base) + std::to_wstring(idx)) != want) ok = false;
    };
    num(L"Back", -1, I::kBack);
    num(L"Ready", -1, I::kReady);
    num(L"ReadyLabel", -1, I::kReadyLabel);
    num(L"Changes", -1, I::kChanges);
    num(L"ChangesLabel", -1, I::kChangesLabel);
    num(L"Title", -1, I::kTitle);
    num(L"Mission", -1, I::kMission);
    for (int t = 0; t < I::kTabs; ++t) num(L"Tab", t, I::kTab + t);
    for (int t = 0; t < I::kTabs; ++t) num(L"TabText", t, I::kTabText + t);
    for (int t = 0; t < I::kTabs; ++t) num(L"TabSel", t, I::kTabSel + t);
    for (int i = 0; i < 2; ++i) num(L"NoteHead", i, I::kNoteHead + i);
    for (int r = 0; r < I::kRows; ++r) num(L"FlightBtn", r, I::kFlightBtn + r);
    for (int r = 0; r < I::kRows; ++r) num(L"FlightName", r, I::kFlightName + r);
    for (int r = 0; r < I::kRows; ++r) num(L"FlightDetail", r, I::kFlightDetail + r);
    for (int i = 0; i < 2; ++i) num(L"Legend", i, I::kLegend + i);
    for (int c = 0; c < 7; ++c) num(L"Head", c, I::kHead + c);
    for (int r = 0; r < I::kRows; ++r)
        for (const wchar_t* c : {L"RowBtn", L"EditBtn", L"Name", L"Takeoff", L"Cruise", L"Hold", L"Tot", L"CheckGood", L"CheckMuted", L"CheckWarn", L"EditLabel", L"EditMuted"})
            n.add(std::wstring(c) + std::to_wstring(r));
    num(L"Up", -1, I::kUp);
    num(L"Down", -1, I::kDown);
    for (int i = 0; i < 2; ++i) num(L"Note", i, I::kNote + i);
    num(L"MapNote", -1, I::kMapNote);
    num(L"Probe", -1, I::kProbe);
    num(L"ToHost", -1, I::kToHost);
    num(L"ToJoin", -1, I::kToJoin);
    num(L"ToRoute", -1, I::kToRoute);
    num(L"ToChanges", -1, I::kToChanges);
    if (static_cast<int>(n.v.size()) != I::kCount) ok = false;
    ini.screen(kLobbyBriefScreen, L"RosterScreen.JPG", n.v, dll);
    const int by = brief_layout::kBottomY;
    ini.button(n.at(I::kBack), L"", L"LargerTextLeft", L"TXT_LAZY_BRIEF_BACK", brief_layout::kBackX, by, L"TXT_LAZY_BRIEF_BACK_INFO");
    ini.button(n.at(I::kReady), L"", L"LargerTextRight", kBlank20, brief_layout::kRightX, by, L"TXT_LAZY_BRIEF_READY_INFO");
    ini.text(n.at(I::kReadyLabel), L"LargerTextRight", kLobbyBlankKey, brief_layout::kRightX, by);
    ini.button(n.at(I::kChanges), L"", L"LargerTextCenter", kBlank40, L::kChangesX, by, L"TXT_LAZY_BRIEF_CHANGES_INFO");
    ini.text(n.at(I::kChangesLabel), L"LargerTextCenter", kLobbyBlankKey, L::kChangesX, by);
    ini.text(n.at(I::kTitle), kTitleStyle, kLobbyBlankKey, L::kTitleX, L::kTitleY);
    ini.text(n.at(I::kMission), kMutedRight, kLobbyBlankKey, L::kMissionX, L::kMissionY);
    for (int t = 0; t < I::kTabs; ++t) {
        const int x = L::kTabX + L::kTabStep * t;
        ini.button(n.at(I::kTab + t), L"", L"MediumTextLeft", kBlank40, x + 4, L::kTabY + L::kTabLabelDy, L"TXT_LAZY_BRIEF_ROW_INFO");
        ini.text(n.at(I::kTabText + t), kMuted, kLobbyBlankKey, x + L::kTabLabelDx, L::kTabY + L::kTabLabelDy);
        ini.text(n.at(I::kTabSel + t), kAmber, kLobbyBlankKey, x + L::kTabLabelDx, L::kTabY + L::kTabLabelDy);
    }
    for (int i = 0; i < 2; ++i) ini.text(n.at(I::kNoteHead + i), kMuted, kLobbyBlankKey, L::kColX, L::kNoteY + L::kNoteStep * i);
    for (int r = 0; r < I::kRows; ++r) {
        const int y = L::kFlightY + L::kFlightStep * r + L::kFlightTextDy;
        ini.button(n.at(I::kFlightBtn + r), L"", L"MediumTextLeft", kBlank80, L::kFlightNameX - 4, y, L"TXT_LAZY_BRIEF_ROW_INFO");
        ini.text(n.at(I::kFlightName + r), kTxt, kLobbyBlankKey, L::kFlightNameX, y);
        ini.text(n.at(I::kFlightDetail + r), kMuted, kLobbyBlankKey, L::kFlightDetailX, y);
    }
    ini.text(n.at(I::kLegend), kMuted, L"TXT_LAZY_BRIEF_LEGEND1", L::kColX, L::kLegendY);
    ini.text(n.at(I::kLegend + 1), kMuted, L"TXT_LAZY_BRIEF_LEGEND2", L::kColX, L::kLegendY + L::kNoteStep);
    static const wchar_t* const kHeads[7] = {L"TXT_LAZY_BRIEF_H_FLIGHT", L"TXT_LAZY_BRIEF_H_TAKEOFF", L"TXT_LAZY_BRIEF_H_CRUISE", L"TXT_LAZY_BRIEF_H_HOLD",
                                             L"TXT_LAZY_BRIEF_H_TOT", L"TXT_LAZY_BRIEF_H_CHECK", nullptr};
    const int hx[7] = {L::kColName, L::kColTakeoff, L::kColCruise, L::kColHold, L::kColTot, L::kColCheck, L::kColEdit};
    for (int c = 0; c < 7; ++c) ini.text(n.at(I::kHead + c), kMuted, kHeads[c] ? kHeads[c] : kLobbyBlankKey, hx[c], L::kHeadY);
    for (int r = 0; r < I::kRows; ++r) {
        const int y = L::kRowY + L::kRowStep * r + L::kRowDy;
        ini.button(n.at(I::row_item(r, I::kRowBtn)), L"", L"MediumTextLeft", kBlank190, L::kColName - 4, y, L"TXT_LAZY_BRIEF_ROW_INFO");
        ini.button(n.at(I::row_item(r, I::kEditBtn)), L"", L"MediumTextLeft", kBlank20, L::kColEdit, y, L"TXT_LAZY_BRIEF_EDIT_INFO");
        const std::pair<int, std::pair<int, const wchar_t*>> cells[] = {
            {I::kName, {L::kColName, kTxt}},          {I::kTakeoff, {L::kColTakeoff, kTxt}},     {I::kCruise, {L::kColCruise, kTxt}},
            {I::kHold, {L::kColHold, kTxt}},          {I::kTot, {L::kColTot, kTxt}},             {I::kCheckGood, {L::kColCheck, kGood}},
            {I::kCheckMuted, {L::kColCheck, kMuted}}, {I::kCheckWarn, {L::kColCheck, kWarn}},    {I::kEditLabel, {L::kColEdit, kAmber}},
            {I::kEditMuted, {L::kColEdit, kMuted}}};
        for (const auto& c : cells) ini.text(n.at(I::row_item(r, c.first)), c.second.second, kLobbyBlankKey, c.second.first, y);
    }
    ini.button(n.at(I::kUp), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_UP", L::kScrollUpX, L::kScrollY, L"TXT_LAZY_BRIEF_SCROLL_INFO");
    ini.button(n.at(I::kDown), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_DOWN", L::kScrollDownX, L::kScrollY, L"TXT_LAZY_BRIEF_SCROLL_INFO");
    for (int i = 0; i < 2; ++i) ini.text(n.at(I::kNote + i), kMuted, kLobbyBlankKey, L::kTblX, L::kNoteLineY + L::kNoteLineStep * i);
    ini.text(n.at(I::kMapNote), kMuted, kLobbyBlankKey, L::kMapX + 16, L::kMapY + L::kMapH / 2 - 10);
    probe_list(ini, n.at(I::kProbe));
    hidden_go(ini, n.at(I::kToHost), kLobbyHostScreen);
    hidden_go(ini, n.at(I::kToJoin), kLobbyJoinScreen);
    hidden_go(ini, n.at(I::kToRoute), kLobbyRouteScreen);
    hidden_go(ini, n.at(I::kToChanges), kLobbyChangesScreen);
    return ok;
}

bool route_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::rt;
    namespace I = brief_item::rt;
    Names n{L"LazyBriefRt"};
    bool ok = true;
    auto num = [&](const wchar_t* base, int idx, int want) {
        if (n.add(idx < 0 ? std::wstring(base) : std::wstring(base) + std::to_wstring(idx)) != want) ok = false;
    };
    num(L"Back", -1, I::kBack);
    num(L"Reset", -1, I::kReset);
    num(L"Title", -1, I::kTitle);
    num(L"Sub", -1, I::kSub);
    num(L"Banner", -1, I::kBanner);
    num(L"CardTitle", -1, I::kCardTitle);
    num(L"CardUnit", -1, I::kCardUnit);
    for (int i = 0; i < 5; ++i) num(L"CardLabel", i, I::kCardLabel + i);
    for (int i = 0; i < 5; ++i) num(L"CardValue", i, I::kCardValue + i);
    num(L"PowerLabel", -1, I::kPowerLabel);
    num(L"Power", -1, I::kPower);
    num(L"PowerOver", -1, I::kPowerOver);
    for (int i = 0; i < 3; ++i) num(L"CardNote", i, I::kCardNote + i);
    for (int c = 0; c < 6; ++c) num(L"Head", c, I::kHead + c);
    for (int r = 0; r < I::kRows; ++r)
        for (const wchar_t* c : {L"LegBtn", L"SpeedBtn", L"AltBtn", L"Leg", L"Dist", L"Speed", L"Alt", L"Time", L"Profile"}) n.add(std::wstring(c) + std::to_wstring(r));
    num(L"Up", -1, I::kUp);
    num(L"Down", -1, I::kDown);
    num(L"StripLabel", -1, I::kStripLabel);
    num(L"SpeedLabel", -1, I::kSpeedLabel);
    num(L"SpeedEdit", -1, I::kSpeedEdit);
    num(L"AltLabel", -1, I::kAltLabel);
    num(L"AltEdit", -1, I::kAltEdit);
    num(L"Set", -1, I::kSet);
    for (int i = 0; i < 2; ++i) num(L"Hint", i, I::kHint + i);
    num(L"MapNote", -1, I::kMapNote);
    num(L"ToOverview", -1, I::kToOverview);
    num(L"ToAbsorb", -1, I::kToAbsorb);
    if (static_cast<int>(n.v.size()) != I::kCount) ok = false;
    ini.screen(kLobbyRouteScreen, L"RosterScreen.JPG", n.v, dll);
    const int by = brief_layout::kBottomY;
    ini.button(n.at(I::kBack), L"", L"LargerTextLeft", L"TXT_LAZY_BRIEF_BACK", brief_layout::kBackX, by, L"TXT_LAZY_BRIEF_BACK_INFO");
    ini.button(n.at(I::kReset), L"", L"LargerTextRight", L"TXT_LAZY_BRIEF_RESET", L::kResetX, by, L"TXT_LAZY_BRIEF_RESET_INFO");
    ini.text(n.at(I::kTitle), kTitleStyle, kLobbyBlankKey, L::kTitleX, L::kTitleY);
    ini.text(n.at(I::kSub), kMutedRight, kLobbyBlankKey, L::kSubX, L::kSubY);
    ini.text(n.at(I::kBanner), kAmber, kLobbyBlankKey, L::kBannerTextX, L::kBannerTextY);
    const int cx = L::kCardX + L::kCardPad, cr = L::kCardX + L::kCardW - L::kCardPad;
    ini.text(n.at(I::kCardTitle), kHeadStyle, kLobbyBlankKey, cx, L::kCardTitleY + 10);
    ini.text(n.at(I::kCardUnit), kMuted, kLobbyBlankKey, cx, L::kCardUnitY);
    for (int i = 0; i < 5; ++i) {
        ini.text(n.at(I::kCardLabel + i), kTxt, kLobbyBlankKey, cx, L::kCardRowY + L::kCardRowStep * i);
        ini.text(n.at(I::kCardValue + i), kValue, kLobbyBlankKey, cr, L::kCardRowY + L::kCardRowStep * i);
    }
    ini.text(n.at(I::kPowerLabel), kTxt, kLobbyBlankKey, cx, L::kPowerY);
    ini.text(n.at(I::kPower), kValue, kLobbyBlankKey, cr, L::kPowerY);
    ini.text(n.at(I::kPowerOver), kOverRight, kLobbyBlankKey, cr, L::kPowerY);
    for (int i = 0; i < 3; ++i) ini.text(n.at(I::kCardNote + i), kMuted, kLobbyBlankKey, cx, L::kCardNoteY + L::kCardNoteStep * i);
    static const wchar_t* const kHeads[6] = {L"TXT_LAZY_BRIEF_H_LEG", L"TXT_LAZY_BRIEF_H_DIST", L"TXT_LAZY_BRIEF_H_SPEED", L"TXT_LAZY_BRIEF_H_ALT",
                                             L"TXT_LAZY_BRIEF_H_TIME", L"TXT_LAZY_BRIEF_H_PROFILE"};
    const int hx[6] = {L::kColLeg, L::kColDist, L::kColSpeed, L::kColAlt, L::kColTime, L::kColProfile};
    for (int c = 0; c < 6; ++c) ini.text(n.at(I::kHead + c), kMuted, kHeads[c], hx[c], L::kHeadY);
    for (int r = 0; r < I::kRows; ++r) {
        const int y = L::kRowY + L::kRowStep * r + L::kRowDy;
        ini.button(n.at(I::row_item(r, I::kLegBtn)), L"", L"MediumTextLeft", kBlank40, L::kColLeg - 4, y, L"TXT_LAZY_BRIEF_ROW_INFO");
        ini.button(n.at(I::row_item(r, I::kSpeedBtn)), L"", L"MediumTextLeft", kBlank30, L::kColSpeed - 4, y, L"TXT_LAZY_BRIEF_FIELD_INFO");
        ini.button(n.at(I::row_item(r, I::kAltBtn)), L"", L"MediumTextLeft", kBlank30, L::kColAlt - 4, y, L"TXT_LAZY_BRIEF_FIELD_INFO");
        const std::pair<int, int> cells[] = {{I::kLeg, L::kColLeg}, {I::kDist, L::kColDist}, {I::kSpeed, L::kColSpeed},
                                             {I::kAlt, L::kColAlt}, {I::kTime, L::kColTime}, {I::kProfile, L::kColProfile}};
        for (const auto& c : cells) ini.text(n.at(I::row_item(r, c.first)), kTxt, kLobbyBlankKey, c.second, y);
    }
    ini.button(n.at(I::kUp), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_UP", L::kScrollUpX, L::kScrollY, L"TXT_LAZY_BRIEF_SCROLL_INFO");
    ini.button(n.at(I::kDown), L"", L"MediumTextLeft", L"TXT_LAZY_BRIEF_DOWN", L::kScrollDownX, L::kScrollY, L"TXT_LAZY_BRIEF_SCROLL_INFO");
    ini.text(n.at(I::kStripLabel), kMuted, kLobbyBlankKey, L::kStripLabelX, L::kStripY);
    ini.text(n.at(I::kSpeedLabel), kTxt, L"TXT_LAZY_BRIEF_SPEED", L::kSpeedLabelX, L::kStripY);
    ini.edit(n.at(I::kSpeedEdit), L::kSpeedEditX, L::kStripY - 3, 15, L"TXT_LAZY_BRIEF_FIELD_INFO", L::kEditW);
    ini.text(n.at(I::kAltLabel), kTxt, L"TXT_LAZY_BRIEF_ALT", L::kAltLabelX, L::kStripY);
    ini.edit(n.at(I::kAltEdit), L::kAltEditX, L::kStripY - 3, 15, L"TXT_LAZY_BRIEF_FIELD_INFO", L::kEditW);
    ini.button(n.at(I::kSet), L"", L"LargerTextLeft", L"TXT_LAZY_BRIEF_SET", L::kSetX, L::kSetY, L"TXT_LAZY_BRIEF_SET_INFO");
    ini.text(n.at(I::kHint), kMuted, L"TXT_LAZY_BRIEF_RT_HINT1", L::kStripLabelX, L::kHintY);
    ini.text(n.at(I::kHint + 1), kMuted, L"TXT_LAZY_BRIEF_RT_HINT2", L::kStripLabelX, L::kHintY + L::kHintStep);
    ini.text(n.at(I::kMapNote), kMuted, kLobbyBlankKey, L::kMapX + 16, L::kMapY + L::kMapH / 2 - 10);
    hidden_go(ini, n.at(I::kToOverview), kLobbyBriefScreen);
    hidden_go(ini, n.at(I::kToAbsorb), kLobbyAbsorbScreen);
    return ok;
}

bool absorb_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::ab;
    namespace I = brief_item::ab;
    Names n{L"LazyBriefAb"};
    bool ok = true;
    auto num = [&](const wchar_t* base, int idx, int want) {
        if (n.add(idx < 0 ? std::wstring(base) : std::wstring(base) + std::to_wstring(idx)) != want) ok = false;
    };
    num(L"Cancel", -1, I::kCancel);
    num(L"Apply", -1, I::kApply);
    num(L"Title", -1, I::kTitle);
    num(L"Sub", -1, I::kSub);
    for (int i = 0; i < 2; ++i) num(L"Sentence", i, I::kSentence + i);
    num(L"Legend", -1, I::kLegend);
    num(L"CancelLabel", -1, I::kCancelLabel);
    for (int o = 0; o < I::kOpts; ++o)
        for (const wchar_t* c : {L"Btn", L"Title", L"TitleGrey", L"Line1", L"Line1Grey", L"Line1Warn", L"Line2", L"Line2Grey", L"Line2Warn"})
            n.add(std::wstring(c) + std::to_wstring(o));
    for (int i = 0; i < 3; ++i) num(L"Note", i, I::kNote + i);
    num(L"Probe", -1, I::kProbe);
    num(L"ToRoute", -1, I::kToRoute);
    if (static_cast<int>(n.v.size()) != I::kCount) ok = false;
    ini.screen(kLobbyAbsorbScreen, L"RosterScreen.JPG", n.v, dll);
    const int by = brief_layout::kBottomY;
    ini.button(n.at(I::kCancel), L"", L"LargerTextLeft", kBlank20, brief_layout::kBackX, by, L"TXT_LAZY_BRIEF_UNDO_DRAG_INFO");
    ini.text(n.at(I::kCancelLabel), L"LargerTextLeft", kLobbyBlankKey, brief_layout::kBackX, by);
    ini.button(n.at(I::kApply), L"", L"LargerTextRight", L"TXT_LAZY_BRIEF_APPLY", brief_layout::kRightX, by, L"TXT_LAZY_BRIEF_APPLY_INFO");
    ini.text(n.at(I::kTitle), kTitleStyle, kLobbyBlankKey, L::kTitleX, L::kTitleY);
    ini.text(n.at(I::kSub), kMutedRight, kLobbyBlankKey, L::kSubX, L::kSubY);
    for (int i = 0; i < 2; ++i) ini.text(n.at(I::kSentence + i), kTxt, kLobbyBlankKey, L::kSentTextX, L::kSentTextY + L::kSentStep * i);
    ini.text(n.at(I::kLegend), kHeadStyle, kLobbyBlankKey, L::kLegendX, L::kLegendY);
    for (int o = 0; o < I::kOpts; ++o) {
        const int top = L::kOptY + L::kOptStep * o;
        const int tx = L::kOptX + L::kTitleDx, ty = top + L::kTitleDy, lx = L::kOptX + L::kLineDx, ly = top + L::kLineDy;
        ini.button(n.at(I::opt_item(o, I::kBtn)), L"", L"MediumTextLeft", kBlank190, tx - 4, ty, L"TXT_LAZY_BRIEF_OPT_INFO");
        ini.text(n.at(I::opt_item(o, I::kTitleText)), kTxt, kLobbyBlankKey, tx, ty);
        ini.text(n.at(I::opt_item(o, I::kTitleGrey)), kGrey, kLobbyBlankKey, tx, ty);
        const wchar_t* const styles[3] = {kMuted, kGrey, kWarn};
        for (int line = 0; line < 2; ++line)
            for (int v = 0; v < 3; ++v)
                ini.text(n.at(I::opt_item(o, (line ? I::kLine2 : I::kLine1) + v)), styles[v], kLobbyBlankKey, lx, ly + L::kLineStep * line);
    }
    static const wchar_t* const kNotes[3] = {L"TXT_LAZY_BRIEF_AB_NOTE1", L"TXT_LAZY_BRIEF_AB_NOTE2", L"TXT_LAZY_BRIEF_AB_NOTE3"};
    for (int i = 0; i < 3; ++i) ini.text(n.at(I::kNote + i), kMuted, kNotes[i], L::kNoteX, L::kNoteY + L::kNoteStep * i);
    probe_list(ini, n.at(I::kProbe));
    hidden_go(ini, n.at(I::kToRoute), kLobbyRouteScreen);
    return ok;
}

bool changes_screen(Ini& ini, const std::wstring& dll) {
    namespace L = brief_layout::ch;
    namespace I = brief_item::ch;
    Names n{L"LazyBriefCh"};
    bool ok = true;
    auto num = [&](const wchar_t* base, int idx, int want) {
        if (n.add(idx < 0 ? std::wstring(base) : std::wstring(base) + std::to_wstring(idx)) != want) ok = false;
    };
    num(L"Back", -1, I::kBack);
    num(L"Ready", -1, I::kReady);
    num(L"ReadyLabel", -1, I::kReadyLabel);
    num(L"Title", -1, I::kTitle);
    num(L"Mission", -1, I::kMission);
    for (int i = 0; i < 2; ++i) num(L"Banner", i, I::kBanner + i);
    num(L"BannerUndo", -1, I::kBannerUndo);
    num(L"BannerUndoLabel", -1, I::kBannerUndoLabel);
    num(L"BannerAdjust", -1, I::kBannerAdjust);
    num(L"BannerAdjustLabel", -1, I::kBannerAdjustLabel);
    for (int c = 0; c < 5; ++c) num(L"Head", c, I::kHead + c);
    for (int r = 0; r < I::kRows; ++r)
        for (const wchar_t* c : {L"Name", L"Takeoff", L"Hold", L"Tot", L"CheckGood", L"CheckMuted", L"CheckWarn"}) n.add(std::wstring(c) + std::to_wstring(r));
    num(L"ListHead", -1, I::kListHead);
    num(L"List", -1, I::kList);
    num(L"Undo", -1, I::kUndo);
    num(L"UndoLabel", -1, I::kUndoLabel);
    for (int i = 0; i < 2; ++i) num(L"Note", i, I::kNote + i);
    num(L"ToOverview", -1, I::kToOverview);
    num(L"ToHost", -1, I::kToHost);
    num(L"ToJoin", -1, I::kToJoin);
    if (static_cast<int>(n.v.size()) != I::kCount) ok = false;
    ini.screen(kLobbyChangesScreen, L"RosterScreen.JPG", n.v, dll);
    const int by = brief_layout::kBottomY;
    ini.button(n.at(I::kBack), L"", L"LargerTextLeft", L"TXT_LAZY_BRIEF_BACK", brief_layout::kBackX, by, L"TXT_LAZY_BRIEF_BACK_INFO");
    ini.button(n.at(I::kReady), L"", L"LargerTextRight", kBlank20, brief_layout::kRightX, by, L"TXT_LAZY_BRIEF_READY_INFO");
    ini.text(n.at(I::kReadyLabel), L"LargerTextRight", kLobbyBlankKey, brief_layout::kRightX, by);
    ini.text(n.at(I::kTitle), kTitleStyle, kLobbyBlankKey, L::kTitleX, L::kTitleY);
    ini.text(n.at(I::kMission), kMutedRight, kLobbyBlankKey, L::kMissionX, L::kMissionY);
    for (int i = 0; i < 2; ++i) ini.text(n.at(I::kBanner + i), kAmber, kLobbyBlankKey, L::kBannerTextX, L::kBannerTextY + L::kBannerStep * i);
    ini.button(n.at(I::kBannerUndo), L"", L"MediumTextLeft", kBlank20, L::kUndoX - 4, L::kUndoY, L"TXT_LAZY_BRIEF_UNDO_INFO");
    ini.text(n.at(I::kBannerUndoLabel), kAmber, kLobbyBlankKey, L::kUndoX, L::kUndoY);
    ini.button(n.at(I::kBannerAdjust), L"", L"MediumTextLeft", kBlank20, L::kAdjustX - 4, L::kUndoY, L"TXT_LAZY_BRIEF_ADJUST_INFO");
    ini.text(n.at(I::kBannerAdjustLabel), kTxt, kLobbyBlankKey, L::kAdjustX, L::kUndoY);
    static const wchar_t* const kHeads[5] = {L"TXT_LAZY_BRIEF_H_FLIGHT", L"TXT_LAZY_BRIEF_H_TAKEOFF", L"TXT_LAZY_BRIEF_H_HOLD2", L"TXT_LAZY_BRIEF_H_TOT",
                                             L"TXT_LAZY_BRIEF_H_CHECK"};
    const int hx[5] = {L::kColName, L::kColTakeoff, L::kColHold, L::kColTot, L::kColCheck};
    for (int c = 0; c < 5; ++c) ini.text(n.at(I::kHead + c), kMuted, kHeads[c], hx[c], L::kHeadY);
    for (int r = 0; r < I::kRows; ++r) {
        const int y = L::kRowY + L::kRowStep * r + L::kRowDy;
        const std::pair<int, std::pair<int, const wchar_t*>> cells[] = {
            {I::kName, {L::kColName, kTxt}},        {I::kTakeoff, {L::kColTakeoff, kTxt}},   {I::kHold, {L::kColHold, kTxt}},
            {I::kTot, {L::kColTot, kTxt}},          {I::kCheckGood, {L::kColCheck, kGood}},  {I::kCheckMuted, {L::kColCheck, kMuted}},
            {I::kCheckWarn, {L::kColCheck, kWarn}}};
        for (const auto& c : cells) ini.text(n.at(I::row_item(r, c.first)), c.second.second, kLobbyBlankKey, c.second.first, y);
    }
    ini.text(n.at(I::kListHead), kMuted, L"TXT_LAZY_BRIEF_CH_HEAD", L::kListHeadX, L::kListHeadY);
    ini.list(n.at(I::kList), L::kListX, L::kListY, L::kListW, L::kListH, L::kColOffset, L::kColLimit, L::kColumns, L"TXT_LAZY_BRIEF_CHANGES_INFO");
    ini.button(n.at(I::kUndo), L"", L"MediumTextLeft", kBlank20, L::kUndoBtnX - 4, L::kUndoBtnY, L"TXT_LAZY_BRIEF_UNDO_INFO");
    ini.text(n.at(I::kUndoLabel), kAmber, kLobbyBlankKey, L::kUndoBtnX, L::kUndoBtnY);
    for (int i = 0; i < 2; ++i) ini.text(n.at(I::kNote + i), kMuted, kLobbyBlankKey, L::kNoteX, L::kNoteY + L::kNoteStep * i);
    hidden_go(ini, n.at(I::kToOverview), kLobbyBriefScreen);
    hidden_go(ini, n.at(I::kToHost), kLobbyHostScreen);
    hidden_go(ini, n.at(I::kToJoin), kLobbyJoinScreen);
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

bool splice_lobby_screen(std::wstring& text, const std::wstring& menu_code_dll) {
    const std::wstring low = lower(text);
    for (const wchar_t* s : {kLobbyScreen, kLobbyHostScreen, kLobbyJoinScreen, kLobbyBriefScreen, kLobbyRouteScreen, kLobbyAbsorbScreen, kLobbyChangesScreen}) {
        if (low.find(L"[" + lower(s) + L"]") != std::wstring::npos) return false;
    }
    // The ini value runs to the end of the line, and MenuSystem treats a name with ':' as an absolute path.
    if (menu_code_dll.size() < 4 || menu_code_dll.size() > 200 || menu_code_dll[1] != L':' ||
        menu_code_dll.find_first_of(L"\r\n;[]") != std::wstring::npos) {
        return false;
    }

    Ini ini;
    ini.t = text;
    if (!ini.t.empty() && ini.t.back() != L'\n') ini.t += L"\r\n";
    ini.t += L"\r\n";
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
    if (!overview_screen(ini, menu_code_dll) || !route_screen(ini, menu_code_dll) || !absorb_screen(ini, menu_code_dll) ||
        !changes_screen(ini, menu_code_dll))
        return false;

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
    // for the dark panel. The brief's styles follow the boards' palette: text, muted, amber, good, warning, greyed, and the
    // right-aligned and large ones.
    struct Style {
        const wchar_t* name;
        const wchar_t* colour;
        int size = 16;
        bool bold = false, right = false, centre = false;
    };
    const Style styles[] = {{L"LazyRowOwnText", L"110,230,110"},          {L"LazyRowOtherText", L"130,180,255"},       {L"LazyRowOpenText", L"235,215,90"},
                            {L"LazyBriefGreyText", L"150,150,150"},        {L"LazyBriefOverText", L"255,120,80"},       {L"LazyBriefText", L"230,232,235"},
                            {L"LazyBriefMuted", L"184,192,201"},           {L"LazyBriefAmber", L"243,201,110"},         {L"LazyBriefGood", L"154,208,138"},
                            {L"LazyBriefWarn", L"240,168,160"},            {L"LazyBriefValue", L"230,232,235", 16, false, true},
                            {L"LazyBriefMutedRight", L"184,192,201", 16, false, true}, {L"LazyBriefOverRight", L"255,120,80", 16, false, true},
                            {L"LazyBriefTitle", L"230,232,235", 30, true, false, true}, {L"LazyBriefHead", L"230,232,235", 24, true, false, true}};
    for (const Style& st : styles) {
        ini.t += L"[" + std::wstring(st.name) + L"]\r\n"
                 L"TextFontName=Arial\r\n"
                 L"TextSize=" + std::to_wstring(st.size) + L"\r\n"
                 L"TextBold=" + (st.bold ? L"TRUE" : L"FALSE") + L"\r\n"
                 L"TextItalic=FALSE\r\n"
                 L"TextUnderline=FALSE\r\n"
                 L"TextStrikeOut=FALSE\r\n"
                 L"TextShadow=FALSE\r\n"
                 L"HorizontalAlignment=" + (st.right ? L"RIGHT" : L"LEFT") + L"\r\n"
                 L"VerticalAlignment=" + (st.centre ? L"CENTER" : L"TOP") + L"\r\n"
                 L"ForegroundColor=" + std::wstring(st.colour) + L"\r\n"
                 L"TransparentBackground=TRUE\r\n\r\n";
    }
    text = std::move(ini.t);
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
