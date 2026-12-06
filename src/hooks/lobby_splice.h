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
/// <summary>The briefing: one screen (opened by "Briefing..." on the host and join screens) with the map, the flights, the legs and
/// the loadout. Boards 20 and 21 of the lobby briefing v2 design.</summary>
inline constexpr wchar_t kLobbyBriefScreen[] = L"LazyLobbyBriefScreen";
/// <summary>The briefing's edit box (board 21) and its list of changes: stock-style popups over the briefing, both spliced.</summary>
inline constexpr wchar_t kLobbyBriefPopup[] = L"LazyLobbyBriefPopup";
inline constexpr wchar_t kLobbyBriefChanges[] = L"LazyLobbyBriefChanges";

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
    {L"TXT_LAZY_LOBBY_HANGAR_READY", L"Ready: back to the lobby."},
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
    {L"TXT_LAZY_BRIEF_B44", L"                                            "},
    {L"TXT_LAZY_BRIEF_B16", L"                "},
    {L"TXT_LAZY_BRIEF_B66", L"                                                                  "},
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

/// <summary>Pixel positions of the host and join screens' picker (the one place to change them: a later version can read
/// them from a Menu ini). The list's columns are offsets from its left edge; a limit of 0 leaves the column's text
/// unsqueezed.</summary>
namespace session_layout {
inline constexpr int kTabY = 168, kTabFlightsX = 380, kTabPilotsX = 480;  // the two tab buttons (left-aligned)
inline constexpr int kHintX = 590, kHintY = 172;
inline constexpr int kHeadY = 192;
inline constexpr int kListX = 380, kListY = 214, kListW = 560, kListH = 330;
inline constexpr int kRowStep = 22;                     // the list's row step (Arial 16, Spacing 2)
inline constexpr int kListRows = kListH / kRowStep;      // rows visible at once
inline constexpr int kColumns = 5;
inline constexpr int kColOffset[kColumns] = {0, 160, 240, 325, 410};
inline constexpr int kColLimit[kColumns] = {0, 78, 80, 80, 130};
inline constexpr int kPaneX = 108, kPaneTitleY = 282, kPaneInfoY = 312;
inline constexpr int kSeatY = 340, kSeatStep = 22, kSeatStatusX = 290;
inline constexpr int kPaneNoteY = 432, kPaneLoadoutY = 454;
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
/// <summary>The seat buttons' placeholder text: wide spaces, so the click area is a whole row.</summary>
inline constexpr const wchar_t* kLobbyRowBlankKey = L"TXT_LAZY_LOBBY_ROW_BLANK";
}  // namespace session_item

/// <summary>Pixel positions of the briefing (board 20) and its edit box (board 21), in the boards' own 1024x768 coordinates; the one
/// place to change them. Text items: Medium styles are top-left anchored, Larger ones vertically centred. The flat shapes (panels,
/// highlights, route swatches) are not items: brief_deco.cpp draws them from these numbers.</summary>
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
struct Region {
    const char* name;
    Rect r;
};

/// <summary>Text widths the layout is measured with: the average pixels of a Medium (Arial 16) character, and of a space (the click
/// areas of TEXTBUTTONs are rows of spaces, see the TXT_LAZY_BRIEF_Bnn strings).</summary>
inline constexpr int kCharPx = 8, kSpacePx = 4;

// The stock frame: the black top bar (mission line left, BRIEFING right), the grey button bar and the black hint strip.
inline constexpr int kTopBarH = 50, kBarY = 672, kBarH = 46, kHintY = 718, kHintH = 50;
inline constexpr int kBarTextY = 694, kBackX = 48, kRightX = 976;  // the button text's centre line (the stock y); Back's left, Ready's right
inline constexpr int kMissionX = 24, kMissionY = 17, kHintTextX = 512, kHintTextY = 743;
inline constexpr Rect kTopBar{0, 0, kScreenW, kTopBarH};
inline constexpr Rect kBar{0, kBarY, kScreenW, kBarH};
inline constexpr Rect kHintStrip{0, kHintY, kScreenW, kHintH};

