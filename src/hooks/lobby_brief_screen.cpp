// The lobby's brief screen (LazyLobbyBriefScreen): package timing per objective, the selected flight's legs and their
// edit, the performance card, the absorb prompt and the change log. Its pure texts are lobby_brief.h; the menu access is
// lobby_screen.cpp's (lobby_menu.h); the map in its rectangle is brief_map.cpp's. See lazy-sf2-recon: recon-notes §36, §39.
//
// Menu thread only: the menu system calls the screen's handler there, and every route and loadout read is menu-thread.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "hooks/hooks.h"
#include "hooks/lobby_brief.h"
#include "hooks/lobby_menu.h"
#include "hooks/lobby_splice.h"
#include "hooks/perf_data.h"
#include "hooks/route_absorb.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace M = lobby_menu;
namespace I = brief_item;
namespace L = brief_layout;
using Row = picker::ListRow;

enum class Tab { Timing, Legs, Log };

/// <summary>The absorb prompt: the plan the change was made against, the plan right after it, and the four choices.</summary>
struct Prompt {
    bool open = false;
    route::Plan before, edited;
    int flight = -1;
    std::vector<route::Option> opts;
    int chosen = -1;
};

bool g_open = false;
Prompt g_prompt;
Tab g_tab = Tab::Timing;
int g_area = 0;
int g_flight = -1;  // the selected flight (plan index)
int g_leg = -1;     // the selected waypoint of it (Legs tab)
int g_log = -1;     // the selected change (index in g_edits)
int g_unit = 0;
route::Plan g_plan, g_before;
bool g_have_before = false;
std::vector<net::RouteEdit> g_edits;
std::vector<int> g_flights;  // the plan indexes the timing table lists
std::wstring g_note;         // a line for the banner: what was refused, what was sent
ULONGLONG g_note_until = 0;
std::vector<Row> g_listed;
Tab g_listed_tab = Tab::Timing;
bool g_listed_valid = false;
int g_sel = -1;  // the list's selected row as of our last look
int g_fields_leg = -2, g_fields_flight = -2;
ULONGLONG g_next = 0;
bool g_dirty = true;
uint32_t g_plan_serial = 0;  // counts the times refresh() read the plan again, for the map
perf::Card g_card;
struct CardKey {
    int flight = -1;
    std::string type;
    bool known = false;
    std::vector<net::LoadoutStation> stations;
} g_card_key;

std::wstring from_utf8(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n, 0)), L' ');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring trim(std::wstring s) {
    const size_t a = s.find_first_not_of(L" \t");
    const size_t b = s.find_last_not_of(L" \t");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

/// <summary>ASCII text of a typed field; any other character becomes '?', which no number parser takes.</summary>
std::string narrow(const std::wstring& w) {
    std::string s;
    for (const wchar_t c : w) s.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return s;
}

int display_unit() {
    int v = 0;
    return game_option_int(L"GameplayOptions", L"DisplayUnit", &v) ? v : 0;
}

/// <summary>The type's speed limits for options(); a type whose data cannot be read refuses nothing (said once).</summary>
route::Limits limits_for(const std::string& type) {
    static std::set<std::string> said;
    const std::optional<perf::Aircraft> a = perf::load_aircraft(type);
    if (!a) {
        if (said.insert(type).second) LOG("brief: no speed limits for %s (its data cannot be read); no speed is refused", type.c_str());
        return {0.0f, 1e9f, 1e9f};
    }
    auto or_else = [](float v, float def) { return std::isfinite(v) ? v : def; };
    return {or_else(a->stall, 0.0f), or_else(a->max_sl, 1e9f), or_else(a->mach_limit, 1e9f)};
}

void note(const std::wstring& text) {
    g_note = text;
    g_note_until = GetTickCount64() + 8000;
    g_dirty = true;
}

bool in_list(int flight) { return std::find(g_flights.begin(), g_flights.end(), flight) != g_flights.end(); }

bool editable(const M::Who& who, int flight) { return brief::can_edit(who.host, who.you, who.seats, flight); }

/// <summary>The row of `rows` whose payload is id, else -1.</summary>
int row_of(const std::vector<Row>& rows, int id) {
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].flight == id) return static_cast<int>(i);
    return -1;
}

void set_tab_heads() {
    static const wchar_t* const kHeads[3][L::kColumns] = {{L"Flight", L"Take-off", L"Hold", L"TOT", L"Check"},
                                                          {L"Leg", L"Speed", L"Altitude", L"Source", L"Last change"},
                                                          {L"#", L"Pilot", L"Kind", L"Change", L" "}};
    for (int c = 0; c < L::kColumns; ++c) M::set_text(I::kColHead + c, kHeads[static_cast<int>(g_tab)][c]);
}

