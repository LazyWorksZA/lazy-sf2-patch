#pragma once
// Pure text edits of MAINSCREEN.INI and MenuSystem.ini for the multiplayer lobby (no game calls, unit tested).
// See lazy-sf2-recon: recon-notes §28.
#include <string>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The screen the stock (hidden) Multiplayer button goes to: the lobby's connect screen.</summary>
inline constexpr wchar_t kLobbyScreen[] = L"NetworkConnectScreen";
/// <summary>The lobby's screens while hosting and while joined (same menu code, see lobby_screen.cpp).</summary>
inline constexpr wchar_t kLobbyHostScreen[] = L"LazyLobbyHostScreen";
inline constexpr wchar_t kLobbyJoinScreen[] = L"LazyLobbyJoinScreen";
/// <summary>The brief: package timing, leg edits, the performance card and the change log (opened from the host and join screens).</summary>
inline constexpr wchar_t kLobbyBriefScreen[] = L"LazyLobbyBriefScreen";
/// <summary>The brief's other three screens: one flight's route editor, the absorb prompt, the change list.</summary>
inline constexpr wchar_t kLobbyRouteScreen[] = L"LazyLobbyRouteScreen";
inline constexpr wchar_t kLobbyAbsorbScreen[] = L"LazyLobbyAbsorbScreen";
inline constexpr wchar_t kLobbyChangesScreen[] = L"LazyLobbyChangesScreen";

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
    {L"TXT_LAZY_LOBBY_BRIEFING_INFO", L"Read the host's mission in the Hangar."},
    {L"TXT_LAZY_LOBBY_HOSTBRIEF_INFO", L"Read this mission's briefing in the Hangar. Nothing changes."},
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
    {L"TXT_LAZY_LOBBY_BRIEF", L"Brief"},
    {L"TXT_LAZY_LOBBY_BRIEF_INFO", L"Package timing, routes and the performance card for the flights."},
    {L"TXT_LAZY_BRIEF_BACK", L"Back"},
    {L"TXT_LAZY_BRIEF_BACK_INFO", L"Back."},
    {L"TXT_LAZY_BRIEF_ROW_INFO", L"Click to choose."},
    {L"TXT_LAZY_BRIEF_EDIT_INFO", L"Edit this flight's route. The flight's lead and the host can."},
    {L"TXT_LAZY_BRIEF_READY_INFO", L"Tell the host you are ready to fly (clients), or go back to the lobby (host)."},
    {L"TXT_LAZY_BRIEF_CHANGES_INFO", L"Every change to the plan, newest first."},
    {L"TXT_LAZY_BRIEF_SCROLL_INFO", L"Show the previous or next rows."},
    {L"TXT_LAZY_BRIEF_UP", L"\u25B2"},
    {L"TXT_LAZY_BRIEF_DOWN", L"\u25BC"},
    {L"TXT_LAZY_BRIEF_H_FLIGHT", L"Flight"},
    {L"TXT_LAZY_BRIEF_H_TAKEOFF", L"Take-off"},
    {L"TXT_LAZY_BRIEF_H_CRUISE", L"Cruise"},
    {L"TXT_LAZY_BRIEF_H_HOLD", L"Hold (marshal)"},
    {L"TXT_LAZY_BRIEF_H_HOLD2", L"Hold"},
    {L"TXT_LAZY_BRIEF_H_TOT", L"TOT"},
    {L"TXT_LAZY_BRIEF_H_CHECK", L"Check"},
    {L"TXT_LAZY_BRIEF_H_LEG", L"Leg"},
    {L"TXT_LAZY_BRIEF_H_DIST", L"Distance"},
    {L"TXT_LAZY_BRIEF_H_SPEED", L"Speed (IAS)"},
    {L"TXT_LAZY_BRIEF_H_ALT", L"Altitude"},
    {L"TXT_LAZY_BRIEF_H_TIME", L"Time"},
    {L"TXT_LAZY_BRIEF_H_PROFILE", L"Profile"},
    {L"TXT_LAZY_BRIEF_LEGEND1", L"Each flight has its own colour. The circle on"},
    {L"TXT_LAZY_BRIEF_LEGEND2", L"a route is its marshal point; hold is shown there."},
    {L"TXT_LAZY_BRIEF_RESET", L"Reset to generated"},
    {L"TXT_LAZY_BRIEF_RESET_INFO", L"Put this flight's route and times back as the mission generated them."},
    {L"TXT_LAZY_BRIEF_SPEED", L"Speed"},
    {L"TXT_LAZY_BRIEF_ALT", L"Altitude"},
    {L"TXT_LAZY_BRIEF_SET", L"Set"},
    {L"TXT_LAZY_BRIEF_SET_INFO", L"Use the typed speed and altitude for the selected leg."},
    {L"TXT_LAZY_BRIEF_FIELD_INFO", L"Type a value in the game's units, then press Set."},
    {L"TXT_LAZY_BRIEF_RT_HINT1", L"Click a speed or altitude to pick the leg, type the new value and press Set; that opens the"},
    {L"TXT_LAZY_BRIEF_RT_HINT2", L"same prompt as a drag. Drag the flight's marshal point, IP or waypoints on the map to move them."},
    {L"TXT_LAZY_BRIEF_UNDO_DRAG", L"Undo the drag"},
    {L"TXT_LAZY_BRIEF_UNDO_DRAG_INFO", L"Drop the change; the route stays as it was."},
    {L"TXT_LAZY_BRIEF_APPLY", L"Apply"},
    {L"TXT_LAZY_BRIEF_APPLY_INFO", L"Make the change with the chosen absorber."},
    {L"TXT_LAZY_BRIEF_OPT_INFO", L"Choose what takes up the time change, then press Apply."},
    {L"TXT_LAZY_BRIEF_AB_NOTE1", L"Take-off and TOT can always absorb a change, so a drag never has to be undone. Hold and cruise are"},
    {L"TXT_LAZY_BRIEF_AB_NOTE2", L"greyed out, with the reason, when the result breaks a limit: a hold below 0:00, or a speed outside"},
    {L"TXT_LAZY_BRIEF_AB_NOTE3", L"stall and the aircraft's maximum. Any package flight's lead can pick TOT; other flights move alone."},
    {L"TXT_LAZY_BRIEF_CH_HEAD", L"Changes this briefing"},
    {L"TXT_LAZY_BRIEF_UNDO", L"Undo"},
    {L"TXT_LAZY_BRIEF_UNDO_INFO", L"Take back this change. Only the host can."},
    {L"TXT_LAZY_BRIEF_ADJUST", L"Adjust..."},
    {L"TXT_LAZY_BRIEF_ADJUST_INFO", L"Back to the overview, to change the flights' routes."},
    {L"TXT_LAZY_BRIEF_ZOOM_INFO", L"Zoom the map with the mouse wheel; drag the map to move it."},
    {L"TXT_LAZY_BRIEF_B30", L"                              "},
    {L"TXT_LAZY_BRIEF_B20", L"                    "},
    {L"TXT_LAZY_BRIEF_B80", L"                                                                                "},
    {L"TXT_LAZY_BRIEF_B190", L"                                                                                                                                                                                              "},
};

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
inline constexpr int kBrief = kCount + 1;         // Brief (the brief screen), on both screens
inline constexpr int kHostBriefing = kCount + 2;  // the host screen only: Briefing... (the Hangar, read-only)
/// <summary>The seat buttons' placeholder text: wide spaces, so the click area is a whole row.</summary>
inline constexpr const wchar_t* kLobbyRowBlankKey = L"TXT_LAZY_LOBBY_ROW_BLANK";
}  // namespace session_item

