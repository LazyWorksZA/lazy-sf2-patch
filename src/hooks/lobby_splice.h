#pragma once
// Pure text edits of MAINSCREEN.INI and MenuSystem.ini for the multiplayer lobby (no game calls, unit tested).
// See lazy-sf2-recon: recon-notes §28.
#include <cwchar>
#include <cstdint>
#include <string>
#include <vector>

#include "hooks/brief_glyphs.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The screen the stock (hidden) Multiplayer button goes to: the lobby's connect screen.</summary>
inline constexpr wchar_t kLobbyScreen[] = L"NetworkConnectScreen";
/// <summary>The lobby's screens while hosting and while joined (same menu code, see lobby_screen.cpp).</summary>
inline constexpr wchar_t kLobbyHostScreen[] = L"LazyLobbyHostScreen";
inline constexpr wchar_t kLobbyJoinScreen[] = L"LazyLobbyJoinScreen";
/// <summary>The lobby's Hangar (own screen on the stock Hangar's menu code), and the alias of the host screen its Done button opens: the
/// menu code tells the alias from the host screen by the name it was opened under (lobby_alias_of).</summary>
inline constexpr wchar_t kLobbyHangarScreen[] = L"LazyLobbyHangarScreen";
inline constexpr wchar_t kLobbyHostDoneScreen[] = L"LazyLobbyHostDoneScreen";
/// <summary>The lobby's Debrief after a flight: our own screens (host and pilot) on the stock Debrief's menu code, whose [Navigation] leads
/// Exit, Refly and the Award screen back to the lobby. The stock Debrief's open turns into one of them (lobby_debrief_screen).</summary>
inline constexpr wchar_t kLobbyDebriefHostScreen[] = L"LazyLobbyDebriefHostScreen";
inline constexpr wchar_t kLobbyDebriefJoinScreen[] = L"LazyLobbyDebriefJoinScreen";
/// <summary>The lobby's Loadout: our own screen on the stock Loadout's menu code and the stock screen file's items, Fly parked. The Hangar and the
/// briefing open it by name.</summary>
inline constexpr wchar_t kLobbyLoadoutScreen[] = L"LazyLobbyLoadoutScreen";
/// <summary>The briefing: one screen (opened by "Briefing..." on the host and join screens) with the map, the flights, the legs and
/// the loadout. Boards 20 and 21 of the lobby briefing v2 design.</summary>
inline constexpr wchar_t kLobbyBriefScreen[] = L"LazyLobbyBriefScreen";
/// <summary>The briefing's edit box (board 21) and its list of changes: stock-style popups over the briefing, both spliced.</summary>
inline constexpr wchar_t kLobbyBriefPopup[] = L"LazyLobbyBriefPopup";
inline constexpr wchar_t kLobbyBriefChanges[] = L"LazyLobbyBriefChanges";
/// <summary>The system-menu icon: the last item of the four full screens, dropped when MenuSystem.ini has no [SystemPopupMenu].</summary>
inline constexpr wchar_t kLobbySystemMenuItem[] = L"LazyLobbySystemMenu";

/// <summary>Characters of read-buffer headroom MenuSystem.ini gets (stock 0xf000), and the most the spliced lobby text may
/// add. The game's buffer is the file plus twice the headroom in bytes; a unit test holds the splice under the budget.</summary>
inline constexpr int kLobbyIniHeadroom = 0x1e000;
inline constexpr int kLobbySpliceBudget = 100000;

/// <summary>The initial text of items the menu code fills: a TEXT item created empty gets no text node, and one set later
/// is created hidden (StaticText SetText copies the old node's visibility), so these start as one space.</summary>
inline constexpr wchar_t kLobbyBlankKey[] = L"TXT_LAZY_LOBBY_BLANK";

