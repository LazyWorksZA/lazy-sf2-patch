// The lobby's brief screens, one menu code for the four (see lobby_splice.h): the overview of an objective's package timing
// (board 12), one flight's route editor (16), the prompt that asks what absorbs a change (17) and the lobby's changes (18).
// Their pure texts are lobby_brief.h and the flat shapes deco (brief_deco.h); the menu access is lobby_screen.cpp's
// (lobby_menu.h); the map is brief_map.cpp's. See lazy-sf2-recon: recon-notes §36, §39, §41.
//
// Menu thread only: the menu system calls the screen's handler there, and every route and loadout read is menu-thread. The
// module is pinned, so the globals below outlive a screen: the selection and the open prompt carry from one screen to the next.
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
namespace B = brief_item;
namespace D = deco;
using Kind = BriefScreen;

/// <summary>The absorb prompt: the plan the change was made against, the plan right after it, and the four choices.</summary>
struct Prompt {
    bool open = false, dragged = false;
    route::Plan before, edited;
    int flight = -1;
    std::string what;
    std::vector<route::Option> opts;
    brief::AbsorbText text;
    int chosen = -1;
};

bool g_open = false;
Kind g_kind = Kind::Overview;
Prompt g_prompt;
int g_group = 0;
int g_flight = -1;       // the selected flight (plan index; -1: none), shared by the list, the table and the map
int g_edit_flight = -1;  // the flight the route editor shows
int g_leg = -1;          // the selected waypoint of it
int g_scroll = 0, g_leg_scroll = 0;
int g_log = -1;  // the selected change (index in g_edits)
int g_unit = 0;
route::Plan g_plan, g_before;
bool g_have_before = false;
std::vector<net::RouteEdit> g_edits;
std::vector<brief::Group> g_groups;
std::vector<int> g_flights;  // the plan indexes of the shown group (or the one flight of the editor)
std::vector<int> g_movable;  // the flights of them this pilot may drag
std::wstring g_note;
ULONGLONG g_note_until = 0;
std::vector<picker::ListRow> g_listed;
bool g_listed_valid = false;
int g_sel = -1;
int g_fields_leg = -2, g_fields_flight = -2;
ULONGLONG g_next = 0;
bool g_dirty = true;
uint32_t g_plan_serial = 0;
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

void txt(int item, const std::wstring& text) { M::set_text(item, text.empty() ? L" " : text.c_str()); }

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
bool valid_flight(int f) { return f >= 0 && static_cast<size_t>(f) < g_plan.flights.size(); }
bool editable(const M::Who& who, int flight) { return brief::can_edit(who.host, who.you, who.seats, flight); }
const route::Flight& flight_at(int f) { return g_plan.flights[static_cast<size_t>(f)]; }

int goto_item(const char* which) {
    const bool host = net_session_role() == NetRole::Host;
    const std::string w = which;
    if (g_kind == Kind::Overview) {
        if (w == "back") return host ? B::ov::kToHost : B::ov::kToJoin;
        if (w == "route") return B::ov::kToRoute;
        return B::ov::kToChanges;
    }
    if (g_kind == Kind::Changes) return w == "back" ? (host ? B::ch::kToHost : B::ch::kToJoin) : B::ch::kToOverview;
    if (g_kind == Kind::Route) return w == "absorb" ? B::rt::kToAbsorb : B::rt::kToOverview;
    return B::ab::kToRoute;
}

void go(const char* which) { M::post(M::kCmdGoTo, goto_item(which)); }

// ---- the performance card of the edited flight ----