// The objective tabs, a row of buttons under the top bar (each: a click area, its text and the selected text over it).
inline constexpr int kTabs = 5, kTabX = 16, kTabY = 60, kTabStep = 198, kTabW = 194, kTabH = 32, kTabTextDx = 14, kTabTextDy = 8, kTabEdgeH = 2;
inline constexpr int kTabChars = (kTabW - 2 * kTabTextDx) / kCharPx;

// Left column: the toolbar (seven 40 px icon buttons: three, a gap, two, a gap, two) and the map.
inline constexpr int kToolY = 100, kToolSize = 40, kToolIcon = 32;  // the stock icons are 32 px, centred in their 40 px cell
inline constexpr int kToolX[7] = {16, 62, 108, 169, 215, 276, 322};
inline constexpr Rect kToolbar{16, 100, 660, 40};
inline constexpr Rect kMap{16, 146, 660, 470};

// Right column: the flight table, the legs list, then Loadout... and Changes....
inline constexpr int kColX = 688, kColW = 320, kPadX = 10;
inline constexpr Rect kFlights{688, 100, 320, 184};
inline constexpr int kFlightRows = 4, kFlightHeadY = 108, kFlightRuleY = 128, kFlightY = 130, kFlightStep = 32, kFlightTextDy = 8;
inline constexpr int kFlightNameX = 716, kFlightTakeoffX = 858, kFlightTotX = 928, kFlightNameChars = (kFlightTakeoffX - kFlightNameX - 6) / kCharPx;
inline constexpr int kFlightClickX = 696, kPerfY = 262, kPerfChars = (kColW - 2 * kPadX) / kCharPx;

inline constexpr Rect kLegs{688, 292, 320, 326};
inline constexpr int kLegRows = 7, kLegHeadY = 300, kLegRuleY = 320, kLegY = 324, kLegStep = 28, kLegTextDy = 5;
inline constexpr int kLegNameX = 698, kLegSpeedX = 810, kLegAltX = 858, kLegArriveX = 926, kLegNameChars = (kLegSpeedX - kLegNameX - 6) / kCharPx;
inline constexpr int kLegClickX = 696, kScrollY = 526, kRangeX = 815;
// Row step = text height (kRowStep - 2*2) + 2 x Spacing; recon §36.1. The bar's list steps like our legs rows, so kLegRows rows fit.
inline constexpr int kBarSpacing = (kLegStep - (session_layout::kRowStep - 4)) / 2;
static_assert((session_layout::kRowStep - 4) + 2 * kBarSpacing == kLegStep, "the bar list's row step is the legs step");
inline constexpr int kScrollBarW = 16;  // the game's scroll bar at the right edge of the rows box; its real width comes from the game's style
inline constexpr Rect kLegRowsBox{688, 324, 320, 196};
inline constexpr Rect kScrollRow{688, 522, 320, 30};
inline constexpr Rect kReasonBox{694, 556, 308, 58};
inline constexpr int kReasonLines = 3, kReasonX = 700, kReasonY = 560, kReasonStep = 18, kReasonChars = (308 - 12) / kCharPx;

inline constexpr int kRowInset = 4, kRowGap = 2;                     // a highlighted row: inset from the panel's edges, shorter than its step
inline constexpr int kSwatchW = 14, kSwatchH = 4, kSwatchDy = 14;    // the flight colour line of a flight row
inline constexpr int kHintChars = 100;                               // the hint strip's text
inline constexpr Rect kLoadoutBox{688, 626, 154, 38};
inline constexpr Rect kChangesBox{854, 626, 154, 38};

