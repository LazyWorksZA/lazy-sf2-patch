#pragma once
/// <summary>
/// The host's network core: an ENet host on its own thread, plus two small queues to the game thread. No game
/// or Windows-API dependencies beyond what ENet brings, so the loopback tests run it without the game.
/// </summary>
/// <remarks>
/// Threads: the network thread owns ENet (creates, services every 5 ms, destroys it); nothing else calls ENet.
/// The game thread (any single caller in the tests) uses only poll(), send(), disconnect(), set_welcomed() and
/// set_host_time(), each a short mutex or an atomic. The queues are fixed rings.
/// The in ring reserves room for control events (Connect, Disconnect, Hello, Bye: at most 4 per connection) and
/// gives each slot a State quota (kStateQuota), so one client's States cannot crowd out another's join or leave.
/// The network thread answers Pings itself (so clock sync works while the game is paused) and decodes and checks
/// every packet before queueing it, dropping bad ones with a counted log line once a second.
/// Nothing logs while a lock is held; the log callback is called from the network thread only.
/// </remarks>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/auth.h"
#include "net/lobby_book.h"
#include "net/loadout_table.h"
#include "net/route_table.h"
#include "net/protocol.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

inline constexpr uint32_t kTimeoutMs = 5000;  // no packet from a peer for this long (wall clock) ends it
// ... except after its password answer and Hello, while it waits for its Welcome: a client sends nothing then, and the
// host's game thread may be loading the flight (a client waits ClientLimits::welcome_ms, 60 s, for it). Connections
// before the answer keep AuthLimits' deadline.
inline constexpr uint32_t kAwaitWelcomeMs = 65000;

/// <summary>What the game thread reads from the core.</summary>
struct HostEvent {
    enum Kind : uint8_t { Connect = 1, Disconnect = 2, Message = 3 };
    Kind kind = Connect;
    uint8_t slot = 0;     // 0..kMaxClients-1; the client_id on the wire is slot + 1
    uint32_t gen = 0;     // the connection that holds the slot: bumped on every connect, never 0. Commands for a
                          // slot carry it, and the network thread ignores one whose generation is no longer current
    uint8_t is_state = 0;  // Message: a State (counted against its slot's quota until it is polled)
    uint8_t reason = 0;   // Disconnect: 0 the peer left (or ENet's own timeout), 1 no packets for kTimeoutMs
    uint8_t channel = 0;  // Message
    uint16_t len = 0;     // Message: bytes in data
    uint8_t data[96] = {};  // Message: a checked Hello, Ping, State or Bye, exactly as received
};

struct HostCounters {
    uint32_t received = 0;        // packets that arrived from ENet
    uint32_t dropped_format = 0;  // wrong size, magic, version, type or channel, or the wrong sender
    uint32_t dropped_range = 0;   // a State with a number out of range
    uint32_t dropped_state = 0;   // a State, or a repeated Hello, in the wrong phase
    uint32_t dropped_queue = 0;   // States refused: a slot was over its quota, or the ring was nearly full
    uint32_t dropped_quota[kMaxClients] = {};  // ... of which refused because that slot was over its quota
    uint32_t dropped_control = 0; // Connect or Disconnect events lost: the ring was completely full
    uint32_t dropped_sealed = 0;  // datagrams after the handshake that did not open: forged, damaged, replayed or in clear
};

/// <summary>
/// Parses a host spec: "port" or "address:port", the address a numeric IPv4 one (default 127.0.0.1) and the port
/// 1..65535. Writes the address to addr (cap bytes) and the port to *port. False for anything else.
/// </summary>
bool parse_host_spec(const char* spec, char* addr, size_t cap, uint16_t* port);

class HostCore {
public:
    using LogFn = void (*)(const char* line);  // called from the network thread only
    enum class State { Idle, Starting, Running, Failed };

    HostCore() = default;
    ~HostCore() { stop(); }
    HostCore(const HostCore&) = delete;
    HostCore& operator=(const HostCore&) = delete;

