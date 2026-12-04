#pragma once
// The route edits of the host's mission, as the lobby shares them (v22): a change log of whole flight states, numbered in
// the order the host took them. The host keeps the table (HostCore guards it with its mission lock) and each pilot keeps
// a copy of what the host has sent it. Same shape as LoadoutTable. No network or game calls (unit tested).
#include <cstddef>
#include <cstdint>
#include <functional>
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
    Stale,         // a flight the edit touches has an entry newer than its base_seq: "The plan changed. Check it and try again."
    HostOnly,      // a pilot's Undo
    NoUndoTarget,  // an Undo that names no entry of the table
    TooBig,        // over kRouteEditMax bytes
    Invalid,       // malformed: counts, text, numbers or no `after` flight
    Full,          // the table holds kMaxEntries entries already
    NoMission,     // the host has no mission yet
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

class RouteTable {
public:
    static constexpr size_t kMaxEntries = 256;
    /// <summary>Whether the mission section `other` is in the package of the one `lead` belongs to, on the host's model.</summary>
    using PackageFn = std::function<bool(uint16_t lead_section, uint16_t other_section)>;

    uint32_t mission() const { return mission_; }
    /// <summary>The number of the newest entry taken (numbers keep counting across missions).</summary>
    uint32_t seq() const { return seq_; }
    uint8_t epoch() const { return epoch_; }
    size_t size() const { return e_.size(); }

    /// <summary>The package check of submit(); unset, only the first `after` flight's own flight is allowed.</summary>
    void set_package(PackageFn f) { package_ = std::move(f); }

    /// <summary>The host's mission is now `mission` (0: none): every entry goes when it is another one.</summary>
    void reset(uint32_t mission) {
        if (mission == mission_) return;
        mission_ = mission;
        e_.clear();
        bump_epoch();
    }
    /// <summary>Forgets everything, the count included (a pilot whose host started a new session).</summary>
    void clear_all() {
        mission_ = 0;
        seq_ = 0;
        epoch_ = 0;
        e_.clear();
    }
    /// <summary>A pilot: the host's table generation is another one: the held entries go.</summary>
    void adopt_epoch(uint8_t epoch) {
        if (epoch == epoch_) return;
        epoch_ = epoch;
        mission_ = 0;
        e_.clear();
    }

    /// <summary>The host takes an edit for its mission from a pilot (sender_seat, a seat byte; -1 none) or from itself
    /// (kLoadoutSenderHost), whose entries skip the lead and package checks but not the others. A taken edit gets the next
    /// number and the table's epoch. An edit's epoch 0 means the sender holds none yet.</summary>
    RouteResult submit(const RouteEdit& in, int sender_seat, const SeatLeads& leads) {
        if (mission_ == 0) return RouteResult::NoMission;
        if (in.mission_id != mission_) return RouteResult::WrongMission;
        if (in.epoch != 0 && in.epoch != epoch_) return RouteResult::WrongEpoch;
        const size_t bytes = route_edit_size(in);
        if (bytes == 0) return RouteResult::Invalid;
        if (bytes > kRouteEditMax) return RouteResult::TooBig;
        const bool host = sender_seat == kLoadoutSenderHost;
        if (!host) {
            if (in.kind == RouteKind::Undo) return RouteResult::HostOnly;
            const uint32_t key = in.after[0].flight_key;
            const int lead = leads.lead_of(key);
            if (sender_seat < 0 || lead != sender_seat) return RouteResult::NotLead;
            for (const RouteFlight& f : in.after)
                if (f.flight_key != key && !(package_ && package_(in.after[0].section, f.section))) return RouteResult::NotPackage;
        }
        for (size_t i = 0; i < in.after.size(); ++i)
            for (size_t k = i + 1; k < in.after.size(); ++k)
                if (in.after[i].section == in.after[k].section) return RouteResult::Invalid;
        if (in.kind == RouteKind::Undo && !holds(in.undoes)) return RouteResult::NoUndoTarget;
        for (const RouteEdit& e : e_) {
            if (e.seq <= in.base_seq) continue;
            for (const RouteFlight& a : e.after)
                for (const RouteFlight& b : in.after)
                    if (a.section == b.section) return RouteResult::Stale;
        }
        if (e_.size() >= kMaxEntries) return RouteResult::Full;
        RouteEdit stored = in;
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
    PackageFn package_;
    std::vector<RouteEdit> e_;
};

}  // namespace LazyWorks::SF2Patch::net