/// <summary>Every top-level region of the content area: none meets another, all lie between the top bar and the grey bar.</summary>
inline constexpr Region kRegions[] = {
    {"tabs", {16, 60, 992, 32}}, {"toolbar", kToolbar}, {"map", kMap},           {"flights", kFlights},
    {"legs", kLegs},             {"loadout", kLoadoutBox}, {"changes", kChangesBox},
};
/// <summary>The legs panel's parts: inside kLegs, and none meets another.</summary>
inline constexpr Region kLegParts[] = {
    {"head", {688, 296, 320, 28}}, {"rows", kLegRowsBox}, {"scroll", kScrollRow}, {"reason", kReasonBox},
};

/// <summary>Board 21: the edit box over the briefing (the key-remap style popup, centred above the middle). Its CLOSE and ACCEPT are
/// the stock icon buttons; the fields are three rows of a label, an input and a unit.</summary>
inline constexpr Rect kModal{272, 150, 480, 400};
inline constexpr int kModalTitleX = 292, kModalTitleY = 166, kModalSubX = 732;  // the title at the left; the leg's distance at the right edge
inline constexpr int kModalFieldY = 212, kModalFieldStep = 42, kModalFields = 3;
inline constexpr int kModalLabelX = 292, kModalInputX = 462, kModalInputW = 130, kModalInputH = 32, kModalUnitX = 602;
inline constexpr int kModalEffectY = 348, kModalEffectStep = 24, kModalEffects = 3, kModalNoteY = 424, kModalNoteLines = 3, kModalNoteStep = 18;
inline constexpr int kModalButtonY = 486, kModalButton = 48, kModalCloseX = 626, kModalAcceptX = 684;
inline constexpr int kModalLabelDy = 8, kModalInputDy = 5, kModalSubDy = 10, kModalCruiseDx = 24, kModalCloseIcon = 24, kModalAcceptIcon = 32;  // text and icon offsets inside a row or button
inline constexpr int kModalTitleChars = 28, kModalErrorChars = 27, kFlightTimesX = kFlightTakeoffX - 4;  // fitted text widths; where a flight row's time cells start
inline constexpr int kModalApplyY = 330, kModalTickDx = 24, kModalErrorX = 402, kModalResetX = 292, kModalLineY = kModalButtonY + 16;  // the toggle line under the fields; the error and Reset on the button row

/// <summary>The changes list (the key-remap style popup like the edit box, but wider): a title, eight rows of the log (newest first) with an
/// Undo for the host, a scroll line, the error line and the stock CLOSE.</summary>
inline constexpr Rect kChangesModal{232, 150, 560, 400};
inline constexpr int kChangesTitleX = 252, kChangesTitleY = 166, kChangesSubX = 772;  // the title at the left; the count at the right edge
inline constexpr int kChangesRows = 8, kChangesRowY = 208, kChangesRowStep = 28, kChangesRowDy = 4;
inline constexpr int kChangesTextX = 252, kChangesUndoX = 728;
inline constexpr int kChangesRowChars = (kChangesUndoX - kChangesTextX - 8) / kCharPx;  // a row's text before its Undo
inline constexpr int kChangesScrollY = 444, kChangesUpX = 252, kChangesDownX = 760, kChangesRangeX = 440;
inline constexpr int kChangesCloseX = 724, kChangesErrorX = 252, kChangesErrorChars = (kChangesCloseX - kChangesErrorX - 8) / kCharPx;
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

/// <summary>Whether the splice gave the item an InfoTextStringID (the game then draws that text on the bottom line while the pointer is over it).</summary>
inline constexpr bool has_info_text(int item) {
    if (item == kBack || item == kReady || item == kScrollBar || item == kLoadout || item == kChanges) return true;
    if (item >= kTab && item < kTab + kTabs) return true;
    if (item >= kFlight && item < kFlightHead) return (item - kFlight) % kFlightItems == kFlBtn;
    if (item >= kLeg && item < kScrollBar) return (item - kLeg) % kLegItems == kLgBtn;
    return item >= kNewWp && item <= kZoomOut;
}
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

