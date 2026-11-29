#pragma once
// Pure decisions of the shared-world tooling (world_sync.cpp), free of Windows headers so the tests can use them.
// See lazy-sf2-recon: network-recon §10.2 (seat) and §10.4 (remote).
#include <cstdint>
#include <cstdio>
#include <string>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The most members a mission slot holds (slot record +0x24..+0xe4).</summary>
constexpr int kWorldMaxMembers = 48;

struct SeatDecision {
    bool apply = false;  // write the member index before the start call
    int member = 0;      // the player's member index (0 = the lead, stock)
    const char* why = "";
};

/// <summary>
/// The player's seat in the player flight. requested is the member index (1 = "x-2"); members is the flight record's
/// member count (+0xe8). Stock (no change) for a request below 1 or a flight that is too small.
/// </summary>
inline SeatDecision decide_seat(int requested, int members) {
    SeatDecision d;
    if (requested < 1) {
        d.why = "seat 0 is the stock seat";
        return d;
    }
    if (members < 1 || members > kWorldMaxMembers) {
        d.why = "the player flight's member count is not plausible";
        return d;
    }
    if (requested >= members) {
        d.why = "the player flight has too few members";
        return d;
    }
    d.apply = true;
    d.member = requested;
    d.why = "ok";
    return d;
}

/// <summary>Parses LAZYSF2_WORLD_SEAT: a seat byte 1..254 (flight * 4 + member); -1 for anything else (empty, junk, 0,
/// too big).</summary>
inline int parse_seat(const wchar_t* s) {
    if (!s || !*s) return -1;
    int v = 0;
    for (; *s; ++s) {
        if (*s < L'0' || *s > L'9') return -1;
        v = v * 10 + (*s - L'0');
        if (v >= 255) return -1;
    }
    return v >= 1 ? v : -1;
}

/// <summary>
/// A joined lobby pilot's seat now: the host's latest roster is the book's word (its seat byte, or none: -1); without a
/// roster yet, the latest mission offer's seat (0xff: keep current). In a lobby session a pilot without a seat never
/// flies (world_sync's seat check).
/// </summary>
inline int lobby_seat_now(bool have_roster, uint8_t your_seat, uint8_t offer_seat, int current) {
    if (have_roster) return your_seat == 0xff ? -1 : your_seat;
    return offer_seat == 0xff ? current : offer_seat;
}

/// <summary>Flight record flags (+0x77c): a parked filler, the help flight.</summary>
constexpr uint32_t kFlightFiller = 0x1000u, kFlightHelp = 0x1000000u;
/// <summary>
/// Whether a flight of the mission's list holds lobby seats: it has members, is on the friendly side (its side mask
/// +0x88 against SingleMission's friendly mask, the rule Save writes Alignment=FRIENDLY by), and is neither a parked
/// filler nor the help flight (neither is saved, so neither is in the lobby's list).
/// </summary>
inline bool seat_flight_usable(uint32_t flags, uint32_t side, uint32_t friendly_mask, int members) {
    return members > 0 && friendly_mask != 0 && (side & friendly_mask) != 0 && !(flags & (kFlightFiller | kFlightHelp));
}

enum class SeatRoute : uint8_t {
    Stock,    // member 0 of the player flight: nothing to change
    Member,   // another member of the player flight: +0x2b28 before the start
    Move,     // a member of another friendly flight: the player object after the start (all PCs build the same world)
    Refused,  // the stock seat
};
struct SeatRoutePlan {
    SeatRoute route = SeatRoute::Refused;
    int flight = 0, member = 0;
    const char* why = "";
};
/// <summary>
/// How this PC takes seat (flight, member). player_flight / player_members: the mission's player flight (+0x2b24) and
/// its size; flight_members / flight_usable: the seat's flight (seat_flight_usable). force_member: write member 0 too
/// (a joined client's seat 0 is the host's choice, not stock).
/// </summary>
inline SeatRoutePlan plan_seat(int flight, int member, int player_flight, int player_members, int flight_members,
                               bool flight_usable, bool force_member) {
    SeatRoutePlan p;
    p.flight = flight;
    p.member = member;
    if (flight == player_flight) {
        if (member == 0) {
            p.route = force_member ? SeatRoute::Member : SeatRoute::Stock;
            p.why = force_member ? "ok" : "member 0 of the player flight is the stock seat";
            return p;
        }
        const SeatDecision d = decide_seat(member, player_members);
        p.route = d.apply ? SeatRoute::Member : SeatRoute::Refused;
        p.why = d.why;
        return p;
    }
    if (flight_members < 1 || flight_members > kWorldMaxMembers) {
        p.why = "the seat's flight could not be read";
    } else if (!flight_usable) {
        p.why = "the seat's flight is not a friendly flight with seats";
    } else if (member < 0 || member >= flight_members) {
        p.why = "the seat's flight has too few members";
    } else {
        p.route = SeatRoute::Move;
        p.why = "ok";
    }
    return p;
}

