// The briefing screen's menu code (board 20, brief_item::v2): objective tabs, the flight table with its performance line and the legs
// list. The pure texts and the selection rules are lobby_brief.h and brief_v2_state.h, the flat shapes deco (brief_deco.h), the menu
// access lobby_screen.cpp's (lobby_menu.h) and the map brief_map.cpp's. See lazy-sf2-recon: recon-notes §36, §39, §41.
// Menu thread only. The module is pinned, so the globals below outlive a screen: the selection carries from one opening to the next.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "hooks/brief_glyphs.h"
#include "hooks/brief_v2_state.h"
#include "hooks/hooks.h"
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

bool g_open = false;
bool g_popup_up = false;    // the edit popup is over this screen: no refresh until it closes
bool g_popup_open = false;  // the popup's own screen is live (its code runs beside this one)
brief::State g_st;
int g_flight_top = 0;  // the first flight row shown (the table holds four)
route::Plan g_plan;
std::vector<brief::Group> g_groups;
std::vector<net::RouteEdit> g_edits;
std::vector<int> g_flights;  // the plan indexes of the shown group
std::vector<int> g_movable;  // none yet: the map rewrite (Task 7) decides what can be dragged
int g_unit = 0;
std::wstring g_note;
ULONGLONG g_note_until = 0;
ULONGLONG g_next = 0;
bool g_dirty = true;
uint32_t g_plan_serial = 0;
perf::Card g_card;
// The toolbar, in board order: its item and tool, the last enabled state set (-1: not set yet) and the reason shown when it is disabled.
struct ToolSlot {
    int item;
    brief::Tool tool;
    int on;            // the last enabled state the game was given (-1: none yet)
    bool enabled = false;  // the rule's verdict, kept even when the game call is refused
    std::wstring hint;
};
ToolSlot g_tools[7] = {{I::kNewWp, brief::Tool::NewWp, -1, {}}, {I::kTrash, brief::Tool::Trash, -1, {}}, {I::kEdit, brief::Tool::Edit, -1, {}},
                       {I::kPrev, brief::Tool::Prev, -1, {}},   {I::kNext, brief::Tool::Next, -1, {}},   {I::kZoomIn, brief::Tool::ZoomIn, -1, {}},
                       {I::kZoomOut, brief::Tool::ZoomOut, -1, {}}};
/// <summary>A waypoint this pilot just added: selected once the plan holds it (the host's table may take a moment to come back).</summary>
struct Pending {
    int flight = -1;
    size_t wp = 0;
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
void go_back() { M::post(M::kCmdGoTo, net_session_role() == NetRole::Host ? I::kToHost : I::kToJoin); }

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
        if (g_pending.flight == g_st.flight && valid_flight(g_pending.flight) && g_pending.wp < flight_at(g_pending.flight).wps.size() && changed) {
            g_st = brief::select_wp(g_st, g_plan, static_cast<int>(g_pending.wp), L::kLegRows);
            g_pending = Pending{};
        } else if (GetTickCount64() >= g_pending.until) {
            g_pending = Pending{};
        }
    }
    refresh_checks();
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
        if (on != s.on && M::set_enabled(s.item, ts.enabled)) s.on = on;
    }
}

void render_none(std::vector<D::Box>& boxes) {
    txt(I::kMission, L"");
    for (int t = 0; t < I::kTabs; ++t) {
        txt(I::kTabText + t, L"");
        txt(I::kTabSel + t, L"");
    }
    for (int r = 0; r < I::kFlightRows; ++r) clear_cells(I::flight_item(r, 0), I::kFlightItems);
    for (int r = 0; r < I::kLegRows; ++r) clear_cells(I::leg_item(r, 0), I::kLegItems);
    txt(I::kPerf, L"");
    txt(I::kRange, L"");
    txt(I::kUp, L"");
    txt(I::kDown, L"");
    clear_cells(I::kReason, L::kReasonLines);
    txt(I::kMapNote, g_plan.flights.empty() ? L"No shared mission yet: the host shares one first." : L"No friendly flight has an objective in this mission.");
    txt(I::kHint, L"");
    brief_deco_set(boxes);
}

