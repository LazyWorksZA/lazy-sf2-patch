#pragma once
// The one-screen brief's selection state, toolbar rules and leg rows with no game calls (unit tested). The screen is lobby_brief_screen.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include "hooks/brief_deco.h"
#include "hooks/brief_glyphs.h"
#include "hooks/brief_map.h"
#include "hooks/lobby_brief.h"
#include "hooks/lobby_geometry.h"
#include "hooks/route_check.h"
#include "hooks/route_edit.h"
#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::brief {

enum class Tool : uint8_t { NewWp, Trash, Edit, Prev, Next, ZoomIn, ZoomOut, Move };  // Move is no button: only the change log's word for a drag

/// <summary>hint = the reason when disabled, empty when enabled.</summary>
struct ToolState {
    bool enabled = false;
    std::wstring hint;
};

struct State {
    int group = 0, flight = -1, wp = -1, scroll = 0;
    uint64_t plan_gen = 0;
};

namespace detail {

inline int point_count(const route::Plan& p, int flight) {
    return flight >= 0 && static_cast<size_t>(flight) < p.flights.size() ? static_cast<int>(p.flights[static_cast<size_t>(flight)].wps.size()) : 0;
}

inline int max_scroll(int points, int visible_rows) { return (std::max)(0, points - (std::max)(1, visible_rows)); }

}  // namespace detail

/// <summary>Selects a flight (-1 or out of range: none), its first leg and the top of the list.</summary>
inline State select_flight(State s, const route::Plan& p, int flight) {
    const bool ok = flight >= 0 && static_cast<size_t>(flight) < p.flights.size();
    s.flight = ok ? flight : -1;
    s.wp = ok && detail::point_count(p, flight) > 0 ? 0 : -1;
    s.scroll = 0;
    return s;
}

/// <summary>Selects a point (clamped) and scrolls the least that brings its row into view.</summary>
inline State select_wp(State s, const route::Plan& p, int wp, int visible_rows) {
    const int n = detail::point_count(p, s.flight);
    if (n == 0) {
        s.wp = -1;
        s.scroll = 0;
        return s;
    }
    const int rows = (std::max)(1, visible_rows);
    s.wp = std::clamp(wp, 0, n - 1);
    if (s.wp < s.scroll) s.scroll = s.wp;
    else if (s.wp >= s.scroll + rows) s.scroll = s.wp - rows + 1;
    s.scroll = std::clamp(s.scroll, 0, detail::max_scroll(n, rows));
    return s;
}

inline State step_wp(State s, const route::Plan& p, int delta, int visible_rows) {
    return select_wp(s, p, (s.wp < 0 ? 0 : s.wp) + delta, visible_rows);
}

/// <summary>After the plan changed (a local edit or the network): keeps the selection where it still exists, else clamps it, and bumps plan_gen
/// so the screen re-runs its checks.</summary>
inline State on_plan_changed(State s, const route::Plan& p) {
    ++s.plan_gen;
    if (s.flight >= static_cast<int>(p.flights.size())) s.flight = static_cast<int>(p.flights.size()) - 1;
    if (s.flight < 0) {
        s.flight = -1;
        s.wp = -1;
        s.scroll = 0;
        return s;
    }
    const int n = detail::point_count(p, s.flight);
    s.wp = n == 0 || s.wp < 0 ? -1 : std::clamp(s.wp, 0, n - 1);  // no selection stays none
    s.scroll = std::clamp(s.scroll, 0, (std::max)(0, n - 1));
    return s;
}

/// <summary>The point NEW_WP inserts after: the selected waypoint (the first allowed one when none is selected: Depart in a normal flight). None when no flight is selected or
/// nothing follows that point (a waypoint cannot go after the last one), or when that point is the take-off, the approach or a landing
/// point (a new point would fall inside the departure or the landing sequence).</summary>
inline std::optional<size_t> new_wp_anchor(const route::Plan& p, const State& s) {
    if (s.flight < 0 || static_cast<size_t>(s.flight) >= p.flights.size()) return std::nullopt;
    const route::Flight& f = p.flights[static_cast<size_t>(s.flight)];
    const size_t n = f.wps.size();
    const auto allowed = [&](size_t i) { return i + 1 < n && !(route::is_fixed(f.wps[i].cmd) && f.wps[i].cmd != route::Cmd::Depart); };
    if (s.wp >= 0) return allowed(static_cast<size_t>(s.wp)) ? std::optional<size_t>(static_cast<size_t>(s.wp)) : std::nullopt;
    for (size_t i = 0; i < n; ++i)
        if (allowed(i)) return i;
    return std::nullopt;
}