    /// <summary>
    /// Starts the network thread and returns at once (never waits for it, so it is safe under the loader lock).
    /// address is a numeric IPv4 address; port 0 picks a free port (see port()). The thread binds, logs
    /// "net: host on udp addr:port" or the failure through log, and sets state(). key: the session password's key
    /// (required): every connection must answer the host's challenge with it before anything of it is handled or queued.
    /// </summary>
    bool start(const char* address, uint16_t port, LogFn log, const AuthKey& key);
    /// <summary>
    /// Ends the thread and joins it (never under the loader lock).
    /// </summary>
    void stop();
    /// <summary>Limits on connections before their password answer (call before start(); tests shorten them).</summary>
    void set_auth_limits(const AuthLimits& limits) { auth_limits_ = limits; }

    State state() const { return state_.load(std::memory_order_acquire); }
    uint16_t port() const { return port_.load(std::memory_order_acquire); }  // the bound port, once Running

    static constexpr size_t kOutCap = 256;
    /// <summary>
    /// Entries of the out ring that only reliable messages (Welcome, PeerInfo, PeerLeft, Bye) and disconnects may use:
    /// unreliable sends (States) are refused once the ring is this close to full, so a burst of States can never
    /// refuse a control message.
    /// </summary>
    static constexpr size_t kOutReserve = 64;
    /// <summary>At most this many BuildingHits per connection in a second, and this many waiting for the game thread;
    /// more are dropped on the network thread. Two dispensers' bomblets at once fit.</summary>
    static constexpr uint32_t kMaxBuildingHitsPerSecond = 512;
    static constexpr size_t kMaxBuildingHitsWaiting = 512;


    // --- Game thread ---
    /// <summary>Moves up to max queued events into out. One atomic load when the queue is empty.</summary>
    size_t poll(HostEvent* out, size_t max);
    /// <summary>
    /// Queues a message (at most 96 bytes) for a slot. False if the queue is full (for an unreliable message: all but
    /// kOutReserve entries are used) or the message too large.
    /// gen is the connection generation from the HostEvent that introduced the client: a message for a slot
    /// reassigned since is dropped, never delivered to the new client.
    /// </summary>
    bool send(uint8_t slot, uint32_t gen, const uint8_t* data, size_t len, uint8_t channel, bool reliable);
    /// <summary>
    /// Asks the network thread to disconnect the slot's peer after what is already queued for it. False if the
    /// out queue is full (the peer's own silence timeout then ends it).
    /// </summary>
    bool disconnect(uint8_t slot, uint32_t gen);
    /// <summary>Lets State packets from a slot through. Set before sending the Welcome. Ignored for a stale gen.</summary>
    void set_welcomed(uint8_t slot, uint32_t gen, bool welcomed);
    /// <summary>The host's game clock, for the range check of State times. Updated every step by the game thread.</summary>
    void set_host_time(double t) {
        host_time_.store(t, std::memory_order_relaxed);
        host_time_valid_.store(true, std::memory_order_release);
    }
    /// <summary>
    /// The session is over: the published time is stale. Pings are not answered and States not passed until
    /// set_host_time is called again.
    /// </summary>
    void reset_host_time() { host_time_valid_.store(false, std::memory_order_release); }
    uint32_t rtt_ms(uint8_t slot) const;  // ENet's smoothed round trip time, 0 for a bad slot
    /// <summary>
    /// The mission package (world_proto.h pack_mission) that the network thread sends, offer and chunks, to any peer
    /// that asks with a MissionRequest, in menus as in flight. Any thread; replaces the previous one. Empty = none.
    /// </summary>
    /// <param name="flights">The mission's friendly flights (world_proto.h friendly_flights): with the lobby on, their
    /// seats are the lobby's (the host's own seat_of(seats.flight, seats.host_member)). Null or empty: the seats are
    /// members 0..seats.members-1 of the host's flight, as before v15.</param>
    /// <summary>Any thread, for tests: the number of open connection slots, as the network thread last counted them.</summary>
    int open_peers() const { return open_peers_.load(std::memory_order_relaxed); }
    void set_mission(std::vector<uint8_t> packed, uint32_t id, uint32_t raw, const SeatPlan& seats = {},
                     const std::vector<SeatFlight>* flights = nullptr);
    /// <summary>
    /// The seat byte (world_proto.h Seat) of the client with this world tag: the lobby's, or by the owner's rule (SeatBook):
    /// held while one of its connections is open, released when the last closes (the network thread does that), and
    /// given back to the same tag while still free. -1 for tag 0, no plan or no free member. Any thread.
    /// </summary>
    int seat_for(uint32_t tag);
    SeatPlan seat_plan() const;
    /// <summary>The seat byte the host flies (the lobby's, or its member of its flight); -1: none. Any thread.</summary>
    int host_seat() const;