/// <summary>The cell of a leg row in the variant of its colour (normal, blue when selected, amber, red).</summary>
void leg_cell(int r, int normal, int sel, int amber, int warn, const std::wstring& text, uint32_t colour) {
    const int which = colour == D::kTextSelected ? sel : colour == D::kAmber ? amber : colour == D::kTextRed ? warn : normal;
    for (const int v : {normal, sel, amber, warn})
        if (v >= 0) txt(I::leg_item(r, v), v == which ? text : std::wstring());
}

void render(const M::Who& who, bool have) {
    std::vector<D::Box> boxes;
    // the stock frame is under the backdrop: its bars are drawn again
    boxes.push_back(D::filled(L::kTopBar.x, L::kTopBar.y, L::kTopBar.w, L::kTopBar.h, D::kBlackBar));
    boxes.push_back(D::filled(L::kHintStrip.x, L::kHintStrip.y, L::kHintStrip.w, L::kHintStrip.h, D::kBlackBar));
    boxes.push_back(D::outlined(L::kMap.x - 1, L::kMap.y - 1, L::kMap.w + 2, L::kMap.h + 2, D::kEdge));
    boxes.push_back(D::framed(L::kLoadoutBox.x, L::kLoadoutBox.y, L::kLoadoutBox.w, L::kLoadoutBox.h, D::kTab, D::kEdge));
    boxes.push_back(D::framed(L::kChangesBox.x, L::kChangesBox.y, L::kChangesBox.w, L::kChangesBox.h, D::kTab, D::kEdge));
    boxes.push_back(D::framed(L::kFlights.x, L::kFlights.y, L::kFlights.w, L::kFlights.h, D::kPanel, D::kEdge));
    boxes.push_back(D::filled(L::kFlights.x, L::kFlightRuleY, L::kFlights.w, 1, D::kEdge));
    boxes.push_back(D::framed(L::kLegs.x, L::kLegs.y, L::kLegs.w, L::kLegs.h, D::kPanel, D::kEdge));
    boxes.push_back(D::filled(L::kLegs.x, L::kLegRuleY, L::kLegs.w, 1, D::kEdge));
    boxes.push_back(D::framed(L::kReasonBox.x, L::kReasonBox.y, L::kReasonBox.w, L::kReasonBox.h, D::kBack, D::kEdge));
    update_tools(who);
    if (!have) {
        render_none(boxes);
        return;
    }
    const int origin = world_mission_clock();
    txt(I::kMission, brief::mission_line(g_plan, brief_theatre_name(), origin));
    txt(I::kMapNote, L"");

    // objective tabs
    for (int t = 0; t < I::kTabs; ++t) {
        const bool exists = t < static_cast<int>(g_groups.size());
        const bool sel = exists && t == g_st.group;
        const std::wstring label = exists ? picker::fit(brief::group_label(g_groups[static_cast<size_t>(t)]), L::kTabChars) : std::wstring();
        txt(I::kTabText + t, sel ? L"" : label);
        txt(I::kTabSel + t, sel ? label : L"");
        const int x = L::kTabX + L::kTabStep * t;
        if (exists && sel) {
            boxes.push_back(D::filled(x, L::kTabY, L::kTabW, L::kTabH, D::kPanel));
            boxes.push_back(D::filled(x, L::kTabY + L::kTabH - L::kTabEdgeH, L::kTabW, L::kTabEdgeH, D::kTextSelected));
        } else if (exists) {
            boxes.push_back( D::framed(x, L::kTabY, L::kTabW, L::kTabH, D::kBack, D::kEdge));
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
            clear_cells(I::flight_item(r, 0), I::kFlightItems);
            continue;
        }
        const int fi = g_flights[static_cast<size_t>(k)];
        const route::Flight& f = flight_at(fi);
        const bool sel = fi == g_st.flight;
        const int y = L::kFlightY + L::kFlightStep * r;
        boxes.push_back(D::filled(L::kFlightClickX, y + L::kSwatchDy, L::kSwatchW, L::kSwatchH, briefmap::flight_colour(static_cast<size_t>(k))));
        const std::wstring name = picker::fit(brief::detail::wide(f.name), L::kFlightNameChars);
        const brief::TimingRow& tr = trows[static_cast<size_t>(k)];
        const bool wrong = has_issue(fi, {route::Problem::Late, route::Problem::Early, route::Problem::OutsidePackage});
        txt(I::flight_item(r, I::kFlName), sel ? L"" : name);
        txt(I::flight_item(r, I::kFlNameSel), sel ? name : L"");
        txt(I::flight_item(r, I::kFlTakeoff), tr.takeoff);
        txt(I::flight_item(r, I::kFlTakeoffAmber), L"");
        txt(I::flight_item(r, I::kFlTot), !f.set_tot && !wrong ? tr.tot : L"");
        txt(I::flight_item(r, I::kFlTotAmber), f.set_tot && !wrong ? tr.tot : L"");
        txt(I::flight_item(r, I::kFlTotWarn), wrong ? tr.tot : L"");
    }

    // the performance line
    std::wstring perf;
    if (valid_flight(g_st.flight)) {
        refresh_card();
        const route::Flight& f = flight_at(g_st.flight);
        const brief::CardText ct = brief::card_text(g_card, g_unit);
        perf = picker::fit(brief::perf_line(brief::detail::wide(f.type), brief::detail::wide(picker::task_text(f.mission_type.c_str())), ct.speeds[2].value, ct.power),
                           L::kPerfChars);
    }
    txt(I::kPerf, perf);

    // the legs list
    int shown = 0;
    if (valid_flight(g_st.flight)) {
        const route::Flight& f = flight_at(g_st.flight);
        const std::vector<brief::LegRowV2> rows = brief::leg_rows(f, g_issues, g_st.flight, g_unit, origin, g_st.wp);
        const int n = static_cast<int>(rows.size());
        g_st.scroll = std::clamp(g_st.scroll, 0, brief::detail::max_scroll(n, I::kLegRows));
        shown = n;
        for (int r = 0; r < I::kLegRows; ++r) {
            const int k = g_st.scroll + r;
            if (k >= n) {
                clear_cells(I::leg_item(r, 0), I::kLegItems);
                continue;
            }
            const brief::LegRowV2& lr = rows[static_cast<size_t>(k)];
            const int y = L::kLegY + L::kLegStep * r;
            if (lr.issue)
                boxes.push_back(D::framed(L::kLegRowsBox.x + L::kRowInset, y, L::kLegRowsBox.w - 2 * L::kRowInset, L::kLegStep - L::kRowGap, D::kIssueFill, D::kIssueEdge));
            leg_cell(r, I::kLgName, I::kLgNameSel, -1, -1, picker::fit(lr.name, L::kLegNameChars), lr.colour);
            leg_cell(r, I::kLgSpeed, I::kLgSpeedSel, I::kLgSpeedAmber, -1, lr.speed, lr.speed_colour);
            leg_cell(r, I::kLgAlt, I::kLgAltSel, I::kLgAltAmber, -1, lr.alt, lr.alt_colour);
            leg_cell(r, I::kLgArrive, I::kLgArriveSel, -1, I::kLgArriveWarn, lr.arrive, lr.arrive_colour);
        }
    } else {
        for (int r = 0; r < I::kLegRows; ++r) clear_cells(I::leg_item(r, 0), I::kLegItems);
    }
    const bool scrolls = shown > I::kLegRows;
    txt(I::kUp, scrolls ? brief::kUp : L"");
    txt(I::kDown, scrolls ? brief::kDown : L"");
    txt(I::kRange, scrolls ? brief::range_text(g_st.scroll, I::kLegRows, shown) : L"");
    const route::Issue* told = shown_issue();
    const std::vector<std::wstring> reason =
        told ? brief::wrap_text(route::issue_text(g_plan, *told, g_unit, origin), L::kReasonBox.w - 2 * (L::kReasonX - L::kReasonBox.x), L::kCharPx, L::kReasonLines)
              : std::vector<std::wstring>();
    for (int i = 0; i < L::kReasonLines; ++i) txt(I::kReason + i, static_cast<size_t>(i) < reason.size() ? reason[static_cast<size_t>(i)] : L"");

    // the hint strip: the newest note or change, else how to read the screen
    std::wstring hint = !g_note.empty() && GetTickCount64() < g_note_until ? g_note : brief::banner_text(g_edits);
    if (hint.empty()) hint = L"Click a flight or a waypoint to show it on the map.";
    txt(I::kHint, picker::fit(hint, L::kHintChars));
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
    float x = 0, z = 0;
    if (!brief_map_world({L::kMap.x + L::kMap.w / 2, L::kMap.y + L::kMap.h / 2}, &x, &z)) {
        note(L"The map is not available");
        return;
    }
    route::Plan after = g_plan;
    const std::optional<size_t> at = route::add_after(after.flights[static_cast<size_t>(g_st.flight)], *anchor, x, z);
    if (!at) {
        note(L"No more waypoints");
        return;
    }
    if (submit_edit(brief::Tool::NewWp, after, *at)) {
        g_pending = {g_st.flight, *at, GetTickCount64() + 3000};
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

/// <summary>A toolbar click. A disabled tool says why on the hint strip; EDIT does nothing yet (Task 9 opens the edit box from it).</summary>
void tool_click(int i) {
    const ToolSlot& s = g_tools[i];
    if (!s.enabled) {
        if (!s.hint.empty()) note(s.hint);
        return;
    }
    switch (s.tool) {
    case brief::Tool::NewWp: if (valid_flight(g_st.flight)) tool_new_wp(); break;
    case brief::Tool::Trash: if (valid_flight(g_st.flight)) tool_trash(); break;
    case brief::Tool::Prev: g_st = brief::step_wp(g_st, g_plan, -1, L::kLegRows); break;
    case brief::Tool::Next: g_st = brief::step_wp(g_st, g_plan, 1, L::kLegRows); break;
    case brief::Tool::ZoomIn: brief_map_zoom_step(1); break;
    case brief::Tool::ZoomOut: brief_map_zoom_step(-1); break;
    default: break;
    }
}

/// <summary>A client the join screen would follow into the host's Launch goes back toward it at once (the roster's launch count
/// outlives the screens). Anyone else, a pilot already flown or not Ready, stays and reads.</summary>
bool client_launched() {
    static uint32_t told = 0;
    if (net_session_role() != NetRole::Client) return false;
    net::LobbyRosterMsg m;
    uint32_t rtt = 0;
    if (!world_lobby_roster(&m, &rtt) || !M::launch_follow_due()) return false;
    if (told != m.launch_seq) {
        told = m.launch_seq;
        LOG("brief: the host launched (Launch %u); back to the join screen", m.launch_seq & ~net::kLaunchFlying);
    }
    go_back();
    return true;
}

/// <summary>The map's flights, selection and plan issues, for the open screen.</summary>
void map_state(BriefMapState* s) {
    s->plan = &g_plan;
    s->flights = &g_flights;
    s->editable = &g_movable;
    s->selected = std::find(g_flights.begin(), g_flights.end(), g_st.flight) != g_flights.end() ? g_st.flight : -1;
    s->selected_wp = g_st.wp;
    s->overview = false;
    s->issues = &g_issues;
    s->serial = g_plan_serial;
}

brief::DragState g_dragst;
int g_drag_flight = -1;  // the flight of the drag in progress, for the cancel hint

std::string drag_callsign() { return valid_flight(g_drag_flight) ? flight_at(g_drag_flight).name : std::string("The route"); }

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
    if (!route_submit(net::RouteKind::Edit, brief::tool_summary(brief::Tool::Move, flight_at(e.flight), static_cast<size_t>(e.wp)), g_plan, *after, refusal)) {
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
        g_dragst.cancel();
        LOG("brief: the waypoint drag was cancelled by the map");
        note(brief::drag_cancel_hint(drag_callsign(), g_edits));
    }
}

void map_events() {
    BriefMapEvent e;
    while (brief_map_poll(&e)) {
        if (e.kind == BriefMapEvent::Kind::DragEnd) {
            drag_drop(e);
            continue;
        }
        if (!valid_flight(e.flight) || std::find(g_flights.begin(), g_flights.end(), e.flight) == g_flights.end()) continue;
        if (e.flight != g_st.flight) select_flight(e.flight);
        if (e.kind == BriefMapEvent::Kind::PickWaypoint && e.wp >= 0) select_leg(e.wp);
        g_dirty = true;
    }
}

}  // namespace

