// The lobby's route table on this PC (v22): the counterpart of loadout_sync.cpp for flight routes. The shared mission is
// kept as it was received; before each load the table's entries (the host's order) are put on that text and written as a
// copy beside it, which the game then loads. The host's own copy is the file its publish hashes, so it is never rewritten.
// See lazy-sf2-recon: recon-notes §36.
//
// Everything here runs on the menu thread: the network threads only fill the tables read through host_routes and
// world_routes.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "hooks/hooks.h"
#include "hooks/route_absorb.h"
#include "hooks/route_lineup.h"
#include "hooks/route_wire.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

// Menu thread only.
uint32_t g_id = 0;  // the held mission (0: none)
bool g_have = false;
std::wstring g_text;  // its text as received
bool g_utf16 = false;
route::Plan g_plan;  // parsed from g_text
uint32_t g_prepared_id = 0, g_prepared_newest = 0;  // what route_apply_to_file last prepared: the newest entry it put on
uint32_t g_loaded_id = 0, g_loaded_newest = 0;      // ... and what the game loaded last
uint32_t g_lined_id = 0;                             // host: the mission the line-up ran for
route::Plan g_cur;                                   // route_current_plan's answer
uint32_t g_cur_id = 0, g_cur_newest = UINT32_MAX;
bool g_cur_ok = false;

void log_once(const std::string& text) {
    static std::set<std::string> seen;
    if (seen.size() < 128 && seen.insert(text).second) LOG("route: %s", text.c_str());
}

bool fetch(uint32_t after, std::vector<net::RouteEdit>* out, uint32_t* mission, uint32_t* seq) {
    out->clear();
    *mission = 0;
    *seq = 0;
    switch (net_session_role()) {
    case NetRole::Host: return host_routes(after, out, mission, seq);
    case NetRole::Client: return world_routes(after, out, mission, seq);
    default: return false;
    }
}

/// <summary>The held mission's entries, oldest first, and the table's newest number. Empty when the table is for another
/// mission (a pilot applies only the entries of the mission it holds).</summary>
void held_entries(std::vector<net::RouteEdit>* out, uint32_t* seq) {
    uint32_t mission = 0;
    if (!fetch(0, out, &mission, seq) || mission != g_id) {
        out->clear();
        *seq = 0;
    }
}

void hold(uint32_t id, const std::vector<uint8_t>& msn) {
    if (g_have && g_id == id) return;
    g_have = false;
    g_cur_ok = false;
    g_id = id;
    g_prepared_id = g_loaded_id = 0;
    g_plan = route::Plan{};
    if (!id) return;
    if (!route::decode_text(msn, &g_text, &g_utf16)) {
        LOG("route: the mission's text is not UTF-16LE or 8-bit; its routes cannot be shared");
        return;
    }
    g_plan = route::parse_plan(g_text);
    g_have = true;
}

bool read_all(const std::wstring& path, std::vector<uint8_t>* out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= net::kMissionMaxRaw;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(f, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) && got == out->size();
    }
    CloseHandle(f);
    return ok;
}

/// <summary>Writes the file whole to a temp name beside it, then renames it over `path`.</summary>
bool write_atomic(const std::wstring& path, const std::vector<uint8_t>& data) {
    const std::wstring tmp = path + L".tmp";
    if (tmp.size() >= MAX_PATH) return false;
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    CloseHandle(f);
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

const char* refusal_text(net::RouteResult r) {
    switch (r) {
    case net::RouteResult::Stored: return "";
    case net::RouteResult::WrongMission:
    case net::RouteResult::WrongEpoch:
    case net::RouteResult::NoModel:
    case net::RouteResult::NoMission: return "The mission changed. Try again in a moment.";
    case net::RouteResult::NotLead: return "Only the flight lead can change this route.";
    case net::RouteResult::NotPackage: return "That flight is not in your package.";
    case net::RouteResult::Stale: return "The plan changed. Check it and try again.";
    case net::RouteResult::HostOnly: return "Only the host can undo.";
    case net::RouteResult::NoUndoTarget: return "There is nothing to undo.";
    case net::RouteResult::TooBig: return "The change is too big to send.";
    case net::RouteResult::FixedPoint: return "Take-off, departure and landing points are fixed.";
    case net::RouteResult::Launched: return "The flight has launched. Changes are closed.";
    case net::RouteResult::Full: return "No more route changes can be made in this session.";
    default: return "The change is not valid.";
    }
}

std::string ascii_summary(const std::string& in) {
    std::string out;
    for (const char c : in) {
        if (out.size() >= net::kRouteMaxSummary) break;
        out.push_back(c >= 0x20 && c < 0x7f ? c : '?');
    }
    return out;
}

}  // namespace