    // --- The lobby (L4): with it on, seats are the pilots' own choice (LobbyBook) instead of the join-order rule. ---
    /// <summary>Before start(): turns the lobby on; clients whose content hash differs are kept out of it.</summary>
    void enable_lobby(uint32_t content_hash);
    /// <summary>Game thread: the host's own row (callsign, seat wish or -1). Returns kLobbyOk or kLobbySeatTaken.</summary>
    uint8_t lobby_host(const char* callsign, int want_seat);
    /// <summary>Menu thread: the host has a briefing screen open (its row says so).</summary>
    void set_lobby_host_briefing(bool briefing);
    /// <summary>Game thread: the mission summary (three ASCII lines) every roster carries.</summary>
    void set_lobby_info(const char* const lines[3]);
    /// <summary>Menu thread: the host's difficulty every roster carries (v25): whether pilots use it, Simulation, the ten keys.</summary>
    void set_lobby_difficulty(bool pilots_use, const uint8_t block[11]);
    /// <summary>Game thread: the Launch count (with kLaunchFlying while the host flies it).</summary>
    void set_lobby_launch(uint32_t launch_seq);
    struct LobbyView {
        int members = 0, clients = 0, host_seat = -1;
        uint32_t mission_id = 0, launch_seq = 0;
        size_t count = 0;
        LobbyRow rows[kLobbyRows] = {};
        size_t flight_count = 0;
        LobbyFlight flights[kLobbyFlights] = {};
        char summary[3][40] = {};
    };
    /// <summary>Any thread: the roster as the host sees it.</summary>
    LobbyView lobby_view() const;
    /// <summary>Any thread: whether that client is Ready (for Launch, L7).</summary>
    /// <summary>Game thread, at the flight's start: the host's seat in a flight of members, from the book (-1: none).
    /// </summary>
    int lobby_host_seat_for(int members);
    /// <summary>Game thread, at the flight's start: the host's seat among the mission's seats (seat bytes), from the
    /// book (-1: none, -2: no lobby).</summary>
    int lobby_host_seat_in(const std::vector<int>& seats);
    /// <summary>Game thread, in flight: whether a lobby seat's aircraft is lost (destroyed or never built). A lost
    /// seat is given to no one.</summary>
    void set_lobby_seat_dead(int seat, bool dead);
    /// <summary>Any thread: the complete inventories of the pilots in the lobby (in book order), and the callsigns of
    /// those whose inventory has not all arrived.</summary>
    void lobby_inventories(std::vector<std::vector<InventoryEntry>>* complete, std::vector<std::string>* waiting) const;
    struct LobbyPilotInventory {
        uint32_t tag = 0;
        std::string callsign;
        bool complete = false;  // every entry has arrived
        uint32_t version = 0;   // changes whenever a chunk of the inventory is stored
        std::vector<InventoryEntry> e;  // only filled when want(tag, version) said so
    };
    /// <summary>Any thread: each joined pilot's callsign and inventory version; the entries are copied only for the
    /// pilots want() asks for.</summary>
    std::vector<LobbyPilotInventory> lobby_pilot_inventories(const std::function<bool(uint32_t, uint32_t)>& want) const;
    /// <summary>Menu thread, the host's own edit of an aircraft's stores (any flight): numbered (in.mission_id must be the
    /// host's mission: another gives WrongMission) and, like a pilot's, handed to every pilot on its next status. The origin is set here.
    /// </summary>
    LoadoutResult loadout_local(AircraftLoadout in);
    /// <summary>Any thread: the aircraft edits numbered after `after`, oldest first, with the host's mission and the newest
    /// number. Includes the host's own, whose origin is 0.</summary>
    std::vector<AircraftLoadout> loadouts_after(uint32_t after, uint32_t* mission, uint32_t* seq) const;
    /// <summary>Menu thread, the host's own route entry (an Edit, Undo or LineUp; the lead and package checks are skipped):
    /// numbered (in.mission_id must be the host's mission, in.base_seq the newest number it knew) and handed to every pilot
    /// on its next status. The origin is set here.</summary>
    RouteResult route_local(RouteEdit in);
    /// <summary>Any thread: the route entries numbered after `after`, oldest first, with the host's mission and the newest
    /// number. Includes the host's own, whose origin is 0.</summary>
    std::vector<RouteEdit> routes_after(uint32_t after, uint32_t* mission, uint32_t* seq) const;
    /// <summary>Menu thread, as the mission is published: the host's flights of it (sections, seat flights, packages) that
    /// pilots' route edits are checked against. Plain data, copied under the lock; another mission drops it.</summary>
    void set_route_model(RouteModel model);
    /// <summary>For a log line: the lobby book's view of tag (row, seat, last heard of), into out.</summary>
    void lobby_describe(uint32_t tag, char* out, size_t cap) const;
    uint32_t mission_id() const;
    /// <summary>True while the tag holds a seat (one of its connections is open).</summary>
    bool seat_active(uint32_t tag) const;
    /// <summary>
    /// Queues a world message (world_proto.h, up to 1,000 bytes) for a slot. WorldStates (unreliable, channel 1) and
    /// WorldEvents (reliable, channel 0) have queues of their own, apart from the session's: the states can never
    /// fill the events' queue. False if that queue is full or the message too large; gen as for send(). A false for a
    /// reliable message means the client would diverge: the caller ends that client's session.
    /// </summary>
    bool send_world(uint8_t slot, uint32_t gen, const uint8_t* data, size_t len, bool reliable);
    /// <summary>
    /// Queues a PeerFrames (unreliable) in a ring of its own, so a WorldStates burst cannot starve it nor it them.
    /// False if the ring is full (kPeerFramesCap) or the message too large.
    /// </summary>
    bool send_peer_frames(uint8_t slot, uint32_t gen, const uint8_t* data, size_t len);
    /// <summary>Drops the queued PeerFrames, as the network thread would send them (the tests have no thread). Returns how many.</summary>
    size_t discard_peer_frames();
    /// <summary>
    /// The states ring holds two ticks of the busiest stream: a tick queues up to 4 broadcast messages per client plus the
    /// joiners' catch-up (net::kCatchUpPerTick, 4), so a network thread that is a tick late loses nothing (15 clients: 128).
    /// The peer-frames ring holds one batch per client for two ticks.
    /// </summary>
    static constexpr size_t kWorldStatesCap = 2 * (kMaxClients * 4 + 4), kWorldEventsCap = 256, kPeerFramesCap = kMaxClients * 2;
    /// <summary>Connection slots. Only 0..kMaxClients-1 can hold a session, and the game hears only of these; a new
    /// connection takes the first free slot, and its Hello moves it to a session slot if it is in another (swapping with
    /// a connection that has no Hello). The extra slots are for connections without a Hello, mission fetch rounds (one
    /// a second per pilot, waiting or flying): a full session never leaves a pilot's fetch without a slot.</summary>
    static constexpr int kFetchSlots = kMaxClients + 1, kConnSlots = kMaxClients + kFetchSlots;
    /// <summary>Missions sent in full since start (offers with chunks).</summary>
    uint32_t missions_sent() const { return n_missions_.load(std::memory_order_relaxed); }
    HostCounters counters() const;

private:
    struct OutMsg {
        enum Op : uint8_t { Send = 1, Disconnect = 2 };
        Op op = Send;
        uint8_t slot = 0, channel = 0, reliable = 0, len = 0;
        uint32_t gen = 0;
        uint8_t data[96] = {};
    };
    static_assert(sizeof(HostEvent::data) >= kMaxMessage && sizeof(OutMsg::data) >= kMaxMessage,
                  "every protocol message must fit the queues");
    static constexpr size_t kInCap = 1024;
    /// <summary>
    /// Entries of the in ring that only control events may use: States are refused once the ring is this close to
    /// full, so a client that floods States while the game is paused or in a menu cannot hide a Disconnect.
    /// </summary>
    static constexpr size_t kControlReserve = 128;
    /// <summary>At most this many States per slot in the ring at once; the quotas of all slots together fit outside the reserve.</summary>
    static constexpr size_t kStateQuota = (kInCap - kControlReserve) / kMaxClients;
    // The reserve covers every kind of control event for every client (4 each), twice over: enough for clients that
    // do not reconnect faster than the game drains the ring.
    static_assert(kControlReserve >= 4 * kMaxClients * 2, "the control reserve is too small");
    static_assert(kStateQuota * kMaxClients <= kInCap - kControlReserve, "the State quotas must fit outside the reserve");
    // BuildingHits come in bursts of hundreds, so they wait in room of their own: kInCap and the reserve count the rest.
    static constexpr size_t kInRing = kInCap + kMaxClients * kMaxBuildingHitsWaiting;