void refresh_card() {
    if (!valid_flight(g_edit_flight)) {
        g_card = perf::Card{};
        g_card_key = CardKey{};
        return;
    }
    CardKey k;
    k.flight = g_edit_flight;
    k.type = flight_at(g_edit_flight).type;
    k.known = loadout_flight_stations(g_edit_flight, &k.stations);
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

// ---- reading the plan ----

/// <summary>Reads the plan, the log and the groups again; false when there is nothing to show.</summary>
bool refresh_data() {
    g_dirty = false;
    g_unit = display_unit();
    g_plan = route_current_plan();
    route_entries(&g_edits);
    g_have_before = !g_plan.flights.empty() && route_plan_before_newest(&g_before) && g_before.flights.size() == g_plan.flights.size();
    if (g_prompt.open && !brief::same_plan(g_prompt.before, g_plan)) {
        g_prompt = Prompt{};
        LOG("brief: the plan changed under the absorb prompt; it is closed");
        note(L"The plan changed. Check it and try again.");
    }
    if (std::string refusal; route_poll_refusal(&refusal)) {
        LOG("brief: the host refused this pilot's change: %s", refusal.c_str());
        note(picker::wide(refusal));
    }
    g_groups = brief::groups(g_plan);
    if (g_plan.flights.empty() || g_groups.empty()) {
        g_flights.clear();
        g_movable.clear();
        g_flight = -1;
        return false;
    }
    g_group = std::clamp(g_group, 0, static_cast<int>(g_groups.size()) - 1);
    if (!valid_flight(g_edit_flight)) g_edit_flight = -1;
    return true;
}

// ---- drawing the flat shapes ----

void button_box(std::vector<D::Box>& b, int x, int y, int w, int h, bool on = false) {
    b.push_back(on ? D::framed(x, y, w, h, D::kAmberFill, D::kAmber) : D::framed(x, y, w, h, D::kTab, D::kEdge));
}

/// <summary>The bottom row's boxes: Back at the left, then an optional middle box and the right button.</summary>
void bottom_boxes(std::vector<D::Box>& b, int mid_w, int right_w, bool right_on) {
    const int y = brief_layout::kBottomY - 22;
    button_box(b, brief_layout::kBackX - 8, y, 140, 44);
    if (mid_w) button_box(b, brief_layout::ov::kChangesX - mid_w / 2, y, mid_w, 44);
    if (right_w) button_box(b, brief_layout::kRightX + 8 - right_w, y, right_w, 44, right_on);
}

void panel(std::vector<D::Box>& b, int x, int y, int w, int h) { b.push_back(D::framed(x, y, w, h, D::kPanel, D::kEdge)); }
void rule(std::vector<D::Box>& b, int x, int y, int w) { b.push_back(D::filled(x, y, w, 1, D::kEdge)); }

void clear_cells(int first, int count) {
    for (int i = 0; i < count; ++i) txt(first + i, L"");
}

// ---- board 12: the overview ----

std::wstring ready_label(const M::Who& who) { return who.host ? L"Done" : who.ready ? L"Ready (on)" : L"Ready"; }

void render_overview(const M::Who& who, bool have) {
    namespace L = brief_layout::ov;
    namespace I = B::ov;
    std::vector<D::Box> boxes;
    const int origin = world_mission_clock();
    txt(I::kTitle, L"Lobby brief");
    txt(I::kReadyLabel, ready_label(who));
    txt(I::kChangesLabel, L"Changes (" + std::to_wstring(g_edits.size()) + L")");
    bottom_boxes(boxes, 190, 160, !who.host && who.ready);
    boxes.push_back(D::outlined(L::kMapX - 1, L::kMapY - 1, L::kMapW + 2, L::kMapH + 2, D::kEdge));
    if (!have) {
        txt(I::kMission, L"");
        for (int t = 0; t < I::kTabs; ++t) {
            txt(I::kTabText + t, L"");
            txt(I::kTabSel + t, L"");
        }
        for (int i = 0; i < 2; ++i) txt(I::kNoteHead + i, L"");
        for (int r = 0; r < I::kRows; ++r) {
            txt(I::kFlightName + r, L"");
            txt(I::kFlightDetail + r, L"");
            clear_cells(I::row_item(r, I::kName), 10);
        }
        txt(I::kNote, g_plan.flights.empty() ? L"No shared mission yet: the host shares one first." : L"No friendly flight has an objective in this mission.");
        txt(I::kNote + 1, L"");
        brief_deco_set(boxes);
        return;
    }
    const brief::Group& grp = g_groups[static_cast<size_t>(g_group)];
    txt(I::kMission, brief::mission_line(g_plan, brief_theatre_name(), origin));
    for (int t = 0; t < I::kTabs; ++t) {
        const int x = L::kTabX + L::kTabStep * t;
        const bool exists = t < static_cast<int>(g_groups.size());
        const bool sel = t == g_group;
        const std::wstring label = exists ? picker::fit(brief::group_label(g_groups[static_cast<size_t>(t)]), L::kTabChars) : std::wstring();
        txt(I::kTabText + t, sel ? L"" : label);
        txt(I::kTabSel + t, sel ? label : L"");
        if (exists) boxes.push_back(sel ? D::framed(x, L::kTabY, L::kTabW, L::kTabH, D::kAmberFill, D::kAmber) : D::framed(x, L::kTabY, L::kTabW, L::kTabH, D::kTab, D::kEdge));
    }
    const std::vector<std::wstring> notes = brief::group_note(grp);
    for (int i = 0; i < 2; ++i) txt(I::kNoteHead + i, static_cast<size_t>(i) < notes.size() ? notes[static_cast<size_t>(i)] : L"");

    const std::vector<std::wstring>& names = who.names;
    const std::vector<brief::FlightRow> frows = brief::flight_rows(g_plan, grp.flights, who.seats, names);
    const std::vector<brief::TimingRow> trows = brief::timing_table(g_plan, grp.flights, g_have_before ? &g_before : nullptr, g_unit, origin);
    const int total = static_cast<int>(frows.size());
    g_scroll = std::clamp(g_scroll, 0, std::max(0, total - I::kRows));
    boxes.push_back(D::framed(L::kTblX, L::kTblY, L::kTblW, L::kTblH, D::kPanel, D::kEdge));
    rule(boxes, L::kTblX, L::kRuleY, L::kTblW);
    for (int r = 0; r < I::kRows; ++r) {
        const int k = g_scroll + r;
        const int fy = L::kFlightY + L::kFlightStep * r;
        const int ty = L::kRowY + L::kRowStep * r;
        if (k >= total) {
            txt(I::kFlightName + r, L"");
            txt(I::kFlightDetail + r, L"");
            clear_cells(I::row_item(r, I::kName), 10);
            continue;
        }
        const int fi = frows[static_cast<size_t>(k)].flight;
        const bool sel = fi == g_flight;
        boxes.push_back(sel ? D::framed(L::kColX, fy, L::kColW, L::kFlightH, D::kAmberFill, D::kAmber) : D::framed(L::kColX, fy, L::kColW, L::kFlightH, D::kPanel, D::kEdge));
        boxes.push_back(D::filled(L::kColX + L::kSwatchDx, fy + L::kSwatchDy, L::kSwatchW, L::kSwatchH, briefmap::flight_colour(static_cast<size_t>(k))));
        txt(I::kFlightName + r, frows[static_cast<size_t>(k)].name);
        txt(I::kFlightDetail + r, frows[static_cast<size_t>(k)].detail);
        if (sel) boxes.push_back(D::framed(L::kTblX + 4, ty - 2, L::kTblW - 8, L::kRowStep - 2, D::kAmberFill, D::kAmber));
        const brief::TimingRow& tr = trows[static_cast<size_t>(k)];
        txt(I::row_item(r, I::kName), tr.name);
        txt(I::row_item(r, I::kTakeoff), tr.takeoff);
        txt(I::row_item(r, I::kCruise), tr.cruise);
        txt(I::row_item(r, I::kHold), tr.hold);
        txt(I::row_item(r, I::kTot), tr.tot);
        txt(I::row_item(r, I::kCheckGood), tr.kind == brief::Check::Good ? tr.check : L"");
        txt(I::row_item(r, I::kCheckMuted), tr.kind == brief::Check::Muted || tr.kind == brief::Check::None ? tr.check : L"");
        txt(I::row_item(r, I::kCheckWarn), tr.kind == brief::Check::Warn ? tr.check : L"");
        const bool can = editable(who, fi);
        const bool human = !brief::lead_name(who.seats, names, fi).empty();
        txt(I::row_item(r, I::kEditLabel), can ? L"Edit\u2026" : L"");
        txt(I::row_item(r, I::kEditMuted), !can && !human ? L"AI: host" : L"");
        if (can) button_box(boxes, L::kColEdit - 8, ty - 3, 80, L::kRowStep - 2);
    }
    // the flights of the group coloured as the map colours them
    txt(I::kUp, total > I::kRows ? L"\u25B2" : L"");
    txt(I::kDown, total > I::kRows ? L"\u25BC" : L"");
    std::wstring line0 = brief::banner_text(g_edits);
    if (!g_note.empty() && GetTickCount64() < g_note_until) line0 = g_note;
    txt(I::kNote, picker::fit(line0, 118));
    txt(I::kNote + 1, L"Click a flight or its route to show it on the map. Edit\u2026 opens its route. Check compares each TOT with the strike's.");
    brief_deco_set(boxes);
}

void overview_select(int flight) {
    g_flight = flight == g_flight ? -1 : flight;
    LOG("brief: flight %d selected", g_flight);
    g_dirty = true;
}

void overview_click(int item) {
    namespace I = B::ov;
    const M::Who who = M::who();
    if (item == I::kBack) {
        go("back");
    } else if (item == I::kReady) {
        if (who.host) {
            go("back");
        } else {
            std::wstring msg;
            M::toggle_ready(&msg);
            note(msg);
        }
    } else if (item == I::kChanges) {
        go("changes");
    } else if (item >= I::kTab && item < I::kTab + I::kTabs) {
        const int t = item - I::kTab;
        if (t < static_cast<int>(g_groups.size()) && t != g_group) {
            g_group = t;
            g_flight = -1;
            g_scroll = 0;
            LOG("brief: objective %d of %d", t + 1, static_cast<int>(g_groups.size()));
        }
    } else if (item == I::kUp || item == I::kDown) {
        g_scroll += item == I::kDown ? 1 : -1;
    } else if (item >= I::kFlightBtn && item < I::kFlightBtn + I::kRows && !g_groups.empty()) {
        const brief::Group& g = g_groups[static_cast<size_t>(g_group)];
        const size_t k = static_cast<size_t>(g_scroll + item - I::kFlightBtn);
        if (k < g.flights.size()) overview_select(g.flights[k]);
    } else if (!g_groups.empty()) {
        const brief::Group& g = g_groups[static_cast<size_t>(g_group)];
        for (int r = 0; r < I::kRows; ++r) {
            const size_t k = static_cast<size_t>(g_scroll + r);
            if (k >= g.flights.size()) continue;
            if (item == I::row_item(r, I::kRowBtn)) {
                overview_select(g.flights[k]);
            } else if (item == I::row_item(r, I::kEditBtn)) {
                const int fi = g.flights[k];
                if (!editable(who, fi)) {
                    note(brief::lead_name(who.seats, who.names, fi).empty() ? L"This flight is flown by the AI: only the host edits its route."
                                                                          : L"Only the flight's lead or the host edits its route.");
                } else {
                    g_edit_flight = fi;
                    g_flight = fi;
                    g_leg = -1;
                    g_leg_scroll = 0;
                    LOG("brief: edit route of flight %d (%s)", fi, flight_at(fi).name.c_str());
                    go("route");
                }
            }
        }
    }
    g_dirty = true;
}

// ---- board 16: the route editor ----

void fill_fields() {
    if (g_fields_leg == g_leg && g_fields_flight == g_edit_flight) return;
    g_fields_leg = g_leg;
    g_fields_flight = g_edit_flight;
    if (!valid_flight(g_edit_flight) || g_leg < 0 || static_cast<size_t>(g_leg) >= flight_at(g_edit_flight).wps.size()) {
        M::set_edit(B::rt::kSpeedEdit, L"");
        M::set_edit(B::rt::kAltEdit, L"");
        return;
    }
    const route::Waypoint& w = flight_at(g_edit_flight).wps[static_cast<size_t>(g_leg)];
    M::set_edit(B::rt::kSpeedEdit, w.speed_tas > 0 ? picker::wide(route::fmt_speed(route::ias_from_tas(w.speed_tas, w.alt), g_unit)).c_str() : L"");
    M::set_edit(B::rt::kAltEdit, picker::wide(route::fmt_alt(w.alt, g_unit)).c_str());
}

void render_route(const M::Who& who, bool have) {
    namespace L = brief_layout::rt;
    namespace I = B::rt;
    std::vector<D::Box> boxes;
    boxes.push_back(D::outlined(L::kMapX - 1, L::kMapY - 1, L::kMapW + 2, L::kMapH + 2, D::kEdge));
    boxes.push_back(D::framed(L::kCardX, L::kCardY, L::kCardW, L::kCardH, D::kPanel, D::kEdge));
    boxes.push_back(D::framed(L::kTblX, L::kTblY, L::kTblW, L::kTblH, D::kPanel, D::kEdge));
    rule(boxes, L::kTblX, L::kRuleY, L::kTblW);
    rule(boxes, L::kCardX + L::kCardPad, L::kCardRowY - 6, L::kCardW - 2 * L::kCardPad);
    rule(boxes, L::kCardX + L::kCardPad, L::kPowerY - 8, L::kCardW - 2 * L::kCardPad);
    button_box(boxes, brief_layout::kBackX - 8, brief_layout::kBottomY - 22, 140, 44);
    button_box(boxes, brief_layout::kRightX + 8 - 230, brief_layout::kBottomY - 22, 230, 44);
    if (!have || !valid_flight(g_edit_flight)) {
        txt(I::kTitle, L"Route");
        txt(I::kSub, L"No flight is selected: go back and press Edit\u2026.");
        txt(I::kBanner, L"");
        brief_deco_set(boxes);
        return;
    }
    const route::Flight& f = flight_at(g_edit_flight);
    const bool can = editable(who, g_edit_flight);
    const std::wstring lead = brief::lead_name(who.seats, who.names, g_edit_flight);
    txt(I::kTitle, picker::fit(brief::detail::wide(f.name), 14) + L": route");
    txt(I::kSub, (lead.empty() ? std::wstring(L"AI") : lead + L", flight lead") + L" \u00B7 " + brief::detail::wide(f.type) + L" \u00B7 " +
                     brief::detail::wide(picker::task_text(f.mission_type.c_str())));
    int df = -1, dwp = -1;
    briefmap::Px at{};
    if (brief_map_drag(&df, &dwp, &at) && valid_flight(df) && dwp >= 0 && static_cast<size_t>(dwp) < flight_at(df).wps.size()) {
        float x = 0, z = 0;
        if (brief_map_world(at, &x, &z)) {
            const route::Plan edited = briefmap::moved(g_plan, df, static_cast<size_t>(dwp), x, z);
            txt(I::kBanner, picker::fit(brief::drag_banner(flight_at(df), edited.flights[static_cast<size_t>(df)], brief::point_name(flight_at(df).wps[static_cast<size_t>(dwp)])), 112));
            boxes.push_back(D::framed(L::kBannerX, L::kBannerY, L::kBannerW, L::kBannerH, D::kAmberFill, D::kAmber));
        }
    } else if (!g_note.empty() && GetTickCount64() < g_note_until) {
        txt(I::kBanner, picker::fit(g_note, 112));
        boxes.push_back(D::framed(L::kBannerX, L::kBannerY, L::kBannerW, L::kBannerH, D::kAmberFill, D::kAmber));
    } else {
        txt(I::kBanner, L"");
    }

    // the performance card
    const brief::CardText ct = brief::card_text(g_card, g_unit);
    txt(I::kCardTitle, picker::fit(brief::detail::wide(f.type), 18) + L" performance");
    txt(I::kCardUnit, g_unit == 0 ? L"Indicated airspeed \u00B7 game units (kt, ft)" : L"Indicated airspeed \u00B7 game units (km/h, m)");
    for (int i = 0; i < 5; ++i) {
        txt(I::kCardLabel + i, static_cast<size_t>(i) < ct.speeds.size() ? ct.speeds[static_cast<size_t>(i)].label : L"");
        txt(I::kCardValue + i, static_cast<size_t>(i) < ct.speeds.size() ? ct.speeds[static_cast<size_t>(i)].value : L"");
    }
    txt(I::kPowerLabel, L"Cruise power");
    txt(I::kPower, ct.over ? L"" : ct.power);
    txt(I::kPowerOver, ct.over ? ct.power + L"  over" : L"");
    D::bar(boxes, L::kCardX + L::kCardPad, L::kBarY, L::kCardW - 2 * L::kCardPad, L::kBarH, ct.power_fraction, ct.over ? D::kWarn : D::kGood);
    const std::vector<std::wstring> cn = brief::wrap(ct.power == brief::detail::wide(brief::kDash) ? L"The loadout is not loaded here yet, so the power is not known."
                                                                                                    : L"Cruise power with the lead's loadout. It updates when the loadout changes; 100% or more is flagged.", 36);
    for (int i = 0; i < 3; ++i) txt(I::kCardNote + i, static_cast<size_t>(i) < cn.size() ? cn[static_cast<size_t>(i)] : L"");

    // the legs
    const route::Flight* prior = g_have_before ? &g_before.flights[static_cast<size_t>(g_edit_flight)] : nullptr;
    const std::vector<brief::LegRow> rows = brief::leg_table(f, prior, g_unit);
    const int total = static_cast<int>(rows.size());
    g_leg_scroll = std::clamp(g_leg_scroll, 0, std::max(0, total - I::kRows));
    for (int r = 0; r < I::kRows; ++r) {
        const int k = g_leg_scroll + r;
        const int y = L::kRowY + L::kRowStep * r;
        if (k >= total) {
            clear_cells(I::row_item(r, I::kLeg), 6);
            continue;
        }
        const brief::LegRow& lr = rows[static_cast<size_t>(k)];
        const bool sel = g_leg == lr.wp;
        if (lr.changed) boxes.push_back(D::framed(L::kTblX + 4, y - 1, L::kTblW - 8, L::kRowStep - 2, D::kAmberFill, D::kAmber));
        else if (sel) boxes.push_back(D::framed(L::kTblX + 4, y - 1, L::kTblW - 8, L::kRowStep - 2, D::kTab, D::kAmber));
        txt(I::row_item(r, I::kLeg), lr.leg);
        txt(I::row_item(r, I::kDist), lr.dist);
        txt(I::row_item(r, I::kSpeed), lr.speed);
        txt(I::row_item(r, I::kAlt), lr.alt);
        txt(I::row_item(r, I::kTime), lr.time);
        txt(I::row_item(r, I::kProfile), lr.profile);
    }
    txt(I::kUp, total > I::kRows ? L"\u25B2" : L"");
    txt(I::kDown, total > I::kRows ? L"\u25BC" : L"");

    // the edit strip
    if (can && g_leg >= 1 && static_cast<size_t>(g_leg) < f.wps.size()) txt(I::kStripLabel, L"Leg " + brief::leg_name(f, static_cast<size_t>(g_leg)) + L":");
    else txt(I::kStripLabel, can ? L"Click a speed or altitude to change it." : L"Only the lead or the host edits this route.");
    fill_fields();
    brief_deco_set(boxes);
}

void route_do_change() {
    const M::Who who = M::who();
    if (!valid_flight(g_edit_flight)) return;
    if (!editable(who, g_edit_flight)) {
        note(L"Only the flight's lead or the host can change its route.");
        return;
    }
    const route::Flight& f = flight_at(g_edit_flight);
    if (g_leg < 1 || static_cast<size_t>(g_leg) >= f.wps.size()) {
        note(L"Click a leg's speed or altitude first.");
        return;
    }
    const route::Waypoint& w = f.wps[static_cast<size_t>(g_leg)];
    const std::wstring speed_now = w.speed_tas > 0 ? picker::wide(route::fmt_speed(route::ias_from_tas(w.speed_tas, w.alt), g_unit)) : L"";
    const std::wstring alt_now = picker::wide(route::fmt_alt(w.alt, g_unit));
    const std::wstring st = trim(M::edit_text(B::rt::kSpeedEdit)), at = trim(M::edit_text(B::rt::kAltEdit));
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
    edited.flights[static_cast<size_t>(g_edit_flight)] = brief::edit_leg(f, static_cast<size_t>(g_leg), ias, alt);
    if (ias) {
        brief_open_prompt(edited, g_edit_flight, ias && alt ? "speed and altitude changed" : "speed changed", false);
        return;
    }
    std::string refusal;  // an altitude alone moves no time: nothing to absorb
    const std::string summary = brief::leg_summary(f, edited.flights[static_cast<size_t>(g_edit_flight)], g_unit);
    if (route_submit(net::RouteKind::Edit, summary, g_plan, edited, refusal)) {
        LOG("brief: change sent by %s: %s", who.host ? "the host" : "a pilot", summary.c_str());
        note(L"Change sent.");
    } else {
        note(picker::wide(refusal));
    }
}

void route_do_reset() {
    const M::Who who = M::who();
    if (!valid_flight(g_edit_flight)) return;
    if (!editable(who, g_edit_flight)) {
        note(L"Only the flight's lead or the host can change its route.");
        return;
    }
    const route::Plan pristine = route_agreed_plan();
    if (static_cast<size_t>(g_edit_flight) >= pristine.flights.size() || pristine.flights.size() != g_plan.flights.size()) {
        note(L"The generated route is not available.");
        return;
    }
    route::Plan after = g_plan;
    after.flights[static_cast<size_t>(g_edit_flight)] = pristine.flights[static_cast<size_t>(g_edit_flight)];
    if (brief::same_plan(g_plan, after)) {
        note(L"This flight already has its generated route.");
        return;
    }
    std::string refusal;
    const std::string summary = flight_at(g_edit_flight).name + ": reset to the agreed route";
    if (route_submit(net::RouteKind::Edit, summary, g_plan, after, refusal)) {
        LOG("brief: change sent: %s", summary.c_str());
        note(L"Change sent.");
    } else {
        note(picker::wide(refusal));
    }
}

void route_pick_leg(int wp, bool fill) {
    g_leg = wp;
    const int row = wp - 1;  // the legs table lists the legs 1..n: scroll the picked one into view
    g_leg_scroll = brief::scroll_into_view(g_leg_scroll, row, B::rt::kRows);
    g_fields_leg = -2;
    if (fill) note(L"Type the new value in the strip below, then press Set.");
    g_dirty = true;
}

void route_click(int item) {
    namespace I = B::rt;
    if (item == I::kBack) {
        int f = -1, w = -1;
        briefmap::Px at{};
        if (brief_map_drag(&f, &w, &at)) {
            brief_map_drag_cancel();
            LOG("brief: the drag is cancelled");
            note(L"Drag cancelled: the point is where it was.");
        } else {
            go("back");
        }
    } else if (item == I::kReset) {
        route_do_reset();
    } else if (item == I::kSet) {
        route_do_change();
    } else if (item == I::kUp || item == I::kDown) {
        g_leg_scroll += item == I::kDown ? 1 : -1;
    } else if (valid_flight(g_edit_flight)) {
        const std::vector<brief::LegRow> rows = brief::leg_table(flight_at(g_edit_flight), nullptr, g_unit);
        for (int r = 0; r < I::kRows; ++r) {
            const size_t k = static_cast<size_t>(g_leg_scroll + r);
            if (k >= rows.size()) continue;
            if (item == I::row_item(r, I::kLegBtn)) route_pick_leg(rows[k].wp, false);
            else if (item == I::row_item(r, I::kSpeedBtn) || item == I::row_item(r, I::kAltBtn)) route_pick_leg(rows[k].wp, true);
        }
    }
    g_dirty = true;
}

/// <summary>The route editor's map events: a click on a waypoint picks its leg, a dropped drag opens the prompt.</summary>
void route_map_events() {
    BriefMapEvent e;
    while (brief_map_poll(&e)) {
        if (!valid_flight(e.flight) || e.flight != g_edit_flight) continue;
        if (e.kind == BriefMapEvent::Kind::PickWaypoint) {
            if (e.wp >= 1) route_pick_leg(e.wp, false);
        } else if (e.kind == BriefMapEvent::Kind::DragEnd) {
            float x = 0, z = 0;
            const route::Flight& f = flight_at(e.flight);
            if (!brief_map_world(e.at, &x, &z) || static_cast<size_t>(e.wp) >= f.wps.size()) continue;
            const route::Waypoint& w = f.wps[static_cast<size_t>(e.wp)];
            if (std::hypot(x - w.x, z - w.z) < 50.0f) {
                note(L"The point did not move.");
                continue;
            }
            const std::string name = brief::point_name(w);
            brief_open_prompt(briefmap::moved(g_plan, e.flight, static_cast<size_t>(e.wp), x, z), e.flight, name + " moved", true);
        }
    }
}

// ---- board 17: what absorbs the change ----

void render_absorb(const M::Who& who) {
    namespace L = brief_layout::ab;
    namespace I = B::ab;
    std::vector<D::Box> boxes;
    button_box(boxes, brief_layout::kBackX - 8, brief_layout::kBottomY - 22, 200, 44);
    button_box(boxes, brief_layout::kRightX + 8 - 140, brief_layout::kBottomY - 22, 140, 44, g_prompt.open && g_prompt.chosen >= 0);
    if (!g_prompt.open || g_prompt.text.choices.size() != 4) {
        txt(I::kTitle, L"Nothing to absorb");
        txt(I::kSub, L"");
        txt(I::kSentence, L"There is no change waiting. Go back to the route.");
        txt(I::kSentence + 1, L"");
        txt(I::kLegend, L"");
        txt(I::kCancelLabel, L"Back");
        for (int o = 0; o < I::kOpts; ++o) clear_cells(I::opt_item(o, I::kTitleText), I::kOptItems - 1);
        brief_deco_set(boxes);
        return;
    }
    const brief::AbsorbText& t = g_prompt.text;
    txt(I::kTitle, t.header);
    const std::wstring lead = brief::lead_name(who.seats, who.names, g_prompt.flight);
    txt(I::kSub, picker::fit(brief::detail::wide(g_prompt.before.flights[static_cast<size_t>(g_prompt.flight)].type) + L" \u00B7 " +
                                 brief::detail::wide(picker::task_text(g_prompt.before.flights[static_cast<size_t>(g_prompt.flight)].mission_type.c_str())), 40));
    const std::vector<std::wstring> sent = brief::wrap(t.sentence, 112);
    for (int i = 0; i < 2; ++i) txt(I::kSentence + i, static_cast<size_t>(i) < sent.size() ? sent[static_cast<size_t>(i)] : L"");
    boxes.push_back(D::framed(L::kSentX, L::kSentY, L::kSentW, L::kSentH, D::kAmberFill, D::kAmber));
    boxes.push_back(D::framed(L::kSetX, L::kSetY, L::kSetW, L::kSetH, D::kPanel, D::kEdge));
    txt(I::kLegend, L"What absorbs the change?");
    txt(I::kCancelLabel, g_prompt.dragged ? L"Undo the drag" : L"Cancel");
    for (int o = 0; o < I::kOpts; ++o) {
        const brief::AbsorbText::Choice& c = t.choices[static_cast<size_t>(o)];
        const bool chosen = g_prompt.chosen == o;
        const int top = L::kOptY + L::kOptStep * o;
        boxes.push_back(chosen ? D::framed(L::kOptX, top, L::kOptW, L::kOptH, D::kAmberFill, D::kAmber) : D::framed(L::kOptX, top, L::kOptW, L::kOptH, D::kBack, D::kEdge));
        const int rx = L::kOptX + 14, ry = top + L::kTitleDy + 3;  // the radio mark
        boxes.push_back(D::framed(rx, ry, 12, 12, D::kBack, c.allowed ? D::kAmber : D::kEdge));
        if (chosen) boxes.push_back(D::filled(rx + 3, ry + 3, 6, 6, D::kAmber));
        txt(I::opt_item(o, I::kTitleText), c.allowed ? picker::fit(c.title, 100) : L"");
        txt(I::opt_item(o, I::kTitleGrey), c.allowed ? L"" : picker::fit(c.title, 100));
        const bool warn = c.allowed && g_prompt.opts[static_cast<size_t>(o)].new_mission_start_shift < -0.5f;
        for (int line = 0; line < 2; ++line) {
            const std::wstring s = static_cast<size_t>(line) < c.lines.size() ? c.lines[static_cast<size_t>(line)] : L"";
            const int base = line ? I::kLine2 : I::kLine1;
            txt(I::opt_item(o, base), c.allowed && !warn ? s : L"");
            txt(I::opt_item(o, base + 1), c.allowed ? L"" : s);
            txt(I::opt_item(o, base + 2), warn ? s : L"");
        }
    }
    brief_deco_set(boxes);
}

void absorb_apply() {
    if (!g_prompt.open) return;
    if (!editable(M::who(), g_prompt.flight)) {
        LOG("brief: Apply refused: this pilot does not lead flight %d", g_prompt.flight);
        g_prompt = Prompt{};
        note(L"Only the flight's lead or the host can change its route.");
        go("back");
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
    g_prompt = Prompt{};
    go("back");
}

void absorb_click(int item) {
    namespace I = B::ab;
    if (item == I::kCancel) {
        if (g_prompt.open) LOG("brief: the change is dropped");
        g_prompt = Prompt{};
        go("back");
    } else if (item == I::kApply) {
        absorb_apply();
    } else if (g_prompt.open) {
        for (int o = 0; o < I::kOpts; ++o)
            if (item == I::opt_item(o, I::kBtn)) {
                if (!g_prompt.opts[static_cast<size_t>(o)].allowed) note(picker::wide(g_prompt.opts[static_cast<size_t>(o)].reason));
                else g_prompt.chosen = o;
            }
    }
    g_dirty = true;
}

// ---- board 18: the lobby's changes ----

void render_changes(const M::Who& who, bool have) {
    namespace L = brief_layout::ch;
    namespace I = B::ch;
    std::vector<D::Box> boxes;
    const int origin = world_mission_clock();
    txt(I::kTitle, L"Lobby brief");
    txt(I::kReadyLabel, ready_label(who));
    bottom_boxes(boxes, 0, 160, !who.host && who.ready);
    txt(I::kMission, have ? brief::mission_line(g_plan, brief_theatre_name(), origin) : std::wstring());
    boxes.push_back(D::framed(L::kBannerX, L::kBannerY, L::kBannerW, L::kBannerH, D::kAmberFill, D::kAmber));
    const std::wstring banner = brief::banner_text(g_edits);
    txt(I::kBanner, banner.empty() ? L"No change has been made to the routes yet." : picker::fit(banner, 80));
    txt(I::kBanner + 1, banner.empty() ? L"" : who.host ? L"Everyone in the lobby sees this. As host you can undo it." : L"Everyone in the lobby sees this. The host can undo it.");
    txt(I::kBannerUndoLabel, who.host && !g_edits.empty() ? L"Undo" : L"");
    txt(I::kBannerAdjustLabel, L"Adjust\u2026");
    if (who.host && !g_edits.empty()) button_box(boxes, L::kUndoX - 8, L::kUndoY - 4, 62, 26);
    button_box(boxes, L::kAdjustX - 8, L::kUndoY - 4, 86, 26);
    boxes.push_back(D::framed(L::kTblX, L::kTblY, L::kTblW, L::kTblH, D::kPanel, D::kEdge));
    rule(boxes, L::kTblX, L::kRuleY, L::kTblW);
    boxes.push_back(D::framed(L::kTblX, L::kListPanelY, L::kTblW, L::kListPanelH, D::kPanel, D::kEdge));
    std::vector<brief::TimingRow> trows;
    if (have) trows = brief::timing_table(g_plan, g_groups[static_cast<size_t>(g_group)].flights, g_have_before ? &g_before : nullptr, g_unit, origin);
    for (int r = 0; r < I::kRows; ++r) {
        if (static_cast<size_t>(r) >= trows.size()) {
            clear_cells(I::row_item(r, I::kName), 7);
            continue;
        }
        const brief::TimingRow& tr = trows[static_cast<size_t>(r)];
        txt(I::row_item(r, I::kName), tr.name);
        txt(I::row_item(r, I::kTakeoff), tr.takeoff);
        txt(I::row_item(r, I::kHold), tr.hold);
        txt(I::row_item(r, I::kTot), tr.tot);
        txt(I::row_item(r, I::kCheckGood), tr.kind == brief::Check::Good ? tr.check : L"");
        txt(I::row_item(r, I::kCheckMuted), tr.kind == brief::Check::Muted || tr.kind == brief::Check::None ? tr.check : L"");
        txt(I::row_item(r, I::kCheckWarn), tr.kind == brief::Check::Warn ? tr.check : L"");
    }
    const bool can_undo = who.host && g_log >= 0 && static_cast<size_t>(g_log) < g_edits.size();
    txt(I::kUndoLabel, who.host ? L"Undo selected" : L"");
    if (who.host) button_box(boxes, L::kUndoBtnX - 8, L::kUndoBtnY - 4, 110, 26, can_undo);
    std::wstring line = !g_note.empty() && GetTickCount64() < g_note_until ? g_note : L"";
    txt(I::kNote, line);
    txt(I::kNote + 1, L"Adjust\u2026 goes back to the overview, where each flight's Edit\u2026 opens its route.");
    brief_deco_set(boxes);

    std::vector<picker::ListRow> rows = brief::log_rows(g_edits);
    int want = -1;
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].flight == g_log) want = static_cast<int>(i);
    const bool same = g_listed_valid && rows == g_listed;
    if (!same) {
        if (M::list_fill(I::kList, rows, g_listed_valid, want, L::kListRows)) {
            g_listed = rows;
            g_listed_valid = true;
            g_sel = want;
        }
    } else if (want != g_sel) {
        M::list_select(I::kList, want);
        g_sel = want;
    }
}

