#pragma once
// The lobby screens' pixel layout and colours, read at run time from the [LazySF2LobbyLayout] section of the lobby ini (see
// src/hooks/lobby/LazySF2Lobby.ini). The defaults here are the built-in layout (the one in LazySF2Lobby.ini). Pure text parsing, unit tested.
#include <cstdint>
#include <string>
#include <vector>

#include "hooks/lobby_splice.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Every position, size and colour the lobby screens' code uses. `session` holds the host and join screens' picker
/// (ini keys prefixed Session: SessionTabY), `brief` the briefing and its two popups (key = field name without the k: kMap is Map),
/// `deco` the briefing's palette (colours as R,G,B). A Rect is x,y,w,h; an array is a comma list. Counts (rows, tabs, fields) are not
/// here: they stay constexpr, because the item numbers depend on them.</summary>
struct LobbyGeometry {
    using Rect = brief_layout::v2::Rect;

    struct Session {
        int kTabY = 168, kTabFlightsX = 380, kTabPilotsX = 480;
        int kHintX = 590, kHintY = 172;
        int kHeadY = 192;
        int kListX = 380, kListY = 214, kListW = 560, kListH = 330;
        int kRowStep = 22;
        int kColOffset[session_layout::kColumns] = {0, 160, 240, 325, 410};
        int kColLimit[session_layout::kColumns] = {0, 78, 80, 80, 130};
        int kPaneX = 108, kPaneTitleY = 282, kPaneInfoY = 312;
        int kSeatY = 340, kSeatStep = 22, kSeatStatusX = 290;
        int kPaneNoteY = 432, kPaneLoadoutY = 454;
        /// <summary>The gold rule under each tab label: dy below the tab's y, height, widths, colour (0x00RRGGBB).</summary>
        int kTabRuleDy = 18, kTabRuleH = 2, kTabFlightsW = 79, kTabPilotsW = 65;
        uint32_t kTabRule = 0xbfbe86;
        /// <summary>Rows of the list visible at once.</summary>
        int kListRows() const { return kListH / kRowStep; }
    } session;

    struct Brief {
        int kTopBarH = 50, kBarY = 672, kBarH = 46, kHintY = 718, kHintH = 50;
        int kBarTextY = 694, kBackX = 48, kRightX = 976;
        int kMissionX = 52, kMissionY = 17, kHintTextX = 512, kHintTextY = 743;
        Rect kTopBar{0, 0, 1024, 50}, kBar{0, 672, 1024, 46}, kHintStrip{0, 718, 1024, 50};

        /// <summary>The objective tabs: a vertical list (row i at x + i*StepX, y + i*StepY, a row kTabH high, its text Dx,Dy inside it).</summary>
        int kTabX = 680, kTabY = 74, kTabStepX = 0, kTabStepY = 20, kTabW = 304, kTabH = 20, kTabTextDx = 0, kTabTextDy = 2;
        int kTabChars() const { return (kTabW - 2 * kTabTextDx) / brief_layout::v2::kCharPx; }

        int kToolY = 576, kToolSize = 40, kToolIcon = 32;
        int kToolX[7] = {672, 716, 760, 804, 848, 892, 936};
        Rect kToolbar{672, 576, 320, 40}, kMap{47, 79, 606, 550};
        /// <summary>The frame drawn around the map, in px on each side of it (colour: Deco::kMapFrameColour).</summary>
        int kMapFrame = 7;

        int kColX = 672, kColW = 320, kPadX = 8;
        Rect kFlights{672, 174, 320, 142};
        int kFlightHeadY = 178, kFlightRuleY = 194, kFlightY = 196, kFlightStep = 24, kFlightTextDy = 4;
        int kFlightNameX = 700, kFlightTakeoffX = 840, kFlightTotX = 912;
        int kFlightClickX = 680, kPerfY = 296;
        int kFlightNameChars() const { return (kFlightTakeoffX - kFlightNameX - 6) / brief_layout::v2::kCharPx; }
        int kPerfChars() const { return (kColW - 2 * kPadX) / brief_layout::v2::kCharPx; }
        /// <summary>Where a flight row's time cells start.</summary>
        int kFlightTimesX() const { return kFlightTakeoffX - 4; }

        Rect kLegs{672, 316, 320, 260};
        int kLegHeadY = 318, kLegRuleY = 334, kLegY = 336, kLegStep = 24, kLegTextDy = 4;
        int kLegNameX = 680, kLegSpeedX = 792, kLegAltX = 840, kLegArriveX = 908;
        int kLegNameChars() const { return (kLegSpeedX - kLegNameX - 6) / brief_layout::v2::kCharPx; }
        int kLegClickX = 680, kScrollY = 506, kRangeX = 799;
        int kScrollBarW = 16;
        Rect kLegRowsBox{672, 336, 320, 168}, kScrollRow{672, 504, 320, 18}, kReasonBox{676, 522, 312, 50};
        int kReasonX = 680, kReasonY = 524, kReasonStep = 16;
        int kReasonChars() const { return (kReasonBox.w - 12) / brief_layout::v2::kCharPx; }

        int kRowInset = 4, kRowGap = 2;
        int kSwatchW = 14, kSwatchH = 4, kSwatchDy = 10;
        int kHintChars = 100;
        Rect kLoadoutBox{672, 618, 152, 24}, kChangesBox{840, 618, 152, 24};