/// <summary>The lobby's MenuItemNNN numbers, resolved by item name from the lobby ini (the menu code addresses items by number).
/// Field names are those of lobby_item, session_item and brief_item (the compiled defaults); a field is 0 until resolved. host and
/// join share one struct: kHostBriefing is set on host only, kReadyLabel and kReadyOn on join only.</summary>
struct LobbyItemNumbers {
    struct Connect {
        int kBack = 0, kHost = 0, kJoin = 0, kCallsign = 0, kAddress = 0, kStatus = 0, kPassword = 0;
    } connect;
    struct Session {
        int kLeave = 0, kAction = 0, kMissionButton = 0, kHeader = 0, kSummary = 0, kTabFlights = 0, kTabPilots = 0, kListHint = 0;
        int kColHead = 0, kList = 0, kStatus = 0, kYouFly = 0, kPaneTitle = 0, kPaneInfo = 0, kPaneNote = 0, kPaneLoadout = 0;
        int kRowFirst = 0, kHostBriefing = 0, kReadyLabel = 0, kReadyOn = 0;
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
/// `menu_code_dll` (an absolute path) as the MenuCodeDLL of each of the six screens, and returns their item numbers in `items`
/// (if not null). Returns false, `*why` set (if not null) and `text` untouched, if a screen is already defined, the path is
/// not usable in an ini value, a screen section or a named item is missing, or the text is over kLobbySpliceBudget.
/// </summary>
bool splice_lobby_screen(std::wstring& text, const std::wstring& menu_code_dll, const std::wstring& lobby_ini, LobbyItemNumbers* items,
                         std::wstring* why);

/// <summary>Where the lobby ini text carries the path of the menu code DLL (the mod fills it in).</summary>
inline constexpr wchar_t kLobbyMenuCodeToken[] = L"%LAZYSF2_MENU_CODE%";

/// <summary>The lobby screens' ini text embedded in the DLL (src/hooks/lobby/LazySF2Lobby.ini), widened; ASCII only.</summary>
std::wstring lobby_ini_default();

/// <summary>The item numbers of the layout the last successful splice used (the default's before any). Menu thread only.</summary>
const LobbyItemNumbers& lobby_items();
void set_lobby_items(const LobbyItemNumbers& items);

/// <summary>
/// SINGLEMISSIONSCREEN.INI while hosting a lobby session (L5): Cancel goes back to the host screen. The Mission Editor
/// button stays: world_sync shares the edited mission at the editor's Accept. False (text untouched) if the file is
/// not as expected.
/// </summary>
bool splice_single_mission_for_lobby(std::wstring& text);

/// <summary>
/// HANGARSCREEN.INI in a lobby session (L5, L6): Fly reads Done (host) or Ready (client), Loadout is kept,
/// and a hidden button going back to the lobby screen is added as the next MenuItem. Returns that item's
/// number (the Hangar hook posts it instead of Fly), or 0 and leaves the text untouched if the file is not as expected.
/// Loadout stays, for the host and the pilots: the briefing seat (briefing_seat.cpp) points it at the pilot's flight.
/// </summary>
int splice_hangar_for_lobby(std::wstring& text, bool host);
/// <summary>DEBRIEFSCREEN.INI in a lobby session (L8): Exit (the Accept button) goes back to the host or join screen,
/// also through a hidden [LazyLobbyReturn] item (the screen's code sets Exit's destination itself); Refly and the
/// Mission Editor are moved off the screen. Returns the hidden item's number, or 0 (text untouched) if the file is not
/// as expected.</summary>
int splice_debrief_for_lobby(std::wstring& text, bool host);
/// <summary>The MenuItem number under which [screen] lists item, or 0.</summary>
int screen_item_number(const std::wstring& text, const wchar_t* screen, const wchar_t* item);

}  // namespace LazyWorks::SF2Patch::hooks
