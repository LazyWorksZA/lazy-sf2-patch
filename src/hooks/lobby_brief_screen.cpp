// The briefing screen's menu code (board 20, brief_item::v2): objective tabs, the flight table with its performance line and the legs
// list. The pure texts and the selection rules are lobby_brief.h and brief_v2_state.h, the flat shapes deco (brief_deco.h), the menu
// access lobby_screen.cpp's (lobby_menu.h) and the map brief_map.cpp's. See lazy-sf2-recon: recon-notes §36, §39, §41.
// Menu thread only. The module is pinned, so the globals below outlive a screen: the selection carries from one opening to the next.
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "hooks/brief_glyphs.h"
#include "hooks/brief_modal.h"
#include "hooks/brief_v2_state.h"
#include "hooks/hooks.h"
#include "hooks/lobby_geometry.h"
#include "hooks/lobby_menu.h"
#include "hooks/lobby_splice.h"
#include "hooks/perf_data.h"
#include "hooks/route_check.h"
#include "hooks/route_edit.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace M = lobby_menu;
namespace I = brief_item::v2;
namespace L = brief_layout::v2;
namespace D = deco;

/// <summary>The briefing's geometry and palette, from the lobby ini.</summary>
const LobbyGeometry::Brief& GB() { return lobby_geometry().brief; }
const LobbyGeometry::Deco& PAL() { return lobby_geometry().deco; }

/// <summary>The item numbers of the brief screens, from the lobby ini.</summary>
const LobbyItemNumbers::Brief& BR() { return lobby_items().brief; }
const LobbyItemNumbers::Popup& PU() { return lobby_items().popup; }
const LobbyItemNumbers::Changes& CG() { return lobby_items().changes; }

bool g_open = false;
bool g_popup_up = false;    // the edit popup is over this screen: no refresh until it closes
bool g_popup_open = false;  // the popup's own screen is live (its code runs beside this one)
ULONGLONG g_loadout_at = 0;   // when the Loadout was last opened from the brief (0 = never)
ULONGLONG g_leave_ok_at = 0;  // Back and Ready (host) are ignored until this tick: a click carried over from the Loadout's Cancel
brief::State g_st;
int g_flight_top = 0;  // the first flight row shown (the table holds four)
route::Plan g_plan;
std::vector<brief::Group> g_groups;
std::vector<net::RouteEdit> g_edits;
std::vector<int> g_flights;  // the plan indexes of the shown group
std::vector<int> g_pickable;  // every group's flights: a click on one's map square selects it and its tab
std::vector<int> g_movable;  // the shown flights this pilot may drag (set by map_state)
int g_unit = 0;
std::wstring g_note;
ULONGLONG g_note_until = 0;
ULONGLONG g_next = 0;
bool g_dirty = true;
uint32_t g_plan_serial = 0;
std::vector<units::Icon> g_units;  // the stock map's unit icons for the viewer's flight (read on open, and when the viewer or mission changes)
bool g_units_read = false;
int g_units_viewer = -2;
uint64_t g_units_sig = 0;
bool g_units_axis_told = false;
bool g_units_fail_told = false;
ULONGLONG g_units_retry_at = 0;  // after a failed read: the next try
perf::Card g_card;
// The toolbar, in board order: its item and tool, the last enabled state set (-1: not set yet) and the reason shown when it is disabled.
struct ToolSlot {
    int index;  // from BR().kNewWp: the toolbar items are consecutive in the ini
    brief::Tool tool;
    int on;            // the last enabled state the game was given (-1: none yet)
    bool enabled = false;  // the rule's verdict, kept even when the game call is refused
    std::wstring hint;
};
ToolSlot g_tools[7] = {{0, brief::Tool::NewWp, -1, {}}, {1, brief::Tool::Trash, -1, {}}, {2, brief::Tool::Edit, -1, {}},
                       {3, brief::Tool::Prev, -1, {}},   {4, brief::Tool::Next, -1, {}},   {5, brief::Tool::ZoomIn, -1, {}},
                       {6, brief::Tool::ZoomOut, -1, {}}};
/// <summary>A waypoint this pilot just added: selected once the flight holds a point at its place (the host's table may take a moment to
/// come back, and another edit may land first, so an index would pick the wrong point).</summary>
struct Pending {
    int flight = -1;
    float x = 0, z = 0;
    ULONGLONG until = 0;
} g_pending;
struct CardKey {
    int flight = -1;
    std::string type;
    bool known = false;
    std::vector<net::LoadoutStation> stations;
} g_card_key;

void txt(int item, const std::wstring& text) { M::set_text(item, text.empty() ? L" " : text.c_str()); }

void note(const std::wstring& text) {
    g_note = text;
    g_note_until = GetTickCount64() + 8000;
    g_dirty = true;
}

int display_unit() {
    int v = 0;
    return game_option_int(L"GameplayOptions", L"DisplayUnit", &v) ? v : 0;
}

bool valid_flight(int f) { return f >= 0 && static_cast<size_t>(f) < g_plan.flights.size(); }
const route::Flight& flight_at(int f) { return g_plan.flights[static_cast<size_t>(f)]; }

/// <summary>Back to the lobby screen the session is on (the hidden go-to items hold the destinations).</summary>
void go_back() {
    LOG("brief: going back to the lobby screen");
    M::post(M::kCmdGoTo, net_session_role() == NetRole::Host ? BR().kToHost : BR().kToJoin);
}

// ---- the performance line of the selected flight ----

void refresh_card() {
    if (!valid_flight(g_st.flight)) {
        g_card = perf::Card{};
        g_card_key = CardKey{};
        return;
    }
    CardKey k;
    k.flight = g_st.flight;
    k.type = flight_at(g_st.flight).type;
    k.known = loadout_flight_stations(g_st.flight, &k.stations);
    if (g_card_key.flight == k.flight && g_card_key.type == k.type && g_card_key.known == k.known && g_card_key.stations == k.stations) return;
    g_card_key = k;
    g_card = perf::Card{};
    if (const std::optional<perf::Aircraft> a = perf::load_aircraft(k.type)) {
        std::vector<perf::StationLoad> load;
        for (const net::LoadoutStation& s : k.stations) load.push_back({s.station, s.quantity, s.weapon, s.rack});
        g_card = perf::card(*a, perf::load_stores(k.type, load));
        if (!k.known) {  // the loadout is not loaded here yet: the power would be for a clean aircraft
            g_card.cruise_power = perf::kNaN;
            g_card.over = false;
        }
    }
}

// ---- the plan checks ----

brief::CheckKey g_check_key;
std::vector<route::Issue> g_issues;

/// <summary>A flight's aircraft data and loadout stores; a type whose data is missing or incomplete is said once.</summary>
brief::FlightPerf flight_perf(int fi) {
    static std::set<std::string> said;
    brief::FlightPerf p;
    const std::string& type = flight_at(fi).type;
    std::vector<net::LoadoutStation> stations;
    p.loadout_known = loadout_flight_stations(fi, &stations);
    p.aircraft = perf::load_aircraft(type);
    if ((!p.aircraft || !p.aircraft->power_ok) && said.insert(type).second)
        LOG("brief: %s data is %s; the speed, power and climb checks it cannot support are skipped", type.c_str(), p.aircraft ? "incomplete" : "unreadable");
    if (p.aircraft) {
        std::vector<perf::StationLoad> load;
        for (const net::LoadoutStation& s : stations) load.push_back({s.station, s.quantity, s.weapon, s.rack});
        p.load = perf::load_stores(type, load);
    }
    return p;
}

/// <summary>Runs the checks of the shown group again when the plan, the group or a shown flight's loadout changed; never per frame.</summary>
void refresh_checks() {
    brief::CheckKey k;
    k.plan_gen = g_st.plan_gen;
    k.flights = g_flights;
    for (const int fi : g_flights) {
        std::vector<net::LoadoutStation> st;
        const bool known = loadout_flight_stations(fi, &st);
        k.loadouts.emplace_back(known, std::move(st));
    }
    k.tots = brief::tot_stamps(g_plan, g_flights);
    const route::Plan agreed = route_agreed_plan();
    k.packages = route::packages(agreed);
    if (k == g_check_key) return;
    g_check_key = k;
    std::vector<brief::FlightPerf> perfs(g_plan.flights.size());
    for (const int fi : g_flights)
        if (valid_flight(fi)) perfs[static_cast<size_t>(fi)] = flight_perf(fi);
    g_issues = route::check_plan(g_plan, g_flights, brief::check_input(std::move(perfs), k.packages));
}