void changes_poll_list() {
    const int sel = M::list_selected(B::ch::kList);
    if (sel == g_sel) return;
    g_sel = sel;
    if (sel < 0 || static_cast<size_t>(sel) >= g_listed.size()) return;
    g_log = g_listed[static_cast<size_t>(sel)].flight;
    g_dirty = true;
}

void changes_undo() {
    if (!M::who().host) {
        note(L"Only the host can undo a change.");
        return;
    }
    if (g_log < 0 || static_cast<size_t>(g_log) >= g_edits.size()) {
        note(L"Pick a change in the list first.");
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

void changes_click(int item) {
    namespace I = B::ch;
    if (item == I::kBack) {
        go("back");
    } else if (item == I::kReady) {
        const M::Who who = M::who();
        if (who.host) {
            go("back");
        } else {
            std::wstring msg;
            M::toggle_ready(&msg);
            note(msg);
        }
    } else if (item == I::kBannerAdjust) {
        go("adjust");
    } else if (item == I::kUndo) {
        changes_undo();
    } else if (item == I::kBannerUndo) {
        if (!g_edits.empty()) {
            g_log = static_cast<int>(g_edits.size()) - 1;
            changes_undo();
        }
    }
    g_dirty = true;
}

// ---- the shared frame ----

/// <summary>A client the join screen would follow into the host's Launch goes back toward it at once (its frame follows; it keys on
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
    if (g_kind == Kind::Absorb || g_kind == Kind::Route) g_prompt = Prompt{};
    go("back");
    return true;
}

void render(const M::Who& who) {
    const bool have = refresh_data();
    if (g_kind == Kind::Overview) {
        render_overview(who, have);
    } else if (g_kind == Kind::Route) {
        refresh_card();
        render_route(who, have);
    } else if (g_kind == Kind::Absorb) {
        render_absorb(who);
    } else {
        render_changes(who, have);
    }
}

/// <summary>The map's flights and what this pilot may drag, for the open screen.</summary>
void map_state(BriefMapState* s, const M::Who& who) {
    g_movable.clear();
    if (g_kind == Kind::Route) {
        g_flights.clear();
        if (valid_flight(g_edit_flight)) {
            g_flights.push_back(g_edit_flight);
            if (editable(who, g_edit_flight)) g_movable.push_back(g_edit_flight);
        }
        s->selected = g_edit_flight;
        s->selected_wp = g_leg;
        s->overview = false;
    } else {
        g_flights = !g_groups.empty() ? g_groups[static_cast<size_t>(std::clamp(g_group, 0, static_cast<int>(g_groups.size()) - 1))].flights : std::vector<int>();
        s->selected = in_list(g_flight) ? g_flight : -1;
        s->selected_wp = -1;
        s->overview = true;
    }
    s->plan = &g_plan;
    s->flights = &g_flights;
    s->editable = &g_movable;
    s->serial = g_plan_serial;
}

/// <summary>The overview map: a click on a route or waypoint selects that flight.</summary>
void overview_map_events() {
    BriefMapEvent e;
    while (brief_map_poll(&e))
        if (valid_flight(e.flight) && in_list(e.flight) && e.flight != g_flight) {
            g_flight = e.flight;
            LOG("brief: flight %d selected on the map", e.flight);
            g_dirty = true;
        }
}

}  // namespace