/// <summary>Our English strings, answered by the text hook (menu_hooks.cpp). Keys stay under ~31 characters.</summary>
struct LobbyText {
    const wchar_t* key;
    const wchar_t* text;
};
inline constexpr LobbyText kLobbyTexts[] = {
    {kLobbyBlankKey, L" "},
    {L"TXT_LAZY_LOBBY_STATUS", L"Not connected."},
    {L"TXT_LAZY_LOBBY_JOIN_INFO", L"Join the game at the address above."},
    {L"TXT_LAZY_LOBBY_NET_HINT1", L"Internet play: the host opens UDP port 7777,"},
    {L"TXT_LAZY_LOBBY_NET_HINT2", L"or both players use Tailscale."},
    {L"TXT_LAZY_LOBBY_CLOSE", L"Close session"},
    {L"TXT_LAZY_LOBBY_CLOSE_INFO", L"Close the session and return to the Multiplayer screen."},
    {L"TXT_LAZY_LOBBY_LAUNCH", L"Launch"},
    {L"TXT_LAZY_LOBBY_LAUNCH_INFO", L"Start the mission for every ready pilot."},
    {L"TXT_LAZY_LOBBY_SETUP", L"Set up mission..."},
    {L"TXT_LAZY_LOBBY_SETUP_INFO", L"Choose the mission on the Single Mission screen."},
    {L"TXT_LAZY_LOBBY_LEAVE", L"Leave"},
    {L"TXT_LAZY_LOBBY_LEAVE_INFO", L"Leave the session and return to the Multiplayer screen."},
    {L"TXT_LAZY_LOBBY_READY", L"Ready"},
    {L"TXT_LAZY_LOBBY_READY_INFO", L"Tell the host you are ready to fly."},
    {L"TXT_LAZY_LOBBY_DIFF", L"Pilots use my difficulty"},
    {L"TXT_LAZY_LOBBY_DIFF_BLANK", L"                                                "},
    {L"TXT_LAZY_LOBBY_DIFF_INFO", L"On: every pilot flies with your difficulty settings. Off: each pilot keeps their own."},
    {L"TXT_LAZY_LOBBY_BRIEFING", L"Briefing..."},
    {L"TXT_LAZY_LOBBY_BRIEFING_INFO", L"Open the briefing: the routes, the timing and your loadout."},
    {L"TXT_LAZY_LOBBY_HOSTBRIEF_INFO", L"Open the briefing: the routes, the timing and the flights' loadouts."},
    {L"TXT_LAZY_LOBBY_MISSION", L"Mission"},
    {L"TXT_LAZY_LOBBY_HOST_MISSION", L"Host's mission"},
    {L"TXT_LAZY_LOBBY_PILOTS", L"Pilots"},
    {L"TXT_LAZY_LOBBY_FLIGHTS", L"Flights"},
    {L"TXT_LAZY_LOBBY_TAB_FLIGHTS_INFO", L"List the friendly flights by home base."},
    {L"TXT_LAZY_LOBBY_TAB_PILOTS_INFO", L"List the pilots. Click one to see their flight."},
    {L"TXT_LAZY_LOBBY_PASSWORD", L"Session password"},
    {L"TXT_LAZY_LOBBY_PASS_HINT", L"Required. The host sets it; players type the same."},
    {L"TXT_LAZY_LOBBY_DONE", L"Done"},
    {L"TXT_LAZY_LOBBY_DONE_INFO", L"Back to the lobby: the players get this mission."},
    {L"TXT_LAZY_HANGAR_TITLE", L"HANGAR"},
    {L"TXT_LAZY_HANGAR_BACK_INFO", L"Back to the previous screen."},
    {L"TXT_LAZY_DEBRIEF_TITLE", L"DEBRIEFING"},
    {L"TXT_LAZY_DEBRIEF_HEAD", L"Mission debrief"},
    {L"TXT_LAZY_DEBRIEF_PAGE", L"Debrief"},
    {L"TXT_LAZY_DEBRIEF_PAGE_INFO", L"Show the debrief."},
    {L"TXT_LAZY_DEBRIEF_STATS", L"Stats"},
    {L"TXT_LAZY_DEBRIEF_STATS_INFO", L"Show the weapon statistics."},
    {L"TXT_LAZY_DEBRIEF_LOG", L"Log"},
    {L"TXT_LAZY_DEBRIEF_LOG_INFO", L"Show the log of events."},
    {L"TXT_LAZY_DEBRIEF_ROSTER", L"Roster"},
    {L"TXT_LAZY_DEBRIEF_ROSTER_INFO", L"Show the pilot roster."},
    {L"TXT_LAZY_DEBRIEF_ACCEPT", L"Accept"},
    {L"TXT_LAZY_DEBRIEF_ACCEPT_INFO", L"Back to the lobby."},
    {L"TXT_LAZY_DEBRIEF_SAVE_INFO", L"Save this mission."},
    {L"TXT_LAZY_DEBRIEF_DELETE_INFO", L"Delete this mission."},
    {L"TXT_LAZY_LOBBY_ROW_INFO", L"Click a free seat to take it."},
    {L"TXT_LAZY_LOBBY_LIST_INFO", L"Click a flight to see its seats, or a pilot to open their flight."},
    {L"TXT_LAZY_LOBBY_ROW_BLANK", L"                                        "},
    {L"TXT_LAZY_BRIEF_TITLE", L"BRIEFING"},
    {L"TXT_LAZY_BRIEF_BACK", L"Back"},
    {L"TXT_LAZY_BRIEF_BACK_INFO", L"Back to the lobby."},
    {L"TXT_LAZY_BRIEF_ROW_INFO", L"Click to choose."},
    {L"TXT_LAZY_BRIEF_READY_INFO", L"Tell the host you are ready to fly. Click again to cancel."},
    {L"TXT_LAZY_BRIEF_READY_ON", brief::kReadyOn},
    {L"TXT_LAZY_BRIEF_HINT", L"Click a leg to select it. EDIT changes its speed, altitude or hold."},
    {L"TXT_LAZY_BRIEF_TAB_INFO", L"Show this objective's flights on the map."},
    {L"TXT_LAZY_BRIEF_FLIGHT_INFO", L"Select this flight: its route and legs follow."},
    {L"TXT_LAZY_BRIEF_LEG_INFO", L"Select this leg. EDIT changes its speed, altitude or hold."},
    {L"TXT_LAZY_BRIEF_SCROLL_INFO", L"Show the previous or next legs."},
    {L"TXT_LAZY_BRIEF_UP", brief::kUp},
    {L"TXT_LAZY_BRIEF_DOWN", brief::kDown},
    {L"TXT_LAZY_BRIEF_H_FLIGHT", L"Flight"},
    {L"TXT_LAZY_BRIEF_H_TAKEOFF", L"Take-off"},
    {L"TXT_LAZY_BRIEF_H_TOT", L"TOT"},
    {L"TXT_LAZY_BRIEF_H_WAYPOINT", L"Waypoint"},
    {L"TXT_LAZY_BRIEF_H_SPEED", L"Speed"},
    {L"TXT_LAZY_BRIEF_H_ALT", L"Alt"},
    {L"TXT_LAZY_BRIEF_H_ARRIVE", L"Arrive"},
    {L"TXT_LAZY_BRIEF_LOADOUT", L"Loadout..."},
    {L"TXT_LAZY_BRIEF_LOADOUT_INFO", L"Edit your flight's loadout on the Loadout screen."},
    {L"TXT_LAZY_BRIEF_CHANGES", L"Changes..."},
    {L"TXT_LAZY_BRIEF_CHANGES_INFO", L"Every change to the plan, newest first."},
    {L"TXT_LAZY_BRIEF_T_NEWWP_INFO", L"Add a waypoint halfway between the selected waypoint and the next one."},
    {L"TXT_LAZY_BRIEF_T_TRASH_INFO", L"Delete the selected waypoint."},
    {L"TXT_LAZY_BRIEF_T_EDIT_INFO", L"Change the selected waypoint's speed, altitude or hold."},
    {L"TXT_LAZY_BRIEF_T_PREV_INFO", L"Select the previous waypoint."},
    {L"TXT_LAZY_BRIEF_T_NEXT_INFO", L"Select the next waypoint."},
    {L"TXT_LAZY_BRIEF_T_ZOOMIN_INFO", L"Zoom the map in."},
    {L"TXT_LAZY_BRIEF_T_ZOOMOUT_INFO", L"Zoom the map out."},
    {L"TXT_LAZY_BRIEF_B76", L"                                                                            "},
    {L"TXT_LAZY_BRIEF_B16", L"                "},
    {L"TXT_LAZY_BRIEF_B74", L"                                                                          "},
    {L"TXT_LAZY_BRIEF_P_SPEED", L"Speed (IAS)"},
    {L"TXT_LAZY_BRIEF_P_ALT", L"Altitude"},
    {L"TXT_LAZY_BRIEF_P_HOLD", L"Hold"},
    {L"TXT_LAZY_BRIEF_P_TAKEOFF", L"Take-off"},
    {L"TXT_LAZY_BRIEF_P_TOT", L"TOT"},
    {L"TXT_LAZY_BRIEF_P_KT", L"kt"},
    {L"TXT_LAZY_BRIEF_P_FT", L"ft"},
    {L"TXT_LAZY_BRIEF_P_MSS", L"m:ss"},
    {L"TXT_LAZY_BRIEF_P_CLOCK", L"h:mm:ss, or - for none"},
    {L"TXT_LAZY_BRIEF_P_CRUISE", L"Use cruise"},
    {L"TXT_LAZY_BRIEF_P_CRUISE_INFO", L"Fly this leg at the aircraft's cruise speed."},
    {L"TXT_LAZY_BRIEF_P_APPLY", L"Apply altitude to the following nav points"},
    {L"TXT_LAZY_BRIEF_P_APPLY_INFO", L"Give the nav points after this one the same altitude."},
    {L"TXT_LAZY_BRIEF_P_RESET", L"Reset route"},
    {L"TXT_LAZY_BRIEF_P_RESET_INFO", L"Put the route back to the host's original plan."},
    {L"TXT_LAZY_BRIEF_P_FIELD_INFO", L"Type a value. ACCEPT applies it."},
    {L"TXT_LAZY_BRIEF_P_CLOSE_INFO", L"Close without changing anything."},
    {L"TXT_LAZY_BRIEF_P_ACCEPT_INFO", L"Apply the change."},
    {L"TXT_LAZY_BRIEF_C_TITLE", L"Changes"},
    {L"TXT_LAZY_BRIEF_C_UNDO", L"Undo"},
    {L"TXT_LAZY_BRIEF_C_UNDO_INFO", L"Take this change back. Only the host can."},
};