bool has_issue(int flight, std::initializer_list<route::Problem> kinds) {
    for (const route::Issue& i : g_issues)
        if (i.flight == flight)
            for (const route::Problem p : kinds)
                if (i.what == p) return true;
    return false;
}

/// <summary>The issue the reason box tells: the selected leg's, else the selected flight's first.</summary>
const route::Issue* shown_issue() {
    const route::Issue* first = nullptr;
    for (const route::Issue& i : g_issues) {
        if (i.flight != g_st.flight) continue;
        if (i.wp == g_st.wp && g_st.wp >= 0) return &i;
        if (!first) first = &i;
    }
    return first;
}

// ---- reading the plan ----

/// <summary>Reads the mission's unit scene again, only when the viewer's flight or the shared mission (the plan's flight sections and names)
/// changed since the last read: it walks the mission lists.</summary>
void refresh_units(const M::Who& who) {
    int viewer = -1;
    if (who.you >= 0) viewer = who.you / net::kSeatMembers;
    else if (!g_flights.empty()) viewer = g_flights.front();
    uint64_t sig = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { sig = (sig ^ v) * 1099511628211ull; };
    mix(g_plan.flights.size());
    for (const route::Flight& f : g_plan.flights) {
        mix(static_cast<uint64_t>(f.section));
        for (const char c : f.name) mix(static_cast<unsigned char>(c));
        if (!f.wps.empty()) {
            uint32_t bits[2];
            std::memcpy(&bits[0], &f.wps.front().x, 4);
            std::memcpy(&bits[1], &f.wps.front().z, 4);
            mix(bits[0]);
            mix(bits[1]);
        }
    }
    if (g_units_read && viewer == g_units_viewer && sig == g_units_sig) return;
    const ULONGLONG now = GetTickCount64();
    if (!g_units_read && now < g_units_retry_at) return;
    if (viewer < 0) {
        g_units.clear();
        g_units_read = true;
        g_units_viewer = viewer;
        g_units_sig = sig;
        return;
    }
    units::Scene scene;
    if (!read_unit_scene(viewer, &scene)) {  // tried again at most once a second
        g_units.clear();
        g_units_read = false;
        g_units_retry_at = now + 1000;
        if (!g_units_fail_told) {
            g_units_fail_told = true;
            LOG("map icons: the mission's unit lists could not be read; no unit icons (retrying)");
        }
        return;
    }
    if (!units::lines_up_with_plan(scene, g_plan.flights.size())) {  // the MSN's list and the brief's plan must line up, or the viewer could be an enemy
        g_units.clear();
        g_units_read = false;
        g_units_retry_at = now + 1000;
        if (!g_units_fail_told) {
            g_units_fail_told = true;
            LOG("map icons: mission has %d flights, the brief %d; no icons", static_cast<int>(scene.flights.size()), static_cast<int>(g_plan.flights.size()));
        }
        return;
    }
    g_units_read = true;
    g_units_viewer = viewer;
    g_units_sig = sig;
    g_units = units::unit_icons(scene, 0.0);  // no world nudge: the map spreads the squares in pixels (brief_map.h spread_px)
    if (!g_units_axis_told && scene.viewer >= 0 && static_cast<size_t>(scene.viewer) < scene.flights.size() && static_cast<size_t>(viewer) < g_plan.flights.size() &&
        !g_plan.flights[static_cast<size_t>(viewer)].wps.empty()) {
        g_units_axis_told = true;
        const units::Flight& vf = scene.flights[static_cast<size_t>(scene.viewer)];
        const route::Waypoint& w0 = g_plan.flights[static_cast<size_t>(viewer)].wps.front();
        LOG("map icons: viewer flight %d at MSN %.0f, %.0f; route first waypoint %.0f, %.0f", viewer, vf.x, vf.y, w0.x, w0.z);
    }
}

/// <summary>Reads the plan, the log and the groups again and keeps the selection valid. False when there is nothing to show.</summary>
bool refresh_data() {
    g_dirty = false;
    g_unit = display_unit();
    const route::Plan fresh = route_current_plan();
    const bool changed = fresh.flights.size() != g_plan.flights.size() || !brief::same_plan(fresh, g_plan);
    g_plan = fresh;
    route_entries(&g_edits);
    if (std::string refusal; route_poll_refusal(&refusal)) {
        LOG("brief: the host refused this pilot's change: %s", refusal.c_str());
        note(picker::wide(refusal));
    }
    g_groups = brief::groups(g_plan);
    g_flights.clear();
    if (g_plan.flights.empty() || g_groups.empty()) {
        g_st.flight = g_st.wp = -1;
        g_st.scroll = 0;
        return false;
    }
    if (const int g = brief::group_of(g_groups, g_st.flight); g >= 0) g_st.group = g;  // the selected flight's group, wherever it moved to
    g_st.group = std::clamp(g_st.group, 0, static_cast<int>(g_groups.size()) - 1);
    g_flights = g_groups[static_cast<size_t>(g_st.group)].flights;
    if (changed) {
        g_st = brief::on_plan_changed(g_st, g_plan);
        if (g_st.wp >= 0) g_st = brief::select_wp(g_st, g_plan, g_st.wp, L::kLegRows);  // the scroll never passes max_scroll
    }
    if (std::find(g_flights.begin(), g_flights.end(), g_st.flight) == g_flights.end()) g_st = brief::select_flight(g_st, g_plan, g_flights.front());
    if (g_pending.flight >= 0) {
        const std::optional<size_t> at = g_pending.flight == g_st.flight && valid_flight(g_pending.flight) && changed
                                             ? brief::find_point_near(flight_at(g_pending.flight), g_pending.x, g_pending.z)
                                             : std::nullopt;
        if (at) {
            g_st = brief::select_wp(g_st, g_plan, static_cast<int>(*at), L::kLegRows);
            g_pending = Pending{};
        } else if (GetTickCount64() >= g_pending.until) {
            g_pending = Pending{};
        }
    }
    refresh_checks();
    refresh_units(M::who());
    return true;
}

// ---- drawing ----

void clear_cells(int first, int count) {
    for (int i = 0; i < count; ++i) txt(first + i, L"");
}

/// <summary>The roster says the host has launched: the plan is frozen.</summary>
bool plan_frozen() {
    net::LobbyRosterMsg m;
    uint32_t rtt = 0;
    return world_lobby_roster(&m, &rtt) && (m.launch_seq & net::kLaunchFlying) != 0;
}

/// <summary>Enables or disables each toolbar button by its rule; the game is only called when a value changes.</summary>
void update_tools(const M::Who& who) {
    const bool can = brief::can_edit(who.host, who.you, who.seats, g_st.flight);
    const bool frozen = plan_frozen();
    for (ToolSlot& s : g_tools) {
        const brief::ToolState ts = brief::tool_state(s.tool, g_st, g_plan, can, frozen, L"Only the flight's lead can change its route");
        s.hint = ts.hint;
        s.enabled = ts.enabled;
        const int on = ts.enabled ? 1 : 0;
        if (on != s.on && M::set_enabled(BR().kNewWp + s.index, ts.enabled)) s.on = on;
    }
}

int g_ready_shown = -1;   // -1 unknown, 0 not ready (or the host), 1 ready: what the Ready texts show
uint32_t g_ready_since = 0;  // the newest change number seen when Ready went on: only a newer change replaces the ready hint
int g_loadout_on = -1;    // the Loadout button's enabled state as last set
int g_bar_rows = -1;      // the rows the scroll bar's list holds (one per point); -1 until filled on this screen open
int g_bar_top = 0;        // the bar's top row as we last pushed or read it
bool g_bar_logged = false;  // "scroll bar moves the legs list" is logged once per session
bool g_wheel_logged = false;  // "wheel scrolls the legs list" is logged once per brief session
std::wstring g_map_tip;     // the map's hover text shown on the hint strip: a change redraws it at once
int g_hover = 0;            // the item with a game tooltip under the pointer as last seen: a change redraws the hint at once
bool g_tip_logged = false;  // the tooltip-over-hint line is logged once per brief session

