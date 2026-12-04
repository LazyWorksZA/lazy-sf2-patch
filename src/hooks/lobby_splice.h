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
    {L"TXT_LAZY_BRIEF_BACK_INFO", L"Back to the lobby."},
    {L"TXT_LAZY_BRIEF_PREV", L"<"},
    {L"TXT_LAZY_BRIEF_NEXT", L">"},
    {L"TXT_LAZY_BRIEF_PREV_INFO", L"The previous objective."},
    {L"TXT_LAZY_BRIEF_NEXT_INFO", L"The next objective."},
    {L"TXT_LAZY_BRIEF_SPEED", L"Speed"},
    {L"TXT_LAZY_BRIEF_ALT", L"Altitude"},
    {L"TXT_LAZY_BRIEF_EDIT_INFO", L"Type a value in the game's units, then press Change."},
    {L"TXT_LAZY_BRIEF_CHANGE", L"Change"},
    {L"TXT_LAZY_BRIEF_CHANGE_INFO", L"Change the selected leg. The flight's lead and the host can."},
    {L"TXT_LAZY_BRIEF_TAB_TIMING", L"Timing"},
    {L"TXT_LAZY_BRIEF_TAB_LEGS", L"Legs"},
    {L"TXT_LAZY_BRIEF_TAB_LOG", L"Change log"},
    {L"TXT_LAZY_BRIEF_TAB_TIMING_INFO", L"Take-off, hold and time on target of the objective's flights."},
    {L"TXT_LAZY_BRIEF_TAB_LEGS_INFO", L"The selected flight's legs. Click one to edit it."},
    {L"TXT_LAZY_BRIEF_TAB_LOG_INFO", L"Every change to the plan, newest first."},
    {L"TXT_LAZY_BRIEF_UNDO", L"Undo"},
    {L"TXT_LAZY_BRIEF_UNDO_INFO", L"Take back the selected change. Only the host can."},
    {L"TXT_LAZY_BRIEF_LIST_INFO", L"Click a flight, a leg or a change."},
    {L"TXT_LAZY_BRIEF_PROMPT", L"Absorb the change with:"},
    {L"TXT_LAZY_BRIEF_OPT_HOLD", L"Hold"},
    {L"TXT_LAZY_BRIEF_OPT_CRUISE", L"Cruise speed"},
    {L"TXT_LAZY_BRIEF_OPT_TAKEOFF", L"Take-off"},
    {L"TXT_LAZY_BRIEF_OPT_TOT", L"TOT"},
    {L"TXT_LAZY_BRIEF_OPT_INFO", L"Choose what takes up the time change, then press Apply."},
    {L"TXT_LAZY_BRIEF_APPLY", L"Apply"},
    {L"TXT_LAZY_BRIEF_APPLY_INFO", L"Make the change."},
    {L"TXT_LAZY_BRIEF_CANCEL", L"Cancel"},
    {L"TXT_LAZY_BRIEF_CANCEL_INFO", L"Drop the change."},
    {L"TXT_LAZY_BRIEF_ZOOM_IN", L"+"},
    {L"TXT_LAZY_BRIEF_ZOOM_OUT", L"-"},
    {L"TXT_LAZY_BRIEF_ZOOM_IN_INFO", L"Zoom the map in. The mouse wheel does too."},
    {L"TXT_LAZY_BRIEF_ZOOM_OUT_INFO", L"Zoom the map out. Drag the map to move it."},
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

/// <summary>Pixel positions of the brief screen (1024x768): the objective switcher and banner on top, the map's reserved
/// rectangle (the map's DSP nodes are drawn in it), the card and the leg editor and the absorb prompt in the right column, and one
/// TEXTLIST (timing, legs or change log) under the map. The list's columns serve all three tabs.</summary>
namespace brief_layout {
inline constexpr int kBackX = 48, kBackY = 694;
inline constexpr int kPrevX = 108, kNextX = 134, kAreaX = 164, kAreaY = 150, kBannerX = 108, kBannerY = 178;
inline constexpr int kMapX = 108, kMapY = 204, kMapW = 600, kMapH = 286;
inline constexpr int kRightX = 724, kCardTitleY = 204, kCardY = 228, kCardStep = 22, kCardLines = 6;
inline constexpr int kSpeedY = 374, kAltY = 402, kEditX = 800, kEditW = 136, kChangeY = 430, kNoteY = 458;
inline constexpr int kTabY = 498, kTabTimingX = 108, kTabLegsX = 200, kTabLogX = 270, kUndoX = 420;
inline constexpr int kHeadY = 524, kListX = 108, kListY = 546, kListW = 600, kListH = 144;
inline constexpr int kRowStep = 22, kListRows = kListH / kRowStep;
inline constexpr int kColumns = 5;
inline constexpr int kColOffset[kColumns] = {0, 74, 198, 290, 414};
inline constexpr int kColLimit[kColumns] = {70, 0, 0, 0, 186};
inline constexpr int kPromptTitleY = 486, kOptY = 508, kOptStep = 40, kReasonDy = 20, kOptions = 4;
inline constexpr int kApplyX = 976, kApplyY = 694, kCancelX = 880, kCancelY = 694;
// The map's zoom buttons sit above it, not in it: the game draws the map over every item made before it.
inline constexpr int kZoomY = kAreaY, kZoomInX = 650, kZoomOutX = 680;
inline constexpr int kMapNoteX = kMapX + 16, kMapNoteY = kMapY + kMapH / 2 - 10;  // shown in the map's rectangle only when it has no map
}  // namespace brief_layout

/// <summary>The brief screen's MenuItemNNN numbers. Item 16 is an EDIT: the menu code tells this screen from the connect
/// screen by it (the connect screen's EDITs are items 9 and 15).</summary>
namespace brief_item {
inline constexpr int kBack = 1;  // also what Esc reports
inline constexpr int kTitle = 2;
inline constexpr int kPrev = 3;
inline constexpr int kNext = 4;
inline constexpr int kArea = 5;
inline constexpr int kBanner = 6;
inline constexpr int kCardTitle = 7;
inline constexpr int kCard = 8;       // six lines: 8..13
inline constexpr int kCardOver = 14;  // the last line again, highlighted when the cruise power is at or above 100%
inline constexpr int kSpeedLabel = 15;
inline constexpr int kSpeedEdit = 16;
inline constexpr int kAltLabel = 17;
inline constexpr int kAltEdit = 18;
inline constexpr int kChange = 19;
inline constexpr int kNote = 20;
inline constexpr int kTabTiming = 21;
inline constexpr int kTabLegs = 22;
inline constexpr int kTabLog = 23;
inline constexpr int kUndo = 24;
inline constexpr int kColHead = 25;  // five headings: 25..29
inline constexpr int kList = 30;
inline constexpr int kPromptTitle = 31;
inline constexpr int kOption = 32;   // four buttons: 32..35 (Hold, Cruise speed, Take-off, TOT)
inline constexpr int kReason = 36;   // each one's reason text: 36..39
inline constexpr int kGrey = 40;     // ... and the same text greyed, for a refused option: 40..43
inline constexpr int kApply = 44;
inline constexpr int kCancel = 45;
inline constexpr int kReturnHost = 46;  // hidden buttons the Back button's click goes through (to the host or join screen)
inline constexpr int kReturnJoin = 47;
inline constexpr int kZoomIn = 48;   // + and - above the map
inline constexpr int kZoomOut = 49;
inline constexpr int kMapNote = 50;  // a TEXT in the map's rectangle: why there is no map
inline constexpr int kCount = 50;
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