/// <summary>The English text of one of our keys (empty for an unknown key), so a label drawn at run time and the text hook read the same entry.</summary>
inline const wchar_t* lobby_text(const wchar_t* key) {
    for (const LobbyText& t : kLobbyTexts)
        if (wcscmp(key, t.key) == 0) return t.text;
    return L"";
}

/// <summary>MenuItemNNN numbers of the connect screen's items (the menu code addresses them by number).</summary>
namespace lobby_item {
inline constexpr int kBack = 1;  // also what Esc reports (menu-code click idiom)
inline constexpr int kHost = 2;
inline constexpr int kJoin = 3;
inline constexpr int kCallsign = 7;
inline constexpr int kAddress = 9;  // an EDIT field: only the connect screen has one, which identifies it
inline constexpr int kStatus = 11;
inline constexpr int kPassword = 15;  // EDIT; not masked (the menu system's EDIT has no mask option)
inline constexpr int kCount = 16;
}  // namespace lobby_item

/// <summary>The host and join screens' picker: its column count (positions are read from the lobby ini, lobby_geometry.h).</summary>
namespace session_layout {
inline constexpr int kColumns = 5;
}  // namespace session_layout

/// <summary>Item numbers shared by the host and join screens (the menu code tells them apart by the session's role).</summary>
namespace session_item {
inline constexpr int kLeave = 1;          // Close session / Leave; also Esc
inline constexpr int kAction = 2;         // Launch / Ready
inline constexpr int kMissionButton = 3;  // Set up mission... / Briefing...
inline constexpr int kHeader = 5;
inline constexpr int kSummary = 7;        // three lines: 7, 8, 9
inline constexpr int kTabFlights = 10;    // TEXTBUTTONs over the list
inline constexpr int kTabPilots = 11;
inline constexpr int kListHint = 12;
inline constexpr int kColHead = 13;       // five TEXT headings: 13..17
inline constexpr int kList = 18;          // the TEXTLIST (flights or pilots)
inline constexpr int kStatus = 19;
inline constexpr int kYouFly = 20;
inline constexpr int kPaneTitle = 21;     // the selected flight: callsign, aircraft, task
inline constexpr int kPaneInfo = 22;      // its base and start
inline constexpr int kPaneNote = 23;      // "+n AI" or the hint to click a seat
inline constexpr int kPaneLoadout = 24;
// kSeatRows rows of seven items for the selected flight's seats: the seat and callsign as three TEXT items in the three
// row colours (your seat, another pilot's, a free one; one shows the text, the others a space), a TEXTBUTTON of spaces
// over them (the click area), and the status as three TEXT items in the same colours. TEXT is the item kind known to
// show run-time text; a style cannot be switched at run time, so each colour is its own item.
inline constexpr int kSeatRows = net::kSeatMembers;
inline constexpr int kRowFirst = 25;
inline constexpr int kRowItems = 7;
enum RowColour { kRowOwn = 0, kRowOther = 1, kRowOpen = 2 };
inline constexpr int row_label(int r, int colour) { return kRowFirst + kRowItems * r + colour; }
inline constexpr int row_button(int r) { return kRowFirst + kRowItems * r + 3; }
inline constexpr int row_status(int r, int colour) { return kRowFirst + kRowItems * r + 4 + colour; }
/// <summary>The seat row whose button is item, or -1.</summary>
inline constexpr int row_of_button(int item) {
    return item >= kRowFirst && item < kRowFirst + kRowItems * kSeatRows && (item - kRowFirst) % kRowItems == 3
               ? (item - kRowFirst) / kRowItems
               : -1;
}
inline constexpr int kCount = kRowFirst + kRowItems * kSeatRows - 1;
inline constexpr int kHostBriefing = kCount + 1;  // the host screen only: Briefing... (the join screen's is kMissionButton)
inline constexpr int kReadyLabel = kCount + 1, kReadyOn = kCount + 2;  // the join screen only: the Ready label and the blue tick over kAction
inline constexpr int kDiffLine = kCount + 3;  // the join screen only: the host's difficulty line, after the Ready pair
inline constexpr int kDiffButton = kCount + 2, kDiffLabel = kCount + 3, kDiffOn = kCount + 4;  // the host screen only, after kHostBriefing: the "Pilots use my difficulty" toggle (a blank button, the label, the blue tick text over it)
/// <summary>The seat buttons' placeholder text: wide spaces, so the click area is a whole row.</summary>
inline constexpr const wchar_t* kLobbyRowBlankKey = L"TXT_LAZY_LOBBY_ROW_BLANK";
}  // namespace session_item