void route_mission_held(uint32_t mission_id, const std::vector<uint8_t>& msn) { hold(mission_id, msn); }

std::filesystem::path route_apply_to_file(const std::filesystem::path& msn, uint32_t mission_id) {
    g_prepared_id = 0;
    if (net_session_role() == NetRole::None || mission_id == 0) return msn;
    if (!g_have || g_id != mission_id) {
        std::vector<uint8_t> bytes;
        if (!read_all(msn.wstring(), &bytes)) return msn;
        hold(mission_id, bytes);
        if (!g_have) return msn;
    }
    std::vector<net::RouteEdit> entries;
    uint32_t seq = 0;
    held_entries(&entries, &seq);
    g_prepared_id = mission_id;
    g_prepared_newest = entries.empty() ? 0 : entries.back().seq;
    if (entries.empty()) return msn;
    std::vector<bool> touched;
    size_t skipped = 0;
    const route::Plan plan = route::apply_entries(g_plan, entries, &touched, &skipped);
    if (skipped)
        log_once(std::to_string(skipped) + " flights of the table's edits are not in this PC's copy of the mission; they are not applied");
    const std::vector<route::Flight> changed = route::changed_flights(g_plan, plan);
    if (changed.empty()) {
        LOG("route: applied %zu edits (seq %u..%u): the routes are the file's", entries.size(), entries.front().seq, entries.back().seq);
        return msn;
    }
    // The game shows the loaded file's name in the Hangar and the Debrief, so the copy keeps the name (world_NNN.msn) in a
    // folder of its own beside the original.
    const std::filesystem::path folder = msn.parent_path() / L"route";
    std::error_code ec;
    std::filesystem::create_directory(folder, ec);
    const std::filesystem::path copy = folder / msn.filename();
    if (!write_atomic(copy.wstring(), route::encode_text(route::apply_flights(g_text, changed), g_utf16))) {
        LOG("route: ERR could not write %ls; the mission loads without the route edits", copy.c_str());
        g_prepared_id = 0;
        return msn;
    }
    LOG("route: applied %zu edits (seq %u..%u) to %zu flights: %ls", entries.size(), entries.front().seq, entries.back().seq,
        changed.size(), copy.c_str());
    return copy;
}

void route_load_ok() {
    g_loaded_id = g_prepared_id;
    g_loaded_newest = g_prepared_newest;
}

bool route_reload_due(uint32_t mission_id) {
    if (net_session_role() == NetRole::None || !g_have || g_id != mission_id) return false;
    std::vector<net::RouteEdit> entries;
    uint32_t seq = 0;
    held_entries(&entries, &seq);
    const uint32_t newest = entries.empty() ? 0 : entries.back().seq;
    return newest != (g_loaded_id == mission_id ? g_loaded_newest : 0);
}

void route_session_end() {
    g_id = g_prepared_id = g_loaded_id = g_lined_id = 0;
    g_have = g_cur_ok = false;
    g_text.clear();
    g_plan = route::Plan{};
    g_cur = route::Plan{};
}

const route::Plan& route_current_plan() {
    if (!g_have) {
        g_cur = route::Plan{};
        g_cur_ok = false;
        return g_cur;
    }
    std::vector<net::RouteEdit> entries;
    uint32_t mission = 0, seq = 0;
    fetch(UINT32_MAX, &entries, &mission, &seq);  // just the numbers: the entries are copied only on a change
    const uint32_t newest = mission == g_id ? seq : 0;
    if (g_cur_ok && g_cur_id == g_id && g_cur_newest == newest) return g_cur;
    held_entries(&entries, &seq);
    std::vector<bool> touched;
    size_t skipped = 0;
    g_cur = route::apply_entries(g_plan, entries, &touched, &skipped);
    g_cur_id = g_id;
    g_cur_newest = newest;
    g_cur_ok = true;
    return g_cur;
}

const route::Plan& route_pristine_plan() { return g_plan; }