/// <summary>The card of the selected flight: its type's data and the stores of its lead aircraft this PC holds. Computed again
/// only when one of those changed.</summary>
void refresh_card() {
    if (g_flight < 0) {
        g_card = perf::Card{};
        g_card_key = CardKey{};
        return;
    }
    CardKey k;
    k.flight = g_flight;
    k.type = g_plan.flights[static_cast<size_t>(g_flight)].type;
    k.known = loadout_flight_stations(g_flight, &k.stations);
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

void render_card() {
    const std::vector<std::string> lines = brief::card_lines(g_card, g_unit);
    const bool over = g_card.over;
    M::set_text(I::kCardTitle, g_flight >= 0 ? (L"Performance: " + picker::wide(g_plan.flights[static_cast<size_t>(g_flight)].name)).c_str() : L" ");
    for (int i = 0; i < L::kCardLines; ++i) {
        const bool power = i == L::kCardLines - 1;
        M::set_text(I::kCard + i, g_flight < 0 || (power && over) ? L" " : from_utf8(lines[static_cast<size_t>(i)]).c_str());
    }
    M::set_text(I::kCardOver, g_flight >= 0 && over ? from_utf8(lines.back()).c_str() : L" ");
}

void fill_fields() {
    if (g_fields_leg == g_leg && g_fields_flight == g_flight) return;
    g_fields_leg = g_leg;
    g_fields_flight = g_flight;
    if (g_flight < 0 || g_leg < 0 || static_cast<size_t>(g_leg) >= g_plan.flights[static_cast<size_t>(g_flight)].wps.size()) {
        M::set_edit(I::kSpeedEdit, L"");
        M::set_edit(I::kAltEdit, L"");
        return;
    }
    const route::Waypoint& w = g_plan.flights[static_cast<size_t>(g_flight)].wps[static_cast<size_t>(g_leg)];
    M::set_edit(I::kSpeedEdit, w.speed_tas > 0 ? picker::wide(route::fmt_speed(route::ias_from_tas(w.speed_tas, w.alt), g_unit)).c_str() : L"");
    M::set_edit(I::kAltEdit, picker::wide(route::fmt_alt(w.alt, g_unit)).c_str());
}

void render_list() {
    std::vector<Row> rows;
    int id = -1;
    if (g_tab == Tab::Timing) {
        rows = brief::timing_rows(g_plan, g_flights, g_have_before ? &g_before : nullptr, g_unit, world_mission_clock());
        id = g_flight;
    } else if (g_tab == Tab::Legs) {
        if (g_flight >= 0) rows = brief::leg_rows(g_plan.flights[static_cast<size_t>(g_flight)], g_have_before ? &g_before.flights[static_cast<size_t>(g_flight)] : nullptr, g_unit);
        id = g_leg;
    } else {
        rows = brief::log_rows(g_edits);
        id = g_log;
    }
    const int want = row_of(rows, id);
    const bool same = g_listed_valid && g_listed_tab == g_tab && rows == g_listed;
    if (!same) {
        if (!M::list_fill(I::kList, rows, g_listed_valid && g_listed_tab == g_tab, want, L::kListRows)) return;
        g_listed = rows;
        g_listed_tab = g_tab;
        g_listed_valid = true;
        g_sel = want;
    } else if (want != g_sel) {
        M::list_select(I::kList, want);
        g_sel = want;
    }
}

void render_prompt() {
    const bool open = g_prompt.open;
    M::set_text(I::kPromptTitle, open ? L"Absorb the change with:" : L" ");
    std::vector<std::string> lines;
    if (open) lines = brief::option_lines(g_prompt.opts);
    for (int i = 0; i < L::kOptions; ++i) {
        const bool have = open && static_cast<size_t>(i) < lines.size();
        const bool allowed = have && g_prompt.opts[static_cast<size_t>(i)].allowed;
        const std::wstring text = have ? (g_prompt.chosen == i ? L"> " : L"") + picker::wide(lines[static_cast<size_t>(i)]) : std::wstring(L" ");
        M::set_text(I::kReason + i, allowed ? text.c_str() : L" ");
        M::set_text(I::kGrey + i, have && !allowed ? text.c_str() : L" ");
    }
}

void render_banner(const M::Who& who) {
    std::wstring banner;
    if (g_prompt.open) {
        const std::string warn = brief::prompt_warning(g_prompt.opts);
        banner = warn.empty() ? L"Choose what takes up the time change, then press Apply." : picker::wide(warn);
    } else if (!g_note.empty() && GetTickCount64() < g_note_until) {
        banner = g_note;
    } else {
        banner = brief::banner_text(g_edits);
    }
    M::set_text(I::kBanner, picker::fit(banner, 118).c_str());
    std::wstring hint = L" ";
    if (g_flight >= 0) {
        if (!editable(who, g_flight)) hint = L"Only the lead or host edits.";
        else if (g_leg < 1) hint = L"Pick a leg on the Legs tab.";
        else hint = L"Leg " + std::to_wstring(g_leg + 1) + L" of " + picker::wide(g_plan.flights[static_cast<size_t>(g_flight)].name);
    }
    M::set_text(I::kNote, picker::fit(hint, 29).c_str());
}

void clear_all() {
    M::set_text(I::kArea, L"No objective");
    M::set_text(I::kBanner, L"No shared mission yet: the host shares one first.");
    M::set_text(I::kCardTitle, L" ");
    for (int i = 0; i < L::kCardLines; ++i) M::set_text(I::kCard + i, L" ");
    M::set_text(I::kCardOver, L" ");
    M::set_text(I::kNote, L" ");
    set_tab_heads();
    if (g_listed_valid || !g_listed.empty()) {
        M::list_fill(I::kList, {}, false, -1, L::kListRows);
        g_listed.clear();
        g_listed_valid = false;
    }
    render_prompt();
}

void refresh() {
    g_dirty = false;
    g_unit = display_unit();
    g_plan = route_current_plan();
    if (g_plan.flights.empty()) {
        g_flights.clear();
        g_flight = -1;
        clear_all();
        return;
    }
    route_entries(&g_edits);
    g_have_before = route_plan_before_newest(&g_before) && g_before.flights.size() == g_plan.flights.size();
    if (g_prompt.open && !brief::same_plan(g_prompt.before, g_plan)) {
        g_prompt = Prompt{};
        LOG("brief: the plan changed under the absorb prompt; it is closed");
        note(L"The plan changed. Check it and try again.");
    }
    if (std::string refusal; route_poll_refusal(&refusal)) {
        LOG("brief: the host refused this pilot's change: %s", refusal.c_str());
        note(picker::wide(refusal));
    }
    const std::vector<std::string> areas = brief::areas(g_plan);
    if (areas.empty()) {
        g_flights.clear();
        g_flight = -1;
        clear_all();
        M::set_text(I::kBanner, L"No friendly flight has an objective in this mission.");
        return;
    }
    g_area = std::clamp(g_area, 0, static_cast<int>(areas.size()) - 1);
    g_flights = brief::area_flights(g_plan, areas[static_cast<size_t>(g_area)]);
    const M::Who who = M::who();
    if (!in_list(g_flight)) {
        const int own = who.you >= 0 ? who.you / net::kSeatMembers : -1;
        g_flight = in_list(own) ? own : g_flights.empty() ? -1 : g_flights[0];
        g_leg = -1;
    }
    if (g_flight >= 0 && g_leg >= static_cast<int>(g_plan.flights[static_cast<size_t>(g_flight)].wps.size())) g_leg = -1;
    M::set_text(I::kArea, picker::fit(L"Objective: " + picker::wide(areas[static_cast<size_t>(g_area)]) + L"  (" + std::to_wstring(g_area + 1) + L" of " +
                                          std::to_wstring(areas.size()) + L")", 38).c_str());
    set_tab_heads();
    refresh_card();
    render_card();
    fill_fields();
    render_list();
    render_prompt();
    render_banner(who);
}

/// <summary>Every frame: the list's selection, polled (no event message is used). A flight row picks the flight, a leg row the
/// leg to edit, a log row the change an Undo takes back.</summary>
void poll_list() {
    const int sel = M::list_selected(I::kList);
    if (sel == g_sel) return;
    g_sel = sel;
    if (sel < 0 || static_cast<size_t>(sel) >= g_listed.size()) return;
    const int id = g_listed[static_cast<size_t>(sel)].flight;
    if (g_tab == Tab::Timing) {
        if (id != g_flight) LOG("brief: flight %d picked", id);
        g_flight = id;
        g_leg = -1;
    } else if (g_tab == Tab::Legs) {
        g_leg = id;
    } else {
        g_log = id;
    }
    g_dirty = true;
}

void close_prompt() {
    g_prompt = Prompt{};
    g_dirty = true;
}

void do_change() {
    const M::Who who = M::who();
    if (g_flight < 0) return;
    if (!editable(who, g_flight)) {
        note(L"Only the flight's lead or the host can change its route.");
        return;
    }
    const route::Flight& f = g_plan.flights[static_cast<size_t>(g_flight)];
    if (g_leg < 1 || static_cast<size_t>(g_leg) >= f.wps.size()) {
        note(L"Pick a leg on the Legs tab first (the first point has no leg).");
        return;
    }
    const route::Waypoint& w = f.wps[static_cast<size_t>(g_leg)];
    const std::wstring speed_now = w.speed_tas > 0 ? picker::wide(route::fmt_speed(route::ias_from_tas(w.speed_tas, w.alt), g_unit)) : L"";
    const std::wstring alt_now = picker::wide(route::fmt_alt(w.alt, g_unit));
    const std::wstring st = trim(M::edit_text(I::kSpeedEdit)), at = trim(M::edit_text(I::kAltEdit));
    std::optional<float> ias, alt;
    if (!st.empty() && st != speed_now) {
        ias = route::parse_speed(narrow(st), g_unit);
        if (!ias) {
            note(g_unit == 0 ? L"Type the speed in knots, for example 450 kt." : L"Type the speed in km/h, for example 830 km/h.");
            return;
        }
    }
    if (!at.empty() && at != alt_now) {
        alt = brief::parse_alt(narrow(at), g_unit);
        if (!alt) {
            note(g_unit == 0 ? L"Type the altitude in feet, for example 5000 ft." : L"Type the altitude in metres, for example 1500 m.");
            return;
        }
    }
    if (!ias && !alt) {
        note(L"Nothing to change: type a new speed or altitude first.");
        return;
    }
    route::Plan edited = g_plan;
    edited.flights[static_cast<size_t>(g_flight)] = brief::edit_leg(f, static_cast<size_t>(g_leg), ias, alt);
    if (ias) {
        brief_open_prompt(edited, g_flight);
        return;
    }
    std::string refusal;  // an altitude alone moves no time: nothing to absorb
    const std::string summary = brief::leg_summary(f, edited.flights[static_cast<size_t>(g_flight)], g_unit);
    if (route_submit(net::RouteKind::Edit, summary, g_plan, edited, refusal)) {
        LOG("brief: change sent by %s: %s", who.host ? "the host" : "a pilot", summary.c_str());
        note(L"Change sent.");
    } else {
        note(picker::wide(refusal));
    }
}

void do_apply() {
    if (!g_prompt.open) {
        note(L"Nothing to apply: change a leg first.");
        return;
    }
    if (!editable(M::who(), g_prompt.flight)) {  // the prompt can be opened from a map too
        LOG("brief: Apply refused: this pilot does not lead flight %d", g_prompt.flight);
        close_prompt();
        note(L"Only the flight's lead or the host can change its route.");
        return;
    }
    if (g_prompt.chosen < 0) {
        note(L"Choose what takes up the time change first.");
        return;
    }
    const route::Absorb what = g_prompt.opts[static_cast<size_t>(g_prompt.chosen)].what;
    const route::Plan after = route::apply(g_prompt.before, g_prompt.edited, g_prompt.flight, what);
    const std::string summary =
        brief::change_summary(g_prompt.before.flights[static_cast<size_t>(g_prompt.flight)], g_prompt.edited.flights[static_cast<size_t>(g_prompt.flight)], what, g_unit);
    std::string refusal;
    if (route_submit(net::RouteKind::Edit, summary, g_prompt.before, after, refusal)) {
        LOG("brief: change sent by %s: %s", M::who().host ? "the host" : "a pilot", summary.c_str());
        note(L"Change sent.");
    } else {
        LOG("brief: change not taken: %s", refusal.c_str());
        note(picker::wide(refusal));
    }
    close_prompt();
}

void do_undo() {
    const M::Who who = M::who();
    if (!who.host) {
        note(L"Only the host can undo a change.");
        return;
    }
    if (g_tab != Tab::Log || g_log < 0 || static_cast<size_t>(g_log) >= g_edits.size()) {
        note(L"Pick a change on the Change log tab first.");
        return;
    }
    const uint32_t seq = g_edits[static_cast<size_t>(g_log)].seq;
    std::string refusal;
    if (route_undo(seq, "Undo of #" + std::to_string(seq), refusal)) {
        LOG("brief: the host undid change #%u", seq);
        note(L"Change #" + std::to_wstring(seq) + L" undone.");
    } else {
        note(picker::wide(refusal));
    }
}

/// <summary>A client the join screen would follow into the host's Launch goes back to it at once (its frame follows; it keys on
/// the roster's launch count, which outlives the screens). Anyone else, a pilot already flown or not Ready, stays and reads.</summary>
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
    M::set_text(I::kBanner, L"The host has launched.");
    M::post(M::kCmdGoTo, I::kReturnJoin);
    return true;
}