/// <summary>Where NEW_WP puts its point: halfway (x and z) between the anchor and the waypoint after it, so it falls on the leg the map highlights.
/// None when new_wp_anchor is none.</summary>
inline std::optional<std::pair<float, float>> new_wp_position(const route::Plan& p, const State& s) {
    const std::optional<size_t> at = new_wp_anchor(p, s);
    if (!at) return std::nullopt;
    const std::vector<route::Waypoint>& w = p.flights[static_cast<size_t>(s.flight)].wps;
    return std::pair<float, float>{(w[*at].x + w[*at + 1].x) / 2, (w[*at].z + w[*at + 1].z) / 2};
}

/// <summary>The list's top row after one wheel notch (`dir` -1 = up = earlier rows, +1 = down), clamped; unchanged when everything fits.</summary>
inline int wheel_scroll(int scroll, int dir, int points, int rows) {
    return std::clamp(scroll + (dir < 0 ? -1 : dir > 0 ? 1 : 0), 0, detail::max_scroll(points, rows));
}

/// <summary>What the once-a-frame scroll bar sync does: the new list scroll and bar top, whether to push the scroll to the bar, whether the player moved the bar.</summary>
struct BarSync {
    int scroll, bar_top;
    bool push, dirty;
};
/// <summary>`list_top` is the bar's top read now (-1: no list). A bar the player moved (list_top differs from bar_top) sets the scroll, clamped; else a scroll that differs from bar_top is pushed to the bar.</summary>
inline BarSync bar_sync(int scroll, int bar_top, int list_top, int points, int rows) {
    if (list_top < 0) return {scroll, bar_top, false, false};
    if (list_top != bar_top) return {std::clamp(list_top, 0, detail::max_scroll(points, rows)), list_top, false, true};
    if (scroll != bar_top) return {scroll, scroll, true, false};
    return {scroll, bar_top, false, false};
}

/// <summary>Whether a toolbar button works now. Frozen (launched) wins over the lead's reason, which wins over the per-tool reasons.</summary>
inline ToolState tool_state(Tool t, const State& s, const route::Plan& p, bool can_edit, bool frozen, const std::wstring& lead_hint) {
    if (t == Tool::Prev || t == Tool::Next || t == Tool::ZoomIn || t == Tool::ZoomOut) return {true, L""};
    if (frozen) return {false, L"Launched: the plan is frozen"};
    if (!can_edit) return {false, lead_hint};
    if (s.flight < 0 || static_cast<size_t>(s.flight) >= p.flights.size()) return {false, L"Select a flight"};
    const route::Flight& f = p.flights[static_cast<size_t>(s.flight)];
    switch (t) {
    case Tool::NewWp:
        if (f.wps.size() >= route::kMaxWaypoints) return {false, L"No more waypoints (" + std::to_wstring(route::kMaxWaypoints) + L")"};
        if (!new_wp_anchor(p, s)) {
            const size_t at = s.wp < 0 ? 0 : static_cast<size_t>(s.wp);
            const bool landing = at + 1 < f.wps.size() && route::is_fixed(f.wps[at].cmd);
            return {false, landing ? L"A new waypoint cannot go here" : L"Select a waypoint before the last one"};
        }
        return {true, L""};
    case Tool::Trash:
        if (s.wp < 0) return {false, L"Select a waypoint"};
        if (!route::deletable(f, static_cast<size_t>(s.wp))) return {false, L"This point cannot be deleted"};
        return {true, L""};
    case Tool::Edit:  // a waypoint opens its leg, none opens the flight's times
        if (s.wp >= 0 && static_cast<size_t>(s.wp) < f.wps.size() && route::is_fixed(f.wps[static_cast<size_t>(s.wp)].cmd))
            return {false, L"Take-off, departure and landing points are fixed"};
        return {true, L""};
    default: return {true, L""};
    }
}

