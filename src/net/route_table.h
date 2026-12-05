#pragma once
// The route edits of the host's mission, as the lobby shares them (v22): a change log of whole flight states, numbered in
// the order the host took them. The host keeps the table (HostCore guards it with its mission lock) and each pilot keeps
// a copy of what the host has sent it. Same shape as LoadoutTable. No network or game calls (unit tested).
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <utility>
#include <vector>

#include "net/loadout_table.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

enum class RouteResult : uint8_t {
    Stored,        // taken: it has a new number and goes to every pilot
    WrongMission,  // the edit is for another mission than the host's
    WrongEpoch,    // the edit was made against another generation of the table
    NotLead,       // the sender does not lead the flight of the edit's first `after` flight
    NotPackage,    // another `after` flight is not in the first one's package
    NoModel,       // the host has not published the flights of this mission (who leads which section, the packages)
    Stale,         // a flight the edit touches has an entry newer than its base_seq: "The plan changed. Check it and try again."
    HostOnly,      // a pilot's Undo
    NoUndoTarget,  // an Undo that names no entry of the table
    TooBig,        // over kRouteEditMax bytes
    Invalid,       // malformed: counts, text, numbers, no `after` flight, or a (section, flight_key) the host's model does not hold
    Full,          // the table, or the sender's share of it, is full
    NoMission,     // the host has no mission yet
    Launched,      // the lobby is flying: the routes are fixed until it is back in the menus
    FixedPoint,    // a pilot's edit changes a fixed point (take-off, depart, approach, line-up, touchdown)
};

/// <summary>The seats humans fly (seat bytes, the host's included): who leads each flight.</summary>
class SeatLeads {
public:
    void add(int seat) {
        if (seat >= 0 && seat < kNoSeat) seats_.push_back(seat);
    }
    /// <summary>The lowest human seat in flight `flight` (its index in the mission's list), or -1 when no human flies it.</summary>
    int lead_of(uint32_t flight) const {
        int best = -1;
        for (const int s : seats_)
            if (static_cast<uint32_t>(s / kSeatMembers) == flight && (best < 0 || s < best)) best = s;
        return best;
    }

private:
    std::vector<int> seats_;
};

/// <summary>The host's own view of a mission's flights, plain data copied in on the menu thread when the mission is
/// published (the table never calls back): each [AircraftMissionNNN] section with the flight index the seats use and
/// the package it belongs to (-1: none).</summary>
struct RouteModelFlight {
    uint16_t section = 0;
    uint32_t flight_key = 0;
    int package = -1;
    std::vector<RouteWaypoint> base;  // the flight as the mission file has it (the host's own copy); empty: unknown
};
struct RouteModel {
    uint32_t mission_id = 0;
    std::vector<RouteModelFlight> flights;
    const RouteModelFlight* find(uint16_t section) const {
        for (const RouteModelFlight& f : flights)
            if (f.section == section) return &f;
        return nullptr;
    }
};

class RouteTable {
public:
    static constexpr size_t kMaxEntries = 256;
    static constexpr size_t kMaxPerOrigin = 64;   // entries one pilot may hold, so one cannot fill the table
    static constexpr size_t kHostReserve = 32;    // entries only the host may take (its Undo and line-up must always fit)

    uint32_t mission() const { return mission_; }
    /// <summary>The number of the newest entry taken (numbers keep counting across missions).</summary>
    uint32_t seq() const { return seq_; }
    uint8_t epoch() const { return epoch_; }
    size_t size() const { return e_.size(); }

    /// <summary>The host's flights of its mission (model.mission_id); until it matches the table's mission every edit is
    /// refused NoModel. Another mission drops it.</summary>
    void set_model(RouteModel model) { model_ = std::move(model); }