/// <summary>The Ready button: the label in the normal colour, or the blue tick over it once ready; the host reads "Done" (its button goes
/// back to the lobby). Loadout... is enabled for a pilot with a seat; the game is only called when a value changes.</summary>
void update_ready_and_loadout(const M::Who& who) {
    const bool ready = !who.host && who.ready;
    if (g_ready_shown != (ready ? 1 : 0)) {
        g_ready_shown = ready ? 1 : 0;
        g_ready_since = g_edits.empty() ? 0 : g_edits.back().seq;
        txt(BR().kReadyLabel, ready ? std::wstring() : who.host ? lobby_text(L"TXT_LAZY_LOBBY_DONE") : L"Ready");  // the host's button goes back to the lobby: "Done", as in the Hangar
        txt(BR().kReadyOn, brief::ready_label(who.host, ready));
    }
    const brief::ToolState ls = brief::loadout_state(who.you);
    const int on = ls.enabled ? 1 : 0;
    if (on != g_loadout_on && M::set_enabled(BR().kLoadout, ls.enabled)) g_loadout_on = on;
}

/// <summary>Gives the scroll bar's TEXTLIST one blank row per point, so the game draws its bar when they do not all fit; the top follows the legs list.</summary>
void fill_bar(int rows) {
    if (rows == g_bar_rows) return;
    picker::ListRow blank;
    blank.cell[0] = L" ";
    const std::vector<picker::ListRow> list(static_cast<size_t>(rows), blank);
    if (!M::list_fill(BR().kScrollBar, list, true, -1, I::kLegRows)) return;
    if (g_bar_rows < 0) LOG("brief: legs scroll bar filled (%d rows)", rows);
    g_bar_rows = rows;
    M::list_set_top(BR().kScrollBar, g_st.scroll);
    g_bar_top = g_st.scroll;
}

/// <summary>Once a frame: the bar the player moved moves the legs list, and a list moved otherwise (wheel, selection) moves the bar.</summary>
void sync_bar() {
    const int n = valid_flight(g_st.flight) ? static_cast<int>(flight_at(g_st.flight).wps.size()) : 0;
    if (g_bar_rows != n) {
        g_dirty = true;  // the next render refills the bar first
        return;
    }
    const brief::BarSync s = brief::bar_sync(g_st.scroll, g_bar_top, M::list_top(BR().kScrollBar), n, I::kLegRows);
    if (s.push) M::list_set_top(BR().kScrollBar, s.scroll);
    if (s.dirty) {
        g_dirty = true;
        if (!g_bar_logged) {
            g_bar_logged = true;
            LOG("brief: scroll bar moves the legs list");
        }
    }
    g_st.scroll = s.scroll;
    g_bar_top = s.bar_top;
}

void render_none(std::vector<D::Box>& boxes) {
    txt(BR().kMission, L"");
    for (int t = 0; t < I::kTabs; ++t) {
        txt(BR().kTabText + t, L"");
        txt(BR().kTabSel + t, L"");
    }
    for (int r = 0; r < I::kFlightRows; ++r) clear_cells(BR().flight_item(r, 0), I::kFlightItems);
    for (int r = 0; r < I::kLegRows; ++r) clear_cells(BR().leg_item(r, 0), I::kLegItems);
    txt(BR().kPerf, L"");
    txt(BR().kRange, L"");
    fill_bar(0);
    clear_cells(BR().kReason, L::kReasonLines);
    txt(BR().kMapNote, g_plan.flights.empty() ? L"No shared mission yet: the host shares one first." : L"No friendly flight has an objective in this mission.");
    txt(BR().kHint, L"");
    brief_deco_set(boxes);
}

/// <summary>The cell of a leg row in the variant of its colour (normal, blue when selected, amber, red).</summary>
void leg_cell(int r, int normal, int sel, int amber, int warn, const std::wstring& text, uint32_t colour) {
    const int which = colour == PAL().kTextSelected ? sel : colour == PAL().kAmber ? amber : colour == PAL().kTextRed ? warn : normal;
    for (const int v : {normal, sel, amber, warn})
        if (v >= 0) txt(BR().leg_item(r, v), v == which ? text : std::wstring());
}

void render(const M::Who& who, bool have) {
    std::vector<D::Box> boxes;
    // the stock frame is under the backdrop: its bars are drawn again
    boxes.push_back(D::filled(GB().kTopBar.x, GB().kTopBar.y, GB().kTopBar.w, GB().kTopBar.h, PAL().kBlackBar));
    boxes.push_back(D::filled(GB().kHintStrip.x, GB().kHintStrip.y, GB().kHintStrip.w, GB().kHintStrip.h, PAL().kBlackBar));
    boxes.push_back(D::outlined(GB().kMap.x - 1, GB().kMap.y - 1, GB().kMap.w + 2, GB().kMap.h + 2, PAL().kEdge));
    boxes.push_back(D::framed(GB().kLoadoutBox.x, GB().kLoadoutBox.y, GB().kLoadoutBox.w, GB().kLoadoutBox.h, PAL().kTab, PAL().kEdge));
    boxes.push_back(D::framed(GB().kChangesBox.x, GB().kChangesBox.y, GB().kChangesBox.w, GB().kChangesBox.h, PAL().kTab, PAL().kEdge));
    boxes.push_back(D::framed(GB().kFlights.x, GB().kFlights.y, GB().kFlights.w, GB().kFlights.h, PAL().kPanel, PAL().kEdge));
    boxes.push_back(D::filled(GB().kFlights.x, GB().kFlightRuleY, GB().kFlights.w, 1, PAL().kEdge));
    boxes.push_back(D::framed(GB().kLegs.x, GB().kLegs.y, GB().kLegs.w, GB().kLegs.h, PAL().kPanel, PAL().kEdge));
    boxes.push_back(D::filled(GB().kLegs.x, GB().kLegRuleY, GB().kLegs.w, 1, PAL().kEdge));
    boxes.push_back(D::framed(GB().kReasonBox.x, GB().kReasonBox.y, GB().kReasonBox.w, GB().kReasonBox.h, PAL().kBack, PAL().kEdge));
    update_tools(who);
    update_ready_and_loadout(who);
    if (!have) {
        g_map_tip.clear();
        render_none(boxes);
        return;
    }
    const int origin = world_mission_clock();
    txt(BR().kMission, brief::mission_line(g_plan, brief_theatre_name(), origin));
    txt(BR().kMapNote, L"");

    // objective tabs
    for (int t = 0; t < I::kTabs; ++t) {
        const bool exists = t < static_cast<int>(g_groups.size());
        const bool sel = exists && t == g_st.group;
        const std::wstring label = exists ? picker::fit(brief::group_label(g_groups[static_cast<size_t>(t)]), GB().kTabChars()) : std::wstring();
        txt(BR().kTabText + t, sel ? L"" : label);
        txt(BR().kTabSel + t, sel ? label : L"");
        const int x = GB().kTabX + GB().kTabStep * t;
        if (exists && sel) {
            boxes.push_back(D::filled(x, GB().kTabY, GB().kTabW, GB().kTabH, PAL().kPanel));
            boxes.push_back(D::filled(x, GB().kTabY + GB().kTabH - GB().kTabEdgeH, GB().kTabW, GB().kTabEdgeH, PAL().kTextSelected));
        } else if (exists) {
            boxes.push_back( D::framed(x, GB().kTabY, GB().kTabW, GB().kTabH, PAL().kBack, PAL().kEdge));
        }
    }

    // flight table
    const int total = static_cast<int>(g_flights.size());
    const int sel_pos = static_cast<int>(std::find(g_flights.begin(), g_flights.end(), g_st.flight) - g_flights.begin());
    g_flight_top = brief::window_top(g_flight_top, sel_pos < total ? sel_pos : -1, total, I::kFlightRows);
    const std::vector<brief::TimingRow> trows = brief::timing_table(g_plan, g_flights, nullptr, g_unit, origin);
    for (int r = 0; r < I::kFlightRows; ++r) {
        const int k = g_flight_top + r;
        if (k >= total) {
            clear_cells(BR().flight_item(r, 0), I::kFlightItems);
            continue;
        }
        const int fi = g_flights[static_cast<size_t>(k)];
        const route::Flight& f = flight_at(fi);
        const bool sel = fi == g_st.flight;
        const int y = GB().kFlightY + GB().kFlightStep * r;
        boxes.push_back(D::filled(GB().kFlightClickX, y + GB().kSwatchDy, GB().kSwatchW, GB().kSwatchH, briefmap::flight_colour(static_cast<size_t>(k))));
        const std::wstring name = picker::fit(brief::detail::wide(f.name), GB().kFlightNameChars());
        const brief::TimingRow& tr = trows[static_cast<size_t>(k)];
        const bool wrong = has_issue(fi, {route::Problem::Late, route::Problem::Early, route::Problem::OutsidePackage});
        txt(BR().flight_item(r, I::kFlName), sel ? L"" : name);
        txt(BR().flight_item(r, I::kFlNameSel), sel ? name : L"");
        txt(BR().flight_item(r, I::kFlTakeoff), tr.takeoff);
        txt(BR().flight_item(r, I::kFlTakeoffAmber), L"");
        txt(BR().flight_item(r, I::kFlTot), !f.set_tot && !wrong ? tr.tot : L"");
        txt(BR().flight_item(r, I::kFlTotAmber), f.set_tot && !wrong ? tr.tot : L"");
        txt(BR().flight_item(r, I::kFlTotWarn), wrong ? tr.tot : L"");
    }

    // the performance line
    std::wstring perf;
    if (valid_flight(g_st.flight)) {
        refresh_card();
        const route::Flight& f = flight_at(g_st.flight);
        const brief::CardText ct = brief::card_text(g_card, g_unit);
        perf = picker::fit(brief::perf_line(brief::detail::wide(f.type), brief::detail::wide(picker::task_text(f.mission_type.c_str())), ct.speeds[2].value, ct.power),
                           GB().kPerfChars());
    }
    txt(BR().kPerf, perf);

    // the legs list
    int shown = 0;
    if (valid_flight(g_st.flight)) {
        const route::Flight& f = flight_at(g_st.flight);
        const std::vector<brief::LegRowV2> rows = brief::leg_rows(f, g_issues, g_st.flight, g_unit, origin, g_st.wp, PAL());
        const int n = static_cast<int>(rows.size());
        g_st.scroll = std::clamp(g_st.scroll, 0, brief::detail::max_scroll(n, I::kLegRows));
        shown = n;
        for (int r = 0; r < I::kLegRows; ++r) {
            const int k = g_st.scroll + r;
            if (k >= n) {
                clear_cells(BR().leg_item(r, 0), I::kLegItems);
                continue;
            }
            const brief::LegRowV2& lr = rows[static_cast<size_t>(k)];
            const int y = GB().kLegY + GB().kLegStep * r;
            if (lr.issue)
                boxes.push_back(D::framed(GB().kLegRowsBox.x + GB().kRowInset, y, GB().kLegRowsBox.w - 2 * GB().kRowInset, GB().kLegStep - GB().kRowGap, PAL().kIssueFill, PAL().kIssueEdge));
            leg_cell(r, I::kLgName, I::kLgNameSel, -1, -1, picker::fit(lr.name, GB().kLegNameChars()), lr.colour);
            leg_cell(r, I::kLgSpeed, I::kLgSpeedSel, I::kLgSpeedAmber, -1, lr.speed, lr.speed_colour);
            leg_cell(r, I::kLgAlt, I::kLgAltSel, I::kLgAltAmber, -1, lr.alt, lr.alt_colour);
            leg_cell(r, I::kLgArrive, I::kLgArriveSel, -1, I::kLgArriveWarn, lr.arrive, lr.arrive_colour);
        }
    } else {
        for (int r = 0; r < I::kLegRows; ++r) clear_cells(BR().leg_item(r, 0), I::kLegItems);
    }
    const bool scrolls = shown > I::kLegRows;
    fill_bar(shown);
    txt(BR().kRange, scrolls ? brief::range_text(g_st.scroll, I::kLegRows, shown) : L"");
    const route::Issue* told = shown_issue();
    const std::vector<std::wstring> reason =
        told ? brief::wrap_text(route::issue_text(g_plan, *told, g_unit, origin), GB().kReasonBox.w - 2 * (GB().kReasonX - GB().kReasonBox.x), L::kCharPx, L::kReasonLines)
              : std::vector<std::wstring>();
    for (int i = 0; i < L::kReasonLines; ++i) txt(BR().kReason + i, static_cast<size_t>(i) < reason.size() ? reason[static_cast<size_t>(i)] : L"");

    // the hint strip: the newest note or change, else how to read the screen
    std::wstring hint = brief::strip_hint(g_note, GetTickCount64() < g_note_until, !who.host && who.ready, g_ready_since, g_edits);
    if (hint.empty()) hint = L"Click a flight or a waypoint to show it on the map.";
    // The game draws an item's info text on the bottom line over this strip: blank ours while the pointer is on such an item.
    const int tip = M::hovered_item_where(brief_has_info_text, I::kCount);
    if (tip != 0 && !g_tip_logged) {
        g_tip_logged = true;
        LOG("brief: game tooltip shown, hint hidden (item %d)", tip);
    }
    g_map_tip = tip != 0 ? std::wstring() : brief_map_tip();
    txt(BR().kHint, tip != 0 ? std::wstring() : picker::fit(g_map_tip.empty() ? hint : g_map_tip, GB().kHintChars));
    brief_deco_set(boxes);
}