void brief_screen_open() {
    g_open = true;
    g_popup_up = false;
    g_dirty = true;
    g_next = 0;
    g_card_key = CardKey{};
    g_flight_top = 0;
    g_pending = Pending{};
    g_dragst.cancel();
    for (ToolSlot& s : g_tools) s.on = -1;
    lobby_briefing_opened();  // the roster shows "In briefing"; the host and join screens' init closes it again
    brief_deco_open();
    brief_map_open(L::kMap.x, L::kMap.y, L::kMap.w, L::kMap.h, I::kMapNote);
    LOG("lobby: brief screen opened");
}

void brief_screen_activate(bool on_top) {
    if (!g_open) return;
    g_popup_up = !on_top;
    if (on_top) {
        // Back from the popup: the menu system restored the items' enabled flags, so the toolbar is set again, and the plan is read afresh.
        for (ToolSlot& s : g_tools) s.on = -1;
        g_dirty = true;
        g_next = 0;
    }
    LOG("brief: the edit popup %s", on_top ? "closed" : "opened");
}

void brief_popup_open() {
    g_popup_open = true;
    LOG("brief: popup screen opened");
}

void brief_popup_frame() {}

void brief_popup_event(const int* ev) {
    if (!g_popup_open) return;
    if (ev[0] == 1 && ev[2] == 1 && (ev[3] & 0xf) != 0) M::close_popup();  // Esc: as CLOSE
}