/// <summary>A change log text cut to what the network carries (net::kRouteMaxSummary): the end goes, never the callsign or point at the front.</summary>
inline std::string fit_summary(std::string s) {
    if (s.size() > net::kRouteMaxSummary) s.resize(net::kRouteMaxSummary);
    return s;
}

/// <summary>The distance a dragged point moved, "3.2 nm" or "3.2 km" (one decimal).</summary>
inline std::string moved_text(float metres, int unit) {
    char b[32];
    snprintf(b, sizeof b, unit == 0 ? "%.1f nm" : "%.1f km", unit == 0 ? metres / 1852.0 : metres / 1000.0);
    return b;
}

/// <summary>The change log text of a toolbar or drag change: "OYSTER added Waypoint 5" (the point's index + 1, as leg_rows names it); a move
/// adds how far: "OYSTER moved Waypoint 4 (3.2 nm)".</summary>
inline std::string tool_summary(Tool t, const route::Flight& f, size_t wp, float moved_m = 0, int unit = 0) {
    const char* verb = t == Tool::NewWp ? "added" : t == Tool::Trash ? "deleted" : "moved";
    std::string s = f.name + " " + verb + " Waypoint " + std::to_string(wp + 1);
    if (t == Tool::Move) s += " (" + moved_text(moved_m, unit) + ")";
    return fit_summary(s);
}

/// <summary>"Undo of #2: OYSTER Waypoint 3 speed 294 -> 180", the undone entry's own text cut to fit; without that entry just "Undo of #2".</summary>
inline std::string undo_summary(uint32_t seq, const std::vector<net::RouteEdit>& edits) {
    std::string s = "Undo of #" + std::to_string(seq);
    for (const net::RouteEdit& e : edits)
        if (e.seq == seq) {
            s += ": " + e.summary;
            break;
        }
    return fit_summary(s);
}