bool route_submit(net::RouteKind kind, std::string summary, const route::Plan& before, const route::Plan& after,
                  std::string& refusal, uint32_t undoes) {
    const NetRole role = net_session_role();
    if (role == NetRole::None || !g_have) {
        refusal = "There is no shared mission.";
        return false;
    }
    net::RouteEdit e;
    e.mission_id = g_id;
    e.kind = kind;
    e.undoes = undoes;
    e.summary = ascii_summary(summary);
    std::vector<net::RouteEdit> none;
    uint32_t mission = 0, seq = 0;
    fetch(UINT32_MAX, &none, &mission, &seq);
    e.base_seq = mission == g_id ? seq : 0;
    if (route::base_moved(before, after, route_current_plan())) {
        refusal = refusal_text(net::RouteResult::Stale);  // the caller's plan is older than what this PC holds
        return false;
    }
    for (size_t i = 0; i < after.flights.size() && i < g_plan.flights.size(); ++i) {
        if (i < before.flights.size() && route::same_route(before.flights[i], after.flights[i])) continue;
        if (after.flights[i].wps.size() > static_cast<size_t>(net::kRouteMaxWaypoints)) {
            refusal = "That route has too many waypoints.";
            return false;
        }
        e.after.push_back(route::to_wire(after.flights[i], static_cast<uint32_t>(i)));
    }
    if (e.after.empty()) {
        refusal = "Nothing was changed.";
        return false;
    }
    const size_t bytes = net::route_edit_size(e);
    if (e.after.size() > static_cast<size_t>(net::kRouteMaxFlights) || bytes == 0 || bytes > net::kRouteEditMax) {
        refusal = refusal_text(net::RouteResult::TooBig);
        return false;
    }
    if (role == NetRole::Host) {
        net::RouteResult r{};
        if (!host_route_local(e, &r)) {
            refusal = "The lobby is not hosted.";
            return false;
        }
        if (r != net::RouteResult::Stored) {
            refusal = refusal_text(r);
            return false;
        }
        return true;
    }
    if (!world_route_send(e)) {
        refusal = "Too many changes are waiting to be sent. Try again in a moment.";
        return false;
    }
    return true;
}

bool route_undo(uint32_t seq, std::string summary, std::string& refusal) {
    if (net_session_role() != NetRole::Host || !g_have) {
        refusal = refusal_text(net::RouteResult::HostOnly);
        return false;
    }
    std::vector<net::RouteEdit> entries;
    uint32_t newest = 0;
    held_entries(&entries, &newest);
    const net::RouteEdit* target = nullptr;
    for (const net::RouteEdit& e : entries)
        if (e.seq == seq) target = &e;
    if (!target) {
        refusal = refusal_text(net::RouteResult::NoUndoTarget);
        return false;
    }
    const route::Plan before = route_current_plan();
    route::Plan after = before;
    for (const net::RouteFlight& w : target->after) {
        size_t at = g_plan.flights.size();
        for (size_t i = 0; i < g_plan.flights.size(); ++i)
            if (g_plan.flights[i].section == w.section) at = i;
        if (at == g_plan.flights.size() || w.flight_key != at) {
            refusal = refusal_text(net::RouteResult::Invalid);
            return false;
        }
        after.flights[at] = g_plan.flights[at];  // the file's flight, unless an older state of it is in the entry
        for (const net::RouteFlight& old : target->before)
            if (old.section == w.section && !route::from_wire(old, g_plan.flights[at], &after.flights[at])) {
                refusal = refusal_text(net::RouteResult::Invalid);
                return false;
            }
    }
    return route_submit(net::RouteKind::Undo, std::move(summary), before, after, refusal, seq);
}

bool route_poll_refusal(std::string* text) {
    net::RouteResult r{};
    uint32_t base = 0;
    if (!world_route_refusal(&r, &base)) return false;
    *text = refusal_text(r);
    return true;
}

bool route_entries(std::vector<net::RouteEdit>* out) {
    out->clear();
    if (!g_have) return false;
    uint32_t seq = 0;
    held_entries(out, &seq);
    return true;
}

route::Plan route_agreed_plan() {
    std::vector<net::RouteEdit> entries;
    if (!route_entries(&entries)) return g_plan;
    return route::agreed_plan(g_plan, entries);
}

bool route_plan_before_newest(route::Plan* out) {
    std::vector<net::RouteEdit> entries;
    if (!route_entries(&entries) || entries.empty()) return false;
    entries.pop_back();
    std::vector<bool> touched;
    size_t skipped = 0;
    *out = route::apply_entries(g_plan, entries, &touched, &skipped);
    return true;
}