// ---- clicks ----

void select_group(int t) {
    if (t < 0 || t >= static_cast<int>(g_groups.size()) || t == g_st.group) return;
    g_st.group = t;
    g_flight_top = 0;
    const std::vector<int>& fl = g_groups[static_cast<size_t>(t)].flights;
    g_st = brief::select_flight(g_st, g_plan, fl.empty() ? -1 : fl.front());
    LOG("brief: objective %d of %d", t + 1, static_cast<int>(g_groups.size()));
}

void select_flight(int fi) {
    if (fi == g_st.flight) return;
    g_st = brief::select_flight(g_st, g_plan, fi);
    LOG("brief: flight %d selected", fi);
}

void select_leg(int wp) { g_st = brief::select_wp(g_st, g_plan, wp, L::kLegRows); }

/// <summary>Sends an edit of the selected flight; a refusal goes to the hint strip. True when it was taken.</summary>
bool submit_edit(brief::Tool tool, const route::Plan& after, size_t wp) {
    std::string refusal;
    if (!route_submit(net::RouteKind::Edit, brief::tool_summary(tool, flight_at(g_st.flight), wp), g_plan, after, refusal)) {
        LOG("brief: toolbar edit refused: %s", refusal.c_str());
        note(picker::wide(refusal));
        return false;
    }
    return true;
}

void tool_new_wp() {
    const std::optional<size_t> anchor = brief::new_wp_anchor(g_plan, g_st);
    if (!anchor) {
        note(L"Select a waypoint before the last one");
        return;
    }
    const std::optional<std::pair<float, float>> mid = brief::new_wp_position(g_plan, g_st);
    if (!mid) return;
    route::Plan after = g_plan;
    const std::optional<size_t> at = route::add_after(after.flights[static_cast<size_t>(g_st.flight)], *anchor, mid->first, mid->second);
    if (!at) {
        note(L"No more waypoints");
        return;
    }
    if (submit_edit(brief::Tool::NewWp, after, *at)) {
        g_pending = {g_st.flight, mid->first, mid->second, GetTickCount64() + 3000};
        LOG("brief: waypoint %zu added to flight %d", *at + 1, g_st.flight);
    }
}

void tool_trash() {
    if (g_st.wp < 0) return;
    route::Plan after = g_plan;
    if (!route::remove_at(after.flights[static_cast<size_t>(g_st.flight)], static_cast<size_t>(g_st.wp))) {
        note(L"This point cannot be deleted");
        return;
    }
    if (submit_edit(brief::Tool::Trash, after, static_cast<size_t>(g_st.wp))) LOG("brief: waypoint %d deleted from flight %d", g_st.wp + 1, g_st.flight);
}

void open_modal(bool flight_mode);

/// <summary>A toolbar click. A disabled tool says why on the hint strip; EDIT opens the leg's edit popup.</summary>
void tool_click(int i) {
    const ToolSlot& s = g_tools[i];
    if (!s.enabled) {
        if (!s.hint.empty()) note(s.hint);
        return;
    }
    switch (s.tool) {
    case brief::Tool::NewWp: if (valid_flight(g_st.flight)) tool_new_wp(); break;
    case brief::Tool::Trash: if (valid_flight(g_st.flight)) tool_trash(); break;
    case brief::Tool::Edit: open_modal(g_st.wp < 0); break;
    case brief::Tool::Prev: g_st = brief::step_wp(g_st, g_plan, -1, L::kLegRows); break;
    case brief::Tool::Next: g_st = brief::step_wp(g_st, g_plan, 1, L::kLegRows); break;
    case brief::Tool::ZoomIn: brief_map_zoom_step(1); break;
    case brief::Tool::ZoomOut: brief_map_zoom_step(-1); break;
    default: break;
    }
}

