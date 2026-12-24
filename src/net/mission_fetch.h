#pragma once
/// <summary>
/// The client's mission fetch (T5): its own short ENet connections on its own thread, separate from ClientCore's
/// in-flight session, so it works in menus. Every poll it connects, sends a MissionRequest with the id it holds,
/// and gets the offer: the same mission (nothing to do), none yet, or a new mission whose chunks it reassembles and
/// checks. Then it disconnects (a waiting client holds no host slot) and asks again after the poll interval, so a
/// mission the host changes is fetched in the menus before the next Accept. Runs until stop(). No game or Windows-API
/// dependencies beyond ENet.
/// </summary>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/auth.h"
#include "net/loadout_table.h"
#include "net/route_table.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

class MissionFetch {
public:
    using LogFn = void (*)(const char* line);  // called from the fetch thread only
    enum class State { Idle, Running, Stopped };

    MissionFetch() = default;
    ~MissionFetch() { stop(); }
    MissionFetch(const MissionFetch&) = delete;
    MissionFetch& operator=(const MissionFetch&) = delete;

    /// <summary>
    /// Starts the thread and returns at once. host is a name or numeric IPv4 address; tag is the client's world tag
    /// (not 0), which the host keys its seat by; auth answers the host's password challenge on each connection (no
    /// request goes out before it) and checks the host's proof (nothing from the host is used before it); poll_ms is
    /// the time between asks. Only one call ever succeeds on an object (any thread, atomically): a fetch that has run, failed or
    /// been stopped is not restarted.
    /// </summary>
    bool start(const char* host, uint16_t port, uint32_t tag, const AuthClient& auth, LogFn log, uint32_t poll_ms = 5000);
    /// <summary>Ends the thread (joins it). Safe to call twice.</summary>
    void stop();
    State state() const { return state_.load(std::memory_order_acquire); }
    /// <summary>A mission received since the last take(): true once per mission.</summary>
    bool take(std::vector<uint8_t>* packed, MissionOfferMsg* offer);
    /// <summary>The mission id the host named in its latest offer (0: none yet). Any thread.</summary>
    /// <summary>Any thread: this pilot's inventory (lobby mode), sent once the host has proved itself and again while
    /// the roster says the host holds fewer entries. At most kMaxInventory entries are kept.</summary>
    void set_inventory(std::vector<InventoryEntry> entries);
    /// <summary>Any thread: a whole mission is waiting for take().</summary>
    bool has_fresh() const;
    /// <summary>Any thread: ask for the host's mission again in full at the next round (the last one could not be
    /// used here).</summary>
    void refetch() {
        refetch_.store(true);
        poke_.store(true);
    }
    uint32_t latest_id() const { return latest_id_.load(std::memory_order_acquire); }
    /// <summary>The seat the host gave in its latest offer (kNoSeat: none).</summary>
    uint8_t latest_seat() const { return latest_seat_.load(std::memory_order_acquire); }
    /// <summary>The host refused the session password, or could not prove it: the fetch has stopped asking.</summary>
    bool wrong_password() const { return wrong_password_.load(std::memory_order_acquire); }
    /// <summary>The host's protocol version when it is not ours (0: not seen): the fetch has stopped asking.</summary>
    uint8_t host_version() const { return host_version_.load(std::memory_order_acquire); }
    // --- The lobby (L4): with it on, each round also sends a LobbyStatus and waits for the roster. ---
    /// <summary>Before start(): turns the lobby on with this pilot's callsign and content hash.</summary>
    void enable_lobby(const char* callsign, uint32_t content_hash);
    /// <summary>Any thread: Ready on or off, and a seat wish (-1: none); both go out on the next round, which they
    /// start at once.</summary>
    void set_ready(bool ready, uint32_t mission_id);
    /// <summary>A briefing screen is open on this PC: it counts as not Ready, and the host's roster says so.</summary>
    void set_briefing(bool briefing);
    void want_seat(int seat);
    /// <summary>Any thread, once per answer: the seat last wished for and the host's kLobby* answer to it.</summary>
    bool wish_answer(int* seat, uint8_t* result);
    /// <summary>Any thread: the latest roster, the time from this round's status to its roster (ms, a round trip
    /// including the host's answer), and optionally how long ago it came (ms). False before the first.</summary>
    bool roster(LobbyRosterMsg* out, uint32_t* rtt_ms, uint64_t* age_ms = nullptr) const;
    /// <summary>Any thread: an edit of an aircraft's stores for the host (message with mission_id and the aircraft; the host
    /// numbers it). Goes out on the next round, which it starts; a newer edit of the same aircraft replaces one still
    /// waiting. At most kMaxOutLoadouts wait.</summary>
    void send_loadout(const AircraftLoadout& m);
    static constexpr size_t kMaxOutLoadouts = 64;
    /// <summary>Any thread: the edits the host has sent this pilot that are numbered after `after` (oldest first), with
    /// the mission they belong to and the newest number held. Another host session clears them.</summary>
    std::vector<AircraftLoadout> loadouts_after(uint32_t after, uint32_t* mission, uint32_t* seq) const;
    /// <summary>Any thread: a route edit for the host (mission_id, base_seq and the flights; the host numbers it). Goes out
    /// on the next round, which it starts, in the order sent. False (not queued) when kMaxOutRoutes already wait.</summary>
    bool send_route(const RouteEdit& m);
    static constexpr size_t kMaxOutRoutes = 8;  // a round sends at most these (8 x 6 KB stays under the host's waiting-data cap)
    /// <summary>Any thread: why the host refused this pilot's newest route edit (a RouteResult) and that edit's base_seq,
    /// once; false when there is none. Stale means "The plan changed. Check it and try again."</summary>
    bool route_refusal(RouteResult* result, uint32_t* base_seq);
    /// <summary>Any thread: the route entries the host has sent this pilot that are numbered after `after` (oldest first),
    /// with the mission they belong to and the newest number held. Another host session clears them.</summary>
    std::vector<RouteEdit> routes_after(uint32_t after, uint32_t* mission, uint32_t* seq) const;
    /// <summary>Tells the host this pilot leaves (one more round), waiting at most wait_ms; the fetch then stops.</summary>
    void leave(int wait_ms);
    /// <summary>The host's name did not resolve (or not in time): the fetch has stopped. Any thread.</summary>
    bool host_unknown() const { return host_unknown_.load(std::memory_order_acquire); }

private:
    void run();