void brief_open_prompt(const route::Plan& edited, int flight, const std::string& what, bool dragged) {
    const route::Plan before = route_current_plan();
    if (flight < 0 || static_cast<size_t>(flight) >= before.flights.size() || edited.flights.size() != before.flights.size()) {
        LOG("brief: absorb prompt refused: no flight %d in the plan", flight);
        return;
    }
    g_unit = display_unit();
    g_prompt = Prompt{};
    g_prompt.open = true;
    g_prompt.dragged = dragged;
    g_prompt.before = before;
    g_prompt.edited = edited;
    g_prompt.flight = flight;
    g_prompt.what = what;
    g_prompt.opts = route::options(before, edited, flight, limits_for, g_unit);
    g_prompt.text = brief::absorb_text(before, edited, flight, g_prompt.opts, g_unit, what, world_mission_clock());
    int allowed = 0;
    for (size_t i = 0; i < g_prompt.opts.size(); ++i) {
        if (!g_prompt.opts[i].allowed) continue;
        if (!allowed) g_prompt.chosen = static_cast<int>(i);
        ++allowed;
    }
    LOG("brief: absorb prompt for flight %d (%s, %s): %d of 4 choices open", flight, before.flights[static_cast<size_t>(flight)].name.c_str(), what.c_str(), allowed);
    brief_map_drag_cancel();
    g_dirty = true;
    g_next = 0;
    go("absorb");
}