/// <summary>A client the join screen would follow into the host's Launch goes back toward it at once (the roster's launch count
/// outlives the screens). Anyone else, a pilot already flown or not Ready, stays and reads.</summary>
bool client_launch_due() {
    static uint32_t told = 0;
    if (net_session_role() != NetRole::Client) return false;
    net::LobbyRosterMsg m;
    uint32_t rtt = 0;
    if (!world_lobby_roster(&m, &rtt) || !M::launch_follow_due()) return false;
    if (told != m.launch_seq) {
        told = m.launch_seq;
        LOG("brief: the host launched (Launch %u); back to the join screen", m.launch_seq & ~net::kLaunchFlying);
    }
    return true;
}

/// <summary>The same, and goes back at once. Only the brief screen calls it: the go-to item numbers resolve on the top screen.</summary>
bool client_launched() {
    if (!client_launch_due()) return false;
    go_back();
    return true;
}

/// <summary>The map's flights, selection and plan issues, for the open screen.</summary>
void map_state(BriefMapState* s) {
    s->plan = &g_plan;
    s->flights = &g_flights;
    {
        const M::Who who = M::who();
        g_movable = brief::editable_flights(who.host, who.you, who.seats, g_flights, plan_frozen());
    }
    s->editable = &g_movable;
    s->selected = std::find(g_flights.begin(), g_flights.end(), g_st.flight) != g_flights.end() ? g_st.flight : -1;
    s->selected_wp = g_st.wp;
    s->overview = false;
    s->issues = &g_issues;
    s->metric = g_unit != 0;
    s->viewer = g_units_viewer;
    s->clock_origin = world_mission_clock();
    s->units = &g_units;
    g_pickable.clear();
    for (const brief::Group& g : g_groups) g_pickable.insert(g_pickable.end(), g.flights.begin(), g.flights.end());
    s->pickable = &g_pickable;
    s->serial = g_plan_serial;
}

brief::DragState g_dragst;
int g_drag_flight = -1;  // the flight of the drag in progress, for the cancel hint

std::string drag_callsign() { return valid_flight(g_drag_flight) ? flight_at(g_drag_flight).name : std::string("The route"); }

/// <summary>How far the dragged point moved, in metres, from the plan the screen shows to the dropped one.</summary>
float drag_distance(const route::Plan& after, const BriefMapEvent& e) {
    if (!valid_flight(e.flight) || e.wp < 0) return 0;
    const std::vector<route::Waypoint>& a = after.flights[static_cast<size_t>(e.flight)].wps;
    const std::vector<route::Waypoint>& b = flight_at(e.flight).wps;
    const size_t k = static_cast<size_t>(e.wp);
    return k < a.size() && k < b.size() ? std::hypot(a[k].x - b[k].x, a[k].z - b[k].z) : 0.0f;
}

/// <summary>A drop: submits the moved plan as a "moved Waypoint n" edit; nothing for a plain click or a stale drag. A refusal goes to the hint strip.</summary>
void drag_drop(const BriefMapEvent& e) {
    if (!g_dragst.active()) return;
    float x = 0, z = 0;
    if (brief_map_world(e.at, &x, &z)) g_dragst.move(x, z);
    const bool stale = !g_dragst.valid(g_plan, g_st.plan_gen);
    const std::optional<route::Plan> after = g_dragst.drop(g_plan, g_st.plan_gen);
    if (!after) {
        if (stale) note(brief::drag_cancel_hint(drag_callsign(), g_edits));
        return;
    }
    std::string refusal;
    if (!route_submit(net::RouteKind::Edit, brief::tool_summary(brief::Tool::Move, flight_at(e.flight), static_cast<size_t>(e.wp), drag_distance(*after, e), g_unit), g_plan, *after, refusal)) {
        LOG("brief: waypoint drag refused: %s", refusal.c_str());
        note(picker::wide(refusal));
    }
    g_dirty = true;
}

/// <summary>Follows the map's drag with the pure DragState and cancels it, with a hint, when the plan or the point changed under it.</summary>
void drag_sync() {
    int fl = -1, wp = -1;
    briefmap::Px at;
    if (brief_map_drag(&fl, &wp, &at)) {
        if (!g_dragst.active() && valid_flight(fl) && wp >= 0 && g_dragst.start(g_plan, g_st, fl, static_cast<size_t>(wp))) g_drag_flight = fl;
        if (g_dragst.active() && !g_dragst.valid(g_plan, g_st.plan_gen)) {
            g_dragst.cancel();
            brief_map_drag_cancel();
            LOG("brief: the plan changed under a waypoint drag; it is cancelled");
            note(brief::drag_cancel_hint(drag_callsign(), g_edits));
        } else if (g_dragst.active()) {
            float x = 0, z = 0;
            if (brief_map_world(at, &x, &z)) g_dragst.move(x, z);
        }
    } else if (g_dragst.active()) {  // the map ended it itself (the plan changed there, or the point went)
        const std::wstring hint = brief::drag_end_hint(g_dragst.plan_moved(g_st.plan_gen), g_dragst.point_gone(g_plan), drag_callsign(), g_edits);
        g_dragst.cancel();
        LOG("brief: the waypoint drag was ended by the map%s", hint.empty() ? " (the plan is unchanged)" : "; the plan changed");
        if (!hint.empty()) note(hint);
    }
}

void map_events() {
    BriefMapEvent e;
    while (brief_map_poll(&e)) {
        if (e.kind == BriefMapEvent::Kind::DragEnd) {
            drag_drop(e);
            continue;
        }
        if (e.kind == BriefMapEvent::Kind::Scroll) {
            const L::Rect& b = GB().kLegRowsBox;
            if (!valid_flight(g_st.flight) || e.at.x < b.x || e.at.x >= b.x + b.w || e.at.y < b.y || e.at.y >= b.y + b.h) continue;
            const int n = static_cast<int>(flight_at(g_st.flight).wps.size());
            int top = g_st.scroll;
            for (int k = 0; k < std::abs(e.wp); ++k) top = brief::wheel_scroll(top, e.wp, n, I::kLegRows);
            if (top == g_st.scroll) continue;
            g_st.scroll = top;
            g_dirty = true;
            if (!g_wheel_logged) {
                g_wheel_logged = true;
                LOG("brief: wheel scrolls the legs list");
            }
            continue;
        }
        if (!valid_flight(e.flight)) continue;
        if (std::find(g_flights.begin(), g_flights.end(), e.flight) == g_flights.end()) {  // another tab's flight: its tab first
            const int g = brief::group_of(g_groups, e.flight);
            if (g < 0) continue;
            select_group(g);
            g_flights = g_groups[static_cast<size_t>(g)].flights;
        }
        if (e.flight != g_st.flight) select_flight(e.flight);
        if (e.kind == BriefMapEvent::Kind::PickWaypoint && e.wp >= 0) select_leg(e.wp);
        g_dirty = true;
    }
}


// ---- the edit popup (board 21) ----

namespace P = brief_item::popup;

/// <summary>What the open popup edits: the flight (and point) as they were when it opened, the fields as they were filled and as last
/// read, and the preview shown. One struct for both screens: the brief opens it, the popup's frames run it.</summary>
struct Modal {
    bool active = false;  // opened by the brief, until the popup closes
    bool done = false;    // accepted, reset or closed on a remote change: the pop is posted, nothing more is read or submitted
    bool filled = false;  // the popup's first frame has filled the fields
    bool flight_mode = false;
    int flight = -1;
    size_t wp = 0;
    route::Plan plan;  // the plan the edit is made on (the popup closes if the shared plan moves from it)
    int unit = 0, origin = 0;
    float cruise_ias = std::numeric_limits<float>::quiet_NaN();
    bool use_cruise = false, cascade = false;
    std::wstring filled_text[5];  // speed, alt, hold, take-off, TOT as filled
    std::wstring seen[5];         // as last read
    bool seen_use_cruise = false, seen_cascade = false;
    bool recompute = true;
    brief::Preview pv;
    std::string callsign;
    route::CheckInput chk;
} g_modal;

int field_edit(int k) {
    const int fields[5] = {PU().kSpeed, PU().kAlt, PU().kHold, PU().kTakeoff, PU().kTot};
    return fields[k];
}

/// <summary>The checks for one flight's preview: its own aircraft data and loadout, the package times of the agreed plan.</summary>
route::CheckInput modal_check_input(int fi) {
    std::vector<brief::FlightPerf> perfs(g_plan.flights.size());
    if (valid_flight(fi)) perfs[static_cast<size_t>(fi)] = flight_perf(fi);
    return brief::check_input(std::move(perfs), route::packages(route_agreed_plan()));
}