/// <summary>The briefing's (board 20) and its popups' counts and screen size; the positions, sizes and colours are read from the lobby
/// ini (lobby_geometry.h). Counts stay constexpr because the item numbers depend on them.</summary>
namespace brief_layout {
namespace v2 {
inline constexpr int kScreenW = 1024, kScreenH = 768;

struct Rect {
    int x, y, w, h;
};
constexpr bool overlaps(const Rect& a, const Rect& b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}
constexpr bool inside(const Rect& r, const Rect& outer) {
    return r.x >= outer.x && r.y >= outer.y && r.x + r.w <= outer.x + outer.w && r.y + r.h <= outer.y + outer.h;
}

/// <summary>Text widths the layout is measured with: the average pixels of a Medium (Arial 16) character, and of a space (the click
/// areas of TEXTBUTTONs are rows of spaces, see the TXT_LAZY_BRIEF_Bnn strings).</summary>
inline constexpr int kCharPx = 8, kSpacePx = 4;

inline constexpr int kTabs = 5, kFlightRows = 4, kLegRows = 7, kReasonLines = 3;
inline constexpr int kModalFields = 3, kModalEffects = 3, kModalNoteLines = 3, kChangesRows = 8;
}  // namespace v2
}  // namespace brief_layout

/// <summary>The briefing's MenuItemNNN numbers: the groups below follow each other, one number per item. The seven toolbar numbers
/// come last and are reserved: the splice adds those HOTSPOT items with the code that drives them.</summary>
namespace brief_item {
namespace v2 {
namespace L = brief_layout::v2;
inline constexpr int kBack = 1, kReady = 2, kReadyLabel = 3, kReadyOn = 4, kTitle = 5, kMission = 6;
inline constexpr int kTabs = L::kTabs, kFlightRows = L::kFlightRows, kLegRows = L::kLegRows;
inline constexpr int kTab = 7, kTabText = kTab + kTabs, kTabSel = kTabText + kTabs;                    // click area, text, selected (blue) text
/// <summary>A flight row: the click area, the callsign (normal and selected), take-off and TOT (normal, amber when set by hand; the TOT red when it is wrong).</summary>
enum FlightItem { kFlBtn = 0, kFlName, kFlNameSel, kFlTakeoff, kFlTakeoffAmber, kFlTot, kFlTotAmber, kFlTotWarn };
inline constexpr int kFlight = kTabSel + kTabs, kFlightItems = 8;
inline constexpr int flight_item(int r, int what) { return kFlight + kFlightItems * r + what; }
inline constexpr int kFlightHead = kFlight + kFlightItems * kFlightRows;                              // Flight, Take-off, TOT
inline constexpr int kPerf = kFlightHead + 3;
inline constexpr int kLegHead = kPerf + 1;                                                            // Waypoint, Speed, Alt, Arrive
/// <summary>A leg row: the click area; the four cells; the same four in the selected (blue) text; speed and altitude in amber (set by hand); the arrival in red (late or early).</summary>
enum LegItem { kLgBtn = 0, kLgName, kLgSpeed, kLgAlt, kLgArrive, kLgNameSel, kLgSpeedSel, kLgAltSel, kLgArriveSel, kLgSpeedAmber, kLgAltAmber, kLgArriveWarn };
inline constexpr int kLeg = kLegHead + 4, kLegItems = 12;
inline constexpr int leg_item(int r, int what) { return kLeg + kLegItems * r + what; }
/// <summary>kScrollBar is the game's TEXTLIST that only supplies the bar (one blank row per point); kSpare is a blank, never-written text that keeps the numbers after it where they were.</summary>
inline constexpr int kScrollBar = kLeg + kLegItems * kLegRows, kSpare = kScrollBar + 1, kRange = kSpare + 1;
inline constexpr int kReason = kRange + 1;                                                            // three lines
inline constexpr int kLoadout = kReason + L::kReasonLines, kChanges = kLoadout + 1, kHint = kChanges + 1;
inline constexpr int kMapNote = kHint + 1, kProbe = kMapNote + 1, kToHost = kProbe + 1, kToJoin = kToHost + 1;
inline constexpr int kSplicedCount = kToJoin;
inline constexpr int kNewWp = kSplicedCount + 1, kTrash = kNewWp + 1, kEdit = kTrash + 1, kPrev = kEdit + 1, kNext = kPrev + 1, kZoomIn = kNext + 1,
                     kZoomOut = kZoomIn + 1;
inline constexpr int kCount = kZoomOut;

struct Range {
    int first, count;
};
/// <summary>Every group of numbers, in order: they tile 1..kCount without a gap or an overlap (a unit test holds it).</summary>
inline constexpr Range kGroups[] = {
    {kBack, 6},       {kTab, kTabs * 3},   {kFlight, kFlightItems * kFlightRows}, {kFlightHead, 3}, {kPerf, 1},       {kLegHead, 4},
    {kLeg, kLegItems * kLegRows}, {kScrollBar, 3}, {kReason, L::kReasonLines},            {kLoadout, 1},    {kChanges, 1},   {kHint, 1},
    {kMapNote, 1},    {kProbe, 1},         {kToHost, 1},                          {kToJoin, 1},     {kNewWp, 7},
};

}  // namespace v2

/// <summary>The edit popup's MenuItemNNN numbers (board 21). A popup is a screen of its own: its numbers start at 1 and are looked up on
/// it alone while it is open. The leg fields, the flight fields and the preview lines are all there; the menu code shows the set it needs.</summary>
namespace popup {
namespace L = brief_layout::v2;
inline constexpr int kTitle = 1, kSub = 2;
inline constexpr int kSpeedLabel = 3, kSpeed = 4, kSpeedUnit = 5;  // the leg's fields: a label, the EDIT, its unit (EDIT numbers identify the screen)
inline constexpr int kAltLabel = 6, kAlt = 7, kAltUnit = 8;
inline constexpr int kHoldLabel = 9, kHold = 10, kHoldUnit = 11;
inline constexpr int kUseCruise = 12, kUseCruiseTick = 13, kApplyAlt = 14, kApplyAltTick = 15;  // toggles: a button and its tick text
inline constexpr int kTakeoffLabel = 16, kTakeoff = 17, kTakeoffUnit = 18;  // the flight's fields
inline constexpr int kTotLabel = 19, kTot = 20, kTotUnit = 21;
inline constexpr int kEffect = 22, kEffectValue = kEffect + L::kModalEffects, kNote = kEffectValue + L::kModalEffects;  // the preview: three lines, three values; the red note
inline constexpr int kError = kNote + L::kModalNoteLines, kReset = kError + 1, kClose = kReset + 1, kAccept = kClose + 1;
inline constexpr int kCount = kAccept;
inline constexpr v2::Range kGroups[] = {
    {kTitle, 2}, {kSpeedLabel, 9}, {kUseCruise, 4}, {kTakeoffLabel, 6}, {kEffect, L::kModalEffects}, {kEffectValue, L::kModalEffects},
    {kNote, L::kModalNoteLines}, {kError, 1}, {kReset, 1}, {kClose, 1}, {kAccept, 1},
};
}  // namespace popup

/// <summary>The changes popup's MenuItemNNN numbers: a screen of its own like the edit popup (numbers from 1). Its TEXTLIST probe tells it
/// apart from the edit popup (which has an EDIT at popup::kSpeed instead).</summary>
namespace changes {
namespace L = brief_layout::v2;
inline constexpr int kTitle = 1, kSub = 2;
inline constexpr int kRows = L::kChangesRows;
/// <summary>A row: its text, the same text in the muted colour (an undone change), and the Undo button (hidden unless the host may use it).</summary>
enum RowItem { kText = 0, kMuted, kUndo };
inline constexpr int kRow = 3, kRowItems = 3;
inline constexpr int row_item(int r, int what) { return kRow + kRowItems * r + what; }
inline constexpr int kUp = kRow + kRowItems * kRows, kDown = kUp + 1, kRange = kDown + 1;
inline constexpr int kEmpty = kRange + 1, kError = kEmpty + 1, kProbe = kError + 1, kClose = kProbe + 1;
inline constexpr int kCount = kClose;
inline constexpr v2::Range kGroups[] = {{kTitle, 2}, {kRow, kRowItems * kRows}, {kUp, 3}, {kEmpty, 1}, {kError, 1}, {kProbe, 1}, {kClose, 1}};
}  // namespace changes
// identify_screen tells the screens apart by the TEXTLIST at these numbers: the scroll bar list must not be one of them
static_assert(v2::kScrollBar != v2::kProbe && v2::kScrollBar != changes::kProbe, "the scroll bar list must not be a probe");
}  // namespace brief_item