void set_tab(Tab t) {
    if (t == g_tab) return;
    g_tab = t;
    g_listed_valid = false;
    g_dirty = true;
}

}  // namespace

void brief_open_prompt(const route::Plan& edited, int flight) {
    const route::Plan before = route_current_plan();
    if (flight < 0 || static_cast<size_t>(flight) >= before.flights.size() || edited.flights.size() != before.flights.size()) {
        LOG("brief: absorb prompt refused: no flight %d in the plan", flight);
        return;
    }
    g_unit = display_unit();
    g_prompt = Prompt{};
    g_prompt.open = true;
    g_prompt.before = before;
    g_prompt.edited = edited;
    g_prompt.flight = flight;
    g_prompt.opts = route::options(before, edited, flight, limits_for, g_unit);
    int allowed = 0;
    for (const route::Option& o : g_prompt.opts) allowed += o.allowed ? 1 : 0;
    LOG("brief: absorb prompt for flight %d (%s): %d of 4 choices open", flight, before.flights[static_cast<size_t>(flight)].name.c_str(), allowed);
    g_dirty = true;
    g_next = 0;
}

void brief_screen_open() {
    g_open = true;
    g_next = 0;
    g_dirty = true;
    g_listed_valid = false;
    g_sel = -1;
    g_fields_leg = g_fields_flight = -2;
    g_card_key = CardKey{};
    g_leg = -1;
    LOG("lobby: brief screen opened");
    brief_map_open(L::kMapX, L::kMapY, L::kMapW, L::kMapH);
}