/// <summary>Whether this pilot may edit the selected flight now; else why not (for the hint strip).</summary>
bool may_edit(std::wstring* why) {
    if (plan_frozen()) {
        *why = L"Launched: the plan is frozen";
        return false;
    }
    const M::Who who = M::who();
    if (!brief::can_edit(who.host, who.you, who.seats, g_st.flight)) {
        *why = L"Only the flight's lead can change its route";
        return false;
    }
    return true;
}

bool same_flight_times(const route::Flight& a, const route::Flight& b) {
    return a.start == b.start && a.set_tot == b.set_tot && (a.tot_target == b.tot_target || (std::isnan(a.tot_target) && std::isnan(b.tot_target)));
}

/// <summary>Opens the leg popup for the selected point, or the flight popup. A pilot who may not edit gets the reason on the hint strip.</summary>
void open_modal(bool flight_mode) {
    if (g_modal.active || !valid_flight(g_st.flight)) return;
    std::wstring why;
    if (!may_edit(&why)) {
        note(why);
        return;
    }
    if (!flight_mode && (g_st.wp < 0 || static_cast<size_t>(g_st.wp) >= flight_at(g_st.flight).wps.size())) {
        note(L"Select a waypoint");
        return;
    }
    g_modal = Modal{};
    g_modal.flight_mode = flight_mode;
    g_modal.flight = g_st.flight;
    g_modal.wp = flight_mode ? 0 : static_cast<size_t>(g_st.wp);
    g_modal.plan = g_plan;
    g_modal.unit = g_unit;
    g_modal.origin = world_mission_clock();
    g_modal.callsign = flight_at(g_st.flight).name;
    if (const std::optional<perf::Aircraft> a = perf::load_aircraft(flight_at(g_st.flight).type); a && std::isfinite(a->cruise) && a->cruise > 0)
        g_modal.cruise_ias = a->cruise;
    g_modal.chk = modal_check_input(g_st.flight);
    g_modal.active = true;
    txt(BR().kHint, picker::fit(flight_mode ? L"Take-off and TOT: type a clock time such as 14:02:30. A TOT of - asks for none."
                                          : L"Speed is for the leg after this point; Altitude and Hold are the point's. Empty fields stay as they are.",
                              GB().kHintChars));
    if (!M::open_popup(kLobbyBriefPopup)) {
        g_modal.active = false;
        note(L"The edit box is not available");
        return;
    }
    if (flight_mode) LOG("brief: edit popup opened for the times of flight %d", g_modal.flight);
    else LOG("brief: edit popup opened for flight %d, waypoint %zu", g_modal.flight, g_modal.wp + 1);
}

std::wstring leg_distance_text(const route::Flight& f, size_t wp, int unit) {
    if (wp + 1 >= f.wps.size()) return L"";
    const double m = std::hypot(static_cast<double>(f.wps[wp + 1].x) - f.wps[wp].x, static_cast<double>(f.wps[wp + 1].z) - f.wps[wp].z);
    wchar_t b[32];
    swprintf_s(b, unit == 0 ? L"%.1f nm" : L"%.1f km", unit == 0 ? m / 1852.0 : m / 1000.0);
    return b;
}

/// <summary>Titles, units, pre-filled values and the shown group of fields; the popup's first frame (its items exist then).</summary>
void modal_fill() {
    Modal& m = g_modal;
    const route::Flight& f = m.plan.flights[static_cast<size_t>(m.flight)];
    const bool leg = !m.flight_mode;
    const bool has_leg = leg && m.wp + 1 < f.wps.size();
    for (int i = PU().kSpeedLabel; i <= PU().kUseCruiseTick; ++i) M::set_active(i, leg);
    for (const int i : {PU().kApplyAlt, PU().kApplyAltTick}) M::set_active(i, leg && route::is_nav(f.wps[m.wp]));
    for (int i = PU().kTakeoffLabel; i <= PU().kTotUnit; ++i) M::set_active(i, !leg);
    M::set_active(PU().kReset, !leg);
    if (leg) {
        txt(PU().kTitle, picker::fit(brief::detail::wide(f.name) + L" \u00B7 " + brief::detail::point_label(f, m.wp), GB().kModalTitleChars));
        txt(PU().kSub, has_leg ? L"leg to " + brief::detail::point_label(f, m.wp + 1) + L" \u00B7 " + leg_distance_text(f, m.wp, m.unit) : L"last point");
        txt(PU().kSpeedUnit, m.unit == 0 ? L"kt" : L"km/h");
        txt(PU().kAltUnit, m.unit == 0 ? L"ft" : L"m");
        const route::Waypoint& next = has_leg ? f.wps[m.wp + 1] : f.wps[m.wp];
        m.filled_text[0] = has_leg && next.speed_tas > 0 ? brief::speed_number(route::ias_from_tas(next.speed_tas, next.alt), m.unit) : L"";
        m.filled_text[1] = brief::alt_number(f.wps[m.wp].alt, m.unit);
        m.filled_text[2] = f.wps[m.wp].loiter > 0 ? brief::hold_text(f.wps[m.wp].loiter) : L"";
    } else {
        txt(PU().kTitle, picker::fit(brief::detail::wide(f.name), GB().kModalTitleChars));
        txt(PU().kSub, L"take-off and time on target");
        m.filled_text[3] = brief::clock_text(f.start, m.origin);
        const std::optional<float> tot = route::tot(f);
        m.filled_text[4] = !std::isnan(f.tot_target) ? brief::clock_text(f.tot_target, m.origin) : tot ? brief::clock_text(*tot, m.origin) : L"";
    }
    for (int k = 0; k < 5; ++k) {
        M::set_edit(field_edit(k), m.filled_text[k].c_str());
        m.seen[k] = m.filled_text[k];
    }
    m.filled = true;
    m.recompute = true;
}

void modal_show() {
    Modal& m = g_modal;
    const brief::Preview& pv = m.pv;
    for (int i = 0; i < L::kModalEffects; ++i) {
        const bool more = i == L::kModalEffects - 1 && pv.lines.size() > static_cast<size_t>(L::kModalEffects);
        std::wstring line = static_cast<size_t>(i) < pv.lines.size() ? pv.lines[static_cast<size_t>(i)] : L"";
        if (more) line = L"+" + std::to_wstring(pv.lines.size() - static_cast<size_t>(L::kModalEffects) + 1) + L" more changes";
        txt(PU().kEffect + i, picker::fit(line, (GB().kModal.w - 2 * (GB().kModalLabelX - GB().kModal.x)) / L::kCharPx));
        txt(PU().kEffectValue + i, L"");
    }
    const std::vector<std::wstring> note_lines =
        brief::wrap_text(pv.red_note, GB().kModal.w - 2 * (GB().kModalLabelX - GB().kModal.x), L::kCharPx, L::kModalNoteLines);
    for (int i = 0; i < L::kModalNoteLines; ++i) txt(PU().kNote + i, static_cast<size_t>(i) < note_lines.size() ? note_lines[static_cast<size_t>(i)] : L"");
    txt(PU().kError, picker::fit(pv.error, GB().kModalErrorChars));
    txt(PU().kUseCruiseTick, m.use_cruise ? L"[x]" : L"[ ]");
    txt(PU().kApplyAltTick, m.cascade ? L"[x]" : L"[ ]");
}

void modal_preview() {
    Modal& m = g_modal;
    if (m.flight_mode) {
        brief::FlightFields in;
        in.takeoff = brief::unless_unchanged(m.seen[3], m.filled_text[3]);
        in.tot = brief::unless_unchanged(m.seen[4], m.filled_text[4]);
        m.pv = brief::preview_flight(m.plan, m.flight, in, m.origin, m.chk);
    } else {
        brief::LegFields in;
        in.speed = brief::unless_unchanged(m.seen[0], m.filled_text[0]);
        in.alt = brief::unless_unchanged(m.seen[1], m.filled_text[1]);
        in.hold = brief::unless_unchanged(m.seen[2], m.filled_text[2]);
        in.use_cruise = m.use_cruise;
        in.cascade_alt = m.cascade;
        in.cruise_ias = m.cruise_ias;
        m.pv = brief::preview_leg(m.plan, m.flight, m.wp, in, m.unit, m.origin, m.chk);
    }
    modal_show();
}