    std::mutex thread_mx_;  // start() and stop() on the thread_ object
    std::thread thread_;
    std::string host_;
    uint16_t port_ = 0;
    uint32_t tag_ = 0, poll_ms_ = 5000;
    LogFn log_ = nullptr;
    std::atomic<State> state_{State::Idle};
    std::atomic<bool> stop_{false};
    std::atomic<uint32_t> latest_id_{0};
    std::atomic<uint8_t> latest_seat_{kNoSeat};
    std::atomic<bool> wrong_password_{false};
    std::atomic<uint8_t> host_version_{0};
    std::atomic<bool> host_unknown_{false};
    // The lobby.
    bool lobby_ = false;  // set before start()
    char callsign_[16] = {};
    uint32_t content_hash_ = 0;
    std::atomic<bool> ready_{false}, briefing_{false}, poke_{false}, leaving_{false}, left_{false};
    std::atomic<uint32_t> ready_mission_{0};
    std::atomic<bool> refetch_{false};
    mutable std::mutex lo_mx_;
    LoadoutTable lo_in_;                    // under lo_mx_: what the host has sent
    std::vector<AircraftLoadout> lo_out_;   // under lo_mx_: edits waiting to go to the host
    uint32_t lo_session_ = 0;               // under lo_mx_: the host session lo_in_ is from
    RouteTable rt_in_;                      // under lo_mx_: the route entries the host has sent
    std::vector<RouteEdit> rt_out_;         // under lo_mx_: route edits waiting to go to the host
    uint8_t rt_refusal_ = 0;                // under lo_mx_: the host's last refusal, until read
    uint32_t rt_refused_base_ = 0;
    std::mutex inv_mx_;
    std::vector<InventoryEntry> inventory_;  // under inv_mx_
    std::atomic<int> want_{-1};
    std::atomic<uint32_t> wish_answer_{0};  // 0x10000 | seat << 8 | result, 0: none
    std::atomic<uint32_t> rtt_{0};
    mutable std::mutex roster_mx_;
    LobbyRosterMsg roster_{};  // under roster_mx_
    bool have_roster_ = false;  // under roster_mx_
    uint64_t roster_ms_ = 0;    // under roster_mx_: when it came
    static constexpr int kLookupMs = 10000;
    AuthClient auth_;
    mutable std::mutex mx_;
    bool fresh_ = false;           // under mx_: packed_ is not taken yet
    std::vector<uint8_t> packed_;  // under mx_
    MissionOfferMsg offer_{};      // under mx_
};

}  // namespace LazyWorks::SF2Patch::net