/// <summary>What move_seat writes after the start: the seat's flight and member (+0x2b24, +0x2b28) and its aircraft
/// (+0x1c, +0x20); ok false with why when the start built no aircraft there.</summary>
struct SeatMoveWrite {
    bool ok = false;
    int flight = 0, member = 0;
    uint32_t id = 0xffffffffu;
    const char* why = "";
};
/// <param name="slot">The seat flight's slot (record +0x82); slot_members: that slot's member count after the start
/// (0 when its spawn draw failed); id: the slot's member id there (-1: none).</param>
inline SeatMoveWrite plan_move(const SeatRoutePlan& p, int slot, int slot_members, uint32_t id) {
    SeatMoveWrite w;
    w.flight = p.flight;
    w.member = p.member;
    w.id = id;
    if (p.route != SeatRoute::Move)
        w.why = "not a seat in another flight";
    else if (slot < 0)
        w.why = "its flight has no slot";
    else if (p.member >= slot_members)
        w.why = "its flight did not spawn that member";
    else if (id == 0xffffffffu)
        w.why = "it has no aircraft";
    else {
        w.ok = true;
        w.why = "ok";
    }
    return w;
}

/// <summary>
/// Whose choice a flight's current waypoint is on a client. The owner's decision (2026-11-26): for now every flight
/// follows the host (the game ties #2's active waypoint to its lead, a remote copy on the client); later the
/// player's own flight may pick its own, which needs that tie undone (network-recon §10.17).
/// </summary>
enum class WaypointPolicy : uint8_t { FollowHost, OwnFlightChooses };
inline WaypointPolicy waypoint_policy() { return WaypointPolicy::FollowHost; }
/// <summary>The single decision point: does a host waypoint change apply to this flight on the client?</summary>
inline bool apply_host_waypoint(WaypointPolicy p, bool players_flight) {
    return p == WaypointPolicy::FollowHost || !players_flight;
}

enum class RemoteKind : uint8_t { Aircraft, Ground, Placed };

/// <summary>What one marking pass did, for its log line.</summary>
struct RemoteCounts {
    int aircraft = 0, ground = 0, placed = 0;  // made REMOTEOBJECT now
    int player = 0;      // the player's object, left alone
    int already = 0;     // already REMOTEOBJECT
    int unresolved = 0;  // an id that names no aircraft or ground object
    int faulted = 0;
    void count(RemoteKind k) { (k == RemoteKind::Aircraft ? aircraft : k == RemoteKind::Ground ? ground : placed)++; }
};

/// <summary>A mission object is made remote unless it is the player's, or its id names no object.</summary>
inline bool should_mark_remote(uint32_t id, uint32_t player_id, bool resolved) {
    return resolved && id != 0xffffffffu && id != player_id;
}

/// <summary>Local damage is dropped only while the remote world is on, for objects with the REMOTEOBJECT bit.</summary>
inline bool block_damage(bool remote_on, uint32_t flags, uint32_t remote_mask) {
    return remote_on && remote_mask != 0 && (flags & remote_mask) != 0;
}

/// <summary>Log the 1st, 10th, 100th, ... occurrence (n counts from 1).</summary>
/// <summary>
/// A REMOTEOBJECT aircraft that sits on the ground (handover task 2): the game marks every remote copy airborne each
/// frame (+0x48dd0), so a parked or taxiing copy would be handed back "in the air". height is its height above the
/// terrain (+0x620), gear the larger of its gear height (+0x2fc) and the type's minimum (data +0x7c8), speed m/s.
/// See lazy-sf2-recon: network-recon §12.1.3.
/// </summary>
inline bool copy_on_ground(float height, float gear, float speed) {
    return height <= gear + 1.0f && speed < 90.0f;
}

inline bool log_milestone(uint64_t n) {
    if (n == 0) return false;
    while (n % 10 == 0) n /= 10;
    return n == 1;
}

inline std::string format_remote_counts(const RemoteCounts& c) {
    char b[200];
    const int n = std::snprintf(b, sizeof(b),
                                "marked %d aircraft, %d ground-group members, %d placed objects remote; player %d, "
                                "already %d, unresolved %d, faulted %d",
                                c.aircraft, c.ground, c.placed, c.player, c.already, c.unresolved, c.faulted);
    return std::string(b, n > 0 ? static_cast<size_t>(n) : 0);
}

/// <summary>The loadout cache's slot for the peers 0..kMaxClients, and one more for our own jet (a seat takeover).</summary>
inline constexpr int kLoadoutSelf = net::kMaxClients + 1;
/// <summary>The cache slot of a peer id, or -1 if it is not a pilot of a session.</summary>
inline constexpr int loadout_slot(int peer) { return peer >= 0 && net::valid_peer_id(static_cast<unsigned>(peer)) ? peer : -1; }

}  // namespace LazyWorks::SF2Patch::hooks