/// <summary>Pixel positions of the brief's four screens (1024x768, the boards' own coordinates; the one place to change them: a
/// later version can read them from a Menu ini). Text items: Medium styles are top-left anchored, Larger ones vertically centred.
/// Every screen's own backdrop, panels and highlights are drawn by brief_deco.cpp from these numbers.</summary>
namespace brief_layout {
inline constexpr int kBottomY = 722, kBackX = 48, kRightX = 976;  // the bottom row's centre line; Back's left, the right button's right edge

/// <summary>Board 12: the overview.</summary>
namespace ov {
inline constexpr int kTitleX = 48, kTitleY = 52, kMissionX = 976, kMissionY = 44;
inline constexpr int kTabs = 5, kTabX = 48, kTabY = 88, kTabStep = 186, kTabW = 182, kTabH = 40, kTabLabelDx = 10, kTabLabelDy = 12;
inline constexpr int kTabChars = 21;
inline constexpr int kMapX = 48, kMapY = 146, kMapW = 520, kMapH = 300;
inline constexpr int kColX = 588, kColW = 388, kNoteY = 146, kNoteStep = 18;
inline constexpr int kRows = 5, kFlightY = 190, kFlightStep = 44, kFlightH = 40, kSwatchDx = 10, kSwatchDy = 18, kSwatchW = 22, kSwatchH = 4;
inline constexpr int kFlightNameX = 632, kFlightDetailX = 724, kFlightTextDy = 11;
inline constexpr int kLegendY = 410;
inline constexpr int kTblX = 48, kTblY = 456, kTblW = 928, kTblH = 186, kHeadY = 464, kRuleY = 486, kRowY = 490, kRowStep = 28, kRowDy = 5;
inline constexpr int kColName = 64, kColTakeoff = 160, kColCruise = 316, kColHold = 392, kColTot = 492, kColCheck = 650, kColEdit = 880;
inline constexpr int kScrollUpX = 940, kScrollDownX = 958, kScrollY = 462;
inline constexpr int kNoteLineY = 648, kNoteLineStep = 18, kChangesX = 512;
}  // namespace ov

/// <summary>Board 16: one flight's route editor.</summary>
namespace rt {
inline constexpr int kTitleX = 40, kTitleY = 46, kSubX = 984, kSubY = 40;
inline constexpr int kBannerX = 40, kBannerY = 72, kBannerW = 944, kBannerH = 38, kBannerTextX = 56, kBannerTextY = 82;
inline constexpr int kMapX = 40, kMapY = 124, kMapW = 600, kMapH = 286;
inline constexpr int kCardX = 656, kCardY = 124, kCardW = 328, kCardH = 286, kCardPad = 16;
inline constexpr int kCardTitleY = 142, kCardUnitY = 166, kCardRowY = 196, kCardRowStep = 22, kPowerY = 316, kBarY = 340, kBarH = 10, kCardNoteY = 358, kCardNoteStep = 18;
inline constexpr int kRows = 6, kTblX = 40, kTblY = 422, kTblW = 944, kTblH = 190, kHeadY = 428, kRuleY = 450, kRowY = 454, kRowStep = 26, kRowDy = 4;
inline constexpr int kColLeg = 56, kColDist = 232, kColSpeed = 326, kColAlt = 492, kColTime = 668, kColProfile = 764;
inline constexpr int kScrollUpX = 944, kScrollDownX = 962, kScrollY = 428;
inline constexpr int kStripY = 622, kStripLabelX = 40, kSpeedLabelX = 350, kSpeedEditX = 408, kAltLabelX = 520, kAltEditX = 596, kEditW = 96, kSetX = 710, kSetY = 632;
inline constexpr int kHintY = 652, kHintStep = 18;
inline constexpr int kResetX = 984;
}  // namespace rt

/// <summary>Board 17: what absorbs the change.</summary>
namespace ab {
inline constexpr int kTitleX = 48, kTitleY = 46, kSubX = 976, kSubY = 40;
inline constexpr int kSentX = 48, kSentY = 84, kSentW = 928, kSentH = 58, kSentTextX = 64, kSentTextY = 92, kSentStep = 20;
inline constexpr int kSetX = 48, kSetY = 164, kSetW = 928, kSetH = 386, kLegendX = 64, kLegendY = 152;
inline constexpr int kOpts = 4, kOptY = 176, kOptStep = 92, kOptH = 84, kOptX = 60, kOptW = 904;
inline constexpr int kTitleDx = 14, kTitleDy = 10, kLineDx = 40, kLineDy = 32, kLineStep = 20;
inline constexpr int kNoteX = 48, kNoteY = 560, kNoteStep = 18;
}  // namespace ab

/// <summary>Board 18: a lobby change, and the list of them.</summary>
namespace ch {
inline constexpr int kTitleX = 48, kTitleY = 52, kMissionX = 976, kMissionY = 44;
inline constexpr int kBannerX = 48, kBannerY = 76, kBannerW = 928, kBannerH = 56, kBannerTextX = 64, kBannerTextY = 84, kBannerStep = 20;
inline constexpr int kUndoX = 800, kUndoY = 94, kAdjustX = 868;
inline constexpr int kRows = 5, kTblX = 48, kTblY = 142, kTblW = 928, kTblH = 190, kHeadY = 148, kRuleY = 170, kRowY = 174, kRowStep = 30, kRowDy = 6;
inline constexpr int kColName = 64, kColTakeoff = 184, kColHold = 354, kColTot = 474, kColCheck = 634;
inline constexpr int kListPanelY = 342, kListPanelH = 296, kListHeadX = 64, kListHeadY = 350, kUndoBtnX = 880, kUndoBtnY = 350;
inline constexpr int kListX = 64, kListY = 374, kListW = 896, kListH = 252, kRowStepList = 22, kListRows = kListH / kRowStepList;
inline constexpr int kColumns = 4;
inline constexpr int kColOffset[kColumns] = {0, 60, 210, 290};
inline constexpr int kColLimit[kColumns] = {56, 140, 76, 0};
inline constexpr int kNoteX = 48, kNoteY = 648, kNoteStep = 18;
}  // namespace ch
}  // namespace brief_layout