        Rect kModal{272, 150, 480, 400};
        int kModalTitleX = 292, kModalTitleY = 166, kModalSubX = 732;
        int kModalFieldY = 212, kModalFieldStep = 42;
        int kModalLabelX = 292, kModalInputX = 462, kModalInputW = 130, kModalInputH = 32, kModalUnitX = 602;
        int kModalEffectY = 348, kModalEffectStep = 24, kModalNoteY = 424, kModalNoteStep = 18;
        int kModalButtonY = 486, kModalButton = 48, kModalCloseX = 626, kModalAcceptX = 684;
        int kModalLabelDy = 8, kModalInputDy = 5, kModalSubDy = 10, kModalCruiseDx = 24, kModalCloseIcon = 24, kModalAcceptIcon = 32;
        int kModalTitleChars = 28, kModalErrorChars = 27;
        int kModalApplyY = 330, kModalTickDx = 24, kModalErrorX = 402, kModalResetX = 292;
        int kModalLineY() const { return kModalButtonY + 16; }

        Rect kChangesModal{232, 150, 560, 400};
        int kChangesTitleX = 252, kChangesTitleY = 166, kChangesSubX = 772;
        int kChangesRowY = 208, kChangesRowStep = 28, kChangesRowDy = 4;
        int kChangesTextX = 252, kChangesUndoX = 728;
        int kChangesRowChars() const { return (kChangesUndoX - kChangesTextX - 8) / brief_layout::v2::kCharPx; }
        int kChangesScrollY = 444, kChangesUpX = 252, kChangesDownX = 760, kChangesRangeX = 440;
        int kChangesCloseX = 724, kChangesErrorX = 252;
        int kChangesErrorChars() const { return (kChangesCloseX - kChangesErrorX - 8) / brief_layout::v2::kCharPx; }
    } brief;

    /// <summary>The briefing's palette and row text colours (0x00RRGGBB).</summary>
    struct Deco {
        uint32_t kBack = 0x1b2026, kPanel = 0x232a31, kEdge = 0x4a5563, kAmber = 0xe8b04a, kAmberFill = 0x3a2f18, kBarBack = 0x14181d,
                 kGood = 0x9ad08a, kWarn = 0xe8b04a, kTab = 0x2a3038;
        uint32_t kTextSelected = 0x3008dc, kTextRed = 0xf0a8a0, kTextDefault = 0xb8c0c9;
        uint32_t kMapFrameColour = 0xc3c28a, kBlackBar = 0x050607, kIssueFill = 0x3a1f1f, kIssueEdge = 0xe5534b;
    } deco;

    /// <summary>The bar list's Spacing: its row step is the legs step (recon §36.1).</summary>
    int kBarSpacing() const { return (brief.kLegStep - (session.kRowStep - 4)) / 2; }
};

/// <summary>Reads [LazySF2LobbyLayout] of the lobby ini text. A key that is missing or malformed (wrong count of numbers, not a
/// number, outside -4096..4096; a colour outside 0..255) keeps its default and is added, by its ini key, to `*defaulted` (if not null).</summary>
LobbyGeometry parse_lobby_geometry(const std::wstring& ini, std::vector<std::wstring>* defaulted);

/// <summary>True when the ini text has a [LazySF2LobbyLayout] header (even with no keys under it).</summary>
bool lobby_geometry_has_section(const std::wstring& ini);

/// <summary>Every ini key of the section, in order.</summary>
std::vector<std::wstring> lobby_geometry_keys();

/// <summary>The section text (header and one `Key=value` line per field, CRLF) for `g`; parse_lobby_geometry reads it back.</summary>
std::wstring lobby_geometry_section(const LobbyGeometry& g);

/// <summary>The lobby layout in use: the item numbers of the screens and the geometry (positions, sizes, colours), with where
/// they came from.</summary>
struct LobbyLayout {
    LobbyItemNumbers items;
    LobbyGeometry geometry;
    std::wstring ini;          // the prepared ini text they were read from
    bool from_file = false;    // the player's LazySF2Lobby.ini was usable and is what was used
    std::wstring failure;      // why the file was not used (empty: no file, or it was used)
};

/// <summary>
/// The layout for a LazySF2Lobby.ini given as bytes (null: no file): the file when its screens and items check out as the
/// MenuSystem.ini splice checks them (same function, against a stock-like text), else the built-in layout, and the reason. A geometry
/// key that is missing or bad keeps its default and is added to `*defaulted`. Pure: no file, no log.
/// </summary>
LobbyLayout lobby_layout_resolve(const std::vector<uint8_t>* override_file, std::vector<std::wstring>* defaulted = nullptr);

enum class OverrideRead { Absent, Ok, Failed };
/// <summary>Reads LazySF2Lobby.ini of the mod's Menu folder (at most 1 MB). Absent when there is none; Failed sets `why`.</summary>
OverrideRead read_lobby_override(std::vector<uint8_t>& bytes, std::wstring& why);

/// <summary>Logs a LazySF2Lobby.ini that is not used, once per reason. Shared by the file-hook splice and lobby_layout_ensure.</summary>
void log_lobby_override_failure(const std::wstring& why);
/// <summary>Logs where the layout comes from, when the source changes.</summary>
void log_lobby_layout_source(bool from_file);
/// <summary>Reads [LazySF2LobbyLayout] of `ini` into the geometry in use; a key that is missing or bad keeps its default, logged once per key per process.</summary>
void set_lobby_geometry_from(const std::wstring& ini);

/// <summary>Makes the layout ready: once per process, before the first accessor answers, unless a splice already set it. Reads the
/// player's LazySF2Lobby.ini, so it needs no MenuSystem.ini read to have happened. Menu thread only.</summary>
void lobby_layout_ensure();

/// <summary>The geometry in use (ready at first use, see lobby_layout_ensure). Menu thread only.</summary>
const LobbyGeometry& lobby_geometry();
void set_lobby_geometry(const LobbyGeometry& g);

}  // namespace LazyWorks::SF2Patch::hooks