/// <summary>Characters the Address and Session password fields hold (TextBufferSize minus the terminator).</summary>
inline constexpr int kLobbyAddressChars = 63;
inline constexpr int kLobbyPasswordChars = 31;

/// <summary>
/// Shows the stock Multiplayer button: makes [MultiplayerHotspot] active and enabled, in the large style one step below
/// Campaign, and moves Pilot Record and Options down to keep the spacing even (EXIT stays). Returns false and leaves
/// `text` untouched if the button's section is missing or does not go to the lobby screen.
/// </summary>
bool splice_main_screen_button(std::wstring& text);

/// <summary>Dev only (LAZYSF2_MSN_WRAP): in MAINSCREEN.INI's [MissionControl] section, changes the value of the key SingleMission
/// from SingleMission to `replacement`. Returns false and leaves `text` untouched if it is not that (so a second call does nothing).</summary>
bool wrap_main_screen_mission(std::wstring& text, const std::wstring& replacement);

/// <summary>Dev only (LAZYSF2_MSN_WRAP): appends a [MissionControlNNN] section (the next free number) with DLLName=`dll` to
/// MissionControlList.ini. Returns false and leaves `text` untouched if a section already names that DLL.</summary>
bool add_mission_control_entry(std::wstring& text, const std::wstring& dll);