/// <summary>The point of the flight within 1 m of (x, z) (the nearest one), where NEW_WP put its point; none when no point is there yet.</summary>
inline std::optional<size_t> find_point_near(const route::Flight& f, float x, float z) {
    std::optional<size_t> best;
    double best_d = 1.0;
    for (size_t i = 0; i < f.wps.size(); ++i) {
        const double d = std::hypot(static_cast<double>(f.wps[i].x) - x, static_cast<double>(f.wps[i].z) - z);
        if (d <= best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

/// <summary>The Ready button's text: "Ready", with the tick once pressed; none for the host (its button keeps its own label and goes back
/// to the lobby). Shared by the briefing and the lobby's own Ready.</summary>
inline std::wstring ready_label(bool host, bool ready) { return host ? std::wstring() : ready ? std::wstring(kReadyOn) : std::wstring(L"Ready"); }

/// <summary>The hint strip's line while this pilot is ready (none otherwise).</summary>
inline std::wstring ready_hint(bool ready) { return ready ? L"You are ready. Click Ready to cancel." : L""; }

/// <summary>The newest change as the hint strip says it: "Cyberwiz: OYSTER Waypoint 4 speed 294 \u2192 180" (a blank author is the host; the
/// summary's ASCII "->" becomes the arrow glyph); empty without edits.</summary>
inline std::wstring changes_newest_hint(const std::vector<net::RouteEdit>& edits) {
    if (edits.empty()) return L"";
    const net::RouteEdit& e = edits.back();
    std::wstring s = detail::wide(e.summary);
    for (size_t at = s.find(L"->"); at != std::wstring::npos; at = s.find(L"->", at + std::wstring(kArrow).size())) s.replace(at, 2, kArrow);
    return (e.author.empty() ? std::wstring(L"Host") : detail::wide(e.author)) + L": " + s;
}

/// <summary>The hint strip's line: a live note, else the change banner when an edit newer than `ready_since` (the newest edit number seen when
/// Ready went on) arrived, else the ready hint while ready, else the older banner; empty when there is nothing (the screen's default shows).</summary>
inline std::wstring strip_hint(const std::wstring& note, bool note_live, bool ready, uint32_t ready_since, const std::vector<net::RouteEdit>& edits) {
    if (note_live && !note.empty()) return note;
    const bool newer = !edits.empty() && edits.back().seq > ready_since;
    if (ready && !newer) return ready_hint(true);
    return changes_newest_hint(edits);
}

/// <summary>One row of the Changes list: the log row (log_rows), its text, whether a later Undo took it back, and whether the host may
/// undo it now (an Edit not yet undone).</summary>
struct ChangeRow {
    ListRow row;
    uint32_t seq = 0;
    std::wstring text;
    bool undone = false, undo = false;
};

/// <summary>The Changes list, newest first: "#3 VIPER: OYSTER moved Waypoint 4". Only the host may undo (`host`).</summary>
inline std::vector<ChangeRow> changes_rows(const std::vector<net::RouteEdit>& edits, bool host) {
    std::vector<ChangeRow> out;
    for (ListRow& r : log_rows(edits)) {
        const net::RouteEdit& e = edits[static_cast<size_t>(r.flight)];
        ChangeRow c;
        for (size_t k = static_cast<size_t>(r.flight) + 1; k < edits.size(); ++k)
            if (edits[k].kind == net::RouteKind::Undo && edits[k].undoes == e.seq) c.undone = true;
        c.seq = e.seq;
        c.text = r.cell[0] + L" " + r.cell[1] + L": " + r.cell[3];
        c.undo = host && e.kind == net::RouteKind::Edit && !c.undone;
        c.row = std::move(r);
        out.push_back(std::move(c));
    }
    return out;
}

/// <summary>Loadout...: only a pilot with a seat has a flight of their own to edit (the stock Loadout screen edits the seat's flight).</summary>
inline ToolState loadout_state(int own_seat) {
    if (own_seat < 0) return {false, L"Take a seat to edit your loadout."};
    return {true, L""};
}

/// <summary>The hint after a drag was cancelled by a change that arrived meanwhile: "OYSTER changed (by VIPER). Check and try again." The newest
/// change log entry names who (a blank author is the host); without one, "OYSTER changed. Check and try again."</summary>
inline std::wstring drag_cancel_hint(const std::string& callsign, const std::vector<net::RouteEdit>& log) {
    std::wstring who;
    if (!log.empty()) who = L" (by " + detail::wide(log.back().author.empty() ? std::string("host") : log.back().author) + L")";
    return detail::wide(callsign) + L" changed" + who + L". Check and try again.";
}

/// <summary>The hint when the map ended a waypoint drag by itself: only a plan that moved or a point that went says so (the same text as
/// a cancelled drag); otherwise empty, and the drag ends quietly.</summary>
inline std::wstring drag_end_hint(bool plan_moved, bool point_gone, const std::string& callsign, const std::vector<net::RouteEdit>& log) {
    return plan_moved || point_gone ? drag_cancel_hint(callsign, log) : std::wstring();
}

/// <summary>A waypoint drag on the map, over the plan it started on. The screen shows `move`'s plan while dragging; Esc calls `cancel`, a
/// release calls `drop`, which refuses (cancels) when the plan changed under the drag or the point is gone, so no stale index is used.</summary>
class DragState {
public:
    /// <summary>Begins on a movable waypoint; false (nothing started) for any other.</summary>
    bool start(const route::Plan& plan, const State& s, int flight, size_t wp) {
        active_ = false;
        if (flight < 0 || static_cast<size_t>(flight) >= plan.flights.size()) return false;
        const route::Flight& f = plan.flights[static_cast<size_t>(flight)];
        if (wp >= f.wps.size() || !briefmap::movable(f.wps[wp])) return false;
        start_ = plan;
        flight_ = flight;
        wp_ = wp;
        gen_ = s.plan_gen;
        last_x_ = f.wps[wp].x;
        last_z_ = f.wps[wp].z;
        moved_ = false;
        active_ = true;
        return true;
    }
    bool active() const { return active_; }
    /// <summary>The plan moved on from the generation the drag started on.</summary>
    bool plan_moved(uint64_t plan_gen) const { return plan_gen != gen_; }
    /// <summary>The dragged point no longer exists in `current`.</summary>
    bool point_gone(const route::Plan& current) const {
        return flight_ < 0 || static_cast<size_t>(flight_) >= current.flights.size() || wp_ >= current.flights[static_cast<size_t>(flight_)].wps.size();
    }
    /// <summary>Still the drag's plan and point: same generation, index in range.</summary>
    bool valid(const route::Plan& current, uint64_t plan_gen) const { return active_ && !plan_moved(plan_gen) && !point_gone(current); }
    /// <summary>The start plan with the point at (x, z) metres; the start plan when no drag is active.</summary>
    route::Plan move(float x, float z) {
        last_x_ = x;
        last_z_ = z;
        moved_ = true;
        return active_ ? briefmap::moved(start_, flight_, wp_, x, z) : start_;
    }
    /// <summary>Ends the drag and returns the plan to show again (the start plan; an empty plan when no drag was ever started, so check `active()` first).</summary>
    route::Plan cancel() {
        active_ = false;
        return start_;
    }
    /// <summary>Ends the drag. The moved plan to submit, or nullopt (cancelled) when it is stale or the point never moved (a plain click). The point is where the last `move` put it.</summary>
    std::optional<route::Plan> drop(const route::Plan& current, uint64_t plan_gen) {
        const bool ok = valid(current, plan_gen) && moved_;
        active_ = false;
        if (!ok) return std::nullopt;
        return briefmap::moved(start_, flight_, wp_, last_x_, last_z_);
    }
private:
    route::Plan start_;
    int flight_ = -1;
    size_t wp_ = 0;
    uint64_t gen_ = 0;
    bool active_ = false, moved_ = false;
    float last_x_ = 0, last_z_ = 0;
};

/// <summary>One row of the legs list: a waypoint with its speed, altitude (display unit, no suffix) and arrival.</summary>
struct LegRowV2 {
    std::wstring name, speed, alt, arrive;
    uint32_t colour = 0, speed_colour = 0, alt_colour = 0, arrive_colour = 0;  // colour = the name; the cells follow board 20
    bool selected = false;
    bool issue = false;  // a check failed on this point (the row also gets the red highlight)
};

namespace detail {

inline std::wstring grouped(long v) {
    std::wstring s = std::to_wstring(v < 0 ? -v : v);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), L",");
    return v < 0 ? L"-" + s : s;
}

/// <summary>"Take-off", "Marshal · hold 1:40", "Waypoint 4" (index + 1), "IP", "Tiran (target)".</summary>
inline std::wstring leg_name(const route::Flight& f, size_t i) {
    const route::Waypoint& w = f.wps[i];
    if (w.objective) return f.target_area.empty() ? L"Target" : wide(f.target_area) + L" (target)";
    if (w.cmd == route::Cmd::Waypoint) return L"Waypoint " + std::to_wstring(i + 1);
    std::wstring n = wide(cmd_name(w));
    if (w.cmd == route::Cmd::Marshal && w.loiter > 0) n += L" \u00B7 hold " + wide(span_text(w.loiter));
    return n;
}

/// <summary>The legs list's Speed cell of point i (the leg leaving it, stored on the next point): the indicated speed in the display unit, grouped; a dash without a leg.</summary>
inline std::wstring speed_cell(const route::Flight& f, size_t i, int unit) {
    const route::Waypoint* out = i + 1 < f.wps.size() ? &f.wps[i + 1] : nullptr;
    return out && out->speed_tas > 0 ? grouped(std::lround(route::ias_from_tas(out->speed_tas, out->alt) * (unit == 0 ? 1.94268f : 3.6f))) : std::wstring(kDashW);
}

/// <summary>The legs list's Altitude cell: feet or metres to the nearest 100, grouped.</summary>
inline std::wstring alt_cell(float metres, int unit) { return grouped(std::lround((unit == 0 ? metres * 3.28084f : metres) / 100.0f) * 100); }

}  // namespace detail

/// <summary>The rows for every waypoint of a flight, named by the waypoint, with a colour per cell (see LegRowV2).</summary>
inline std::vector<LegRowV2> leg_rows(const route::Flight& f, const std::vector<route::Issue>& issues, int flight, int unit, int clock_origin,
                                      int selected_wp, const hooks::LobbyGeometry::Deco& pal) {
    std::vector<LegRowV2> rows;
    for (size_t i = 0; i < f.wps.size(); ++i) {
        const route::Waypoint& w = f.wps[i];
        LegRowV2 r;
        r.name = detail::leg_name(f, i);
        // The Speed cell is the leg leaving this point (stored on the next waypoint); the last point has none.
        const route::Waypoint* out = i + 1 < f.wps.size() ? &f.wps[i + 1] : nullptr;
        r.speed = detail::speed_cell(f, i, unit);
        r.alt = detail::alt_cell(w.alt, unit);
        r.arrive = clock_text(route::arrival(f, i), clock_origin);
        r.selected = static_cast<int>(i) == selected_wp;
        bool issue = false;
        for (const route::Issue& is : issues) issue = issue || (is.flight == flight && is.wp == static_cast<int>(i));
        r.issue = issue;
        // A selected row is blue all through; else amber marks only a Speed or Alt set by hand and red only the Arrive of a leg with an issue.
        auto cell = [&](uint32_t special) { return r.selected ? pal.kTextSelected : special; };
        r.colour = cell(pal.kTextDefault);
        r.speed_colour = cell(out && out->set_speed ? pal.kAmber : pal.kTextDefault);
        r.alt_colour = cell(w.set_alt ? pal.kAmber : pal.kTextDefault);
        r.arrive_colour = cell(issue ? pal.kTextRed : pal.kTextDefault);
        rows.push_back(std::move(r));
    }
    return rows;
}

/// <summary>"1-7 of 9" for the rows shown from `scroll`; empty without rows.</summary>
inline std::wstring range_text(int scroll, int visible_rows, int total) {
    if (total <= 0) return L"";
    const int first = (std::min)(scroll, total - 1) + 1, last = (std::min)(scroll + (std::max)(1, visible_rows), total);
    return std::to_wstring(first) + kRangeDash + std::to_wstring(last) + L" of " + std::to_wstring(total);
}

/// <summary>The first row of a list of `total` rows `rows` high that shows row `selected` (-1: none), moving `current` the least.</summary>
inline int window_top(int current, int selected, int total, int rows) {
    const int n = (std::max)(1, rows);
    int top = std::clamp(current, 0, (std::max)(0, total - n));
    if (selected >= 0) {
        if (selected < top) top = selected;
        else if (selected >= top + n) top = selected - n + 1;
    }
    return std::clamp(top, 0, (std::max)(0, total - n));
}

/// <summary>"A-4B · Strike · cruise 294 kt · power 40% mil"; `cruise` and `power` are already dashes when unknown.</summary>
inline std::wstring perf_line(const std::wstring& type, const std::wstring& task, const std::wstring& cruise, const std::wstring& power) {
    return type + L" \u00B7 " + task + L" \u00B7 cruise " + cruise + L" \u00B7 power " + power;
}

/// <summary>`text` broken at spaces into at most `lines` lines of `box_px` pixels at `char_px` a character; a word longer than a line is cut,
/// and what does not fit in the last line is cut with the ellipsis.</summary>
inline std::vector<std::wstring> wrap_text(const std::wstring& text, int box_px, int char_px, int lines) {
    std::vector<std::wstring> out;
    const size_t width = char_px > 0 && box_px > 0 ? static_cast<size_t>(box_px / char_px) : 0;
    if (width == 0 || lines <= 0) return out;
    size_t pos = text.find_first_not_of(L' ');
    while (pos != std::wstring::npos && static_cast<int>(out.size()) < lines) {
        std::wstring rest = text.substr(pos);
        if (static_cast<int>(out.size()) == lines - 1 || rest.size() <= width) {
            out.push_back(fit_text(rest, box_px, char_px));
            break;
        }
        size_t cut = rest.rfind(L' ', width);
        if (cut == std::wstring::npos || cut == 0) cut = width;
        out.push_back(rest.substr(0, cut));
        const size_t next = rest.find_first_not_of(L' ', cut);
        pos = next == std::wstring::npos ? next : pos + next;
    }
    return out;
}

/// <summary>What the cached plan checks were run on: the plan generation, the shown flights with their loadouts and TOT asks, and the
/// agreed plan's packages. same_plan ignores the TOT asks, so they are compared here (NaN equals NaN).</summary>
struct CheckKey {
    struct Tot {
        float target = std::numeric_limits<float>::quiet_NaN();
        bool set = false;
        bool operator==(const Tot& o) const { return set == o.set && (target == o.target || (std::isnan(target) && std::isnan(o.target))); }
    };
    uint64_t plan_gen = ~0ull;
    std::vector<int> flights;
    std::vector<std::pair<bool, std::vector<net::LoadoutStation>>> loadouts;
    std::vector<Tot> tots;
    std::vector<std::vector<int>> packages;
    bool operator==(const CheckKey& o) const {
        return plan_gen == o.plan_gen && flights == o.flights && loadouts == o.loadouts && tots == o.tots && packages == o.packages;
    }
};

/// <summary>The TOT asks of the listed flights (an unknown flight counts as none).</summary>
inline std::vector<CheckKey::Tot> tot_stamps(const route::Plan& p, const std::vector<int>& flights) {
    std::vector<CheckKey::Tot> out;
    for (const int fi : flights) {
        CheckKey::Tot t;
        if (fi >= 0 && static_cast<size_t>(fi) < p.flights.size()) {
            t.target = p.flights[static_cast<size_t>(fi)].tot_target;
            t.set = p.flights[static_cast<size_t>(fi)].set_tot;
        }
        out.push_back(t);
    }
    return out;
}

/// <summary>What the checks need to know about one flight: its aircraft data (none: unknown) and its loadout's stores.</summary>
struct FlightPerf {
    std::optional<perf::Aircraft> aircraft;
    std::vector<perf::Store> load;
    bool loadout_known = false;  // false: the power would be for a clean aircraft, so it is not judged
};

/// <summary>The CheckInput of a plan from the flights' performance data (indexed by plan flight). Unknown data judges nothing: no
/// limits for an unknown type, a limit the data lacks refuses nothing, power and climb are NaN without complete data.</summary>
inline route::CheckInput check_input(std::vector<FlightPerf> perfs, std::vector<std::vector<int>> packages) {
    route::CheckInput in;
    auto shared = std::make_shared<const std::vector<FlightPerf>>(std::move(perfs));
    auto at = [shared](int f) -> const FlightPerf* { return f >= 0 && static_cast<size_t>(f) < shared->size() ? &(*shared)[static_cast<size_t>(f)] : nullptr; };
    constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
    in.limits = [at](int f) -> std::optional<route::Limits> {
        const FlightPerf* p = at(f);
        if (!p || !p->aircraft) return std::nullopt;
        auto or_else = [](float v, float def) { return std::isfinite(v) ? v : def; };
        const perf::Aircraft& a = *p->aircraft;
        return route::Limits{or_else(a.stall, 0.0f), or_else(a.max_sl, 1e9f), or_else(a.mach_limit, 1e9f)};
    };
    in.ceiling = [at](int f) {
        const FlightPerf* p = at(f);
        return p && p->aircraft && std::isfinite(p->aircraft->ceiling_m) && p->aircraft->ceiling_m > 0 ? p->aircraft->ceiling_m : kNan;
    };
    in.power = [at](int f, float tas, float alt) {
        const FlightPerf* p = at(f);
        if (!p || !p->aircraft || !p->aircraft->power_ok || !p->loadout_known) return kNan;
        const perf::Aircraft& a = *p->aircraft;
        const float drag = perf::drag_n(a, p->load, tas, alt), thrust = perf::mil_thrust_n(a.engine, tas / perf::isa(alt).sound, alt);
        return std::isfinite(drag) && std::isfinite(thrust) && thrust > 0 ? drag / thrust : kNan;
    };
    in.climb = [at](int f, float tas, float alt) {
        const FlightPerf* p = at(f);
        return p && p->aircraft && p->loadout_known ? perf::climb_rate(*p->aircraft, p->load, tas, alt) : kNan;
    };
    in.packages = std::move(packages);
    return in;
}

}  // namespace LazyWorks::SF2Patch::brief