/// <summary>Submits the popup's result; a refusal goes to the hint strip. True when it was taken (or there was nothing to change).</summary>
bool modal_submit(const route::Plan& after, const std::string& summary) {
    if (brief::same_plan(after, g_modal.plan) && same_flight_times(after.flights[static_cast<size_t>(g_modal.flight)], g_modal.plan.flights[static_cast<size_t>(g_modal.flight)])) {
        note(L"Nothing changed");
        return true;
    }
    std::string refusal;
    if (!route_submit(net::RouteKind::Edit, summary, g_modal.plan, after, refusal)) {
        LOG("brief: edit popup change refused: %s", refusal.c_str());
        note(picker::wide(refusal));
        return false;
    }
    LOG("brief: edit popup: %s", summary.c_str());
    return true;
}

bool modal_plan_moved();

void modal_accept() {
    if (modal_plan_moved()) {  // a change arrived since the last frame: never submit over it
        M::close_popup();
        return;
    }
    if (!g_modal.pv.valid) return;  // the error line says why; the popup stays
    const route::Flight& was = g_modal.plan.flights[static_cast<size_t>(g_modal.flight)];
    const route::Flight& now = g_modal.pv.after.flights[static_cast<size_t>(g_modal.flight)];
    modal_submit(g_modal.pv.after, g_modal.flight_mode ? brief::edit_summary_flight(was, now, g_modal.origin) : brief::edit_summary_leg(was, now, g_modal.wp, g_modal.unit));
    g_modal.done = true;  // our own edit moves the plan: the frame before the pop must not take that for a remote change
    M::close_popup();
}

void modal_reset() {
    if (modal_plan_moved()) {
        M::close_popup();
        return;
    }
    route::Plan after = g_modal.plan;
    after.flights[static_cast<size_t>(g_modal.flight)] = brief::reset_flight(route_agreed_plan(), g_modal.flight);
    modal_submit(after, brief::edit_summary_reset(g_modal.callsign));
    g_modal.done = true;
    M::close_popup();
}

/// <summary>The edited flight moved from the one the popup edits: it closes, and the hint strip says who changed what.</summary>
bool modal_plan_moved() {
    const route::Plan& now = route_current_plan();
    const size_t fi = static_cast<size_t>(g_modal.flight);
    if (now.flights.size() == g_modal.plan.flights.size() && fi < now.flights.size()) {
        route::Plan a, b;  // only the edited flight counts
        a.flights.push_back(now.flights[fi]);
        b.flights.push_back(g_modal.plan.flights[fi]);
        if (brief::same_plan(a, b) && same_flight_times(a.flights[0], b.flights[0])) return false;
    }
    std::vector<net::RouteEdit> edits;
    route_entries(&edits);
    LOG("brief: the plan changed under the edit popup; it closes");
    note(brief::drag_cancel_hint(g_modal.callsign, edits));
    g_modal.done = true;
    return true;
}

void modal_frame() {
    Modal& m = g_modal;
    if (!m.active) {  // the popup is not ours (or the brief lost track of it)
        M::close_popup();
        return;
    }
    if (m.done) return;  // submitted: the pop is on its way
    if (client_launch_due() || modal_plan_moved()) {
        M::close_popup();
        return;
    }
    if (!m.filled) modal_fill();
    for (int k = m.flight_mode ? 3 : 0; k < (m.flight_mode ? 5 : 3); ++k) {
        const std::wstring now = M::edit_text(field_edit(k));
        if (now != m.seen[k]) {
            m.seen[k] = now;
            m.recompute = true;
        }
    }
    if (m.recompute) {
        m.recompute = false;
        modal_preview();
    }
}

void modal_click(int item) {
    Modal& m = g_modal;
    if (m.done) return;
    if (item == PU().kClose) {
        M::close_popup();
    } else if (item == PU().kAccept) {
        modal_accept();
    } else if (item == PU().kReset && m.flight_mode) {
        modal_reset();
    } else if (item == PU().kUseCruise && !m.flight_mode) {
        m.use_cruise = !m.use_cruise;
        m.recompute = true;
    } else if (item == PU().kApplyAlt && !m.flight_mode) {
        m.cascade = !m.cascade;
        m.recompute = true;
    }
}

// ---- the changes popup ----

namespace C = brief_item::changes;

/// <summary>What the open changes popup shows: the log as last read, the first row shown, what each Undo button was last set to and the
/// error line (a refused Undo). The brief opens it, the popup's frames run it.</summary>
struct Changes {
    bool active = false;  // opened by the brief, until the popup closes
    int top = 0;
    std::vector<net::RouteEdit> edits;
    std::vector<brief::ChangeRow> rows;
    bool undo_on[C::kRows] = {};  // Undo buttons start hidden (Active=FALSE in the splice)
    std::wstring error;
    bool dirty = true;
    ULONGLONG next = 0;
    uint32_t undo_seq = 0;      // an Undo sent and not yet shown in the table (a second click on it is ignored)
    ULONGLONG undo_until = 0;   // ...but not for longer than this
} g_changes;

/// <summary>Opens the changes list over the brief: every pilot may read it, only the host gets Undo buttons.</summary>
void open_changes() {
    if (g_modal.active || g_changes.active) return;
    g_changes = Changes{};
    g_changes.active = true;
    if (!M::open_popup(kLobbyBriefChanges)) {
        g_changes.active = false;
        note(L"The changes list is not available");
        return;
    }
    LOG("brief: changes popup opened");
}

/// <summary>Reads the log again and draws the rows from `top`: text in the normal or the muted colour (an undone change), Undo shown on the
/// rows the host may undo, the scroll pair and the count. The game is only called for an Undo button whose state changed.</summary>
void changes_draw() {
    Changes& c = g_changes;
    route_entries(&c.edits);
    const M::Who who = M::who();
    c.rows = brief::changes_rows(c.edits, who.host && !plan_frozen());
    if (c.undo_seq != 0) {
        for (const brief::ChangeRow& r : c.rows)
            if (r.seq == c.undo_seq && r.undone) c.undo_seq = 0;
    }
    const int n = static_cast<int>(c.rows.size());
    c.top = std::clamp(c.top, 0, brief::detail::max_scroll(n, C::kRows));
    for (int r = 0; r < C::kRows; ++r) {
        const int k = c.top + r;
        const bool have = k < n;
        const brief::ChangeRow* row = have ? &c.rows[static_cast<size_t>(k)] : nullptr;
        const std::wstring text = have ? picker::fit(row->text, GB().kChangesRowChars()) : std::wstring();
        txt(CG().row_item(r, C::kText), have && !row->undone ? text : L"");
        txt(CG().row_item(r, C::kMuted), have && row->undone ? text : L"");
        const bool want = have && row->undo;
        if (want != c.undo_on[r] && M::set_active(CG().row_item(r, C::kUndo), want)) c.undo_on[r] = want;
    }
    const bool scrolls = n > C::kRows;
    txt(CG().kUp, scrolls ? brief::kUp : L"");
    txt(CG().kDown, scrolls ? brief::kDown : L"");
    txt(CG().kRange, scrolls ? brief::range_text(c.top, C::kRows, n) : L"");
    txt(CG().kSub, n > 0 ? L"newest first \u00B7 " + std::to_wstring(n) + (n == 1 ? L" change" : L" changes") : L"");
    txt(CG().kEmpty, n == 0 ? L"No changes yet." : L"");
    txt(CG().kError, picker::fit(c.error, GB().kChangesErrorChars()));
}

void changes_frame() {
    Changes& c = g_changes;
    if (!c.active || client_launch_due()) {  // not ours, or the host launched: back to the briefing, which follows
        M::close_popup();
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (!c.dirty && now < c.next) return;
    c.dirty = false;
    c.next = now + 500;
    changes_draw();
}

/// <summary>The host's Undo of the change on row r (the log's number): a refusal goes to the error line, the list is read again either way.</summary>
void changes_undo(int r) {
    Changes& c = g_changes;
    const size_t k = static_cast<size_t>(c.top + r);
    if (k >= c.rows.size() || !c.rows[k].undo) return;
    const uint32_t seq = c.rows[k].seq;
    if (c.undo_seq == seq && GetTickCount64() < c.undo_until) {
        LOG("brief: changes popup: undo of #%u is already on its way; ignored", seq);
        return;
    }
    std::string refusal;
    if (route_undo(seq, brief::undo_summary(seq, c.edits), refusal)) {
        LOG("brief: changes popup: undo of #%u", seq);
        c.error.clear();
        c.undo_seq = seq;
        c.undo_until = GetTickCount64() + 3000;
    } else {
        LOG("brief: changes popup: undo of #%u refused: %s", seq, refusal.c_str());
        c.error = picker::wide(refusal);
    }
    c.dirty = true;
}

void changes_click(int item) {
    Changes& c = g_changes;
    if (item == CG().kClose) {
        M::close_popup();
    } else if (item == CG().kUp || item == CG().kDown) {
        c.top += item == CG().kDown ? 1 : -1;
        c.dirty = true;
    } else {
        for (int r = 0; r < C::kRows; ++r)
            if (item == CG().row_item(r, C::kUndo)) changes_undo(r);
    }
}

}  // namespace