void brief_popup_click(int item) {
    if (!g_popup_open) return;
    // ACCEPT applies the fields in Task 9c; until then both buttons just close.
    if (item == brief_item::popup::kClose || item == brief_item::popup::kAccept) M::close_popup();
}

void brief_popup_close() {
    if (g_popup_open) LOG("brief: popup screen closed");
    g_popup_open = false;
}

void brief_screen_close() {
    g_open = false;
    brief_map_close();
    brief_deco_close();
    LOG("lobby: brief screen closed");
}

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
    brief_map_event(ev);
    // A disabled button may swallow its click: its reason is told from the release over it.
    if (ev[0] == 3 && ev[2] == 0 && (ev[3] & 0xf) == 0) {
        const int item = M::pointer_item();
        if (item >= I::kNewWp && item <= I::kZoomOut && !g_tools[item - I::kNewWp].enabled) tool_click(item - I::kNewWp);
    }
}

void brief_screen_frame() {
    if (!g_open || g_popup_up) return;
    if (client_launched()) return;
    const ULONGLONG now = GetTickCount64();
    static M::Who who;
    static bool have = false;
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

void brief_screen_click(int item) {
    if (!g_open) return;
    if (item == I::kBack) {
        go_back();
    } else if (item == I::kReady) {
        if (M::who().host) {
            go_back();
        } else {
            std::wstring msg;
            M::toggle_ready(&msg);
            note(msg);
        }
    } else if (item >= I::kTab && item < I::kTab + I::kTabs) {
        select_group(item - I::kTab);
    } else if (item >= I::kNewWp && item <= I::kZoomOut) {
        tool_click(item - I::kNewWp);
    } else if (item == I::kUp || item == I::kDown) {
        if (valid_flight(g_st.flight)) {
            const int n = static_cast<int>(flight_at(g_st.flight).wps.size());
            g_st.scroll = std::clamp(g_st.scroll + (item == I::kDown ? 1 : -1), 0, brief::detail::max_scroll(n, I::kLegRows));
        }
    } else {
        for (int r = 0; r < I::kFlightRows; ++r)
            if (item == I::flight_item(r, I::kFlBtn)) {
                const size_t k = static_cast<size_t>(g_flight_top + r);
                if (k < g_flights.size()) select_flight(g_flights[k]);
            }
        for (int r = 0; r < I::kLegRows; ++r)
            if (item == I::leg_item(r, I::kLgBtn) && valid_flight(g_st.flight)) {
                const int k = g_st.scroll + r;
                if (k < static_cast<int>(flight_at(g_st.flight).wps.size())) select_leg(k);
            }
    }
    g_dirty = true;
}

}  // namespace LazyWorks::SF2Patch::hooks