    void run();
    bool push_in(const HostEvent& e, bool control);

    std::thread thread_;
    char addr_[48] = {};
    uint16_t req_port_ = 0;
    LogFn log_ = nullptr;
    AuthKey key_{};
    AuthLimits auth_limits_{};
    std::atomic<State> state_{State::Idle};
    std::atomic<uint16_t> port_{0};
    std::atomic<int> open_peers_{0};
    std::atomic<bool> stop_{false};
    std::atomic<bool> finished_{false};  // the network thread has cleaned up and is about to return
    std::atomic<double> host_time_{0.0};
    std::atomic<bool> host_time_valid_{false};
    /// <summary>
    /// Per slot, one word: (connection generation &lt;&lt; 1) | welcomed. 0 = the slot is free. One word, so that
    /// set_welcomed's generation check and its store are a single compare-and-swap.
    /// </summary>
    std::atomic<uint64_t> slot_state_[kMaxClients] = {};
    std::atomic<uint32_t> rtt_[kMaxClients] = {};

    std::mutex in_mx_;
    std::vector<HostEvent> in_ = std::vector<HostEvent>(kInRing);  // on the heap: about 1 MB
    size_t in_head_ = 0, in_n_ = 0;
    bool ring_logged_ = false;  // net thread: the ring's contents were logged at its first full control drop
    size_t in_states_[kMaxClients] = {};  // States per slot currently in the ring (under in_mx_)
    size_t in_hits_[kMaxClients] = {}, in_hits_total_ = 0;  // BuildingHits likewise
    std::atomic<uint32_t> in_count_{0};  // mirrors in_n_ for the lock-free emptiness check