/// <summary>The brief screens' MenuItemNNN numbers. Each screen has one item of a kind no other has, so the menu code can tell them
/// apart (kProbe): the route editor's speed EDIT, a TEXTLIST on the others (the overview's and the absorb prompt's are off screen).</summary>
namespace brief_item {
/// <summary>Board 12.</summary>
namespace ov {
inline constexpr int kBack = 1, kReady = 2, kReadyLabel = 3, kChanges = 4, kChangesLabel = 5, kTitle = 6, kMission = 7;
inline constexpr int kTabs = brief_layout::ov::kTabs, kRows = brief_layout::ov::kRows;
inline constexpr int kTab = 8, kTabText = kTab + kTabs, kTabSel = kTabText + kTabs;                     // buttons, labels, amber labels
inline constexpr int kNoteHead = kTabSel + kTabs;                                                      // two lines over the flight list
inline constexpr int kFlightBtn = kNoteHead + 2, kFlightName = kFlightBtn + kRows, kFlightDetail = kFlightName + kRows;
inline constexpr int kLegend = kFlightDetail + kRows;                                                  // two lines
inline constexpr int kHead = kLegend + 2;                                                              // seven table headings
inline constexpr int kRow = kHead + 7, kRowItems = 12;
/// <summary>Within a table row: the row's click area, the Edit button's, then the cells, the Check text in three colours, the Edit label and "AI: host" in muted.</summary>
enum RowItem { kRowBtn = 0, kEditBtn, kName, kTakeoff, kCruise, kHold, kTot, kCheckGood, kCheckMuted, kCheckWarn, kEditLabel, kEditMuted };
inline constexpr int row_item(int r, int what) { return kRow + kRowItems * r + what; }
inline constexpr int kUp = kRow + kRowItems * kRows, kDown = kUp + 1, kNote = kDown + 1;               // kNote: two lines
inline constexpr int kMapNote = kNote + 2, kProbe = kMapNote + 1, kToHost = kProbe + 1, kToJoin = kToHost + 1, kToRoute = kToJoin + 1, kToChanges = kToRoute + 1;
inline constexpr int kCount = kToChanges;
}  // namespace ov

/// <summary>Board 16.</summary>
namespace rt {
inline constexpr int kRows = brief_layout::rt::kRows;
inline constexpr int kBack = 1, kReset = 2, kTitle = 3, kSub = 4, kBanner = 5, kCardTitle = 6, kCardUnit = 7;
inline constexpr int kCardLabel = 8, kCardValue = kCardLabel + 5, kPowerLabel = kCardValue + 5, kPower = kPowerLabel + 1, kPowerOver = kPower + 1;
inline constexpr int kCardNote = kPowerOver + 1;                                                       // three lines
inline constexpr int kHead = kCardNote + 3;                                                            // six headings
inline constexpr int kRow = kHead + 6, kRowItems = 9;
enum RowItem { kLegBtn = 0, kSpeedBtn, kAltBtn, kLeg, kDist, kSpeed, kAlt, kTime, kProfile };
inline constexpr int row_item(int r, int what) { return kRow + kRowItems * r + what; }
inline constexpr int kUp = kRow + kRowItems * kRows, kDown = kUp + 1;
inline constexpr int kStripLabel = kDown + 1, kSpeedLabel = kStripLabel + 1, kSpeedEdit = kSpeedLabel + 1, kAltLabel = kSpeedEdit + 1, kAltEdit = kAltLabel + 1;
inline constexpr int kSet = kAltEdit + 1, kHint = kSet + 1;                                            // kHint: two lines
inline constexpr int kMapNote = kHint + 2, kToOverview = kMapNote + 1, kToAbsorb = kToOverview + 1;
inline constexpr int kCount = kToAbsorb;
}  // namespace rt

/// <summary>Board 17.</summary>
namespace ab {
inline constexpr int kOpts = brief_layout::ab::kOpts;
inline constexpr int kCancel = 1, kApply = 2, kTitle = 3, kSub = 4, kSentence = 5, kLegend = 7, kCancelLabel = 8;  // kSentence: two lines
inline constexpr int kOpt = 9, kOptItems = 9;
/// <summary>Within an option: the click area (a row of spaces), the title in two colours, then the explanation's two lines in
/// normal, greyed and warning colours.</summary>
enum OptItem { kBtn = 0, kTitleText, kTitleGrey, kLine1, kLine1Grey, kLine1Warn, kLine2, kLine2Grey, kLine2Warn };
inline constexpr int opt_item(int o, int what) { return kOpt + kOptItems * o + what; }
inline constexpr int kNote = kOpt + kOptItems * kOpts, kProbe = kNote + 3, kToRoute = kProbe + 1;      // kNote: three lines
inline constexpr int kCount = kToRoute;
}  // namespace ab

/// <summary>Board 18.</summary>
namespace ch {
inline constexpr int kRows = brief_layout::ch::kRows;
inline constexpr int kBack = 1, kReady = 2, kReadyLabel = 3, kTitle = 4, kMission = 5, kBanner = 6;   // kBanner: two lines
inline constexpr int kBannerUndo = 8, kBannerUndoLabel = 9, kBannerAdjust = 10, kBannerAdjustLabel = 11, kHead = 12;  // five headings
inline constexpr int kRow = kHead + 5, kRowItems = 7;
enum RowItem { kName = 0, kTakeoff, kHold, kTot, kCheckGood, kCheckMuted, kCheckWarn };
inline constexpr int row_item(int r, int what) { return kRow + kRowItems * r + what; }
inline constexpr int kListHead = kRow + kRowItems * kRows, kList = kListHead + 1, kUndo = kList + 1, kUndoLabel = kUndo + 1;
inline constexpr int kNote = kUndoLabel + 1;                                                           // two lines
inline constexpr int kToOverview = kNote + 2, kToHost = kToOverview + 1, kToJoin = kToHost + 1;
inline constexpr int kCount = kToJoin;
}  // namespace ch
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

/// <summary>
/// Appends the lobby's three screens (connect, host, join) and their items to MenuSystem.ini text, with
/// `menu_code_dll` (an absolute path) as their MenuCodeDLL. Returns false and leaves `text` untouched if a screen is
/// already defined or the path is not usable in an ini value.
/// </summary>
bool splice_lobby_screen(std::wstring& text, const std::wstring& menu_code_dll);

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