/// <summary>The lobby's MenuItemNNN numbers, resolved by item name from the lobby ini (the menu code addresses items by number).
/// Field names are those of lobby_item, session_item and brief_item (the compiled defaults); a field is 0 until resolved. host and
/// join share one struct: kHostBriefing and the kDiff toggle items are set on host only, kReadyLabel, kReadyOn and kDiffLine on join only.</summary>
struct LobbyItemNumbers {
    struct Connect {
        int kBack = 0, kHost = 0, kJoin = 0, kCallsign = 0, kAddress = 0, kStatus = 0, kPassword = 0;
        int kSysMenu = 0;  // the system-menu icon (optional: 0 when the ini or the splice left it out)
    } connect;
    struct Session {
        int kLeave = 0, kAction = 0, kMissionButton = 0, kHeader = 0, kSummary = 0, kTabFlights = 0, kTabPilots = 0, kListHint = 0;
        int kColHead = 0, kList = 0, kStatus = 0, kYouFly = 0, kPaneTitle = 0, kPaneInfo = 0, kPaneNote = 0, kPaneLoadout = 0;
        int kRowFirst = 0, kHostBriefing = 0, kReadyLabel = 0, kReadyOn = 0;
        int kDiffButton = 0, kDiffLabel = 0, kDiffOn = 0, kDiffLine = 0;
        int kSysMenu = 0;
        int row_label(int r, int colour) const { return kRowFirst + session_item::kRowItems * r + colour; }
        int row_button(int r) const { return kRowFirst + session_item::kRowItems * r + 3; }
        int row_status(int r, int colour) const { return kRowFirst + session_item::kRowItems * r + 4 + colour; }
        /// <summary>The seat row whose button is item, or -1.</summary>
        int row_of_button(int item) const {
            const int last = kRowFirst + session_item::kRowItems * session_item::kSeatRows;
            return kRowFirst > 0 && item >= kRowFirst && item < last && (item - kRowFirst) % session_item::kRowItems == 3
                       ? (item - kRowFirst) / session_item::kRowItems
                       : -1;
        }
    } host, join;
    struct Brief {
        int kBack = 0, kReady = 0, kReadyLabel = 0, kReadyOn = 0, kTitle = 0, kMission = 0, kTab = 0, kTabText = 0, kTabSel = 0, kFlight = 0;
        int kFlightHead = 0, kPerf = 0, kLegHead = 0, kLeg = 0, kScrollBar = 0, kSpare = 0, kRange = 0, kReason = 0, kLoadout = 0, kChanges = 0;
        int kHint = 0, kMapNote = 0, kProbe = 0, kToHost = 0, kToJoin = 0;
        int kNewWp = 0, kTrash = 0, kEdit = 0, kPrev = 0, kNext = 0, kZoomIn = 0, kZoomOut = 0;
        int kSysMenu = 0;
        int flight_item(int r, int what) const { return kFlight + brief_item::v2::kFlightItems * r + what; }
        int leg_item(int r, int what) const { return kLeg + brief_item::v2::kLegItems * r + what; }
    } brief;
    struct Popup {
        int kTitle = 0, kSub = 0, kSpeedLabel = 0, kSpeed = 0, kSpeedUnit = 0, kAltLabel = 0, kAlt = 0, kAltUnit = 0, kHoldLabel = 0, kHold = 0, kHoldUnit = 0;
        int kUseCruise = 0, kUseCruiseTick = 0, kApplyAlt = 0, kApplyAltTick = 0, kTakeoffLabel = 0, kTakeoff = 0, kTakeoffUnit = 0;
        int kTotLabel = 0, kTot = 0, kTotUnit = 0, kEffect = 0, kEffectValue = 0, kNote = 0, kError = 0, kReset = 0, kClose = 0, kAccept = 0;
    } popup;
    struct Changes {
        int kTitle = 0, kSub = 0, kRow = 0, kUp = 0, kDown = 0, kRange = 0, kEmpty = 0, kError = 0, kProbe = 0, kClose = 0;
        int row_item(int r, int what) const { return kRow + brief_item::changes::kRowItems * r + what; }
    } changes;
};

