// Shared-world messages (protocol v3): the mission transfer (T5) and, later, the world stream. Same framing as
// protocol.h (Header, little-endian, packed); types from 20 up, decoded here, not by peek_type(). No game or Windows
// dependencies. See lazy-sf2-recon: network-recon §10.8 and §10.14.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "net/protocol.h"

namespace LazyWorks::SF2Patch::net {

enum class WorldType : uint8_t {
    MissionRequest = 20,  // client to host, reliable
    MissionOffer = 21,    // host to client, reliable
    MissionChunk = 22,    // host to client, reliable, variable length
    WorldStates = 23,     // host to client, unreliable (channel 1), 1..kWorldStatesMax object states (v11: keyed)
    WorldEvents = 24,     // host to client, reliable, 1..kWorldEventsMax events
    AvatarState = 25,     // each player's own jet, reliable, on change: client to host, host to clients (relayed)
    WorldSnapshot = 26,   // host to a client after its Welcome, reliable: the head of a late-join snapshot
    HitClaim = 27,        // a shooter's PC to the host, reliable: one hit of its own gun on another PC's object
    HitApply = 28,        // the host to the PC that owns a player's jet, reliable: damage for that jet
    WeaponLaunch = 29,    // a player's weapon release, reliable: client to host, host to clients (relayed)
    Loadout = 30,         // a player's stores, reliable, every 10 s and on change: relayed like AvatarState
    Consumables = 31,     // a player's fuel, ammunition and countermeasures, unreliable, every 2 s: relayed
    DamageState = 32,     // a player's jet damage, reliable, on change (polled 4 times a second): relayed
    Countermeasure = 33,  // a player's chaff and flare releases, reliable, as they happen: relayed
    MissionClock = 34,    // the world owner's mission clock, unreliable, every 2 s: owner to the others
    SeatState = 35,       // host to a client after its Welcome, reliable: its seat aircraft's current state
    HandoverBegin = 36,   // the world owner's snapshot offer, reliable (net/handover_format.h)
    HandoverChunk = 37,   // ... its chunks, reliable, 80 bytes each
    HandoverDone = 38,    // the receiver's answer, reliable
    LobbyStatus = 39,     // client to host, reliable, on every mission-fetch round: callsign, ready, seat wish, content
    LobbyRoster = 40,     // host to client, reliable, the answer: the pilots, seats, mission summary and Launch count
    LobbyInventory = 41,  // client to host, reliable: its aircraft and ground object types with hashes, in chunks (once a
                          // session, and again while the roster says the host lacks some)
    JetAnim = 42,         // both ways, unreliable, 20 Hz: a player's control inputs, throttle and configuration, so its
                          // copies' own systems move the surfaces, nosewheel, flaps, nozzle and afterburner (v7)
    JetFrame = 43,        // both ways, unreliable, once per jet per send tick: a player's kinematics and animation
                          // inputs in one quantised message; it replaces State and JetAnim for player jets (v9)
    PeerFrames = 44,      // host to a client, unreliable, once per host send tick: the latest JetFrame of every other jet (v10)
    WorldKeyTable = 45,   // host to clients, reliable, in parts: the slot layout the WorldStates keys index (v11)
    AircraftLoadout = 46, // the stores of one aircraft of the mission, reliable, on the lobby's fetch connections: a pilot's
                          // edit to the host, the host's table to every pilot, answering its status (v18)
    RouteEdit = 47,       // a flight lead's route edit (whole flight states), same paths as AircraftLoadout (v22)
    WorldEnd = 48,        // host to clients, reliable: the host's flight ended, take the world back (v24)
    BuildingHit = 49,     // client to host, reliable: one hit of the client's own weapon on a building
    LogEntry = 50,        // host to clients, reliable: one entry of the host's mission log
    RadarStates = 51,     // host to clients, reliable: the mode and target of the AI radars
    MissileEnd = 52,      // both ways, reliable: where the real missile of a guided launch ended; client to host, host
                          // to clients
    MissilePath = 53,     // both ways, unreliable, 10 Hz: where the real missiles of guided launches are; client to host,
                          // host to clients
    GunStates = 54,       // host to clients, reliable: the guns of the AI that fire
    FlakBursts = 55,      // host to clients, unreliable: where and when the AI's flak bursts
};
inline constexpr uint8_t kWorldTypeFirst = 20, kWorldTypeLast = 55;

/// <summary>The type byte of a v3 packet with a world type, or 0 (not one, or a bad header).</summary>
uint8_t peek_world_type(const uint8_t* data, size_t len);

struct LobbyStatusMsg;
struct LobbyRosterMsg;
size_t encode(const LobbyStatusMsg& m, uint8_t* out, size_t cap);
size_t encode(const LobbyRosterMsg& m, uint8_t* out, size_t cap);
/// <summary>Decoders NUL-terminate the strings.</summary>
Status decode(const uint8_t* data, size_t len, LobbyStatusMsg& out);
Status decode(const uint8_t* data, size_t len, LobbyRosterMsg& out);
struct LobbyInventoryMsg;
size_t encode(const LobbyInventoryMsg& m, uint8_t* out, size_t cap);
/// <summary>Checks counts (first + count <= total <= kMaxInventory, count <= kInventoryPerChunk, kinds 'A'/'G') and
/// NUL-terminates the names.</summary>
Status decode(const uint8_t* data, size_t len, LobbyInventoryMsg& out);

/// <summary>Payload bytes per chunk: a chunk packet (972 bytes) stays under ENet's 1,024-byte limit and one datagram.</summary>
inline constexpr size_t kMissionChunkData = 960;
/// <summary>The largest packed mission (compressed .MSN plus sidecar) the host offers: 274 chunks.</summary>
inline constexpr uint32_t kMissionMaxPacked = 256 * 1024;
inline constexpr uint32_t kMissionMaxRaw = 4 * 1024 * 1024;

inline constexpr uint8_t kOfferOk = 0;       // chunks follow, in order, on the reliable channel
inline constexpr uint8_t kOfferNone = 1;     // the host has no mission yet: ask again later
inline constexpr uint8_t kOfferTooBig = 2;   // the host's mission is over kMissionMaxPacked
inline constexpr uint8_t kOfferSame = 3;     // the client already holds this mission (have_id): no chunks
inline constexpr uint8_t kOfferRefused = 4;  // lobby: the client's game content differs from the host's: no mission

/// <summary>
/// A seat: member `member` of the mission's flight `flight` (its index in the flight list, the slot index). On the
/// wire one byte, flight * kSeatMembers + member; kNoSeat (0xff) is none, so flight 63 has three seats.
/// </summary>
struct Seat {
    uint8_t flight = 0;
    uint8_t member = 0;
};
inline constexpr int kSeatMembers = 4;   // seats per flight: its first four members
inline constexpr int kSeatFlights = 64;  // flights 0..63
/// <summary>The seat's byte; kNoSeat when it has none (member past kSeatMembers, flight past 63, or 0xff).</summary>
inline uint8_t seat_byte(Seat s) {
    if (s.member >= kSeatMembers || s.flight >= kSeatFlights) return kNoSeat;
    return static_cast<uint8_t>(s.flight * kSeatMembers + s.member);
}
/// <summary>The seat a byte names; false for kNoSeat.</summary>
inline bool seat_from_byte(uint8_t b, Seat* s) {
    if (b == kNoSeat) return false;
    s->flight = static_cast<uint8_t>(b / kSeatMembers);
    s->member = static_cast<uint8_t>(b % kSeatMembers);
    return true;
}
/// <summary>The seat byte of an int seat (-1 or out of range: kNoSeat).</summary>
inline uint8_t seat_wire(int seat) { return seat < 0 || seat >= kNoSeat ? kNoSeat : static_cast<uint8_t>(seat); }
/// <summary>The seat byte of member m of flight f; kNoSeat when it has none.</summary>
inline int seat_of(int flight, int member) {
    if (flight < 0 || flight >= kSeatFlights || member < 0 || member >= kSeatMembers) return -1;
    const uint8_t b = seat_byte(Seat{static_cast<uint8_t>(flight), static_cast<uint8_t>(member)});
    return b == kNoSeat ? -1 : b;
}

/// <summary>What the host's seat table needs to know of its own flight.</summary>
struct SeatPlan {
    int members = 0;      // the host's flight's member count (0: no seats to give)
    int host_member = 0;  // the member the host flies
    int flight = 0;       // the host's flight: the join-order rule gives seats in it
};

/// <summary>A friendly flight whose first members are lobby seats: its index, callsign (the mission's Name), size and
/// the facts the lobby shows of it (the saved mission's AircraftType, MissionType, BaseArea, Loadout and StartTime;
/// UTF-8, empty when the file has none). Every PC holds the same file, so these never travel on the wire.</summary>
struct SeatFlight {
    int index = 0;
    char callsign[12] = {};
    int members = 0;  // the flight's size; its seats are the first kSeatMembers
    char aircraft[24] = {};
    char task[20] = {};
    char base[40] = {};
    char loadout[24] = {};
    int start = 0;  // StartTime, whole seconds since the mission start (negative: already in the air)
};
/// <summary>
/// The friendly flights of a saved mission (.MSN, UTF-16 or 8-bit ini text): every [AircraftMissionNNN] section with
/// Alignment=FRIENDLY. The index is the section's position among the [AircraftMissionNNN] sections (the order Load
/// builds the flight list in). Sections without a Size count 1; flights in sections past kSeatFlights are left out (counted in *left_out).
/// </summary>
std::vector<SeatFlight> friendly_flights(const std::vector<uint8_t>& msn, size_t* left_out = nullptr);
/// <summary>The seat bytes of those flights, flight by flight (members 0..min(size, kSeatMembers)).</summary>
std::vector<uint8_t> flight_seats(const std::vector<SeatFlight>& flights);
/// <summary>
/// The owner's seat rule: the first member of the host's flight, in slot order, that is neither the host's nor
/// taken (taken[0..n)). -1 when none is free.
/// </summary>
inline int assign_seat(const SeatPlan& p, const int* taken, size_t n) {
    for (int m = 0; m < p.members; ++m) {
        if (m == p.host_member) continue;
        bool used = false;
        for (size_t i = 0; i < n && !used; ++i) used = taken[i] == m;
        if (!used) return m;
    }
    return -1;
}

#pragma pack(push, 1)
struct MissionRequestMsg {
    Header h;
    uint32_t have_id;  // the mission id the client already holds, 0 for none
    uint32_t tag;      // the client's world tag (random per launch, never 0): the host keys its seat by it
};
struct MissionOfferMsg {
    Header h;
    uint32_t mission_id;    // CRC-32 of the packed bytes
    uint32_t packed_bytes;  // what the chunks carry
    uint32_t raw_bytes;     // unpacked size
    uint16_t chunk_bytes;   // kMissionChunkData
    uint16_t chunk_count;
    uint8_t status;         // kOffer*
    uint8_t seat;           // the seat byte (Seat) the host assigned this client (kNoSeat: none free)
    uint8_t host_seat;      // the seat the host flies
};
/// <summary>The lobby (L4): rows in a roster, and the host's answer to a status.</summary>
inline constexpr int kLobbyRows = kMaxPilots;
inline constexpr uint8_t kLobbyOk = 0;          // the status was taken (and a seat wish granted)
inline constexpr uint8_t kLobbySeatTaken = 1;   // the wished seat is not free: the pilot keeps the one it had
inline constexpr uint8_t kLobbyContent = 2;     // the client's game content differs from the host's: not in the lobby
inline constexpr uint8_t kLobbyFull = 3;        // no room for another pilot
inline constexpr uint8_t kLobbySeatDead = 4;    // the wished seat's aircraft is destroyed or was never built
inline constexpr uint8_t kLobbyRowHost = 1, kLobbyRowReady = 2, kLobbyRowYou = 4, kLobbyRowDead = 8;  // dead: a free seat no one can take
inline constexpr uint8_t kLobbyRowBriefing = 16;  // v19: the pilot has a briefing screen open (Ready is kept)
inline constexpr uint8_t kStatusReady = 1, kStatusBriefing = 2;  // v19: the bits of LobbyStatusMsg::ready
inline constexpr uint8_t kLobbyNoWish = 0xff;   // want_seat: keep the seat
inline constexpr uint32_t kLaunchFlying = 0x80000000u;  // launch_seq: the host is flying that Launch (late joiners may)
struct LobbyStatusMsg {
    Header h;
    uint32_t tag;           // the client's world tag (as in its mission request)
    char callsign[16];
    uint8_t ready;          // kStatusReady | kStatusBriefing (v19; v18 sent 0 or 1)
    uint8_t want_seat;      // a seat byte (Seat), or kLobbyNoWish
    uint8_t leaving;        // 1: the pilot leaves the session (the host drops its row at once)
    uint32_t content_hash;  // hooks/content_hash: what the host compares with its own
    uint32_t ready_mission; // the mission id Ready was pressed for: Ready counts only while it is the host's mission
    uint32_t loadout_seq;   // v18: the newest AircraftLoadout (host's seq) this pilot holds; the host answers with newer ones
    uint32_t route_seq;     // v22: the newest RouteEdit (host's seq) this pilot holds; the host answers with newer ones
};
struct LobbyRow {
    char callsign[16];  // empty: a free seat (the AI flies it)
    uint8_t seat;       // a seat byte (Seat), kNoSeat: none yet
    uint8_t flags;      // kLobbyRow*
};
/// <summary>Every friendly flight the seat byte allows (kSeatFlights) is listed and has seats (v20; v19 listed 16; v21 changed the shared set only).</summary>
inline constexpr int kLobbyFlights = kSeatFlights;
/// <summary>The flights the lobby lists, and so the only ones with seats: the first kLobbyFlights.</summary>
inline std::vector<SeatFlight> lobby_flights(const std::vector<SeatFlight>& all) {
    return all.size() <= static_cast<size_t>(kLobbyFlights)
               ? all
               : std::vector<SeatFlight>(all.begin(), all.begin() + kLobbyFlights);
}
/// <summary>A flight with seats in the roster: its index, seat count and the seats that cannot be taken (bit m: member
/// m is destroyed or was never built). Its callsign and the rest come from the mission file (SeatFlight).</summary>
struct LobbyFlight {
    uint8_t index;
    uint8_t seats;  // 1..kSeatMembers
    uint8_t dead;
};
struct LobbyRosterMsg {
    Header h;
    uint32_t mission_id;  // the host's mission (0: none yet)
    uint32_t launch_seq;  // counts the host's Launches (L7); kLaunchFlying set while the host's flight runs
    uint8_t members;      // seats offered, all flights (0: no mission)
    uint8_t count;        // rows used
    uint8_t result;       // kLobby* for the status this answers
    uint8_t your_seat;    // kNoSeat: none
    char summary[3][40];  // the mission in three short lines (ASCII)
    LobbyRow rows[kLobbyRows];
    uint32_t session;     // random per host session: a client still joined when the host hosts again sees it change
    uint32_t content_hash;  // the host's (hooks/content_hash), shown to a client it keeps out
    uint16_t inventory_have;  // entries of this pilot's inventory the host holds (it sends all again while short)
    uint16_t loadout_epoch;   // v18: the generation of the host's loadout table (low byte)
    uint8_t flight_count;     // v15: the flights with seats, in seat order
    LobbyFlight flights[kLobbyFlights];
    uint8_t route_epoch;      // v22: the generation of the host's route table
    uint8_t route_refusal;    // v22: why the host refused this pilot's newest route edit (a RouteResult, 0: none); sent once
    uint32_t route_refused_base;  // v22: the base_seq of that edit
    uint8_t difficulty_flags;     // v25: bit 0 = pilots use the host's difficulty
    uint8_t difficulty[11];       // v25: Simulation, then the ten keys in hostdiff::kKeys order
};
/// <summary>"CALLSIGN 1-n" for a seat of these flights (the mission's); "#n" when its flight is not among them, "-" for
/// kNoSeat.</summary>
std::string seat_label(int seat, const SeatFlight* flights, size_t n);
/// <summary>Whether a seat is one of these flights' and not dead.</summary>
bool seat_open(int seat, const LobbyFlight* flights, size_t n);
/// <summary>One type of a pilot's inventory: kind 'A' aircraft or 'G' ground object, the content list's hash.</summary>
struct InventoryEntry {
    uint8_t kind;
    uint8_t pad[3];
    uint32_t hash;
    char name[40];
};
inline constexpr int kInventoryPerChunk = 18;
inline constexpr uint16_t kMaxInventory = 4096;
struct LobbyInventoryMsg {
    Header h;
    uint32_t tag;
    uint16_t total;
    uint16_t first;
    uint8_t count;
    uint8_t pad[3];
    InventoryEntry e[kInventoryPerChunk];
};
struct MissionChunkHead {
    Header h;
    uint32_t mission_id;
    uint16_t index;
    uint16_t len;  // payload bytes that follow (1..kMissionChunkData; only the last chunk may be shorter)
};
#pragma pack(pop)
static_assert(sizeof(LobbyStatusMsg) == 43 && sizeof(LobbyRow) == 18 && sizeof(LobbyFlight) == 3);
static_assert(sizeof(LobbyRosterMsg) == 436 + 1 + kLobbyFlights * 3 + 6 + 12);
static_assert(sizeof(LobbyRosterMsg) + 24 <= 1000, "a sealed roster must fit one ENet packet (kEnetMaxPacket 1024)");
static_assert(sizeof(InventoryEntry) == 48 && sizeof(LobbyInventoryMsg) == 880);
static_assert(sizeof(MissionRequestMsg) == 12);  // 4:4 have id, 8:4 tag
static_assert(sizeof(MissionOfferMsg) == 23);    // 4:4 id, 8:4 packed, 12:4 raw, 16:2 chunk, 18:2 count, 20:1 status,
                                                 // 21:1 seat, 22:1 host seat
static_assert(sizeof(MissionChunkHead) == 12);   // 4:4 id, 8:2 index, 10:2 len, then the payload
inline constexpr size_t kMissionChunkMax = sizeof(MissionChunkHead) + kMissionChunkData;
static_assert(kMissionChunkMax == 972 && kMissionChunkMax < 1024);

/// <summary>
/// Hand-edited stores of one aircraft (v18). The stock Loadout screen writes the aircraft's own record (recon-notes §37.3),
/// and the ids it holds are local to each install, so a station is sent by the weapon's and the rack's names.
/// Wire: AircraftLoadoutHead, then `count` stations, each LoadoutStationHead and its two names (no terminator).
/// </summary>
inline constexpr int kLoadoutStations = 32;      // the member record's station table
inline constexpr int kLoadoutMembers = 32;       // members of a flight record
inline constexpr int kLoadoutMaxFlight = 254;    // flight index in the mission's list (kNoSeat's 0xff is never a flight)
inline constexpr int kLoadoutMaxQuantity = 32;   // the stock loader's clamp
inline constexpr size_t kLoadoutMaxName = 31;    // characters of a weapon or rack name
inline constexpr size_t kAircraftLoadoutMax = 1000;  // the cores' world message limit
#pragma pack(push, 1)
struct AircraftLoadoutHead {
    Header h;
    uint32_t mission_id;  // the host's mission the edit belongs to
    uint32_t seq;         // the host's number for it (0 in a pilot's message to the host: the host numbers it)
    uint32_t origin;      // the world tag of the pilot who made it (0: the host)
    uint32_t flight_key;  // hash of the flight's callsign and size: a receiver whose flight at that index differs drops the edit
    uint8_t flight;       // index in the mission's flight list
    uint8_t member;       // the aircraft in it
    uint8_t count;        // stations used, 0..kLoadoutStations
    uint8_t epoch;        // the host's table generation (it changes whenever the table is cleared)
};
struct LoadoutStationHead {
    uint8_t station;  // 0..kLoadoutStations-1, strictly ascending in a message
    uint8_t quantity; // 0..kLoadoutMaxQuantity
    uint8_t weapon_len;  // 1..kLoadoutMaxName
    uint8_t rack_len;    // 0..kLoadoutMaxName (0: no rack)
};
#pragma pack(pop)
static_assert(sizeof(AircraftLoadoutHead) == 24 && sizeof(LoadoutStationHead) == 4);
struct LoadoutStation {
    uint8_t station = 0;
    uint8_t quantity = 0;
    std::string weapon, rack;
    bool operator==(const LoadoutStation& o) const {
        return station == o.station && quantity == o.quantity && weapon == o.weapon && rack == o.rack;
    }
};
struct AircraftLoadout {
    uint32_t mission_id = 0, seq = 0, origin = 0, flight_key = 0;
    uint8_t flight = 0, member = 0, epoch = 0;
    std::vector<LoadoutStation> stations;  // the used stations only, ascending; every other one is empty
    /// <summary>The aircraft's stores, whoever made the edit and whichever number it has.</summary>
    bool same_stores(const AircraftLoadout& o) const {
        return flight == o.flight && member == o.member && stations == o.stations;
    }
};
/// <summary>The bytes of m, or 0 when it is not valid (see decode) or does not fit cap or kAircraftLoadoutMax.</summary>
size_t encode(const AircraftLoadout& m, uint8_t* out, size_t cap);
/// <summary>Checks the header, every index, count, quantity and name length against the limits above, that the stations
/// ascend, that names are printable ASCII, and the exact length. Ok fills out; anything else leaves it empty.</summary>
Status decode(const uint8_t* data, size_t len, AircraftLoadout& out);

/// <summary>
/// A flight lead's route edit (v22): whole flight states, before and after, so any PC can apply or undo it. Every PC
/// rebuilds the waypoint text from its own copy of the mission file, so a waypoint carries only its numbers and `src`,
/// its 1-based index in its flight in that file (0: inserted by the lobby). Wire: RouteEditHead, author and summary (no
/// terminator), then the `before` flights and the `after` flights, each RouteFlightHead and its RouteWaypointWire entries.
/// </summary>
inline constexpr size_t kRouteEditMax = 6000;  // bytes; refused, not cut, above this
inline constexpr int kRouteMaxFlights = 16;    // flights in one list
inline constexpr int kRouteMaxWaypoints = 44;  // waypoints in one flight
inline constexpr size_t kRouteMaxAuthor = 15, kRouteMaxSummary = 80;
inline constexpr uint8_t kRouteCmdDepart = 1;  // route::Cmd::Depart
inline constexpr uint8_t kRouteCmdMax = 9;     // the last route::Cmd
inline constexpr uint8_t kRouteWpObjective = 1, kRouteWpSetSpeed = 2, kRouteWpSetAlt = 4, kRouteWpInserted = 8;
/// <summary>A route::Cmd value of a fixed point (Takeoff, Depart, Approach, LandLineup, LandTouchdown): a pilot cannot edit it.</summary>
inline constexpr bool route_cmd_fixed(uint8_t cmd) { return cmd == 0 || cmd == 1 || cmd == 6 || cmd == 7 || cmd == 8; }
enum class RouteKind : uint8_t { Edit, Undo, LineUp };
#pragma pack(push, 1)
struct RouteEditHead {
    Header h;
    uint32_t mission_id;  // the host's mission the edit belongs to
    uint32_t seq;         // the host's number (0 in a pilot's message to the host)
    uint32_t base_seq;    // the newest number the author held when it made the edit
    uint32_t origin;      // the world tag of the pilot who made it (0: the host)
    uint32_t undoes;      // an Undo: the number it takes back, else 0
    uint8_t epoch;        // the host's table generation (0 in a pilot's message when it holds none)
    uint8_t kind;         // RouteKind
    uint8_t before_count; // 0..kRouteMaxFlights
    uint8_t after_count;  // 1..kRouteMaxFlights
    uint8_t author_len;   // 0..kRouteMaxAuthor
    uint8_t summary_len;  // 0..kRouteMaxSummary
};
struct RouteFlightHead {
    uint16_t section;     // the NNN of [AircraftMissionNNN]
    uint32_t flight_key;  // the flight index the seats and loadouts use
    float start;
    float tot_target;     // v23: the TOT the lead asked for, seconds of day; NaN for none
    uint8_t count;        // 0..kRouteMaxWaypoints
};
struct RouteWaypointWire {
    uint8_t cmd, src;
    float x, z, alt, speed, loiter;
    uint8_t flags;
};
#pragma pack(pop)
static_assert(sizeof(RouteEditHead) == 30 && sizeof(RouteFlightHead) == 15 && sizeof(RouteWaypointWire) == 23);
struct RouteWaypoint {
    uint8_t cmd = 0;  // route::Cmd
    uint8_t src = 0;
    float x = 0, z = 0, alt = 0, speed = 0, loiter = 0;
    uint8_t flags = 0;  // kRouteWp*
};
struct RouteFlight {
    uint16_t section = 0;
    uint32_t flight_key = 0;
    float start = 0;
    float tot_target = std::numeric_limits<float>::quiet_NaN();
    std::vector<RouteWaypoint> wps;
};
struct RouteEdit {
    uint32_t mission_id = 0, seq = 0, base_seq = 0, origin = 0, undoes = 0;
    uint8_t epoch = 0;
    RouteKind kind = RouteKind::Edit;
    std::string author, summary;
    std::vector<RouteFlight> before, after;
};
/// <summary>The bytes m would take, or 0 when it is not valid (see decode). The cap is not applied.</summary>
size_t route_edit_size(const RouteEdit& m);
/// <summary>The bytes of m, or 0 when it is not valid or does not fit cap or kRouteEditMax.</summary>
size_t encode(const RouteEdit& m, uint8_t* out, size_t cap);
/// <summary>Checks the header, the kind, every count, string, flag and number against the limits above (finite floats, a
/// waypoint without a source carries the inserted flag, printable ASCII text) and the exact length. Ok fills out;
/// anything else leaves it empty.</summary>
Status decode(const uint8_t* data, size_t len, RouteEdit& out);

size_t encode(const MissionRequestMsg& m, uint8_t* out, size_t cap);
size_t encode(const MissionOfferMsg& m, uint8_t* out, size_t cap);
/// <summary>Chunk index of packed (n bytes) as one packet; 0 if index is past the end or cap is too small.</summary>
size_t encode_mission_chunk(uint32_t mission_id, uint16_t index, const uint8_t* packed, size_t n, uint8_t* out,
                            size_t cap);
Status decode(const uint8_t* data, size_t len, MissionRequestMsg& out);
Status decode(const uint8_t* data, size_t len, MissionOfferMsg& out);
/// <summary>A chunk's head; *payload points into data. Checks that len matches the head.</summary>
Status decode_mission_chunk(const uint8_t* data, size_t len, MissionChunkHead& head, const uint8_t** payload);

inline size_t mission_chunk_count(size_t packed) { return (packed + kMissionChunkData - 1) / kMissionChunkData; }

/// <summary>
/// The package: "LZWM", uint32 version 1, uint32 sidecar bytes, uint32 .MSN bytes, the sidecar text, the .MSN file,
/// all deflated (miniz). *id is the CRC-32 of the packed bytes, *raw the unpacked size. False if too big.
/// </summary>
bool pack_mission(const std::string& sidecar, const std::vector<uint8_t>& msn, std::vector<uint8_t>* packed,
                  uint32_t* id, uint32_t* raw);
/// <summary>The reverse; checks the CRC, the sizes and the header. *why says what failed.</summary>
bool unpack_mission(const std::vector<uint8_t>& packed, uint32_t id, uint32_t raw, std::string* sidecar,
                    std::vector<uint8_t>* msn, const char** why);

// ---- the world stream (T6) ----

/// <summary>What a stable key names (network-recon §10.3).</summary>
enum class KeyKind : uint8_t { Aircraft = 1, Ground = 2, Placed = 3 };
/// <summary>A kind's letter in log lines.</summary>
inline char key_letter(uint8_t kind) {
    switch (static_cast<KeyKind>(kind)) {
        case KeyKind::Aircraft: return 'A';
        case KeyKind::Ground: return 'G';
        case KeyKind::Placed: return 'P';
    }
    return '?';
}

#pragma pack(push, 1)
/// <summary>
/// One moving object, quantised: position in centimetres (int32, world frame, about 21,000 km either way), velocity in
/// 0.05 m/s (about 1,600 m/s), angles pitch/heading/roll in 2^-16 turns, rates in 0.001 rad/s (32 rad/s).
/// </summary>
struct WorldObjState {
    uint8_t kind;   // KeyKind
    uint16_t a;     // slot index, or area index
    uint16_t b;     // member index, or placed index
    int32_t pos[3];
    int16_t vel[3];
    int16_t ang[3];
    int16_t rates[3];
};
/// <summary>
/// One moving object in the v11 stream: key = index into the host's key table (WorldKeyTable), position in 1/256 m
/// (about 8,400 km either way), velocity in 0.05 m/s, angles in 2^-16 turns. No rates: the copies dead-reckon on velocity.
/// </summary>
struct WorldObjState2 {
    uint16_t key;
    int32_t pos[3];
    int16_t vel[3];
    int16_t ang[3];
};
struct WorldStatesHead {
    Header h;
    uint32_t seq;      // per receiver stream, increasing
    uint32_t host_ms;  // host game time in ms when sampled
    uint8_t table;     // the WorldKeyTable id the keys index
    uint8_t count;
};
/// <summary>One slot of the host's key table: its members (0 = absent) and the hash of their types in member order.</summary>
struct WorldKeySlot {
    uint16_t slot;
    uint8_t members;
    uint32_t hash;
};
struct WorldKeyTableHead {
    Header h;
    uint32_t mission_id;
    uint8_t table;  // changes with every rebuild on the host
    uint8_t part, parts;
    uint8_t count;
};
/// <summary>A world event; value depends on the event.</summary>
struct WorldEventRec {
    uint8_t event;  // kEvent*
    uint8_t kind;   // KeyKind
    uint16_t a, b;
    int16_t value;
};
struct WorldEventsHead {
    Header h;
    uint32_t seq;
    uint32_t host_ms;
    uint8_t count;
};
#pragma pack(pop)
static_assert(sizeof(WorldObjState) == 35);   // 0:1 kind, 1:2 a, 3:2 b, 5:12 pos, 17:6 vel, 23:6 ang, 29:6 rates
static_assert(sizeof(WorldObjState2) == 26);  // 0:2 key, 2:12 pos, 14:6 vel, 20:6 ang
static_assert(sizeof(WorldStatesHead) == 14);  // 4:4 seq, 8:4 host ms, 12:1 table, 13:1 count
static_assert(sizeof(WorldKeySlot) == 7 && sizeof(WorldKeyTableHead) == 12);
static_assert(sizeof(WorldEventRec) == 8);
static_assert(sizeof(WorldEventsHead) == 13);
inline constexpr size_t kWorldStatesMax = 37;  // 14 + 37 * 26 = 976 bytes: under ENet's 1,024 and one datagram
inline constexpr size_t kWorldEventsMax = 64;  // 13 + 64 * 8 = 525 bytes
inline constexpr size_t kKeySlotsPerPart = 140;  // 12 + 140 * 7 = 992 bytes
inline constexpr size_t kKeyTableMaxParts = 30;  // 4,200 slots: more than a mission's slot table holds
inline constexpr size_t kWorldStatesBytes = sizeof(WorldStatesHead) + kWorldStatesMax * sizeof(WorldObjState2);
inline constexpr size_t kWorldEventsBytes = sizeof(WorldEventsHead) + kWorldEventsMax * sizeof(WorldEventRec);
static_assert(kWorldStatesBytes == 976 && kWorldStatesBytes < 1024 && kWorldEventsBytes == 525);
static_assert(sizeof(WorldKeyTableHead) + kKeySlotsPerPart * sizeof(WorldKeySlot) <= 1000);
/// <summary>The largest world message the cores carry.</summary>
inline constexpr size_t kWorldMaxMessage = 1000;  // the cores' world queue entries
static_assert(kWorldStatesBytes <= kWorldMaxMessage && kWorldEventsBytes <= kWorldMaxMessage);

inline constexpr uint8_t kEventDestroyed = 1;     // value: unused
inline constexpr uint8_t kEventAwake = 2;         // the object woke (formation start, scramble)
inline constexpr uint8_t kEventAsleep = 3;        // the object went to sleep (landed)
inline constexpr uint8_t kEventPlacedDamage = 4;  // value: the placed record's damage 0..100 (a delta of its state)
inline constexpr uint8_t kEventWaypoint = 6;      // key (A, slot, kFlightKey): the flight's current waypoint (value)
inline constexpr uint16_t kFlightKey = 0xffff;    // the b of a key that names a whole flight, not a member
inline constexpr uint8_t kEventDamageLevel = 5;   // value: the object's damage level 0..5 (reserved: not sent yet)

/// <summary>An unquantised object state (world metres, m/s, radians).</summary>
struct ObjPose {
    double pos[3];
    float vel[3];
    float ang[3];
    float rates[3];
};
/// <summary>Quantises (clamping to the field's range; not finite gives 0).</summary>
void quantise(const ObjPose& p, WorldObjState* q);
/// <summary>Back to metres, m/s and radians (angles in -pi..pi).</summary>
void dequantise(const WorldObjState& q, ObjPose* p);

/// <summary>Quantises for the v11 stream (the key is left as it is; rates are not sent).</summary>
void quantise(const ObjPose& p, WorldObjState2* q);
/// <summary>Back to metres, m/s and radians; rates 0.</summary>
void dequantise(const WorldObjState2& q, ObjPose* p);

/// <summary>Encodes n (1..kWorldStatesMax) states keyed by key table `table`; returns the byte count or 0.</summary>
size_t encode_world_states(uint32_t seq, uint32_t host_ms, uint8_t table, const WorldObjState2* s, size_t n, uint8_t* out,
                           size_t cap);
/// <summary>Checks the header, the count and the length; *states points into data.</summary>
Status decode_world_states(const uint8_t* data, size_t len, WorldStatesHead& head, const WorldObjState2** states);
/// <summary>Part `part` of `parts` (1..kKeyTableMaxParts) of a key table: n (1..kKeySlotsPerPart) slots.</summary>
size_t encode_key_table_part(uint32_t mission_id, uint8_t table, uint8_t part, uint8_t parts, const WorldKeySlot* s,
                             size_t n, uint8_t* out, size_t cap);
/// <summary>Checks the header, part &lt; parts, the count and the length; *slots points into data.</summary>
Status decode_key_table_part(const uint8_t* data, size_t len, WorldKeyTableHead& head, const WorldKeySlot** slots);
size_t encode_world_events(uint32_t seq, uint32_t host_ms, const WorldEventRec* e, size_t n, uint8_t* out, size_t cap);
Status decode_world_events(const uint8_t* data, size_t len, WorldEventsHead& head, const WorldEventRec** events);

/// <summary>
/// The host's seats by client tag. A tag holds its seat while one of its connections is open (claim on a request or
/// Hello, release when the last one closes, a refused Hello included). A released seat is kept for that tag while
/// free seats remain, so a client that reconnects or restarts with the same tag gets it back; when none remain, a new
/// client takes the oldest released one. Not thread-safe: HostCore guards it.
/// </summary>
class SeatBook {
public:
    static constexpr size_t kMax = 16;
    void reset(const SeatPlan& p) {
        plan_ = p;
        n_ = 0;
    }
    const SeatPlan& plan() const { return plan_; }
    /// <summary>The tag's seat, now active; -1 for tag 0 or no seat to give.</summary>
    int claim(uint32_t tag) {
        if (tag == 0) return -1;
        const uint64_t now = ++clock_;
        for (size_t i = 0; i < n_; ++i) {
            Entry& e = e_[i];
            if (e.tag != tag) continue;
            if (e.active || !held_by_other(e.seat, i)) {
                e.active = true;
                e.stamp = now;
                return e.seat;
            }
            remove(i);  // its old seat went to someone else
            break;
        }
        int taken[kMax];
        size_t nt = 0;
        for (size_t i = 0; i < n_; ++i) taken[nt++] = e_[i].seat;  // active and kept seats
        int s = assign_seat(plan_, taken, nt);
        if (s < 0) {  // only kept seats are left: the oldest released one goes
            size_t old = kMax;
            for (size_t i = 0; i < n_; ++i)
                if (!e_[i].active && (old == kMax || e_[i].stamp < e_[old].stamp)) old = i;
            if (old == kMax) return -1;
            s = e_[old].seat;
            remove(old);
        }
        if (n_ == kMax) {  // forget the oldest released entry
            size_t old = kMax;
            for (size_t i = 0; i < n_; ++i)
                if (!e_[i].active && (old == kMax || e_[i].stamp < e_[old].stamp)) old = i;
            if (old == kMax) return -1;
            remove(old);
        }
        e_[n_++] = Entry{tag, s, true, now};
        return s;
    }
    /// <summary>The tag's last connection closed: its seat is released (kept for it while seats remain).</summary>
    void release(uint32_t tag) {
        for (size_t i = 0; i < n_; ++i)
            if (e_[i].tag == tag) e_[i].active = false;
    }
    /// <summary>True while the tag holds its seat (diagnostics, tests).</summary>
    bool active(uint32_t tag) const {
        for (size_t i = 0; i < n_; ++i)
            if (e_[i].tag == tag) return e_[i].active;
        return false;
    }

private:
    struct Entry {
        uint32_t tag = 0;
        int seat = -1;
        bool active = false;
        uint64_t stamp = 0;
    };
    bool held_by_other(int seat, size_t self) const {
        for (size_t i = 0; i < n_; ++i)
            if (i != self && e_[i].seat == seat && e_[i].active) return true;
        return false;
    }
    void remove(size_t i) { e_[i] = e_[--n_]; }
    SeatPlan plan_{};
    Entry e_[kMax];
    size_t n_ = 0;
    uint64_t clock_ = 0;
};

// ---- the late-join snapshot (T8) ----

#pragma pack(push, 1)
/// <summary>
/// The head of a snapshot: `parts` WorldEvents messages follow on the same reliable channel, `records` events in all,
/// describing every key whose state differs from the mission file's start (destroyed, awake, asleep, placed damage,
/// flight waypoints) at host time host_ms. The movers' poses come with the stream as usual.
/// </summary>
struct WorldSnapshotMsg {
    Header h;
    uint32_t mission_id;
    uint32_t host_ms;
    uint16_t records;
    uint8_t parts;
};
#pragma pack(pop)
static_assert(sizeof(WorldSnapshotMsg) == 15);  // 4:4 mission id, 8:4 host ms, 12:2 records, 14:1 parts
inline constexpr size_t kSnapshotMaxRecords = 255 * kWorldEventsMax;
size_t encode(const WorldSnapshotMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, WorldSnapshotMsg& out);

// ---- a player's jet state (T7) ----

#pragma pack(push, 1)
/// <summary>
/// A player's discrete jet state, sent by its owner on change. radar_mode is the detect interface's mode (0 off,
/// 1 search, 2 track, 3 lock); the target is a stable key (KeyKind::Aircraft slot/member; kind 0 = none). config is
/// the object's state word +0x5f0 masked to kAvatarConfigMask (flaps, airbrake, gear, hook, lights, wheel brakes,
/// jettison).
/// throttle is input channel 3 (0..1, 1 = full afterburner) as 0..255; engines has bit i set while engine i runs
/// (the first 8), engine_count says how many of those bits are meaningful (a receiver leaves the avatar's other engines
/// alone); guns has bit 0 for the primary gun trigger (input 12) and bit 1 for the secondary (13).
/// </summary>
struct AvatarStateMsg {
    Header h;
    uint16_t peer;  // the owner: 0 the host, k client k (the host sets it from the connection)
    uint16_t seq;   // per owner, increasing
    uint8_t radar_mode;
    uint8_t target_kind;
    uint16_t target_a, target_b;
    uint16_t config;
    uint8_t throttle;
    uint8_t engines;
    uint8_t guns;
    uint8_t engine_count;  // 0..8
};
#pragma pack(pop)
static_assert(sizeof(AvatarStateMsg) == 20);  // 4:2 peer, 6:2 seq, 8:1 mode, 9:1 target kind, 10:2 a, 12:2 b, 14:2 config,
                                              // 16:1 throttle, 17:1 engines, 18:1 guns, 19:1 engine count
inline constexpr uint16_t kAvatarConfigMask = 0xff48;  // +0x5f0: 0x100/0x200 flaps, 0x400 airbrake, 0x800 gear,
                                                       // 0x1000 hook, 0x2000/0x4000 lights, 0x8000 wheel brakes;
                                                       // 0x8 drop tanks and 0x40 all stores jettisoned (T5)
size_t encode(const AvatarStateMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, AvatarStateMsg& out);

/// <summary>The detect-interface mode for a radar block (state +0x970, stage +0x974, a target +0x988).</summary>
inline uint8_t radar_mode_of(int state, int stage, bool has_target) {
    if (state < 2 || state > 4) return 0;
    if (has_target && stage >= 3) return 3;
    if (has_target && stage >= 2) return 2;
    return 1;
}
/// <summary>Input channel 3 (0..1) as the wire's 0..255; out of range is clamped, not finite gives 0.</summary>
inline uint8_t throttle_to_wire(float v) {
    if (!(v > 0.0f)) return 0;  // also NaN
    if (v >= 1.0f) return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}
inline float throttle_from_wire(uint8_t q) { return q / 255.0f; }
/// <summary>A throttle change worth sending: at least 2 steps (an axis' noise is not), or onto idle or full.</summary>
inline bool throttle_moved(uint8_t from, uint8_t to) {
    const int d = from > to ? from - to : to - from;
    return d >= 2 || (d == 1 && (to == 0 || to == 255));
}
/// <summary>True when what the receivers see would differ (seq and peer not compared).</summary>
inline bool avatar_state_differs(const AvatarStateMsg& a, const AvatarStateMsg& b) {
    return a.radar_mode != b.radar_mode || a.target_kind != b.target_kind || a.target_a != b.target_a ||
           a.target_b != b.target_b || a.config != b.config || a.engines != b.engines || a.guns != b.guns ||
           a.engine_count != b.engine_count ||
           throttle_moved(a.throttle, b.throttle);
}
/// <summary>Seconds between two sends that only move the throttle: at most 5 a second while it moves.</summary>
inline constexpr double kAvatarThrottleGap = 0.2;
/// <summary>
/// The owner's send rule: a change of anything but the throttle goes at once; a throttle move goes once
/// kAvatarThrottleGap has passed since the last send (since = seconds since then). Nothing goes without a change.
/// </summary>
inline bool avatar_state_due(const AvatarStateMsg& last, const AvatarStateMsg& now, double since) {
    if (!avatar_state_differs(last, now)) return false;
    AvatarStateMsg same = now;
    same.throttle = last.throttle;
    return avatar_state_differs(last, same) || since >= kAvatarThrottleGap;
}
/// <summary>The receiver's RWR call is due: a lock (mode 3) on a target that was not locked by this sender before.</summary>
inline bool avatar_lock_started(const AvatarStateMsg& prev, const AvatarStateMsg& now) {
    return now.radar_mode == 3 && now.target_kind != 0 &&
           (prev.radar_mode != 3 || prev.target_a != now.target_a || prev.target_b != now.target_b ||
            prev.target_kind != now.target_kind);
}

// ---- hits (Phase 5 T3): a shooter's claim, and the damage an owner applies ----

/// <summary>Joules per unit of HitMsg::energy_100j and BuildingHitMsg::energy_100j: 2^32 units is 429 GJ, and the largest
/// stock store has 152 GJ at Weapon Effectiveness 0.</summary>
inline constexpr double kHitEnergyUnit = 100.0;
/// <summary>Joules as the wire's units (rounded and clamped; negative or not a number gives 0).</summary>
inline uint32_t hit_energy_to_wire(double joules) {
    if (!(joules > 0)) return 0;
    const double x = joules / kHitEnergyUnit + 0.5;
    return x >= 4294967295.0 ? 0xffffffffu : static_cast<uint32_t>(x);
}
inline double hit_energy_from_wire(uint32_t units) { return units * kHitEnergyUnit; }

#pragma pack(push, 1)
/// <summary>
/// One hit of a gun round, a bomb, a rocket or a guided missile as the game's damage interface took it (network-recon
/// §9.5): slot 4 kinetic (from, to), 5 directed (pos, velocity), 6 blast (pos). Positions are relative to the target as the sender saw it, in centimetres (about 327 m
/// either way); a directed hit's velocity is in 0.05 m/s. HitClaim goes from the shooter's PC to the host (the host
/// sets peer from the connection); HitApply from the host to the PC that owns the target (a player's jet), which
/// applies it to that jet with the shooter's copy as the attacker. A guided HitClaim with shooter_kind 0 is a
/// hit of the claimer's own launch, and shooter_a is its WeaponLaunchMsg::seq.
/// </summary>
struct HitMsg {
    Header h;
    uint16_t peer;  // HitClaim: the shooter's owner (set by the host); HitApply: 0
    uint16_t seq;
    uint8_t target_kind;  // KeyKind
    uint16_t target_a, target_b;
    uint8_t shooter_kind;  // KeyKind, 0 = unknown (HitClaim: read for a guided hit only; 0 = own launch)
    uint16_t shooter_a, shooter_b;
    uint8_t slot;     // damage interface slot 4, 5 or 6
    uint16_t weapon;  // hit_weapon_to_wire: a gun's data id, or 0x8000 | a store's; hit_guided_weapon
    uint32_t energy_100j;  // units of kHitEnergyUnit (100 J), not joules
    uint32_t radius2;  // directed and blast: radius squared in cm^2
    int16_t p0[3];    // kinetic: from; directed and blast: the position
    int16_t p1[3];    // kinetic: to; directed: velocity (0.05 m/s); blast: 0
    uint8_t warhead;  // directed and blast
    uint8_t flag;     // directed: the last argument
};
#pragma pack(pop)
static_assert(sizeof(HitMsg) == 43);  // 4:2 peer, 6:2 seq, 8:5 target key, 13:5 shooter key, 18:1 slot, 19:2 weapon,
                                      // 21:4 energy, 25:4 r2, 29:6 p0, 35:6 p1, 41:1 warhead, 42:1 flag
size_t encode_hit(const HitMsg& m, WorldType t, uint8_t* out, size_t cap);
/// <summary>t is WorldType::HitClaim or HitApply; checks the slot and the size.</summary>
Status decode_hit(const uint8_t* data, size_t len, WorldType t, HitMsg& out);

/// <summary>The weapon id a gun round's hit carries (BulletObject: gun data id + 0xffff); lower ids are stores.</summary>
inline constexpr uint32_t kGunWeaponBase = 0xffff;
inline bool weapon_is_gun(uint32_t weapon) { return weapon >= kGunWeaponBase && weapon < kGunWeaponBase + 0x8000; }
inline constexpr uint16_t kHitStoreBit = 0x8000;
inline constexpr uint16_t kHitGuidedBit = 0x4000;
/// <summary>A damage call's weapon id on the wire: guns as their data id, stores (ids below 0x4000) with bit 15. False
/// for an id that fits neither.</summary>
inline bool hit_weapon_to_wire(uint32_t weapon, uint16_t* out) {
    if (weapon_is_gun(weapon)) {
        *out = static_cast<uint16_t>(weapon - kGunWeaponBase);
        return true;
    }
    if (weapon < kHitGuidedBit) {
        *out = static_cast<uint16_t>(kHitStoreBit | weapon);
        return true;
    }
    return false;
}
inline uint32_t hit_weapon_from_wire(uint16_t w) {
    return (w & kHitStoreBit) ? static_cast<uint32_t>(w & ~kHitStoreBit) : kGunWeaponBase + w;
}
inline bool hit_is_store(const HitMsg& m) { return (m.weapon & kHitStoreBit) != 0; }
/// <summary>A claim for a guided missile's hit: bit 14 beside the store bit, with the shooter's own weapon id. An older
/// host reads it as a store id from 0x4000 up, which no launch has, and refuses the claim.</summary>
inline bool hit_is_guided(const HitMsg& m) { return (m.weapon & (kHitStoreBit | kHitGuidedBit)) == (kHitStoreBit | kHitGuidedBit); }
inline uint16_t hit_guided_weapon(uint16_t id) { return static_cast<uint16_t>(kHitStoreBit | kHitGuidedBit | id); }
/// <summary>A relative offset in metres as the wire's centimetres (clamped; not finite gives 0).</summary>
inline int16_t hit_rel_to_wire(double m) {
    if (!(m == m) || m > 1e6 || m < -1e6) return 0;
    const double c = m * 100.0;
    return static_cast<int16_t>(c > 32767.0 ? 32767 : c < -32768.0 ? -32768 : (c < 0 ? c - 0.5 : c + 0.5));
}
inline double hit_rel_from_wire(int16_t c) { return c / 100.0; }

// ---- buildings and the mission log ----

#pragma pack(push, 1)
/// <summary>One hit of the sender's own explosion or gun round on a building. The host sets peer from the connection.
/// </summary>
struct BuildingHitMsg {
    Header h;
    uint16_t peer, seq;
    uint8_t kind;          // 0 explosion, 1 gun round
    uint16_t launch_seq;   // guided: WeaponLaunchMsg::seq; 0 otherwise
    uint16_t weapon;       // hit_weapon_to_wire (the sender's id)
    uint32_t energy_100j;  // units of kHitEnergyUnit (100 J), not joules
    uint32_t radius2;      // cm^2; 0 for a gun round
    uint8_t warhead;
    uint16_t area, index;  // gun round: the structure; explosion: 0xffff
    int32_t pos[3];        // cm, world; gun round: 0
    uint16_t reserved;     // 0
};
/// <summary>A mission log entry of the host: who did what to whom, with what.</summary>
struct LogEntryMsg {
    Header h;
    uint8_t event;         // 1 object destroyed, 2 building destroyed, 10 building hit
    uint8_t shooter_kind;  // KeyKind, 0 = unknown
    uint16_t shooter_a, shooter_b;
    uint8_t victim_kind;  // KeyKind
    uint16_t victim_a, victim_b;
    uint8_t weapon_kind;  // 0 none, 1 store (by name), 2 gun (gun_id)
    uint16_t gun_id;
    char weapon[24];  // ASCII, NUL padded
};
#pragma pack(pop)
static_assert(sizeof(BuildingHitMsg) == 40);
static_assert(sizeof(LogEntryMsg) == 42);
size_t encode(const BuildingHitMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, BuildingHitMsg& out);
size_t encode(const LogEntryMsg& m, uint8_t* out, size_t cap);
/// <summary>Checks the event and the kinds; the weapon name must be printable ASCII and end in a NUL.</summary>
Status decode(const uint8_t* data, size_t len, LogEntryMsg& out);


// ---- weapon launches (Phase 5 T4) ----

#pragma pack(push, 1)
/// <summary>
/// A player's weapon release (missile, bomb, rocket), as its PC saw it at MissileObject Release. The shooter and the
/// target are mission keys (target kind 0: none, or a placed target, flag kLaunchPlacedTarget). Position in cm (world),
/// angles as the missile holds them (2^-16 turns), velocities in 0.05 m/s (body: right, forward, up; and world).
/// weapon is the weapon type's name (ASCII, NUL padded): every PC finds its own id for it.
/// </summary>
struct WeaponLaunchMsg {
    Header h;
    uint16_t peer;  // the shooter's owner: 0 the host, k client k (the host sets it from the connection)
    uint16_t seq;   // per owner, increasing: the launch's id
    uint8_t shooter_kind;
    uint16_t shooter_a, shooter_b;
    uint8_t target_kind;
    uint16_t target_a, target_b;
    uint8_t station;  // the shooter's selected station
    uint8_t flags;    // kLaunch*
    uint32_t host_ms;  // the release in host game time
    int32_t pos[3];
    int16_t ang[3];
    int16_t bvel[3];
    int16_t wvel[3];
    char weapon[24];
    uint16_t weapon_id;  // the sender's own id for it: the host ties the sender's store-hit claims to this launch
};
#pragma pack(pop)
static_assert(sizeof(WeaponLaunchMsg) == 80);  // 4:2 peer, 6:2 seq, 8:5 shooter, 13:5 target, 18:1 station, 19:1 flags,
                                               // 20:4 ms, 24:12 pos, 36:6 ang, 42:6 bvel, 48:6 wvel, 54:24 weapon,
                                               // 78:2 weapon id
inline constexpr uint8_t kLaunchGuided = 0x01;         // the weapon has a seeker (GuidanceType != 0)
inline constexpr uint8_t kLaunchAi = 0x02;             // released by the host's AI (launch_by_ai)
inline constexpr uint8_t kLaunchPlacedTarget = 0x04;   // aimed at placed scenery: not replicated as a target
/// <summary>The Weapon Effectiveness a launch flies with (0, 1, or 2 for 2 and higher), in two bits of flags. Every PC
/// uses it for its copy instead of its own.</summary>
inline constexpr uint8_t kLaunchEffectivenessShift = 3;
inline constexpr uint8_t kLaunchEffectivenessMask = 0x18;
inline void set_launch_effectiveness(WeaponLaunchMsg& m, int weapon_effectiveness) {
    const int code = weapon_effectiveness == 0 || weapon_effectiveness == 1 ? weapon_effectiveness : 2;
    m.flags = static_cast<uint8_t>((m.flags & ~kLaunchEffectivenessMask) | (code << kLaunchEffectivenessShift));
}
inline int launch_effectiveness(const WeaponLaunchMsg& m) {
    const int code = (m.flags & kLaunchEffectivenessMask) >> kLaunchEffectivenessShift;
    return code > 2 ? 2 : code;
}
/// <summary>The host, on a client's launch before it replays or relays it: with "Pilots use my difficulty" its own
/// setting replaces what the client sent.</summary>
inline void stamp_host_effectiveness(WeaponLaunchMsg& m, bool pilots_use_host, int host_effectiveness) {
    if (pilots_use_host) set_launch_effectiveness(m, host_effectiveness);
}
inline bool launch_by_ai(const WeaponLaunchMsg& m) { return m.peer == 0 && (m.flags & kLaunchAi) != 0; }
size_t encode(const WeaponLaunchMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, WeaponLaunchMsg& out);

#pragma pack(push, 1)
/// <summary>Where the real missile of a guided launch ended: cm in the world, velocity in 0.1 m/s. near_*: an object the
/// end was close to (kind 0: none) and the offset from it to the end, in cm.</summary>
struct MissileEndMsg {
    Header h;
    uint16_t peer, seq;  // the launch: WeaponLaunchMsg's peer and seq, not the sender's
    uint32_t host_ms;
    uint8_t kind;  // kEnd*
    int32_t pos[3];
    int16_t vel[3];
    uint8_t near_kind;  // KeyKind, 0 = none
    uint16_t near_a, near_b;
    int16_t near_off[3];
};
#pragma pack(pop)
static_assert(sizeof(MissileEndMsg) == 42);  // 4:2 peer, 6:2 seq, 8:4 ms, 12:1 kind, 13:12 pos, 25:6 vel, 31:5 near key,
                                             // 36:6 near offset
inline constexpr uint8_t kEndNothing = 0, kEndLand = 1, kEndWater = 2, kEndHit = 3, kEndSelfDestruct = 4;
size_t encode(const MissileEndMsg& m, uint8_t* out, size_t cap);
/// <summary>Refuses an unknown kind or near kind.</summary>
Status decode(const uint8_t* data, size_t len, MissileEndMsg& out);

#pragma pack(push, 1)
struct MissilePathHead {
    Header h;
    uint32_t host_ms;
    uint8_t count;  // 1..kMissilePathMax
};
/// <summary>A real missile in flight, age_ms before the head's time: cm in the world, velocity in 0.1 m/s.</summary>
struct MissilePathRec {
    uint16_t peer, seq;  // the launch: WeaponLaunchMsg's peer and seq, not the sender's
    uint16_t age_ms;
    int32_t pos[3];
    int16_t vel[3];
};
#pragma pack(pop)
static_assert(sizeof(MissilePathHead) == 9 && sizeof(MissilePathRec) == 24);
inline constexpr size_t kMissilePathMax = 32;  // 9 + 32 * 24 = 777 bytes
size_t encode_missile_path(uint32_t host_ms, const MissilePathRec* r, size_t n, uint8_t* out, size_t cap);
/// <summary>Checks the header, the count and the length; *recs points into data.</summary>
Status decode_missile_path(const uint8_t* data, size_t len, MissilePathHead& head, const MissilePathRec** recs);

/// <summary>Who flies a replicated launch where (the brief's authority model, network-recon §9.4 and §11.7).</summary>
enum class LaunchRole : uint8_t {
    Visual,      // a copy that does no damage (the shooter's avatar fires it, REMOTEOBJECT)
    LiveNative,  // a guided missile at our own jet: the avatar's own fire path launches it live
    LiveSpawn,   // on the host, a guided missile at an object it owns, or one that searches: spawned and made live here
};
/// <summary>
/// The missile finds a target by itself after a launch that came without one: only the anti-radiation seeker does, and
/// only among ground objects, which the host owns. A lock on a placed radar site has no mission key, so it comes
/// without a target too, and the copy may pick another radar. guidance_type is this PC's own data for the weapon. See
/// lazy-sf2-recon: network-recon §9.3.
/// </summary>
inline constexpr int kGuidanceAntiRadiation = 9;
inline bool launch_searches(const WeaponLaunchMsg& m, int guidance_type) {
    return guidance_type == kGuidanceAntiRadiation && m.target_kind == 0 && !(m.flags & kLaunchPlacedTarget);
}
/// <summary>The pilot's own copy does the damage: guided, and no other PC flies a live copy (a building as target, or
/// no target).</summary>
inline bool launch_pilot_decides(const WeaponLaunchMsg& m, int guidance_type) {
    return (m.flags & kLaunchGuided) && m.target_kind == 0 && !launch_searches(m, guidance_type);
}
/// <summary>What a client's launch may claim, by the host's own data.</summary>
struct HostLaunchKind {
    bool guided = false, pilot_decides = false;
};
/// <summary>The sender's guided flag is not trusted: guidance_type is the host's for the weapon found by name, so a
/// missile sent with the flag clear does not get a bomb's claims.</summary>
inline HostLaunchKind host_launch_kind(WeaponLaunchMsg m, int guidance_type) {
    const bool guided = guidance_type != 0;
    m.flags = static_cast<uint8_t>(guided ? m.flags | kLaunchGuided : m.flags & ~kLaunchGuided);
    return {guided, launch_pilot_decides(m, guidance_type)};
}
/// <summary>
/// The role of a launch on this PC. guided: the weapon has a seeker; target_is_us: the target is our own jet;
/// we_are_host and target_host_owned: the host, and the target is one of its objects (its AI, vehicles, ships, or
/// its own jet, not a client's avatar); searches: launch_searches.
/// </summary>
inline LaunchRole launch_role(bool guided, bool target_is_us, bool we_are_host, bool target_host_owned,
                              bool searches) {
    if (!guided) return LaunchRole::Visual;
    if (target_is_us) return LaunchRole::LiveNative;
    if (we_are_host && (target_host_owned || searches)) return LaunchRole::LiveSpawn;
    return LaunchRole::Visual;
}
/// <summary>What the receiver does with a launch: spawn a copy with the recipe, and make that copy live.</summary>
struct LaunchPlan {
    bool spawn = false;
    bool live = false;
};
/// <summary>
/// native_fired: the avatar's own fire path took the store (remote event 2). It launches unguided stores and guided
/// missiles at our jet itself; every other case is spawned, and a spawned copy is live whenever its role is.
/// </summary>
inline LaunchPlan launch_plan(LaunchRole role, bool guided, bool native_fired) {
    LaunchPlan p;
    p.spawn = !native_fired || (guided && role != LaunchRole::LiveNative);
    p.live = p.spawn && role != LaunchRole::Visual;
    return p;
}
/// <summary>Bits of the missile's guidance flags that Release picks by shooter and Weapon Effectiveness.</summary>
inline constexpr uint32_t kGuideBest = 0x10000000, kGuideMiddle = 0x20000000, kGuideUsual = 0x40000000, kGuidePlayer = 0x10;
inline constexpr uint32_t kGuideBehaviourMask = kGuideBest | kGuideMiddle | kGuideUsual | kGuidePlayer;
/// <summary>
/// The guidance flags a spawned copy gets in place of the game's most favourable ones for a remote shooter; 0 = keep
/// the game's own. A missile at a player's jet gets the usual flag, every other one what the game gives its own player
/// at this Weapon Effectiveness. At 2 and higher, a live copy also gets kGuidePlayer (no close-range reliability roll)
/// where the host's own missile skips that roll: GuidanceType 10 to 13 with WeaponDataType 1. See lazy-sf2-recon:
/// network-recon sections 9.3 and 9.9.
/// </summary>
inline uint32_t missile_behaviour(LaunchRole role, bool guided, bool target_is_player_jet, int weapon_effectiveness,
                                  int guidance_type = 0, int data_type = 0) {
    if (!guided || role == LaunchRole::LiveNative) return 0;
    if (target_is_player_jet) return kGuideUsual;
    if (weapon_effectiveness == 0) return kGuideBest | kGuidePlayer;
    if (weapon_effectiveness == 1) return kGuideMiddle | kGuidePlayer;
    const bool skips_roll = role == LaunchRole::LiveSpawn && weapon_effectiveness >= 2 && data_type == 1 &&
                            guidance_type >= 10 && guidance_type <= 13;
    return skips_roll ? kGuideUsual | kGuidePlayer : kGuideUsual;
}
inline uint32_t with_missile_behaviour(uint32_t flags, uint32_t behaviour) {
    return behaviour ? (flags & ~kGuideBehaviourMask) | behaviour : flags;
}
/// <summary>A joined PC's copy of a weapon the AI released.</summary>
struct AiCopy {
    LaunchRole role;
    LaunchPlan plan;
    uint32_t behaviour;
};
/// <summary>A guided one aimed at our jet is live here, with the game's own behaviour. Every other is only shown, as the
/// host decides its hit; a guided one of those gets the usual behaviour, not the game's best for a remote shooter. Weapon
/// Effectiveness is the player's setting and does not apply to the behaviour.</summary>
inline AiCopy ai_copy(bool guided, bool target_is_us) {
    if (guided && target_is_us) return {LaunchRole::LiveNative, {true, true}, 0};
    return {LaunchRole::Visual, {true, false}, guided ? kGuideUsual : 0};
}
/// <summary>The shooter's own guided weapon does damage only where the real one flies: false once its launch was sent
/// and another PC flies it (on the host one at a client's jet, on a client all but those launch_pilot_decides).
/// </summary>
inline bool own_launch_stays_live(bool guided, bool sent, bool we_are_host, bool target_is_client_jet,
                                  bool pilot_decides) {
    const bool another_pc_flies = we_are_host ? target_is_client_jet : !pilot_decides;
    return !(guided && sent && another_pc_flies);
}

// ---- the radars of the AI ----

#pragma pack(push, 1)
struct RadarStatesHead {
    Header h;
    uint8_t flags;
    uint8_t count;
};
struct RadarStateRec {
    uint8_t radar_kind;  // KeyKind
    uint16_t radar_a, radar_b;
    uint8_t mode;         // 0 off, 1 search, 2 track, 3 lock, 4 launch
    uint8_t target_kind;  // KeyKind, 0 = none
    uint16_t target_a, target_b;
};
#pragma pack(pop)
static_assert(sizeof(RadarStatesHead) == 6);
static_assert(sizeof(RadarStateRec) == 11);
/// <summary>The first part of a full list: every AI radar is switched off before its records.</summary>
inline constexpr uint8_t kRadarFullList = 0x01;
inline constexpr size_t kRadarStatesMax = 80;  // 6 + 80 * 11 = 886 bytes
size_t encode_radar_states(const RadarStateRec* r, size_t n, uint8_t flags, uint8_t* out, size_t cap);
Status decode_radar_states(const uint8_t* data, size_t len, RadarStatesHead& head, const RadarStateRec** recs);

// ---- the guns of the AI ----

#pragma pack(push, 1)
struct GunStatesHead {
    Header h;
    uint8_t flags;
    uint8_t count;
};
struct GunStateRec {
    uint8_t shooter_kind;  // KeyKind
    uint16_t shooter_a, shooter_b;
    uint8_t gun;          // the gun's place in the shooter's list of systems
    uint8_t firing;       // 0 or 1
    uint8_t target_kind;  // KeyKind, 0 = none
    uint16_t target_a, target_b;
};
#pragma pack(pop)
static_assert(sizeof(GunStatesHead) == 6);
static_assert(sizeof(GunStateRec) == 12);
/// <summary>The first part of a full list: every gun not in it stops.</summary>
inline constexpr uint8_t kGunFullList = 0x01;
inline constexpr size_t kGunStatesMax = 72;  // 6 + 72 * 12 = 870 bytes
size_t encode_gun_states(const GunStateRec* r, size_t n, uint8_t flags, uint8_t* out, size_t cap);
Status decode_gun_states(const uint8_t* data, size_t len, GunStatesHead& head, const GunStateRec** recs);

// ---- flak bursts ----

#pragma pack(push, 1)
struct FlakBurstsHead {
    Header h;
    uint32_t host_ms;
    uint8_t count;  // 1..kFlakBurstsMax
};
/// <summary>One burst, delay_ms after the head's time: the gun type and cm in the world.</summary>
struct FlakBurstRec {
    uint16_t gun;  // the explosion's weapon id - kGunWeaponBase
    uint16_t delay_ms;
    int32_t pos[3];
};
#pragma pack(pop)
static_assert(sizeof(FlakBurstsHead) == 9 && sizeof(FlakBurstRec) == 16);
inline constexpr size_t kFlakBurstsMax = 40;  // 9 + 40 * 16 = 649 bytes
/// <summary>Position (m) and delay (s) as the wire has them, saturated; false for a value that is not finite or a gun
/// that is no gun type.</summary>
bool quantise_flak(uint32_t gun, const double pos[3], double delay_s, FlakBurstRec* out);
size_t encode_flak_bursts(uint32_t host_ms, const FlakBurstRec* r, size_t n, uint8_t* out, size_t cap);
/// <summary>Checks the header, the count, the length and the gun types; *recs points into data.</summary>
Status decode_flak_bursts(const uint8_t* data, size_t len, FlakBurstsHead& head, const FlakBurstRec** recs);

// ---- stores and consumables (Phase 5 T5) ----

#pragma pack(push, 1)
/// <summary>One loaded station: the sender's weapon id and a 16-bit hash of the weapon's name (weapon_name_hash), so
/// a receiver whose ids differ finds its own; the count and the entry's state (0 empty, 1 untouched, 2 in use).</summary>
struct LoadoutEntry {
    uint8_t station;
    uint16_t weapon;
    uint16_t hash;
    uint8_t count;
    uint8_t state;
};
/// <summary>A player's loadout table (stations with a weapon), in parts of up to kLoadoutPart entries.</summary>
struct LoadoutMsg {
    Header h;
    uint16_t peer;  // the owner (the host sets it from the connection)
    uint16_t seq;
    uint8_t part;   // 0..parts-1
    uint8_t parts;
    uint8_t n;      // entries used in this part
    LoadoutEntry e[12];
};
/// <summary>A player's consumables: internal and external (drop tank) fuel in 4 kg steps, each fixed gun's rounds
/// (system order), chaff, flares.</summary>
struct ConsumablesMsg {
    Header h;
    uint16_t peer;
    uint16_t seq;
    uint16_t fuel;      // internal tanks, kg / 4
    uint16_t fuel_ext;  // external tanks, kg / 4
    uint8_t guns;   // entries used in rounds
    uint16_t rounds[4];
    uint8_t chaff, flares;
};
#pragma pack(pop)
static_assert(sizeof(LoadoutEntry) == 7);
static_assert(sizeof(LoadoutMsg) == 95);      // 4:2 peer, 6:2 seq, 8:1 part, 9:1 parts, 10:1 n, 11:84 entries
static_assert(sizeof(ConsumablesMsg) == 23);  // 4:2 peer, 6:2 seq, 8:2 fuel, 10:2 external fuel, 12:1 guns, 13:8 rounds,
                                              // 21:1 chaff, 22:1 flares
inline constexpr size_t kLoadoutPart = 12;
size_t encode(const LoadoutMsg& m, uint8_t* out, size_t cap);
/// <summary>Checks the size, part < parts and n <= kLoadoutPart.</summary>
Status decode(const uint8_t* data, size_t len, LoadoutMsg& out);
size_t encode(const ConsumablesMsg& m, uint8_t* out, size_t cap);
/// <summary>Checks the size and guns <= 4.</summary>
Status decode(const uint8_t* data, size_t len, ConsumablesMsg& out);

#pragma pack(push, 1)
/// <summary>A player's jet inputs (v7), sent unreliable at 20 Hz: the control axes the game's control surfaces and
/// nosewheel steering read (input channels 0..2 and their trims 9..11), the throttle (channel 3, which drives the
/// nozzle and afterburner), the engines, gun triggers and configuration bits. Its avatars get them in their input
/// array and state word, and their own systems animate.</summary>
struct JetAnimMsg {
    Header h;
    uint16_t peer;  // the owner: 0 the host, k client k (the host sets it from the connection)
    uint16_t seq;   // per owner, increasing (wraps)
    int8_t axis[6];  // pitch, roll, yaw, pitch trim, roll trim, yaw trim: -127..127 = -1..1
    uint8_t throttle;  // 0..255 = 0..1
    uint8_t engines;   // bit i: engine i runs
    uint8_t engine_count;  // 0..8
    uint8_t flags;     // kAnimGun1, kAnimGun2
    uint16_t config;   // state word & kAvatarConfigMask
    int8_t look_yaw;    // v8: where the pilot looks, seat-relative: -127..127 = -180..180 degrees (kAnimLook set)
    int8_t look_pitch;  // v8: -127..127 = -90..90 degrees
};
#pragma pack(pop)
static_assert(sizeof(JetAnimMsg) == 22);  // 4:2 peer, 6:2 seq, 8:6 axes, 14:1 throttle, 15:1 engines, 16:1 count,
                                          // 17:1 flags, 18:2 config, 20:1 look yaw, 21:1 look pitch
inline constexpr uint8_t kAnimGun1 = 0x1, kAnimGun2 = 0x2;
inline constexpr uint8_t kAnimLook = 0x4;  // the look bytes are valid (the player is in a cockpit view)
inline constexpr size_t kAnimAxes = 6;
size_t encode(const JetAnimMsg& m, uint8_t* out, size_t cap);
/// <summary>Checks the size, engine count <= 8, no unknown flag or configuration bit, and that look bytes come with
/// kAnimLook (else both are 0).</summary>
Status decode(const uint8_t* data, size_t len, JetAnimMsg& out);

/// <summary>A look angle in radians as the wire's -127..127 over +-limit: clamped, rounded, not finite gives 0.</summary>
inline int8_t look_to_wire(float rad, float limit) {
    if (!(rad == rad) || !(limit > 0.0f)) return 0;
    float v = rad / limit;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    const float s = v * 127.0f;
    return static_cast<int8_t>(s >= 0.0f ? s + 0.5f : s - 0.5f);
}
inline float look_from_wire(int8_t w, float limit) { return (w < -127 ? -127 : w) * limit / 127.0f; }
inline constexpr float kLookYawLimit = 3.14159265f;      // wire yaw covers -180..180 degrees
inline constexpr float kLookPitchLimit = 1.57079633f;    // wire pitch covers -90..90 degrees

/// <summary>A control axis (-1..1) as the wire's -127..127: clamped, rounded, not finite gives 0.</summary>
inline int8_t axis_to_wire(float v) {
    if (!(v == v) || v > 1e30f || v < -1e30f) return 0;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    const float s = v * 127.0f;
    return static_cast<int8_t>(s < 0 ? s - 0.5f : s + 0.5f);
}
inline float axis_from_wire(int8_t w) { return w < -127 ? -1.0f : static_cast<float>(w) / 127.0f; }
/// <summary>Whether seq is newer than last (16-bit wrap: within half the range ahead).</summary>
inline bool seq16_newer(uint16_t last, uint16_t seq) { return static_cast<int16_t>(static_cast<uint16_t>(seq - last)) > 0; }

/// <summary>FNV-1a of an ASCII weapon name, folded to 16 bits; never 0.</summary>
inline uint16_t weapon_name_hash(const char* s) {
    uint32_t h = 0x811C9DC5u;
    for (; s && *s; ++s) {  // a-z fold to A-Z: PCs spell one weapon with other capitals (MK82, Mk82)
        const uint8_t c = static_cast<uint8_t>(*s);
        h = (h ^ static_cast<uint8_t>(c >= 'a' && c <= 'z' ? c - 32 : c)) * 16777619u;
    }
    const uint16_t f = static_cast<uint16_t>(h ^ (h >> 16));
    return f ? f : 1;
}
inline uint16_t fuel_to_wire(float kg) {
    if (!(kg > 0.0f)) return 0;
    const float q = kg / 4.0f + 0.5f;
    return q >= 65535.0f ? 65535 : static_cast<uint16_t>(q);
}
inline float fuel_from_wire(uint16_t q) { return q * 4.0f; }

/// <summary>
/// What the receiver does with one station. Keep: it matches. Rebuild: the game's rearm rebuilds it with the owner's
/// weapon and count (another weapon, a rearm, or stores the avatar kept that the owner used). Empty: the owner has none
/// left and the avatar still has some (the rearm cannot empty a station; noted). GiveUp: this very rebuild was tried
/// and did not take (a weapon the avatar's station cannot carry): it is not retried until the owner's state changes.
/// Skip: the avatar (a fallback airframe) has no such station.
/// </summary>
enum class StationStep : uint8_t { Keep, Rebuild, Empty, GiveUp, Skip };
inline StationStep station_step(int32_t avatar_weapon, int avatar_count, int32_t owner_weapon, int owner_count,
                                bool tried_same, bool has_station = true) {
    if (owner_count <= 0 && avatar_count <= 0) return StationStep::Keep;
    if (avatar_weapon == owner_weapon && avatar_count == owner_count) return StationStep::Keep;
    if (!has_station) return StationStep::Skip;
    if (owner_count <= 0) return StationStep::Empty;
    if (tried_same) return StationStep::GiveUp;
    return StationStep::Rebuild;
}
/// <summary>The factor each avatar tank's fuel is scaled by so that its total (internal or external, each on its own)
/// becomes the owner's (1 when it cannot); each tank is then clamped to the most it has held.</summary>
inline float fuel_scale(float avatar_total, float owner_total) {
    if (!(avatar_total > 1.0f) || !(owner_total >= 0.0f)) return 1.0f;
    const float k = owner_total / avatar_total;
    return k > 10.0f ? 10.0f : k;
}

// ---- damage, death, ejection and countermeasures (Phase 5 T6) ----

#pragma pack(push, 1)
/// <summary>
/// A player's jet as its owner sees it: damage level 0..5, flags (kDmg*), and per component (index < 64) lost and
/// showing damage, per system (in component order, index < 64) destroyed; the last attacker by mission key.
/// </summary>
struct DamageStateMsg {
    Header h;
    uint16_t peer;
    uint16_t seq;
    uint8_t level;
    uint8_t flags;
    uint8_t components;  // how many the bits describe
    uint8_t systems;
    uint64_t lost;
    uint64_t shown;
    uint64_t dead;
    uint8_t attacker_kind;
    uint16_t attacker_a, attacker_b;
    uint32_t attacker_weapon;  // the owner's +0x31c (its id space), for the host's kill record
    uint16_t life;             // the owner's player epoch: a new flight or respawn is a new life
};
/// <summary>Chaff and flares a player released since its last message (its dispensers' counts fell by these).</summary>
struct CountermeasureMsg {
    Header h;
    uint16_t peer;
    uint16_t seq;
    uint8_t chaff, flares;
};
#pragma pack(pop)
static_assert(sizeof(DamageStateMsg) == 47);  // 4:2 peer, 6:2 seq, 8:1 level, 9:1 flags, 10:1 comps, 11:1 systems,
                                              // 12:8 lost, 20:8 shown, 28:8 dead, 36:5 attacker, 41:4 weapon, 45:2 life
static_assert(sizeof(CountermeasureMsg) == 10);
inline constexpr uint8_t kDmgFire = 0x01, kDmgPilotGone = 0x02, kDmgDestroyed = 0x04;
size_t encode(const DamageStateMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, DamageStateMsg& out);
size_t encode(const CountermeasureMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, CountermeasureMsg& out);

/// <summary>True when receivers would see a difference (seq, peer and the attacker alone do not count).</summary>
inline bool damage_differs(const DamageStateMsg& a, const DamageStateMsg& b) {
    return a.level != b.level || a.flags != b.flags || a.lost != b.lost || a.shown != b.shown || a.dead != b.dead;
}

/// <summary>What a receiver does to mirror a new damage state on the avatar, in this order: the attacker, parts
/// lost (3), parts showing damage (0xc), systems destroyed (4), the level (8), fire and pilot bits, then the
/// destroy (0xb, never the kill event: only the owner's and the host's records count).</summary>
struct DamagePlan {
    uint64_t lose = 0, show = 0, kill_systems = 0;
    bool set_level = false;
    uint8_t level = 0;
    bool fire_on = false, fire_off = false, pilot_gone = false, destroy = false;
};
inline DamagePlan damage_plan(const DamageStateMsg& was, const DamageStateMsg& now) {
    DamagePlan p;
    p.lose = now.lost & ~was.lost;
    p.show = now.shown & ~was.shown & ~now.lost;
    p.kill_systems = now.dead & ~was.dead;
    const bool destroyed = (now.flags & kDmgDestroyed) || now.level >= 5;
    p.destroy = destroyed && !((was.flags & kDmgDestroyed) || was.level >= 5);
    p.set_level = !destroyed && now.level > was.level;
    p.level = now.level;
    p.fire_on = (now.flags & kDmgFire) && !(was.flags & kDmgFire);
    p.fire_off = !(now.flags & kDmgFire) && (was.flags & kDmgFire);
    p.pilot_gone = (now.flags & kDmgPilotGone) && !(was.flags & kDmgPilotGone);
    return p;
}
/// <summary>
/// A receiver's record of one peer's jet. A life (the owner's player epoch) ends at its destruction: later states of
/// that life (the owner resends every 10 s) are not applied to anything, so a retaken aircraft is never destroyed by
/// them, and no aircraft is taken again for the peer until a new life starts. Within a life, another aircraft (a
/// retake after a park) starts undamaged and gets the whole state again.
/// </summary>
class PeerDamage {
public:
    struct Step {
        bool apply = false;
        DamagePlan plan;
    };
    /// <summary>avatar: the aircraft showing the peer (may be null: only the record is kept); avatar_destroyed: its own
    /// damage level is already 5 (mirrored part losses can destroy it first), so no second destroy is sent.</summary>
    Step on_state(const DamageStateMsg& m, const void* avatar, bool avatar_destroyed) {
        Step s;
        if (!have_ || m.life != life_) {
            have_ = true;
            life_ = m.life;
            dead_ = false;
            avatar_ = nullptr;
            last_ = DamageStateMsg{};
        }
        if (dead_) return s;
        if (avatar != avatar_) {
            avatar_ = avatar;
            last_ = DamageStateMsg{};
        }
        const bool destroyed = (m.flags & kDmgDestroyed) || m.level >= 5;
        if (!avatar) {
            if (destroyed) dead_ = true;
            return s;
        }
        s.plan = damage_plan(last_, m);
        if (s.plan.destroy && avatar_destroyed) s.plan.destroy = false;
        last_ = m;
        if (destroyed) dead_ = true;
        s.apply = true;
        return s;
    }
    bool dead() const { return have_ && dead_; }
    void reset() { *this = PeerDamage{}; }

private:
    bool have_ = false, dead_ = false;
    uint16_t life_ = 0;
    const void* avatar_ = nullptr;
    DamageStateMsg last_{};
};

/// <summary>
/// Chaff and flares to send for a fall in the owner's counts: only while it is alive and its dispensers work, and at
/// most cap at once (a bigger fall, or one at death or a dispenser's destruction, is a reset, not a release).
/// </summary>
inline uint8_t cm_released(int before, int now, bool alive, bool dispenser_ok, int cap = 8) {
    const int d = before - now;
    if (!alive || !dispenser_ok || d <= 0 || d > cap) return 0;
    return static_cast<uint8_t>(d);
}

/// <summary>
/// The game's kill event (mission event 1, an aircraft's slot 30) is let through on the host for every aircraft (the
/// single kill record), and on a client only for its own jet: a REMOTEOBJECT copy's death there (mirrored, or from
/// the world stream) must not make a kill entry or move mission success.
/// </summary>
inline bool kill_event_allowed(bool client_join, bool remote_copy) { return !(client_join && remote_copy); }
/// <summary>What the kill-event hooks do with a call: the game calls the kill event every frame for a dead object
/// until its +0x168 bit 0x80000000 is set, so a call with the bit set is a repeat (nothing to log, nothing to count);
/// otherwise block it (and set the bit) on a joined client for a remote copy, else let the game log it.</summary>
enum class KillHook : uint8_t { Repeat, Block, Log };
inline KillHook kill_hook_action(bool already_logged, bool client_join, bool remote_copy) {
    if (already_logged) return KillHook::Repeat;
    return kill_event_allowed(client_join, remote_copy) ? KillHook::Log : KillHook::Block;
}

/// <summary>Releases since the last count: what fell, clamped to a byte; a rise (a rearm) is none.</summary>
inline uint8_t released(int before, int now) {
    const int d = before - now;
    return static_cast<uint8_t>(d <= 0 ? 0 : d > 255 ? 255 : d);
}

// ---- the mission clock (handover task 1) ----

#pragma pack(push, 1)
/// <summary>The world owner's mission clocks (MSN +0x10, the elapsed mission time the formations follow, and +0x14) in
/// ms, at the owner's game time owner_ms (host time).</summary>
struct MissionClockMsg {
    Header h;
    uint16_t peer;  // the owner
    uint16_t seq;
    uint32_t owner_ms;
    uint32_t clock_ms;
    uint32_t clock2_ms;
};
#pragma pack(pop)
static_assert(sizeof(MissionClockMsg) == 20);  // 4:2 peer, 6:2 seq, 8:4 owner ms, 12:4 clock, 16:4 second clock
size_t encode(const MissionClockMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, MissionClockMsg& out);

#pragma pack(push, 1)
/// <summary>The host's flight ended: its clients take their world back. reason 1 = the host left the flight.</summary>
struct WorldEndMsg {
    Header h;
    uint32_t mission_id;
    uint32_t launch_seq;
    uint8_t reason;
};
#pragma pack(pop)
static_assert(sizeof(WorldEndMsg) == 13);  // 4:4 mission, 8:4 launch, 12:1 reason
size_t encode(const WorldEndMsg& m, uint8_t* out, size_t cap);
Status decode(const uint8_t* data, size_t len, WorldEndMsg& out);
inline uint32_t clock_to_wire(float s) { return s > 0.0f ? static_cast<uint32_t>(static_cast<double>(s) * 1000.0 + 0.5) : 0; }

/// <summary>Corrections smaller than this are left to drift (the clocks run at the same game rate).</summary>
inline constexpr double kClockTolerance = 0.25;
/// <summary>
/// The mission clock a receiver should have now: the owner's, plus the one-way latency (half the round trip, clamped
/// to 0..1 s), the owner's decision "client time = owner time + RTT/2". Only game-time values are compared: a pause on
/// either side just shows as one correction when the clocks run again. set is false within the tolerance.
/// </summary>
struct ClockFix {
    bool set = false;
    double target = 0, target2 = 0;
};
inline ClockFix clock_fix(double local, const MissionClockMsg& m, double latency) {
    ClockFix f;
    if (!(latency > 0)) latency = 0;
    if (latency > 1.0) latency = 1.0;
    f.target = m.clock_ms / 1000.0 + latency;
    f.target2 = m.clock2_ms / 1000.0 + latency;
    const double d = f.target - local;
    f.set = d > kClockTolerance || d < -kClockTolerance;
    return f;
}

// ---- seat takeover in place (handover task 3) ----

#pragma pack(push, 1)
/// <summary>
/// The host's current state of the aircraft in a client's seat, sent after each Welcome: on a late join or a
/// reconnect the client's jet takes it over in place (pose, velocity, fuel, stores) instead of starting where the
/// mission put it. pose.kind/a/b is the seat's key.
/// </summary>
struct SeatStateMsg {
    Header h;
    uint8_t seat;
    uint8_t flags;  // kSeat*
    uint32_t host_ms;
    WorldObjState pose;
    uint16_t fuel, fuel_ext;  // kg / 4
    uint8_t damage;
    uint8_t n;
    LoadoutEntry e[12];
    uint32_t state;  // the seat's +0x5f0 masked to kSeatStateMask (airborne, gear, flaps, lights...)
};
#pragma pack(pop)
static_assert(sizeof(SeatStateMsg) == 139);  // 4:1 seat, 5:1 flags, 6:4 ms, 10:35 pose, 45:4 fuel, 49:1 damage, 50:1 n,
                                             // 51:84 entries, 135:4 state
inline constexpr uint32_t kSeatStateMask = 0x0080ff00u;
inline constexpr uint8_t kSeatAlive = 0x01, kSeatAirborne = 0x02;
size_t encode(const SeatStateMsg& m, uint8_t* out, size_t cap);
/// <summary>Checks the size and n <= 12.</summary>
Status decode(const uint8_t* data, size_t len, SeatStateMsg& out);

/// <summary>Metres between the client's jet and the seat's state below which it is already there (a reconnect).</summary>
inline constexpr double kSeatTakeoverMin = 50.0;
/// <summary>
/// Whether the client's jet takes the seat's state: the seat aircraft lives on the host and the jet is not already
/// there. Joining a world the host owns, only a flying seat is taken over (a parked one is where the mission put ours).
/// A client that loaded first ran the world itself and offered it (handover): when the host took it, the client's own
/// jet is the truth; when the host refused it (it owns the world), the seat is taken over on the ground too.
/// </summary>
inline bool seat_takeover_due(const SeatStateMsg& m, double dist, bool we_owned_the_world = false,
                              bool host_refused_our_world = false) {
    if (we_owned_the_world && !host_refused_our_world) return false;
    return (m.flags & kSeatAlive) && ((m.flags & kSeatAirborne) || host_refused_our_world) && dist >= kSeatTakeoverMin;
}

/// <summary>Reassembles a mission from an offer and its chunks (any order, duplicates ignored).</summary>
class MissionAssembly {
public:
    enum class Add { Ok, Done, Duplicate, Bad };
    /// <summary>Starts over for an offer; false (and empty) for a bad or non-Ok offer.</summary>
    bool begin(const MissionOfferMsg& offer);
    Add add(const MissionChunkHead& head, const uint8_t* payload);
    bool active() const { return active_; }
    bool complete() const { return active_ && have_ == count_; }
    size_t received() const { return have_; }
    size_t count() const { return count_; }
    const MissionOfferMsg& offer() const { return offer_; }
    const std::vector<uint8_t>& bytes() const { return bytes_; }

private:
    bool active_ = false;
    MissionOfferMsg offer_{};
    std::vector<uint8_t> bytes_;
    std::vector<uint8_t> got_;
    size_t have_ = 0, count_ = 0;
};

#pragma pack(push, 1)
/// <summary>
/// A player's jet in one message (v9), sent unreliable from the sim step: where it is, how it moves, and the inputs its
/// copies animate from. On the wire it follows a Header (kJetFrameWire bytes in all). No doubles: the position is in
/// 1/256 m, so a theatre fits 8,388 km either way. Angles are modular: pitch, roll and heading all use 2*pi/65536.
/// </summary>
struct JetFrame {
    uint8_t peer;      // the owner: 0 the host, k client k (the host sets it from the connection)
    uint16_t seq;      // per owner, increasing (wraps)
    uint32_t ms;       // the owner's time in host time, milliseconds, modulo 2^32
    int32_t pos[3];    // 1/256 m
    int16_t vel[3];    // 1/32 m/s
    int16_t att[3];    // in the order of StateMsg::ang
    int16_t rates[3];  // 1/1000 rad/s
    int8_t axis[6];    // pitch, roll, yaw, pitch trim, roll trim, yaw trim: -127..127 = -1..1
    uint8_t throttle;  // 0..255 = 0..1
    uint8_t engines;   // bit i: engine i runs
    uint8_t flags;     // kFrameGun1, kFrameGun2, kFrameLook, the engine count in bits 3..6
    uint16_t config;   // state word & kAvatarConfigMask
    int8_t look_yaw;    // where the pilot looks, seat-relative (see JetAnimMsg), valid with kFrameLook
    int8_t look_pitch;
};
#pragma pack(pop)
static_assert(sizeof(JetFrame) == 50);  // 0:1 peer, 1:2 seq, 3:4 ms, 7:12 pos, 19:6 vel, 25:6 att, 31:6 rates, 37:6 axes,
                                        // 43:1 throttle, 44:1 engines, 45:1 flags, 46:2 config, 48:1 look yaw, 49:1 look pitch
inline constexpr size_t kJetFrameWire = sizeof(Header) + sizeof(JetFrame);
inline constexpr uint8_t kFrameGun1 = 0x1, kFrameGun2 = 0x2, kFrameLook = 0x4;
inline constexpr unsigned kFrameCountShift = 3;  // the engine count (0..8) in bits 3..6
inline constexpr uint8_t kFrameNoAnim = 0x80;  // the sender could not read its inputs: receivers leave the animation alone
inline constexpr uint8_t kFrameKnownFlags = 0x87 | (0xf << kFrameCountShift);

size_t encode(const JetFrame& m, uint8_t* out, size_t cap);
/// <summary>Any length but kJetFrameWire is BadLength. Also refused (BadType): an engine count over 8, an unknown flag
/// or configuration bit, look bytes without kFrameLook.</summary>
Status decode(const uint8_t* data, size_t len, JetFrame& out);

/// <summary>The quantised message for a jet: s gives the sender (client_id), seq (low 16 bits), game_time (host time)
/// and kinematics, a the inputs (its guns, look flag, engine count, axes, throttle, engines, config and look).
/// Out-of-range values saturate, the time wraps.</summary>
JetFrame frame_pack(const StateMsg& s, const JetAnimMsg& a);
/// <summary>A frame's time against a receiver's own host time (a reference within about 24 days): the frame's
/// milliseconds are a modular count, so the frame is the time nearest to ref_time that has them.</summary>
double frame_time(uint32_t ms, double ref_time);
/// <summary>True if the frame's time is within kMaxClockSkew of ref_time (a State's range check, for the time).</summary>
bool frame_time_ok(uint32_t ms, double ref_time);
/// <summary>The kinematics of a frame as a State, with the 32-bit seq the receiver tracked (SeqExtender) and the time
/// read against ref_time (see frame_time).</summary>
StateMsg state_from_frame(const JetFrame& f, uint32_t seq32, double ref_time);
/// <summary>The animation inputs of a frame as a JetAnim (header fields not set).</summary>
JetAnimMsg anim_from_frame(const JetFrame& f);

/// <summary>True if batch seq a is newer than b (modular, as SeqExtender reads a seq).</summary>
inline bool seq_newer(uint16_t a, uint16_t b) { return static_cast<int16_t>(static_cast<uint16_t>(a - b)) > 0; }

#pragma pack(push, 1)
/// <summary>
/// The jets a client needs for one host send tick, in one datagram (v10): the Header, then this, then count JetFrames
/// (50 B each, without a Header of their own). Each client has its own batch seq; a batch older than the newest seen is
/// dropped whole.
/// </summary>
struct PeerFramesHead {
    uint16_t seq;      // per receiving client, increasing (wraps)
    uint32_t host_ms;  // host time at the build, milliseconds, modulo 2^32
    uint8_t count;     // 1..kPeerFramesMax
};
#pragma pack(pop)
static_assert(sizeof(PeerFramesHead) == 7);
inline constexpr size_t kPeerFramesMax = 15;
inline constexpr size_t kPeerFramesHeadWire = sizeof(Header) + sizeof(PeerFramesHead);
inline constexpr size_t kPeerFramesMaxWire = kPeerFramesHeadWire + kPeerFramesMax * sizeof(JetFrame);
static_assert(kPeerFramesMaxWire <= 1200);

/// <summary>A decoded batch.</summary>
struct PeerFrames {
    uint16_t seq = 0;
    uint32_t host_ms = 0;
    uint8_t count = 0;
    JetFrame frames[kPeerFramesMax] = {};
};

/// <summary>The batch as bytes, or 0 if n is 0 or over kPeerFramesMax or cap is too small.</summary>
size_t encode_peer_frames(uint16_t seq, uint32_t host_ms, const JetFrame* frames, size_t n, uint8_t* out, size_t cap);
/// <summary>The length must match the count exactly (BadLength); each frame must pass the JetFrame checks (BadType).</summary>
Status decode(const uint8_t* data, size_t len, PeerFrames& out);

/// <summary>Widens the 16-bit seq of one sender to the 32-bit one RemoteJet tracks, so a wrap is not a restart.</summary>
struct SeqExtender {
    bool have = false;
    uint32_t last = 0;
    void reset() { *this = SeqExtender{}; }
    uint32_t extend(uint16_t s) {
        if (!have) {
            have = true;
            last = s;
            return last;
        }
        const int16_t d = static_cast<int16_t>(static_cast<uint16_t>(s - static_cast<uint16_t>(last)));
        const uint32_t ext = last + static_cast<uint32_t>(static_cast<int32_t>(d));
        if (d > 0) last = ext;
        return ext;
    }
};

}  // namespace LazyWorks::SF2Patch::net