void brief_screen_open(BriefScreen which) {
    g_open = true;
    g_kind = which;
    g_next = 0;
    g_dirty = true;
    g_listed_valid = false;
    g_sel = -1;
    g_fields_leg = g_fields_flight = -2;
    g_card_key = CardKey{};
    static const char* const kNames[] = {"overview", "route editor", "absorb prompt", "changes"};
    LOG("lobby: brief screen opened (%s)", kNames[static_cast<int>(which)]);
    brief_deco_open();
    namespace R = brief_layout;
    if (which == Kind::Overview) brief_map_open(R::ov::kMapX, R::ov::kMapY, R::ov::kMapW, R::ov::kMapH, B::ov::kMapNote);
    else if (which == Kind::Route) brief_map_open(R::rt::kMapX, R::rt::kMapY, R::rt::kMapW, R::rt::kMapH, B::rt::kMapNote);
}

void brief_screen_close() {
    g_open = false;
    g_listed_valid = false;
    brief_map_close();
    brief_deco_close();
}

void brief_screen_event(const int* ev) {
    if (g_open && (g_kind == Kind::Overview || g_kind == Kind::Route)) brief_map_event(ev);
}

void brief_screen_frame() {
    if (!g_open) return;
    if (client_launched()) return;
    const ULONGLONG now = GetTickCount64();
    static M::Who who;
    if (g_kind == Kind::Changes) changes_poll_list();
    if (g_dirty || now >= g_next) {
        g_next = now + 500;
        who = M::who();
        render(who);
        ++g_plan_serial;
    }
    if (g_kind == Kind::Overview || g_kind == Kind::Route) {
        BriefMapState map;
        map_state(&map, who);
        brief_map_frame(map);
        if (g_kind == Kind::Route) {
            route_map_events();
            int f, w;
            briefmap::Px at;
            if (brief_map_drag(&f, &w, &at)) g_dirty = true;  // the banner and the amber legs follow the cursor
        } else {
            overview_map_events();
        }
    }
}

void brief_screen_click(int item) {
    switch (g_kind) {
    case Kind::Overview: overview_click(item); break;
    case Kind::Route: route_click(item); break;
    case Kind::Absorb: absorb_click(item); break;
    case Kind::Changes: changes_click(item); break;
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