void brief_changes_open() { LOG("brief: changes popup screen opened"); }

void brief_changes_frame() { changes_frame(); }

void brief_changes_click(int item) { changes_click(item); }

void brief_changes_close() {
    LOG("brief: changes popup screen closed");
    g_changes.active = false;
}

void brief_popup_refused() {
    LOG("brief: a popup was refused; the popup and changes state is cleared");
    g_modal.active = false;
    g_modal.done = false;
    g_changes.active = false;
    g_popup_open = false;
}

void brief_screen_open() {
    g_open = true;
    g_popup_up = false;
    g_popup_open = false;
    g_modal = Modal{};     // no popup state survives from an earlier briefing
    g_changes = Changes{};
    g_dirty = true;
    g_next = 0;
    g_card_key = CardKey{};
    g_flight_top = 0;
    g_pending = Pending{};
    g_dragst.cancel();
    for (ToolSlot& s : g_tools) s.on = -1;
    g_ready_shown = -1;
    g_loadout_on = -1;
    g_leave_ok_at = 0;
    g_tip_logged = false;
    g_wheel_logged = false;
    g_bar_rows = -1;
    g_bar_top = 0;
    g_hover = 0;
    if (g_loadout_at != 0 && GetTickCount64() - g_loadout_at < 120000) {
        // Live 2026-12-05: the screen opened by the Loadout's Cancel closed again 0.6 s later; a second click of the same press reached Back.
        g_leave_ok_at = GetTickCount64() + 1000;
        g_loadout_at = 0;
        LOG("brief: back from the Loadout; Back and Ready are ignored for 1 s");
    }
    lobby_briefing_opened();  // the roster shows "In briefing"; the host and join screens' init closes it again
    brief_deco_open();
    if (BR().kSysMenu > 0) M::set_enabled(BR().kSysMenu, false);  // a popup route out would skip leaving the session
    g_units.clear();
    g_units_read = false;
    g_units_axis_told = false;
    g_units_fail_told = false;
    g_units_retry_at = 0;
    brief_map_open(GB().kMap.x, GB().kMap.y, GB().kMap.w, GB().kMap.h, BR().kMapNote);
    LOG("lobby: brief screen opened");
}

void brief_screen_activate(bool on_top) {
    if (!g_open) return;
    g_popup_up = !on_top;
    if (!on_top) brief_map_drop_scrolls();
    if (on_top) {
        // Back from the popup: the menu system restored the items' enabled flags, so the toolbar is set again, and the plan is read afresh.
        if (BR().kSysMenu > 0) M::set_enabled(BR().kSysMenu, false);
        for (ToolSlot& s : g_tools) s.on = -1;
        g_loadout_on = -1;
        g_dirty = true;
        g_next = 0;
    }
    LOG("brief: the brief is %s", on_top ? "uncovered" : "covered");
}

void brief_popup_open() {
    g_popup_open = true;
    LOG("brief: popup screen opened");
}

void brief_popup_frame() {
    if (g_popup_open) modal_frame();
}

void brief_popup_event(const int* /*ev*/) {}  // Esc closes in the handler

void brief_popup_click(int item) {
    if (g_popup_open) modal_click(item);
}

void brief_popup_close() {
    if (g_popup_open) LOG("brief: popup screen closed");
    g_popup_open = false;
    g_modal.active = false;
}

void brief_screen_close() {
    g_open = false;
    brief_map_close();
    brief_deco_close();
    LOG("lobby: brief screen closed");
}

static void loadout_click();

void brief_screen_event(const int* ev) {
    if (!g_open) return;
    int df = -1, dw = -1;
    briefmap::Px da;
    if (ev[0] == 1 && ev[2] == 1 && (ev[3] & 0xf) != 0 && (g_dragst.active() || brief_map_drag(&df, &dw, &da))) {
        g_dragst.cancel();
        brief_map_drag_cancel();
        LOG("brief: waypoint drag cancelled with Esc");
        g_dirty = true;
        return;
    }
    const bool ends_drag = ev[0] == 3 && (g_dragst.active() || brief_map_drag(&df, &dw, &da));
    brief_map_event(ev);
    // A disabled button may swallow its click: its reason is told from the release over it (not a release that ends a drag).
    if (ev[0] == 3 && ev[2] == 0 && (ev[3] & 0xf) == 0 && !ends_drag) {
        const int item = M::pointer_item();
        if (item >= BR().kNewWp && item <= BR().kZoomOut && !g_tools[item - BR().kNewWp].enabled) tool_click(item - BR().kNewWp);
        if (item == BR().kLoadout && g_loadout_on == 0) loadout_click();
    }
}

void brief_screen_frame() {
    if (!g_open || g_popup_up) return;
    if (client_launched()) return;
    const ULONGLONG now = GetTickCount64();
    static M::Who who;
    static bool have = false;
    const int hover = M::hovered_item_where(brief_has_info_text, I::kCount);
    if (hover != g_hover) {
        g_hover = hover;
        g_dirty = true;
    }
    if (have && hover == 0 && brief_map_tip() != g_map_tip) g_dirty = true;
    sync_bar();
    if (g_dirty || now >= g_next) {
        g_next = now + 500;
        who = M::who();
        have = refresh_data();
        render(who, have);
        ++g_plan_serial;
    }
    if (have) {
        BriefMapState map;
        map_state(&map);
        brief_map_frame(map);
        map_events();
        drag_sync();
    }
}

/// <summary>Loadout...: the stock Loadout screen opens over the brief (the button's DestinationMenu, as the Hangar's does) and its Back or Fly
/// returns here by name; it edits the pilot's own seat flight (briefing_seat). Without a seat the reason goes to the hint strip.</summary>
static void loadout_click() {
    const brief::ToolState ls = brief::loadout_state(M::who().you);
    if (!ls.enabled) {
        note(ls.hint);
        return;
    }
    LOG("brief: Loadout opened from the brief");
    g_loadout_at = GetTickCount64();
    M::post(M::kCmdGoTo, BR().kLoadout);
}

void brief_screen_click(int item) {
    if (!g_open) return;
    if ((item == BR().kBack || item == BR().kReady) && GetTickCount64() < g_leave_ok_at) {
        LOG("brief: item %d ignored (a click carried over from the Loadout screen)", item);
        return;
    }
    if (item == BR().kBack || item == BR().kReady) LOG("brief: item %d clicked (%s)", item, item == BR().kBack ? "Back" : "Ready");
    if (item == BR().kBack) {
        go_back();
    } else if (item == BR().kReady) {
        if (M::who().host) {
            go_back();
        } else {
            std::wstring msg;
            M::toggle_ready(&msg);
            note(msg);
        }
    } else if (item == BR().kLoadout) {
        loadout_click();
    } else if (item == BR().kChanges) {
        open_changes();
    } else if (item >= BR().kTab && item < BR().kTab + I::kTabs) {
        select_group(item - BR().kTab);
    } else if (item >= BR().kNewWp && item <= BR().kZoomOut) {
        tool_click(item - BR().kNewWp);
    } else {
        for (int r = 0; r < I::kFlightRows; ++r)
            if (item == BR().flight_item(r, I::kFlBtn)) {
                const size_t k = static_cast<size_t>(g_flight_top + r);
                if (k < g_flights.size()) {
                    select_flight(g_flights[k]);
                    int cx = 0, cy = 0;  // the take-off and TOT cells open the flight's times
                    if (brief_map_cursor(&cx, &cy) && cx >= GB().kFlightTimesX()) open_modal(true);
                }
            }
        for (int r = 0; r < I::kLegRows; ++r)
            if (item == BR().leg_item(r, I::kLgBtn) && valid_flight(g_st.flight)) {
                const int k = g_st.scroll + r;
                if (k < static_cast<int>(flight_at(g_st.flight).wps.size())) {
                    const bool again = k == g_st.wp;  // a second click on the selected row: the double-click
                    select_leg(k);
                    if (again && !route::is_fixed(flight_at(g_st.flight).wps[static_cast<size_t>(k)].cmd)) open_modal(false);
                }
            }
    }
    g_dirty = true;
}

}  // namespace LazyWorks::SF2Patch::hooks