    struct MissionBlob {
        std::vector<uint8_t> packed;
        uint32_t id = 0, raw = 0;
    };
    struct WorldOut {
        uint8_t slot = 0, reliable = 0;
        uint16_t len = 0;
        uint32_t gen = 0;
        uint8_t data[1000] = {};
    };
    struct WorldRing {
        explicit WorldRing(size_t c) : buf(std::make_unique<WorldOut[]>(c)), cap(c) {}
        std::unique_ptr<WorldOut[]> buf;  // heap
        size_t cap, head = 0, n = 0;
    };
    std::mutex world_mx_;
    WorldRing world_states_{kWorldStatesCap}, world_events_{kWorldEventsCap}, peer_frames_{kPeerFramesCap};  // under world_mx_
    SeatBook seats_;  // under mission_mx_
    bool lobby_ = false;                 // set before start()
    uint32_t content_hash_ = 0;          // set before start()
    LobbyBook book_;                     // under mission_mx_
    char summary_[3][40] = {};           // under mission_mx_
    uint8_t difficulty_flags_ = 0;       // under mission_mx_
    uint8_t difficulty_[11] = {};        // under mission_mx_
    LobbyFlight flights_[kLobbyFlights] = {};  // under mission_mx_: the lobby's flights with seats
    size_t flight_count_ = 0;                  // under mission_mx_
    int host_seat_now() const;                 // the seat byte the host flies, mission_mx_ held
    uint32_t launch_seq_ = 0;            // under mission_mx_
    uint32_t session_id_ = 0;            // under mission_mx_; drawn by enable_lobby
    /// <summary>Network thread: a client's LobbyStatus, answered with its roster (under mission_mx_).</summary>
    size_t lobby_answer(const LobbyStatusMsg& s, uint64_t from, uint8_t* out, size_t cap, bool* content_refused);
    /// <summary>Network thread: a pilot's edit of an aircraft's stores, kept if the sending address owns the pilot's row and
    /// the pilot sits in that flight.</summary>
    LoadoutResult loadout_submit(AircraftLoadout in, uint32_t tag, uint64_t from);
    LoadoutTable loadouts_;  // under mission_mx_
    /// <summary>Network thread: a pilot's route edit, kept if the sending address owns the pilot's row and it leads the flight.</summary>
    RouteResult route_submit(RouteEdit in, uint32_t tag, uint64_t from);
    SeatLeads seat_leads_locked() const;
    RouteTable routes_;  // under mission_mx_
    struct RouteRefusal {  // under mission_mx_: the newest refusal of a pilot's route edit, told with its next roster
        uint32_t tag = 0;
        uint8_t result = 0;
        uint32_t base = 0;
    };
    std::vector<RouteRefusal> route_refusals_;
    /// <summary>Network thread: a chunk of a pilot's inventory, kept if the sending address owns the pilot's row.
    /// </summary>
    void lobby_inventory_chunk(const LobbyInventoryMsg& m, uint64_t from);
    struct Inventory {  // under mission_mx_
        uint32_t tag = 0;
        uint16_t total = 0, have = 0;
        uint32_t version = 0;
        std::vector<InventoryEntry> e;
        std::vector<uint8_t> got;
    };
    std::vector<Inventory> inventories_;
    /// <summary>Under mission_mx_: (tag, sending address) pairs whose last status was refused for the build check
    /// (no mission for them). Keyed on both, so another peer cannot get a player's tag refused.</summary>
    struct Refused {
        uint32_t tag;
        uint64_t from;
    };
    Refused content_refused_[16] = {};
    size_t content_refused_n_ = 0;
    bool content_refused(uint32_t tag, uint64_t from) const;
    void release_seat(uint32_t tag);
    mutable std::mutex mission_mx_;
    std::shared_ptr<const MissionBlob> mission_;  // under mission_mx_; the network thread copies the pointer
    std::atomic<uint32_t> n_missions_{0};

    std::mutex out_mx_;
    OutMsg out_[kOutCap];
    size_t out_head_ = 0, out_n_ = 0;

    std::atomic<uint32_t> n_received_{0}, n_format_{0}, n_range_{0}, n_state_{0}, n_queue_{0}, n_control_{0}, n_sealed_{0}, n_quota_[kMaxClients] = {};
};

}  // namespace LazyWorks::SF2Patch::net