void route_host_published(uint32_t mission_id, const std::vector<uint8_t>& msn) {
    hold(mission_id, msn);
    if (!g_have || g_id != mission_id) return;
    net::RouteModel model;
    model.mission_id = mission_id;
    const std::vector<std::vector<int>> pkgs = route::packages(g_plan);
    for (size_t i = 0; i < g_plan.flights.size() && i < static_cast<size_t>(net::kSeatFlights); ++i) {
        const route::Flight& f = g_plan.flights[i];
        if (f.alignment != "friendly") continue;
        net::RouteModelFlight m;
        m.section = static_cast<uint16_t>(f.section);
        m.flight_key = static_cast<uint32_t>(i);
        for (size_t p = 0; p < pkgs.size(); ++p)
            if (std::find(pkgs[p].begin(), pkgs[p].end(), static_cast<int>(i)) != pkgs[p].end()) m.package = static_cast<int>(p);
        m.base = route::to_wire(f, static_cast<uint32_t>(i)).wps;
        model.flights.push_back(m);
    }
    if (!host_route_model(std::move(model)) || g_lined_id == mission_id) return;
    g_lined_id = mission_id;
    route_host_lineup();
}

void route_host_lineup() {
    if (net_session_role() != NetRole::Host || !g_have) return;
    // The flights a human sits in, from the lobby's roster.
    net::HostCore::LobbyView view;
    std::vector<int> seated;
    if (!host_lobby_view(&view)) return;
    for (size_t i = 0; i < view.count; ++i) {
        const net::LobbyRow& r = view.rows[i];
        if (r.seat == net::kNoSeat || !(r.callsign[0] || (r.flags & net::kLobbyRowHost))) continue;
        const int flight = r.seat / net::kSeatMembers;
        if (std::find(seated.begin(), seated.end(), flight) == seated.end()) seated.push_back(flight);
    }
    std::vector<net::RouteEdit> entries;
    uint32_t seq = 0;
    held_entries(&entries, &seq);
    std::vector<bool> touched(g_plan.flights.size(), false);
    for (const net::RouteEdit& e : entries)
        for (const net::RouteFlight& w : e.after)
            if (w.flight_key < touched.size()) touched[w.flight_key] = true;
    const route::LineupScope scope = route::lineup_scope(route::packages(g_plan), seated, touched);
    if (scope.packages == 0) return;
    const route::Plan lined = route::line_up(g_plan, scope.pilots);
    // Friendly flights the model holds that differ: the packages taken, and every other flight when line_up had to shift the plan.
    std::vector<size_t> changed;
    for (size_t i = 0; i < lined.flights.size() && i < static_cast<size_t>(net::kSeatFlights); ++i) {
        if (g_plan.flights[i].alignment == "friendly" && !touched[i] && !route::same_route(g_plan.flights[i], lined.flights[i])) changed.push_back(i);
    }
    if (changed.empty()) return;
    std::sort(changed.begin(), changed.end());
    // One entry takes at most 16 flights and 6000 bytes: a bigger line-up goes in as several (their flights differ).
    size_t entries_made = 0, taken = 0;
    std::string refusal;
    for (size_t at = 0; at < changed.size();) {
        net::RouteEdit trial;
        route::Plan part = g_plan;
        size_t n = 0;
        for (; at + n < changed.size() && n < static_cast<size_t>(net::kRouteMaxFlights); ++n) {
            const size_t i = changed[at + n];
            trial.after.push_back(route::to_wire(lined.flights[i], static_cast<uint32_t>(i)));
            if (n > 0 && net::route_edit_size(trial) > net::kRouteEditMax) break;
        }
        for (size_t k = 0; k < n; ++k) part.flights[changed[at + k]] = lined.flights[changed[at + k]];
        if (!route_submit(net::RouteKind::LineUp, "Line-up", g_plan, part, refusal)) {
            LOG("route: line-up: not stored (%s)", refusal.c_str());
            break;
        }
        ++entries_made;
        taken += n;
        at += n;
    }
    LOG("route: line-up: %zu flights changed in %zu entries (%zu packages with a seated pilot)", taken, entries_made, scope.packages);
}

}  // namespace LazyWorks::SF2Patch::hooks