/// <summary>
/// Resolves every item the menu code uses from the lobby ini: its number is the position of its `MenuItemNNN=<name>` line in its
/// screen's section. A range (seat rows, column heads, the brief's rows, ...) is found by its first name and must be followed by
/// the other names in order. Returns false, with `*missing` naming the first item that is absent or out of order, otherwise.
/// </summary>
bool resolve_lobby_items(const std::wstring& ini, LobbyItemNumbers& out, std::wstring* missing);

/// <summary>Drops the lines whose first non-blank character is `;`, normalises line ends to CRLF, ends the text with one.</summary>
std::wstring lobby_ini_prepare(const std::wstring& raw);

/// <summary>Decodes a lobby ini file: UTF-16 LE (with its BOM), UTF-8 (with or without a BOM), else the bytes as Latin-1.
/// False for an empty file or UTF-16 of odd length.</summary>
bool lobby_ini_decode(const std::vector<uint8_t>& bytes, std::wstring& out);

/// <summary>
/// Appends the lobby's screens (from `lobby_ini`, prepared text: see lobby_ini_prepare) to MenuSystem.ini text, with
/// `menu_code_dll` (an absolute path) as the MenuCodeDLL of each of the four screens, and returns their item numbers in `items`
/// (if not null). Returns false, `*why` set (if not null) and `text` untouched, if a screen is already defined, the path is
/// not usable in an ini value, a screen section or a named item is missing, or the text is over kLobbySpliceBudget.
/// With `archive_screens` false the connect, host and join screens and their own items are left out of `text` (the lobby archive carries
/// them, see lobby_cat.h); the shared styles and the briefing stay and the item numbers are still returned.
/// </summary>
bool splice_lobby_screen(std::wstring& text, const std::wstring& menu_code_dll, const std::wstring& lobby_ini, LobbyItemNumbers* items,
                         std::wstring* why, bool archive_screens = true);