    /// <summary>The host's mission is now `mission` (0: none): every entry goes when it is another one.</summary>
    void reset(uint32_t mission) {
        if (mission == mission_) return;
        mission_ = mission;
        e_.clear();
        model_ = RouteModel{};
        bump_epoch();
    }
    /// <summary>Forgets everything, the count included (a pilot whose host started a new session).</summary>
    void clear_all() {
        mission_ = 0;
        seq_ = 0;
        epoch_ = 0;
        e_.clear();
        model_ = RouteModel{};
    }
    /// <summary>A pilot: the host's table generation is another one: the held entries go.</summary>
    void adopt_epoch(uint8_t epoch) {
        if (epoch == epoch_) return;
        epoch_ = epoch;
        mission_ = 0;
        e_.clear();
    }

    /// <summary>The host takes an edit for its mission from a pilot (sender_seat, a seat byte; -1 none) or from itself
    /// (kLoadoutSenderHost), whose entries skip the lead and package checks but not the others. Every section of the edit
    /// must be one the model holds with the same flight_key. A pilot leads when it holds the lowest human seat of the
    /// model's flight of `after[0]`, and his edit holds that one flight only (else NotPackage). A taken edit gets
    /// the next number, the table's epoch and `before` filled by the host: the newest state this table holds for each
    /// touched section (a section with no entry yet is left out, meaning "as in the mission file"), whatever the sender
    /// sent. A pilot holds at most kMaxPerOrigin entries (by `in.origin`) and leaves kHostReserve for the host. An
    /// edit's epoch 0 means the sender holds none yet.</summary>
    RouteResult submit(const RouteEdit& in, int sender_seat, const SeatLeads& leads) {
        if (mission_ == 0) return RouteResult::NoMission;
        if (in.mission_id != mission_) return RouteResult::WrongMission;
        if (in.epoch != 0 && in.epoch != epoch_) return RouteResult::WrongEpoch;
        const size_t bytes = route_edit_size(in);
        if (bytes == 0) return RouteResult::Invalid;
        if (bytes > kRouteEditMax) return RouteResult::TooBig;
        if (model_.mission_id != mission_) return RouteResult::NoModel;
        if (!in_model(in.after) || !in_model(in.before)) return RouteResult::Invalid;
        const bool host = sender_seat == kLoadoutSenderHost;
        if (in.base_seq > seq_) return RouteResult::Stale;
        if (!host) {
            if (in.kind == RouteKind::Undo) return RouteResult::HostOnly;
            const RouteModelFlight* first = model_.find(in.after[0].section);
            const int lead = leads.lead_of(first->flight_key);
            if (sender_seat < 0 || lead != sender_seat) return RouteResult::NotLead;
            if (in.after.size() != 1) return RouteResult::NotPackage;  // a pilot edits his own flight alone
            if (!keeps_fixed_points(in)) return RouteResult::FixedPoint;
        }
        if (in.kind == RouteKind::Undo && !holds(in.undoes)) return RouteResult::NoUndoTarget;
        for (const RouteEdit& e : e_) {
            if (e.seq <= in.base_seq) continue;
            for (const RouteFlight& a : e.after)
                for (const RouteFlight& b : in.after)
                    if (a.section == b.section) return RouteResult::Stale;
        }
        if (e_.size() >= (host ? kMaxEntries : kMaxEntries - kHostReserve)) return RouteResult::Full;
        if (!host && std::count_if(e_.begin(), e_.end(), [&](const RouteEdit& e) { return e.origin == in.origin; }) >=
                         static_cast<std::ptrdiff_t>(kMaxPerOrigin))
            return RouteResult::Full;
        RouteEdit stored = in;
        stored.before.clear();
        for (const RouteFlight& f : in.after)
            for (size_t i = e_.size(); i > 0; --i) {
                const RouteFlight* prev = nullptr;
                for (const RouteFlight& g : e_[i - 1].after)
                    if (g.section == f.section) prev = &g;
                if (!prev) continue;
                stored.before.push_back(*prev);
                break;
            }
        if (route_edit_size(stored) > kRouteEditMax) return RouteResult::TooBig;
        stored.seq = ++seq_;
        stored.epoch = epoch_;
        e_.push_back(std::move(stored));
        return RouteResult::Stored;
    }

