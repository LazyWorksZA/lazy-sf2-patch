#pragma once
// The aircraft loadouts of the host's mission, as the lobby shares them (v18): the latest edit of each aircraft, numbered
// in the order the host took them. The host keeps the table (HostCore guards it with its mission lock) and each client
// keeps a copy of what the host has sent it. No network or game calls (unit tested).
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>submit(): sender_seat of the host's own edits, which may touch any flight.</summary>
inline constexpr int kLoadoutSenderHost = -2;

enum class LoadoutResult : uint8_t {
    Stored,        // taken: it has a new number and goes to every pilot
    Unchanged,     // the aircraft already has exactly these stores
    WrongMission,  // the edit is for another mission than the host's
    NotSeated,     // the sender does not sit in that flight
    Full,          // the table holds kMaxEntries aircraft already
    NoMission,     // the host has no mission yet
};

class LoadoutTable {
public:
    static constexpr size_t kMaxEntries = 512;

    uint32_t mission() const { return mission_; }
    /// <summary>The number of the newest edit taken (numbers keep counting across missions, so a pilot that holds number n
    /// asks for the ones after it whatever the mission).</summary>
    uint32_t seq() const { return seq_; }
    uint8_t epoch() const { return epoch_; }
    size_t size() const { return e_.size(); }

    /// <summary>The host's mission is now `mission` (0: none): every entry goes when it is another one.</summary>
    void reset(uint32_t mission) {
        if (mission == mission_) return;
        mission_ = mission;
        e_.clear();
        ++epoch_;  // a pilot holding the old table can tell, even if the mission id comes back
    }
    /// <summary>Forgets everything, the count included (a pilot whose host started a new session).</summary>
    void clear_all() {
        mission_ = 0;
        seq_ = 0;
        epoch_ = 0;
        e_.clear();
    }
    /// <summary>A pilot: the host's table generation is another one (its table was cleared): the held edits go.</summary>
    void adopt_epoch(uint8_t epoch) {
        if (epoch == epoch_) return;
        epoch_ = epoch;
        mission_ = 0;
        e_.clear();
    }

    /// <summary>The host takes an edit: for its mission, from a pilot seated in the flight (sender_seat, a seat byte; -1
    /// none) or from itself (kLoadoutSenderHost), whose flights are all open. A taken edit gets the next number.</summary>
    LoadoutResult submit(AircraftLoadout in, int sender_seat) {
        if (mission_ == 0) return LoadoutResult::NoMission;
        if (in.mission_id != mission_) return LoadoutResult::WrongMission;
        if (sender_seat != kLoadoutSenderHost) {
            Seat s;
            if (sender_seat < 0 || !seat_from_byte(seat_wire(sender_seat), &s) || s.flight != in.flight)
                return LoadoutResult::NotSeated;
        }
        AircraftLoadout* at = find(in.flight, in.member);
        if (at && at->same_stores(in)) return LoadoutResult::Unchanged;
        if (!at && e_.size() >= kMaxEntries) return LoadoutResult::Full;
        in.seq = ++seq_;
        if (at)
            *at = std::move(in);
        else
            e_.push_back(std::move(in));
        return LoadoutResult::Stored;
    }

    /// <summary>A pilot keeps what the host sent it. An entry of another mission than the held one starts the table over
    /// for that mission; one no newer than the held one for its aircraft is ignored. True when it was kept.</summary>
    bool store_remote(const AircraftLoadout& in) {
        if (in.mission_id == 0 || in.seq == 0) return false;
        adopt_epoch(in.epoch);
        if (in.mission_id != mission_) {  // the host's generation counts, not ours
            mission_ = in.mission_id;
            e_.clear();
        }
        AircraftLoadout* at = find(in.flight, in.member);
        if (at && at->seq >= in.seq) return false;
        if (!at && e_.size() >= kMaxEntries) return false;
        if (at)
            *at = in;
        else
            e_.push_back(in);
        if (in.seq > seq_) seq_ = in.seq;
        return true;
    }

    /// <summary>The entries numbered after `after`, oldest first, at most `max`.</summary>
    std::vector<AircraftLoadout> since(uint32_t after, size_t max = static_cast<size_t>(-1)) const {
        std::vector<AircraftLoadout> out;
        for (const AircraftLoadout& e : e_)
            if (e.seq > after) out.push_back(e);
        for (size_t i = 1; i < out.size(); ++i)  // insertion sort by number (a few entries, mostly in order)
            for (size_t j = i; j > 0 && out[j - 1].seq > out[j].seq; --j) std::swap(out[j - 1], out[j]);
        if (out.size() > max) out.resize(max);
        return out;
    }

private:
    AircraftLoadout* find(uint8_t flight, uint8_t member) {
        for (AircraftLoadout& e : e_)
            if (e.flight == flight && e.member == member) return &e;
        return nullptr;
    }

    uint32_t mission_ = 0, seq_ = 0;
    uint8_t epoch_ = 0;
    std::vector<AircraftLoadout> e_;
};

}  // namespace LazyWorks::SF2Patch::net