/// <summary>Where the lobby ini text carries the path of the menu code DLL (the mod fills it in).</summary>
inline constexpr wchar_t kLobbyMenuCodeToken[] = L"%LAZYSF2_MENU_CODE%";

/// <summary>The lobby screens' ini text embedded in the DLL (src/hooks/lobby/LazySF2Lobby.ini), widened; ASCII only.</summary>
std::wstring lobby_ini_default();

/// <summary>The briefing's Edit and Changes popups (src/hooks/lobby/LazySF2LobbyPopups.ini) embedded in the DLL, prepared text with CRLF,
/// ready for mod_screen::register_popup. MenuCodeDLL is set by mod_screen.</summary>
std::wstring lobby_popups_ini();

/// <summary>The item numbers of the layout the last successful splice used (the default's before any). Menu thread only.</summary>
const LobbyItemNumbers& lobby_items();
void set_lobby_items(const LobbyItemNumbers& items);
/// <summary>Registers the function lobby_items() calls before it answers, so the layout is ready at first use (lobby_geometry.cpp
/// registers lobby_layout_ensure). Not set in programs that do not link it (the cat generator): they get the built-in numbers.</summary>
void set_lobby_layout_loader(void (*loader)());

/// <summary>Whether the brief screen's item (by lobby_items()) has an InfoTextStringID: the game then draws that text on the bottom
/// line while the pointer is over it.</summary>
bool brief_has_info_text(int item);

/// <summary>
/// SINGLEMISSIONSCREEN.INI while hosting a lobby session (L5): Cancel goes back to the host screen, and Accept opens the lobby's own
/// Hangar (kLobbyHangarScreen) instead of the stock one. The Mission Editor button stays: world_sync shares the edited mission at the
/// editor's Accept. False (text untouched) if the file is not as expected.
/// </summary>
bool splice_single_mission_for_lobby(std::wstring& text);

/// <summary>The MenuItem number under which [screen] lists item, or 0.</summary>
int screen_item_number(const std::wstring& text, const wchar_t* screen, const wchar_t* item);

}  // namespace LazyWorks::SF2Patch::hooks