    /// <summary>A pilot keeps what the host sent it. An entry of another mission than the held one starts the table over
    /// for that mission; one no newer than the held number is ignored. True when it was kept.</summary>
    bool store_remote(const RouteEdit& in) {
        if (in.mission_id == 0 || in.seq == 0) return false;
        adopt_epoch(in.epoch);
        if (in.mission_id != mission_) {  // the host's generation counts, not ours
            mission_ = in.mission_id;
            e_.clear();
        }
        if (in.seq <= seq_ || e_.size() >= kMaxEntries) return false;
        e_.push_back(in);
        seq_ = in.seq;
        return true;
    }

    /// <summary>The entries numbered after `after`, oldest first, at most `max`.</summary>
    std::vector<RouteEdit> since(uint32_t after, size_t max = static_cast<size_t>(-1)) const {
        std::vector<RouteEdit> out;
        for (const RouteEdit& e : e_) {
            if (e.seq <= after) continue;
            if (out.size() >= max) break;
            out.push_back(e);
        }
        return out;
    }

private:
    /// <summary>Every flight is a section of the model with its flight_key, and no section comes twice.</summary>
    /// <summary>False when a pilot's edit changes a fixed point of its flight against the state the table holds (else the host's copy of
    /// the mission file's flight; none of either: refused; the sender's `before` is never used): one added or removed, or its x, z, alt or
    /// loiter changed, or its speed when the point before it is fixed in both states, or the speed stored on the point after a Depart (a
    /// nav point's speed cell lives on the point after it). The take-off time is not a point field.</summary>
    bool keeps_fixed_points(const RouteEdit& in) const {
        const RouteFlight& now = in.after[0];
        const std::vector<RouteWaypoint>* base = nullptr;
        for (size_t i = e_.size(); i > 0 && !base; --i)
            for (const RouteFlight& g : e_[i - 1].after)
                if (g.section == now.section) base = &g.wps;
        if (!base) {
            const RouteModelFlight* m = model_.find(now.section);
            if (m && !m->base.empty()) base = &m->base;
        }
        if (!base) return false;
        std::vector<size_t> was, is;
        for (size_t i = 0; i < base->size(); ++i)
            if (route_cmd_fixed((*base)[i].cmd)) was.push_back(i);
        for (size_t i = 0; i < now.wps.size(); ++i)
            if (route_cmd_fixed(now.wps[i].cmd)) is.push_back(i);
        if (was.size() != is.size()) return false;
        if (!was.empty() && is[0] != was[0]) return false;
        for (size_t k = 0; k < is.size(); ++k) {
            if (k >= 1 && was[k] - was[k - 1] == 1 && is[k] - is[k - 1] != 1) return false;
            const RouteWaypoint& a = (*base)[was[k]];
            const RouteWaypoint& b = now.wps[is[k]];
            if (a.cmd != b.cmd || a.x != b.x || a.z != b.z || a.alt != b.alt || a.loiter != b.loiter) return false;
            const bool prev_fixed = was[k] == 0 || route_cmd_fixed((*base)[was[k] - 1].cmd);
            if (prev_fixed && a.speed != b.speed) return false;
            if (a.cmd == kRouteCmdDepart && was[k] + 1 < base->size() && is[k] + 1 < now.wps.size() && (*base)[was[k] + 1].speed != now.wps[is[k] + 1].speed)
                return false;
        }
        return true;
    }
    bool in_model(const std::vector<RouteFlight>& l) const {
        for (size_t i = 0; i < l.size(); ++i) {
            const RouteModelFlight* m = model_.find(l[i].section);
            if (!m || m->flight_key != l[i].flight_key) return false;
            for (size_t k = i + 1; k < l.size(); ++k)
                if (l[k].section == l[i].section) return false;
        }
        return true;
    }
    void bump_epoch() {
        if (++epoch_ == 0) epoch_ = 1;  // 0 is "none held yet" on the wire
    }
    bool holds(uint32_t seq) const {
        for (const RouteEdit& e : e_)
            if (e.seq == seq) return true;
        return false;
    }

    uint32_t mission_ = 0, seq_ = 0;
    uint8_t epoch_ = 0;
    RouteModel model_;
    std::vector<RouteEdit> e_;
};

}  // namespace LazyWorks::SF2Patch::net