void brief_screen_close() {
    g_open = false;
    g_listed_valid = false;
    brief_map_close();
}

void brief_screen_event(const int* ev) {
    if (g_open) brief_map_event(ev);
}

void brief_screen_frame() {
    if (!g_open) return;
    if (client_launched()) return;
    poll_list();
    const ULONGLONG now = GetTickCount64();
    if (g_dirty || now >= g_next) {
        g_next = now + 500;
        refresh();
        ++g_plan_serial;
    }
    BriefMapState map;
    map.plan = &g_plan;
    map.flights = &g_flights;
    map.selected = g_flight;
    map.serial = g_plan_serial;
    brief_map_frame(map);
}

void brief_screen_click(int item) {
    if (item == I::kBack) {
        LOG("lobby: brief screen: Back");
        M::post(M::kCmdGoTo, net_session_role() == NetRole::Host ? I::kReturnHost : I::kReturnJoin);
        return;
    }
    if (item == I::kPrev || item == I::kNext) {
        const int n = static_cast<int>(brief::areas(g_plan).size());
        if (n > 0) g_area = (g_area + (item == I::kNext ? 1 : n - 1)) % n;
        g_flight = -1;
        g_leg = -1;
        g_listed_valid = false;
        close_prompt();
        LOG("brief: objective %d of %d", g_area + 1, n);
    } else if (item == I::kZoomIn || item == I::kZoomOut) {
        brief_map_zoom_step(item == I::kZoomIn ? 1 : -1);
    } else if (item == I::kTabTiming) {
        set_tab(Tab::Timing);
    } else if (item == I::kTabLegs) {
        set_tab(Tab::Legs);
    } else if (item == I::kTabLog) {
        set_tab(Tab::Log);
    } else if (item == I::kChange) {
        do_change();
    } else if (item == I::kUndo) {
        do_undo();
    } else if (item >= I::kOption && item < I::kOption + L::kOptions) {
        const size_t i = static_cast<size_t>(item - I::kOption);
        if (!g_prompt.open) note(L"Change a leg first: the choices appear then.");
        else if (!g_prompt.opts[i].allowed) note(picker::wide(g_prompt.opts[i].reason));
        else g_prompt.chosen = static_cast<int>(i);
    } else if (item == I::kApply) {
        do_apply();
    } else if (item == I::kCancel) {
        if (g_prompt.open) LOG("brief: the change is dropped");
        close_prompt();
    }
    g_dirty = true;
}

}  // namespace LazyWorks::SF2Patch::hooks
