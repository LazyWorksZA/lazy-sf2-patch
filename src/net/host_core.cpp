#include "net/host_core.h"

#include <map>

#include "net/world_proto.h"
#include "net/handover_format.h"

#include <random>
#include <enet/enet.h>

#include <chrono>
#include <cstdio>
#include <cstring>

#include "net/receiver_math.h"
#include "net/sealed_io.h"
#include "net/traffic_line.h"

namespace LazyWorks::SF2Patch::net {

namespace {

using Clock = std::chrono::steady_clock;

uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}

constexpr uint32_t kMaxPingsPerSecond = 100;  // per peer; more are dropped
constexpr uint32_t kMaxLobbyPerSecond = 4;    // LobbyStatus per connection (a client sends one a round, plus changes)
constexpr uint32_t kMaxLoadoutsPerSecond = 64;  // AircraftLoadout per connection (a round sends the edits made since the last)
constexpr uint32_t kMaxRoutesPerSecond = 16;  // RouteEdit per connection
constexpr size_t kMaxRoutesPerAnswer = 8;  // the host's route entries sent in answer to one status (up to 6000 bytes each)
constexpr size_t kMaxLoadoutsPerAnswer = 32;  // the host's table entries sent in answer to one status; the rest follow next round
constexpr size_t kMaxPacket = sizeof(HostEvent::data);
// The biggest messages still fit one datagram, and the ENet packet limit, once sealed.
static_assert(kWorldStatesBytes + kSealOverhead <= kEnetMaxPacket && kMissionChunkMax + kSealOverhead <= kEnetMaxPacket &&
                  kPeerFramesMaxWire + kSealOverhead <= kEnetMaxPacket && sizeof(LobbyInventoryMsg) + kSealOverhead <= kEnetMaxPacket &&
                  kAircraftLoadoutMax + kSealOverhead <= kEnetMaxPacket && kRouteEditMax + kSealOverhead <= kEnetMaxLobbyPacket,
              "sealed messages exceed the ENet packet limit");
constexpr size_t kMaxServiceLoop = 512;  // events handled per pass, so a flood cannot starve the queues

}  // namespace

bool parse_host_spec(const char* spec, char* addr, size_t cap, uint16_t* port) {
    if (!spec || !addr || !port || cap < 16) return false;
    const char* colon = std::strrchr(spec, ':');
    const char* port_text = colon ? colon + 1 : spec;
    char host[16] = "127.0.0.1";
    if (colon) {
        const size_t n = static_cast<size_t>(colon - spec);
        if (n < 7 || n > 15) return false;  // "1.2.3.4" .. "255.255.255.255"
        int dots = 0, run = 0;
        for (size_t i = 0; i < n; ++i) {
            const char c = spec[i];
            if (c == '.') {
                if (run == 0) return false;
                ++dots;
                run = 0;
            } else if (c >= '0' && c <= '9') {
                if (++run > 3) return false;
            } else {
                return false;  // names are not resolved: a numeric address only
            }
            host[i] = c;
        }
        if (dots != 3 || run == 0) return false;
        host[n] = 0;
    }
    if (!*port_text) return false;
    unsigned long v = 0;
    for (const char* p = port_text; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + static_cast<unsigned long>(*p - '0');
        if (v > 65535) return false;
    }
    if (v == 0) return false;
    std::snprintf(addr, cap, "%s", host);
    *port = static_cast<uint16_t>(v);
    return true;
}

bool HostCore::start(const char* address, uint16_t port, LogFn log, const AuthKey& key) {
    if (thread_.joinable() || !address || !key.set) return false;
    key_ = key;
    std::snprintf(addr_, sizeof(addr_), "%s", address);
    req_port_ = port;
    log_ = log;
    stop_.store(false);
    finished_.store(false);
    port_.store(0);
    state_.store(State::Starting, std::memory_order_release);
    try {
        thread_ = std::thread([this] { run(); });
    } catch (...) {
        state_.store(State::Failed, std::memory_order_release);
        return false;
    }
    return true;
}

void HostCore::stop() {
    if (!thread_.joinable()) return;
    stop_.store(true);
    thread_.join();
    state_.store(State::Idle, std::memory_order_release);
}

namespace {
bool is_building_hit(const HostEvent& e) {
    return e.kind == HostEvent::Message &&
           peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::BuildingHit);
}
}  // namespace

bool HostCore::push_in(const HostEvent& e, bool control) {
    if (e.slot >= kMaxClients) return true;  // a fetch slot: nothing for the game thread
    const bool hit = is_building_hit(e);
    bool over_quota = false;
    {
        std::lock_guard<std::mutex> lock(in_mx_);
        over_quota = hit ? in_hits_[e.slot] >= kMaxBuildingHitsWaiting : !control && in_states_[e.slot] >= kStateQuota;
        const size_t others = in_n_ - in_hits_total_;
        if (!over_quota && (hit || others < (control ? kInCap : kInCap - kControlReserve))) {
            in_[(in_head_ + in_n_) % kInRing] = e;
            ++in_n_;
            if (hit) {
                ++in_hits_[e.slot];
                ++in_hits_total_;
            }
            if (!control) ++in_states_[e.slot];
            in_count_.store(static_cast<uint32_t>(in_n_), std::memory_order_release);
            return true;
        }
    }
    if (hit) {  // its own bound, so never a lost control event
        n_quota_[e.slot].fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (control && !ring_logged_) {  // once per host: what filled the ring (net thread; logged outside the lock)
        ring_logged_ = true;
        std::map<uint32_t, int> kinds;
        size_t held = 0;
        {
            std::lock_guard<std::mutex> lock(in_mx_);
            held = in_n_;
            for (size_t i = 0; i < in_n_; ++i) {
                const HostEvent& q = in_[(in_head_ + i) % kInRing];
                MsgType t{};
                if (q.kind == HostEvent::Message) peek_type(q.data, q.len, t);
                const uint8_t wt = q.kind == HostEvent::Message ? peek_world_type(q.data, q.len) : 0;
                ++kinds[(static_cast<uint32_t>(q.kind) << 16) | (static_cast<uint32_t>(t) << 8) | wt];
            }
        }
        char line[320];
        int at = std::snprintf(line, sizeof(line), "net: host in ring full at a control event (%u entries); kind/type/world: ",
                               static_cast<unsigned>(held));
        for (const auto& [k, n] : kinds) {
            if (at < 0 || at >= static_cast<int>(sizeof(line)) - 24) break;
            at += std::snprintf(line + at, sizeof(line) - at, "%u/%u/%u x%d, ", k >> 16, (k >> 8) & 0xff, k & 0xff, n);
        }
        if (log_) log_(line);
    }
    (control ? n_control_ : n_queue_).fetch_add(1, std::memory_order_relaxed);
    if (over_quota) n_quota_[e.slot].fetch_add(1, std::memory_order_relaxed);
    return false;
}

size_t HostCore::poll(HostEvent* out, size_t max) {
    if (in_count_.load(std::memory_order_acquire) == 0) return 0;
    std::lock_guard<std::mutex> lock(in_mx_);
    size_t n = 0;
    while (n < max && in_n_ > 0) {
        if (in_[in_head_].is_state && in_states_[in_[in_head_].slot] > 0) --in_states_[in_[in_head_].slot];
        const HostEvent& e = in_[in_head_];
        if (is_building_hit(e) && in_hits_[e.slot] > 0) {
            --in_hits_[e.slot];
            --in_hits_total_;
        }
        out[n++] = e;
        in_head_ = (in_head_ + 1) % kInRing;
        --in_n_;
    }
    in_count_.store(static_cast<uint32_t>(in_n_), std::memory_order_release);
    return n;
}

bool HostCore::send(uint8_t slot, uint32_t gen, const uint8_t* data, size_t len, uint8_t channel, bool reliable) {
    if (slot >= kMaxClients || !data || len == 0 || len > sizeof(OutMsg::data) || channel >= kChannelCount) return false;
    std::lock_guard<std::mutex> lock(out_mx_);
    if (out_n_ >= (reliable ? kOutCap : kOutCap - kOutReserve)) return false;
    OutMsg& m = out_[(out_head_ + out_n_) % kOutCap];
    m.op = OutMsg::Send;
    m.slot = slot;
    m.gen = gen;
    m.channel = channel;
    m.reliable = reliable ? 1 : 0;
    m.len = static_cast<uint8_t>(len);
    std::memcpy(m.data, data, len);
    ++out_n_;
    return true;
}

bool HostCore::disconnect(uint8_t slot, uint32_t gen) {
    if (slot >= kMaxClients) return false;
    std::lock_guard<std::mutex> lock(out_mx_);
    if (out_n_ >= kOutCap) return false;
    OutMsg& m = out_[(out_head_ + out_n_) % kOutCap];
    m.op = OutMsg::Disconnect;
    m.slot = slot;
    m.gen = gen;
    m.len = 0;
    ++out_n_;
    return true;
}

void HostCore::set_welcomed(uint8_t slot, uint32_t gen, bool welcomed) {
    if (slot >= kMaxClients || gen == 0) return;
    uint64_t cur = slot_state_[slot].load(std::memory_order_acquire);
    const uint64_t want = (static_cast<uint64_t>(gen) << 1) | (welcomed ? 1u : 0u);
    // Only while the slot still belongs to this generation; the check and the store are one atomic step.
    while (static_cast<uint32_t>(cur >> 1) == gen && cur != 0) {
        if (slot_state_[slot].compare_exchange_weak(cur, want, std::memory_order_acq_rel)) return;
    }
}

uint32_t HostCore::rtt_ms(uint8_t slot) const {
    return slot < kMaxClients ? rtt_[slot].load(std::memory_order_relaxed) : 0;
}

HostCounters HostCore::counters() const {
    HostCounters c;
    c.received = n_received_.load(std::memory_order_relaxed);
    c.dropped_format = n_format_.load(std::memory_order_relaxed);
    c.dropped_range = n_range_.load(std::memory_order_relaxed);
    c.dropped_state = n_state_.load(std::memory_order_relaxed);
    c.dropped_queue = n_queue_.load(std::memory_order_relaxed);
    c.dropped_control = n_control_.load(std::memory_order_relaxed);
    c.dropped_sealed = n_sealed_.load(std::memory_order_relaxed);
    for (int i = 0; i < kMaxClients; ++i) c.dropped_quota[i] = n_quota_[i].load(std::memory_order_relaxed);
    return c;
}

bool HostCore::send_peer_frames(uint8_t slot, uint32_t gen, const uint8_t* data, size_t len) {
    if (slot >= kMaxClients || !data || len == 0 || len > sizeof(WorldOut::data)) return false;
    std::lock_guard<std::mutex> lock(world_mx_);
    WorldRing& r = peer_frames_;
    if (r.n >= r.cap) return false;
    WorldOut& m = r.buf[(r.head + r.n) % r.cap];
    m.slot = slot;
    m.gen = gen;
    m.reliable = 0;
    m.len = static_cast<uint16_t>(len);
    std::memcpy(m.data, data, len);
    ++r.n;
    return true;
}

size_t HostCore::discard_peer_frames() {
    std::lock_guard<std::mutex> lock(world_mx_);
    const size_t n = peer_frames_.n;
    peer_frames_.head = (peer_frames_.head + n) % peer_frames_.cap;
    peer_frames_.n = 0;
    return n;
}

bool HostCore::send_world(uint8_t slot, uint32_t gen, const uint8_t* data, size_t len, bool reliable) {
    if (slot >= kMaxClients || !data || len == 0 || len > sizeof(WorldOut::data)) return false;
    std::lock_guard<std::mutex> lock(world_mx_);
    WorldRing& r = reliable ? world_events_ : world_states_;
    if (r.n >= r.cap) return false;
    WorldOut& m = r.buf[(r.head + r.n) % r.cap];
    m.slot = slot;
    m.gen = gen;
    m.reliable = reliable ? 1 : 0;
    m.len = static_cast<uint16_t>(len);
    std::memcpy(m.data, data, len);
    ++r.n;
    return true;
}

int HostCore::seat_for(uint32_t tag) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    if (lobby_) return book_.seat_of(tag);
    // Without a lobby (developer runs only: LAZYSF2_HOST and the bots) the join-order rule gives seats in the host's
    // own flight, members 0..3, so at most three clients get a seat there; the others fly without one.
    const int m = seats_.claim(tag);
    return m < 0 ? -1 : seat_of(seats_.plan().flight, m);
}

int HostCore::host_seat_now() const {
    if (lobby_) return book_.host_seat();
    return seat_of(seats_.plan().flight, seats_.plan().host_member);
}

void HostCore::release_seat(uint32_t tag) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    if (!lobby_) seats_.release(tag);  // in the lobby a seat stays with its pilot until it leaves or expires
}

void HostCore::enable_lobby(uint32_t content_hash) {
    std::random_device rd;
    const uint32_t id = rd() | 1u;  // never 0
    std::lock_guard<std::mutex> lock(mission_mx_);
    lobby_ = true;
    content_hash_ = content_hash;
    session_id_ = id;
}

uint8_t HostCore::lobby_host(const char* callsign, int want_seat) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    return book_.set_host(callsign, want_seat);
}

void HostCore::set_lobby_host_briefing(bool briefing) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    book_.set_briefing(LobbyBook::kHostTag, briefing);
}

void HostCore::set_lobby_info(const char* const lines[3]) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    for (int i = 0; i < 3; ++i) set_str(summary_[i], lines[i]);
}

void HostCore::set_lobby_difficulty(bool pilots_use, const uint8_t block[11]) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    difficulty_flags_ = pilots_use ? 1 : 0;
    std::memcpy(difficulty_, block, sizeof(difficulty_));
}

void HostCore::set_lobby_launch(uint32_t launch_seq) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    launch_seq_ = launch_seq;
}

HostCore::LobbyView HostCore::lobby_view() const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    LobbyView v;
    v.members = book_.members();
    v.clients = book_.clients();
    v.host_seat = book_.host_seat();
    v.mission_id = mission_ ? mission_->id : 0;
    v.launch_seq = launch_seq_;
    v.count = book_.rows(v.rows, LobbyBook::kHostTag);
    std::memcpy(v.summary, summary_, sizeof(v.summary));
    v.flight_count = flight_count_;
    std::memcpy(v.flights, flights_, sizeof(v.flights));
    return v;
}

bool HostCore::content_refused(uint32_t tag, uint64_t from) const {
    for (size_t i = 0; i < content_refused_n_; ++i)
        if (content_refused_[i].tag == tag && content_refused_[i].from == from) return true;
    return false;
}

size_t HostCore::lobby_answer(const LobbyStatusMsg& s, uint64_t from, uint8_t* out, size_t cap, bool* refused) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    LobbyRosterMsg r{};
    *refused = s.content_hash != content_hash_;
    // The tags kept out for their content get no mission (a small ring: the newest replace the oldest).
    size_t at = content_refused_n_;
    for (size_t i = 0; i < content_refused_n_; ++i)
        if (content_refused_[i].tag == s.tag && content_refused_[i].from == from) at = i;
    if (*refused && at == content_refused_n_) {
        if (content_refused_n_ < 16) {
            content_refused_[content_refused_n_++] = {s.tag, from};
        } else {
            for (size_t i = 1; i < 16; ++i) content_refused_[i - 1] = content_refused_[i];
            content_refused_[15] = {s.tag, from};
        }
    } else if (!*refused && at < content_refused_n_) {
        for (size_t i = at + 1; i < content_refused_n_; ++i) content_refused_[i - 1] = content_refused_[i];
        --content_refused_n_;
    }
    if (*refused) {
        r.result = kLobbyContent;
        book_.update(s.tag, s.callsign, false, -1, true, now_ms(), from);  // not in the lobby
    } else {
        // After Launch the seats are fixed: the flying pilots' Welcomes are checked against them.
        const bool flying = (launch_seq_ & kLaunchFlying) != 0;
        const int want = s.want_seat == kLobbyNoWish || flying ? -1 : s.want_seat;
        const bool ready = (s.ready & kStatusReady) != 0 && mission_ && s.ready_mission == mission_->id;  // Ready for this mission only
        r.result = book_.update(s.tag, s.callsign, ready, want, s.leaving != 0, now_ms(), from);
        if (r.result == LobbyBook::kRefused) return 0;
        book_.set_briefing(s.tag, (s.ready & kStatusBriefing) != 0);
        if (flying && s.want_seat != kLobbyNoWish && r.result == kLobbyOk && book_.seat_of(s.tag) != s.want_seat)
            r.result = kLobbySeatTaken;
    }
    r.mission_id = mission_ ? mission_->id : 0;
    r.launch_seq = launch_seq_;
    r.session = session_id_;
    r.content_hash = content_hash_;
    r.loadout_epoch = loadouts_.epoch();
    r.route_epoch = routes_.epoch();
    for (size_t i = 0; i < route_refusals_.size(); ++i)
        if (route_refusals_[i].tag == s.tag) {
            r.route_refusal = route_refusals_[i].result;
            r.route_refused_base = route_refusals_[i].base;
            route_refusals_.erase(route_refusals_.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    for (const Inventory& x : inventories_)
        if (x.tag == s.tag) r.inventory_have = x.have;
    r.members = static_cast<uint8_t>(book_.members());
    const int seat = book_.seat_of(s.tag);
    r.your_seat = seat >= 0 ? static_cast<uint8_t>(seat) : kNoSeat;
    std::memcpy(r.summary, summary_, sizeof(r.summary));
    r.count = static_cast<uint8_t>(book_.rows(r.rows, s.tag));
    r.flight_count = static_cast<uint8_t>(flight_count_);
    std::memcpy(r.flights, flights_, sizeof(r.flights));
    r.difficulty_flags = difficulty_flags_;
    std::memcpy(r.difficulty, difficulty_, sizeof(r.difficulty));
    return encode(r, out, cap);
}

void HostCore::lobby_inventory_chunk(const LobbyInventoryMsg& m, uint64_t from) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    if (!book_.owns(m.tag, from)) return;  // only the pilot's own address fills its inventory
    Inventory* inv = nullptr;
    for (Inventory& x : inventories_)
        if (x.tag == m.tag) inv = &x;
    if (!inv || inv->total != m.total) {
        if (!inv) {
            if (inventories_.size() >= LobbyBook::kMax) return;
            inventories_.emplace_back();
            inv = &inventories_.back();
        }
        inv->tag = m.tag;
        inv->total = m.total;
        inv->have = 0;
        inv->e.assign(m.total, InventoryEntry{});
        inv->got.assign(m.total, 0);
    }
    for (int i = 0; i < m.count; ++i) {
        const size_t at = static_cast<size_t>(m.first) + static_cast<size_t>(i);
        if (!inv->got[at] || std::memcmp(&inv->e[at], &m.e[i], sizeof(InventoryEntry)) != 0) ++inv->version;
        inv->e[at] = m.e[i];
        if (!inv->got[at]) {
            inv->got[at] = 1;
            ++inv->have;
        }
    }
}

void HostCore::lobby_inventories(std::vector<std::vector<InventoryEntry>>* complete, std::vector<std::string>* waiting) const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    uint32_t tags[LobbyBook::kMax];
    const char* names[LobbyBook::kMax];
    const size_t n = book_.client_tags(tags, names, LobbyBook::kMax);
    for (size_t i = 0; i < n; ++i) {
        const Inventory* inv = nullptr;
        for (const Inventory& x : inventories_)
            if (x.tag == tags[i]) inv = &x;
        if (inv && inv->total > 0 && inv->have == inv->total)
            complete->push_back(inv->e);
        else
            waiting->push_back(names[i]);
    }
}

std::vector<HostCore::LobbyPilotInventory> HostCore::lobby_pilot_inventories(const std::function<bool(uint32_t, uint32_t)>& want) const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    uint32_t tags[LobbyBook::kMax];
    const char* names[LobbyBook::kMax];
    const size_t n = book_.client_tags(tags, names, LobbyBook::kMax);
    std::vector<LobbyPilotInventory> out;
    for (size_t i = 0; i < n; ++i) {
        LobbyPilotInventory p;
        p.tag = tags[i];
        p.callsign = names[i];
        for (const Inventory& x : inventories_) {
            if (x.tag != tags[i]) continue;
            p.complete = x.total > 0 && x.have == x.total;
            p.version = x.version;
            if (p.complete && want(p.tag, p.version)) p.e = x.e;
        }
        out.push_back(std::move(p));
    }
    return out;
}

LoadoutResult HostCore::loadout_submit(AircraftLoadout in, uint32_t tag, uint64_t from) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    if (!lobby_ || !book_.owns(tag, from)) return LoadoutResult::NotSeated;
    in.origin = tag;
    return loadouts_.submit(std::move(in), book_.seat_of(tag));
}

LoadoutResult HostCore::loadout_local(AircraftLoadout in) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    in.origin = LobbyBook::kHostTag;
    return loadouts_.submit(std::move(in), kLoadoutSenderHost);
}

std::vector<AircraftLoadout> HostCore::loadouts_after(uint32_t after, uint32_t* mission, uint32_t* seq) const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    *mission = loadouts_.mission();
    *seq = loadouts_.seq();
    return loadouts_.since(after);
}

SeatLeads HostCore::seat_leads_locked() const {
    int seats[kLobbyRows];
    const size_t n = book_.human_seats(seats, kLobbyRows);
    SeatLeads leads;
    for (size_t i = 0; i < n; ++i) leads.add(seats[i]);
    return leads;
}

RouteResult HostCore::route_submit(RouteEdit in, uint32_t tag, uint64_t from) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    if (!lobby_ || !book_.owns(tag, from)) return RouteResult::NotLead;
    in.origin = tag;
    in.seq = 0;
    in.author = book_.callsign_of(tag);  // never the sender's own text
    const RouteResult r = (launch_seq_ & kLaunchFlying) ? RouteResult::Launched
                                                         : routes_.submit(in, book_.seat_of(tag), seat_leads_locked());
    if (r != RouteResult::Stored) {
        RouteRefusal* at = nullptr;
        for (RouteRefusal& x : route_refusals_)
            if (x.tag == tag) at = &x;
        if (!at && route_refusals_.size() < LobbyBook::kMax) at = &route_refusals_.emplace_back();
        if (at) *at = RouteRefusal{tag, static_cast<uint8_t>(r), in.base_seq};
    }
    return r;
}

RouteResult HostCore::route_local(RouteEdit in) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    in.origin = LobbyBook::kHostTag;
    in.seq = 0;
    in.author = book_.callsign_of(LobbyBook::kHostTag);
    if (launch_seq_ & kLaunchFlying) return RouteResult::Launched;  // the table the host loaded at Launch is the one for the flight
    return routes_.submit(in, kLoadoutSenderHost, seat_leads_locked());
}

std::vector<RouteEdit> HostCore::routes_after(uint32_t after, uint32_t* mission, uint32_t* seq) const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    *mission = routes_.mission();
    *seq = routes_.seq();
    return routes_.since(after);
}

void HostCore::set_route_model(RouteModel model) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    routes_.set_model(std::move(model));
}

void HostCore::lobby_describe(uint32_t tag, char* out, size_t cap) const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    int seat = -1;
    uint64_t seen = 0;
    if (!lobby_)
        std::snprintf(out, cap, "not a lobby");
    else if (!book_.info(tag, &seat, &seen))
        std::snprintf(out, cap, "no lobby row for tag 0x%08x (%d seats)", static_cast<unsigned>(tag), book_.members());
    else
        std::snprintf(out, cap, "lobby row of tag 0x%08x: seat %d of %d, heard of %llu ms ago", static_cast<unsigned>(tag),
                      seat, book_.members(), static_cast<unsigned long long>(now_ms() - seen));
}

int HostCore::lobby_host_seat_for(int members) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    return lobby_ ? book_.host_seat_for(members) : -1;
}

int HostCore::lobby_host_seat_in(const std::vector<int>& seats) {
    std::lock_guard<std::mutex> lock(mission_mx_);
    return lobby_ ? book_.host_seat_in(seats.data(), seats.size()) : -2;
}

void HostCore::set_lobby_seat_dead(int seat, bool dead) {
    Seat st;
    if (seat < 0 || !seat_from_byte(seat_wire(seat), &st)) return;
    std::lock_guard<std::mutex> lock(mission_mx_);
    book_.set_dead(seat, dead);
    for (size_t i = 0; i < flight_count_; ++i)
        if (flights_[i].index == st.flight)
            flights_[i].dead = static_cast<uint8_t>(dead ? flights_[i].dead | (1u << st.member)
                                                         : flights_[i].dead & ~(1u << st.member));
}

bool HostCore::seat_active(uint32_t tag) const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    return seats_.active(tag);
}

SeatPlan HostCore::seat_plan() const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    if (lobby_) return SeatPlan{book_.members(), book_.host_seat() < 0 ? 0 : book_.host_seat(), 0};
    return seats_.plan();
}

int HostCore::host_seat() const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    return host_seat_now();
}

uint32_t HostCore::mission_id() const {
    std::lock_guard<std::mutex> lock(mission_mx_);
    return mission_ ? mission_->id : 0;
}

void HostCore::set_mission(std::vector<uint8_t> packed, uint32_t id, uint32_t raw, const SeatPlan& seats,
                           const std::vector<SeatFlight>* flights) {
    std::shared_ptr<const MissionBlob> b;
    if (!packed.empty()) {
        auto nb = std::make_shared<MissionBlob>();
        nb->packed = std::move(packed);
        nb->id = id;
        nb->raw = raw;
        b = std::move(nb);
    }
    std::lock_guard<std::mutex> lock(mission_mx_);
    mission_ = std::move(b);
    loadouts_.reset(mission_ ? mission_->id : 0);  // another mission: its aircraft start from the file again
    routes_.reset(mission_ ? mission_->id : 0);
    route_refusals_.clear();
    seats_.reset(seats);  // a new mission: seats are given out again
    flight_count_ = 0;
    std::memset(flights_, 0, sizeof(flights_));
    if (!lobby_) return;
    if (!flights || flights->empty()) {
        book_.set_members(seats.members, seats.host_member);  // the pilots keep their seats where the new flight has them
        return;
    }
    const std::vector<SeatFlight> listed = lobby_flights(*flights);
    for (const SeatFlight& f : listed) {
        LobbyFlight& lf = flights_[flight_count_++];
        lf.index = static_cast<uint8_t>(f.index);
        lf.seats = static_cast<uint8_t>(f.members < kSeatMembers ? f.members : kSeatMembers);
    }
    const std::vector<uint8_t> sb = flight_seats(listed);
    const std::vector<int> all(sb.begin(), sb.end());
    book_.set_seats(all.data(), all.size(), seat_of(seats.flight, seats.host_member));  // the pilots keep seats it has
}

// ENet peers beyond the slots: an incoming connection can arrive while every slot is taken, so the oldest unanswered
// one can make room for it (see the Connect event).
constexpr size_t kSparePeers = 2;
constexpr int kConns = HostCore::kConnSlots;
static_assert(kConns < 255, "slot + 1 must fit a byte");

// The network thread. Everything below runs on it, and only it touches ENet.
void HostCore::run() {
    char line[320];
    auto say = [&](const char* fmt, auto... args) {
        std::snprintf(line, sizeof(line), fmt, args...);
        if (log_) log_(line);  // never under a lock
    };

    if (enet_initialize() != 0) {
        say("net: host failed: enet_initialize");
        state_.store(State::Failed, std::memory_order_release);
        finished_.store(true);
        return;
    }
    ENetAddress addr{};
    ENetHost* host = nullptr;
    if (enet_address_set_host_ip(&addr, addr_) == 0) {
        addr.port = req_port_;
        host = enet_host_create(&addr, kConns + kSparePeers, kChannelCount, 0, 0);
    }
    if (!host) {
        say("net: host failed: cannot bind udp %s:%u (bad address, or the port is in use)", addr_,
            static_cast<unsigned>(req_port_));
        enet_deinitialize();
        state_.store(State::Failed, std::memory_order_release);
        finished_.store(true);
        return;
    }
    host->maximumPacketSize = kEnetMaxLobbyPacket;  // refuse big ones and fragment floods
    host->maximumWaitingData = 64 * 1024;
    port_.store(host->address.port, std::memory_order_release);
    state_.store(State::Running, std::memory_order_release);
    say("net: host on udp %s:%u", addr_, static_cast<unsigned>(host->address.port));
    if (std::strncmp(addr_, "127.", 4) != 0)
        say("net: WARNING host listening on %s - reachable from the network", addr_);

    ENetPeer* peers[kConns] = {};
    bool hello_seen[kConns] = {};
    bool bye_seen[kConns] = {};
    bool version_refused[kConns] = {};
    uint64_t last_rx[kConns] = {};
    uint32_t pings[kConns] = {};
    uint32_t lobby_msgs[kConns] = {};
    uint32_t loadout_msgs[kConns] = {};
    uint32_t route_msgs[kConns] = {};
    uint32_t building_msgs[kConns] = {};
    uint32_t route_logged = 0;  // lines about route edits this second
    uint32_t loadout_logged = 0;  // lines about edits this second
    uint32_t content_logged[16] = {};  // addresses whose content refusal was logged
    size_t content_logged_n = 0;
    uint32_t gens[kConns] = {};
    uint64_t mission_ask_ms[kConns] = {};
    uint32_t slot_tag[kConns] = {};  // the world tag each connection carried (request or Hello)
    // The session password: a connection is nothing to the game (no Connect event, no message, no mission) until its
    // AuthAnswer proves the key for the nonce sent to it.
    bool authed[kConns] = {};
    // The game hears of a connection only with its first event for it (a Hello, say): a lobby's mission fetches, which
    // never say Hello, leave nothing in the ring. Set once the Connect is queued; the Disconnect follows only then.
    bool connect_queued[kConns] = {};
    // Everything after the AuthProof travels sealed (net/aead.h): one link per connection, started with the traffic keys
    // the handshake gave, wiped when the connection ends.
    SecureLink links[kConns];
    uint8_t open_buf[kEnetMaxLobbyPacket];
    bool sealed_logged = false;
    bool auth_refused[kConns] = {};
    uint8_t nonce[kConns][kAuthNonce] = {};
    uint64_t auth_deadline[kConns] = {};
    uint64_t refused_at[kConns] = {};  // a refused connection is cut after a short grace for its Bye
    uint64_t challenged_at[kConns] = {};
    bool welcomed_seen[kConns] = {};  // the game thread's Welcome was noticed here (the quiet timer restarted)
    struct Evictor {
        uint32_t ip = 0;
        uint64_t at = 0;
    } evictors[16] = {};  // the /24s that made room lately (least recently used entry recycled)
    AuthLimiter limiter(auth_limits_);
    auto ip_text = [](const ENetPeer* p, char* out, size_t n) {
        const uint32_t a = p->address.host;  // network byte order
        std::snprintf(out, n, "%u.%u.%u.%u", a & 0xff, (a >> 8) & 0xff, (a >> 16) & 0xff, a >> 24);
        return out;
    };
    // Why a connection was turned away or ended: one log line per address and reason per 10 s (a small table; the
    // oldest entry is recycled).
    struct WhyGate {
        uint32_t ip = 0;
        int reason = 0;
        uint64_t at = 0;
    } why_gate[32] = {};
    auto why_ok = [&](uint32_t ip, int reason) {
        const uint64_t t = now_ms();
        WhyGate* oldest = &why_gate[0];
        for (WhyGate& g : why_gate) {
            if (g.at && g.ip == ip && g.reason == reason) {
                if (t < g.at + 10000) return false;
                g.at = t;
                return true;
            }
            if (g.at < oldest->at) oldest = &g;
        }
        *oldest = {ip, reason, t};
        return true;
    };
    // The first 24 lines of a host session are not held back (the table only thins out a flood).
    uint32_t why_free = 24;
    auto why_log = [&](uint32_t ip, int reason) {
        const bool ok = why_ok(ip, reason);
        if (why_free && (!ok)) {
            --why_free;
            return true;
        }
        return ok;
    };
    auto ip_of = [](uint32_t a, char* out, size_t n) {
        std::snprintf(out, n, "%u.%u.%u.%u", a & 0xff, (a >> 8) & 0xff, (a >> 16) & 0xff, a >> 24);
        return out;
    };
    uint32_t connects = 0;
    uint32_t next_gen = 1;
    uint64_t next_report = now_ms() + 1000;
    HostCounters reported{};
    TrafficMeter traffic;

    auto free_slot = [&](int slot) {
        peers[slot] = nullptr;
        gens[slot] = 0;
        if (slot < kMaxClients) slot_state_[slot].store(0, std::memory_order_release);  // commands for this connection are void from now on
        hello_seen[slot] = false;
        bye_seen[slot] = false;
        version_refused[slot] = false;
        authed[slot] = false;
        connect_queued[slot] = false;
        links[slot].stop();
        auth_refused[slot] = false;
        auth_deadline[slot] = 0;
        refused_at[slot] = 0;
        challenged_at[slot] = 0;
        welcomed_seen[slot] = false;
        mission_ask_ms[slot] = 0;
        // The connection's seat is released when no other open connection carries the same tag.
        if (const uint32_t tag = slot_tag[slot]) {
            slot_tag[slot] = 0;
            bool other = false;
            for (int i = 0; i < kConns; ++i) other = other || (i != slot && slot_tag[i] == tag);
            if (!other) release_seat(tag);
        }
        if (slot < kMaxClients) rtt_[slot].store(0, std::memory_order_relaxed);
    };
    auto welcomed_now = [&](int slot) {
        return slot < kMaxClients && (slot_state_[slot].load(std::memory_order_acquire) & 1) != 0;
    };
    auto swap_conns = [&](int a, int b) {
        std::swap(peers[a], peers[b]);
        std::swap(gens[a], gens[b]);
        std::swap(hello_seen[a], hello_seen[b]);
        std::swap(bye_seen[a], bye_seen[b]);
        std::swap(version_refused[a], version_refused[b]);
        std::swap(last_rx[a], last_rx[b]);
        std::swap(pings[a], pings[b]);
        std::swap(lobby_msgs[a], lobby_msgs[b]);
        std::swap(loadout_msgs[a], loadout_msgs[b]);
        std::swap(route_msgs[a], route_msgs[b]);
        std::swap(building_msgs[a], building_msgs[b]);
        std::swap(mission_ask_ms[a], mission_ask_ms[b]);
        std::swap(slot_tag[a], slot_tag[b]);
        std::swap(authed[a], authed[b]);
        std::swap(connect_queued[a], connect_queued[b]);
        links[a].swap(links[b]);
        std::swap(auth_refused[a], auth_refused[b]);
        std::swap(nonce[a], nonce[b]);
        std::swap(auth_deadline[a], auth_deadline[b]);
        std::swap(refused_at[a], refused_at[b]);
        std::swap(challenged_at[a], challenged_at[b]);
        std::swap(welcomed_seen[a], welcomed_seen[b]);
        for (const int s : {a, b})
            if (peers[s]) peers[s]->data = reinterpret_cast<void*>(static_cast<uintptr_t>(s + 1));
    };
    // A Hello on a fetch slot moves its connection to a session slot: a free one, else one without a Hello (a fetch
    // round, or a connection still answering the password), which takes the fetch slot instead. -1 when every session
    // slot holds a session. The game hears of the move as a new connection in the session slot.
    auto take_session_slot = [&](int from) -> int {
        if (from < kMaxClients) return from;
        int to = -1;
        for (int k = 0; k < kMaxClients && to < 0; ++k)
            if (!peers[k]) to = k;
        for (int k = 0; k < kMaxClients && to < 0; ++k)
            if (!hello_seen[k]) to = k;
        if (to < 0) return -1;
        const bool known = peers[to] && connect_queued[to];  // the game saw it connect in that slot
        const uint32_t old_gen = gens[to];
        swap_conns(to, from);
        connect_queued[to] = false;  // the moved connection's Connect comes with its Hello
        if (known) {
            HostEvent e;
            e.kind = HostEvent::Disconnect;
            e.slot = static_cast<uint8_t>(to);
            e.gen = old_gen;
            push_in(e, true);
        }
        gens[to] = next_gen++;
        if (next_gen == 0) next_gen = 1;
        slot_state_[to].store(static_cast<uint64_t>(gens[to]) << 1, std::memory_order_release);
        rtt_[to].store(0, std::memory_order_relaxed);
        return to;
    };
    auto drop =[&](std::atomic<uint32_t>& counter) { counter.fetch_add(1, std::memory_order_relaxed); };
    // Queues a message for the game thread, behind the connection's Connect (queued just before its first one).
    auto push_msg = [&](const HostEvent& m, bool control) {
        const int s = m.slot;
        if (!connect_queued[s]) {
            HostEvent c;
            c.kind = HostEvent::Connect;
            c.slot = m.slot;
            c.gen = m.gen;
            if (!push_in(c, true)) return false;
            connect_queued[s] = true;
        }
        return push_in(m, control);
    };

    auto send_raw = [&](int slot, const uint8_t* data, size_t n) {
        if (!peers[slot] || !n) return false;
        ENetPacket* p = make_packet(&links[slot], kChannelReliable, data, n, ENET_PACKET_FLAG_RELIABLE);
        if (!p) return false;
        if (enet_peer_send(peers[slot], kChannelReliable, p) != 0) {
            enet_packet_destroy(p);
            return false;
        }
        return true;
    };
    // A MissionRequest is answered here, in any phase (before a Hello too, and while the game is in menus): the offer
    // and every chunk are handed to ENet at once, which paces them on the reliable channel.
    auto handle_world = [&](int slot, uint8_t channel, uint8_t wt, const uint8_t* data, size_t len) {
        if (wt == static_cast<uint8_t>(WorldType::AvatarState)) {  // a client's jet state: to the game thread
            AvatarStateMsg am;
            if (channel != kChannelReliable || decode(data, len, am) != Status::Ok) return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);  // welcomed only
            am.peer = static_cast<uint16_t>(slot + 1);  // the connection says who sent it
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            e.len = static_cast<uint16_t>(encode(am, e.data, sizeof(e.data)));
            if (!push_msg(e, true)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::Loadout) || wt == static_cast<uint8_t>(WorldType::Consumables) ||
            wt == static_cast<uint8_t>(WorldType::DamageState) || wt == static_cast<uint8_t>(WorldType::Countermeasure)) {
            LoadoutMsg lm;
            ConsumablesMsg cm;
            DamageStateMsg dm;
            CountermeasureMsg km;
            const bool lo = wt != static_cast<uint8_t>(WorldType::Consumables);  // the reliable ones
            const bool ok =
                wt == static_cast<uint8_t>(WorldType::Loadout)       ? channel == kChannelReliable && decode(data, len, lm) == Status::Ok
                : wt == static_cast<uint8_t>(WorldType::Consumables) ? channel == kChannelUnreliable && decode(data, len, cm) == Status::Ok
                : wt == static_cast<uint8_t>(WorldType::DamageState) ? channel == kChannelReliable && decode(data, len, dm) == Status::Ok
                                                                      : channel == kChannelReliable && decode(data, len, km) == Status::Ok;
            if (!ok) return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            const uint16_t peer = static_cast<uint16_t>(slot + 1);
            std::memcpy(e.data, data, len);
            std::memcpy(e.data + sizeof(Header), &peer, 2);  // the connection says who sent it
            e.len = static_cast<uint16_t>(len);
            e.is_state = lo ? 0 : 1;  // consumables count against the slot's quota, as States do
            if (!push_msg(e, lo)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::JetFrame)) {  // a client's jet: to the game thread
            JetFrame jf;
            if (channel != kChannelUnreliable || decode(data, len, jf) != Status::Ok) return drop(n_format_);
            if (!welcomed_now(slot) ||
                !host_time_valid_.load(std::memory_order_acquire))
                return drop(n_state_);
            if (!frame_time_ok(jf.ms, host_time_.load(std::memory_order_relaxed))) return drop(n_range_);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            jf.peer = static_cast<uint8_t>(slot + 1);  // the connection says who sent it
            e.len = static_cast<uint16_t>(encode(jf, e.data, sizeof(e.data)));
            e.is_state = 1;  // counts against the slot's quota, as States do
            if (!push_msg(e, false)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::HandoverBegin) || wt == static_cast<uint8_t>(WorldType::HandoverChunk)) {
            HandoverBeginMsg hb;
            HandoverChunkMsg hc;
            const bool ok = channel == kChannelReliable &&
                            (wt == static_cast<uint8_t>(WorldType::HandoverBegin) ? decode(data, len, hb) == Status::Ok
                                                                                  : decode(data, len, hc) == Status::Ok);
            if (!ok) return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            std::memcpy(e.data, data, len);
            e.len = static_cast<uint16_t>(len);
            if (!push_msg(e, true)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::WeaponLaunch)) {  // a client's weapon release: to the game thread
            WeaponLaunchMsg wm;
            if (channel != kChannelReliable || decode(data, len, wm) != Status::Ok) return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            wm.peer = static_cast<uint16_t>(slot + 1);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            e.len = static_cast<uint16_t>(encode(wm, e.data, sizeof(e.data)));
            if (!push_msg(e, true)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::MissileEnd)) {  // a client's missile ended: to the game thread
            MissileEndMsg me;
            if (channel != kChannelReliable || decode(data, len, me) != Status::Ok) return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            std::memcpy(e.data, data, len);  // unchanged: its peer names the launch, not the sender
            e.len = static_cast<uint16_t>(len);
            if (!push_msg(e, true)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::MissilePath)) {  // where a client's missiles are: to the game thread
            MissilePathHead ph;
            const MissilePathRec* pr = nullptr;
            HostEvent e;
            if (channel != kChannelUnreliable || decode_missile_path(data, len, ph, &pr) != Status::Ok || len > sizeof(e.data))
                return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            if (!frame_time_ok(ph.host_ms, host_time_.load(std::memory_order_relaxed))) return drop(n_range_);
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            std::memcpy(e.data, data, len);
            e.len = static_cast<uint16_t>(len);
            e.is_state = 1;  // counts against the slot's quota, as States do
            if (!push_msg(e, false)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::HitClaim)) {  // a client's gun hit: to the game thread
            HitMsg hm;
            if (channel != kChannelReliable || decode_hit(data, len, WorldType::HitClaim, hm) != Status::Ok)
                return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            hm.peer = static_cast<uint16_t>(slot + 1);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            e.len = static_cast<uint16_t>(encode_hit(hm, WorldType::HitClaim, e.data, sizeof(e.data)));
            if (!push_msg(e, true)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::BuildingHit)) {  // a client's hit on a building: to the game thread
            BuildingHitMsg bm;
            if (channel != kChannelReliable || decode(data, len, bm) != Status::Ok) return drop(n_format_);
            if (!welcomed_now(slot)) return drop(n_state_);
            if (++building_msgs[slot] > kMaxBuildingHitsPerSecond) return drop(n_state_);
            bm.peer = static_cast<uint16_t>(slot + 1);
            HostEvent e;
            e.kind = HostEvent::Message;
            e.slot = static_cast<uint8_t>(slot);
            e.gen = gens[slot];
            e.channel = channel;
            e.len = static_cast<uint16_t>(encode(bm, e.data, sizeof(e.data)));
            if (!push_msg(e, true)) drop(n_queue_);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::LobbyInventory)) {
            LobbyInventoryMsg im;
            if (channel != kChannelReliable || decode(data, len, im) != Status::Ok) return drop(n_format_);
            if (!lobby_ || !slot_tag[slot] || im.tag != slot_tag[slot]) return drop(n_state_);  // after its status
            lobby_inventory_chunk(im, (static_cast<uint64_t>(peers[slot]->address.host) << 16) | peers[slot]->address.port);
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::AircraftLoadout)) {  // a pilot's edit: kept here, handed on with the answers
            AircraftLoadout am;
            if (channel != kChannelReliable || decode(data, len, am) != Status::Ok) return drop(n_format_);
            if (!lobby_ || !slot_tag[slot]) return drop(n_state_);  // after its status
            if (++loadout_msgs[slot] > kMaxLoadoutsPerSecond) return drop(n_state_);
            const uint32_t tag = slot_tag[slot];
            const LoadoutResult r =
                loadout_submit(am, tag, (static_cast<uint64_t>(peers[slot]->address.host) << 16) | peers[slot]->address.port);
            if (r == LoadoutResult::Stored) {
                if (++loadout_logged <= 4) say("lobby: loadout of flight %u aircraft %u (%zu stations) taken from pilot 0x%08x", static_cast<unsigned>(am.flight),
                    static_cast<unsigned>(am.member), am.stations.size(), static_cast<unsigned>(tag));
            } else if (r != LoadoutResult::Unchanged) {
                drop(n_state_);
                if (++loadout_logged <= 4) {  // at most a few lines a second
                    say("lobby: loadout of flight %u aircraft %u from pilot 0x%08x refused: %s", static_cast<unsigned>(am.flight),
                        static_cast<unsigned>(am.member), static_cast<unsigned>(tag),
                        r == LoadoutResult::WrongMission ? "for another mission"
                        : r == LoadoutResult::NotSeated  ? "the pilot does not sit in that flight"
                        : r == LoadoutResult::Full       ? "the table is full"
                                                         : "no mission");
                }
            }
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::RouteEdit)) {  // a lead's route edit: kept here, handed on with the answers
            RouteEdit rm;
            if (channel != kChannelReliable || decode(data, len, rm) != Status::Ok) return drop(n_format_);
            if (!lobby_ || !slot_tag[slot]) return drop(n_state_);  // after its status
            if (++route_msgs[slot] > kMaxRoutesPerSecond) return drop(n_state_);
            const uint32_t tag = slot_tag[slot];
            const RouteResult r =
                route_submit(rm, tag, (static_cast<uint64_t>(peers[slot]->address.host) << 16) | peers[slot]->address.port);
            if (r == RouteResult::Stored) {
                if (++route_logged <= 4) say("lobby: route edit of %zu flight(s) taken from pilot 0x%08x", rm.after.size(), static_cast<unsigned>(tag));
            } else {
                drop(n_state_);
                if (++route_logged <= 4) {  // at most a few lines a second
                    say("lobby: route edit from pilot 0x%08x refused: %s", static_cast<unsigned>(tag),
                        r == RouteResult::WrongMission  ? "for another mission"
                        : r == RouteResult::WrongEpoch  ? "for another table generation"
                        : r == RouteResult::NotLead     ? "the pilot does not lead that flight"
                        : r == RouteResult::NotPackage  ? "a flight is not in the lead's package"
                        : r == RouteResult::FixedPoint  ? "it changes a fixed take-off, departure or landing point"
                        : r == RouteResult::NoModel     ? "the host has not published the mission's flights"
                        : r == RouteResult::Stale       ? "the plan changed since the pilot's base"
                        : r == RouteResult::HostOnly    ? "only the host undoes"
                        : r == RouteResult::NoUndoTarget ? "it undoes nothing"
                        : r == RouteResult::TooBig      ? "too big"
                        : r == RouteResult::Invalid     ? "malformed"
                        : r == RouteResult::Full        ? "the table is full"
                                                        : "no mission");
                }
            }
            return;
        }
        if (wt == static_cast<uint8_t>(WorldType::LobbyStatus)) {  // answered here, like a mission request
            LobbyStatusMsg ls;
            if (channel != kChannelReliable || decode(data, len, ls) != Status::Ok || ls.tag == 0) return drop(n_format_);
            if (!lobby_) return drop(n_state_);
            if (++lobby_msgs[slot] > kMaxLobbyPerSecond) return drop(n_state_);
            if (slot_tag[slot] && ls.tag != slot_tag[slot]) return drop(n_state_);  // one tag per connection
            slot_tag[slot] = ls.tag;
            // The fetch connects anew each round from one address, so a row is bound to that address (lobby_book.h).
            const uint64_t from = (static_cast<uint64_t>(peers[slot]->address.host) << 16) | peers[slot]->address.port;
            uint8_t out[sizeof(LobbyRosterMsg)];
            bool refused = false;
            const size_t n = lobby_answer(ls, from, out, sizeof(out), &refused);
            if (!n) return drop(n_state_);  // another address's row: unanswered
            if (refused) {
                // Once per address (the fetch asks every second): which content it has, and ours.
                bool seen = false;
                for (size_t i = 0; i < content_logged_n; ++i) seen = seen || content_logged[i] == peers[slot]->address.host;
                if (!seen) {
                    if (content_logged_n < 16) content_logged[content_logged_n++] = peers[slot]->address.host;
                    char ip[24], cs[sizeof(ls.callsign)] = {};
                    for (size_t i = 0, k = 0; i < sizeof(ls.callsign) && ls.callsign[i] && k + 1 < sizeof(cs); ++i)
                        if (ls.callsign[i] >= 0x20 && ls.callsign[i] < 0x7f && ls.callsign[i] != '"') cs[k++] = ls.callsign[i];
                    say("lobby: %s (\"%s\") kept out: its build check 0x%08x differs from ours 0x%08x", ip_text(peers[slot], ip, sizeof(ip)),
                        cs, static_cast<unsigned>(ls.content_hash), static_cast<unsigned>(content_hash_));
                }
            }
            // The aircraft edits this pilot does not hold yet go first, so a roster read by the menu thread means they have
            // arrived (the channel is reliable and in order).
            if (!refused) {
                std::vector<AircraftLoadout> news;
                {
                    std::lock_guard<std::mutex> lock(mission_mx_);
                    news = loadouts_.since(ls.loadout_seq, kMaxLoadoutsPerAnswer);
                    for (AircraftLoadout& e : news) e.epoch = loadouts_.epoch();
                }
                uint8_t lbuf[kAircraftLoadoutMax];
                for (const AircraftLoadout& e : news) send_raw(slot, lbuf, encode(e, lbuf, sizeof(lbuf)));
                std::vector<RouteEdit> route_news;
                {
                    std::lock_guard<std::mutex> lock(mission_mx_);
                    route_news = routes_.since(ls.route_seq, kMaxRoutesPerAnswer);
                    for (RouteEdit& e : route_news) e.epoch = routes_.epoch();
                }
                uint8_t rbuf[kRouteEditMax];
                for (const RouteEdit& e : route_news) send_raw(slot, rbuf, encode(e, rbuf, sizeof(rbuf)));
            }
            send_raw(slot, out, n);
            return;
        }
        MissionRequestMsg rq;
        if (wt != static_cast<uint8_t>(WorldType::MissionRequest) || channel != kChannelReliable ||
            decode(data, len, rq) != Status::Ok)
            return drop(n_format_);
        if (slot_tag[slot] && rq.tag != slot_tag[slot]) return drop(n_state_);  // one tag per connection
        const uint64_t ask_now = now_ms();
        if (mission_ask_ms[slot] && ask_now - mission_ask_ms[slot] < 1000) return drop(n_state_);  // 1 a second at most
        mission_ask_ms[slot] = ask_now;        std::shared_ptr<const MissionBlob> b;
        {
            std::lock_guard<std::mutex> lock(mission_mx_);
            b = mission_;
        }
        MissionOfferMsg o{};
        o.chunk_bytes = static_cast<uint16_t>(kMissionChunkData);
        o.seat = kNoSeat;
        o.host_seat = kNoSeat;
        if (!b) {
            o.status = kOfferNone;
        } else if (lobby_ && [&] {
                       const uint64_t from = (static_cast<uint64_t>(peers[slot]->address.host) << 16) | peers[slot]->address.port;
                       std::lock_guard<std::mutex> lock(mission_mx_);
                       return content_refused(rq.tag, from);
                   }()) {
            o.status = kOfferRefused;  // kept out of the lobby for its game content: no mission
        } else if (b->packed.size() > kMissionMaxPacked) {
            o.status = kOfferTooBig;
        } else {
            o.status = kOfferOk;
            o.mission_id = b->id;
            o.packed_bytes = static_cast<uint32_t>(b->packed.size());
            o.raw_bytes = b->raw;
            o.chunk_count = static_cast<uint16_t>(mission_chunk_count(b->packed.size()));
            // The host gives the seats, by the client's tag, never by connection slot (network-recon §10.16).
            slot_tag[slot] = rq.tag;
            const int seat = seat_for(rq.tag);
            o.seat = seat_wire(seat);
            o.host_seat = [&] {
                std::lock_guard<std::mutex> lock(mission_mx_);
                return seat_wire(host_seat_now());
            }();
            if (rq.have_id == b->id) o.status = kOfferSame;  // it holds this mission: no chunks
        }
        uint8_t out[kMissionChunkMax];
        if (!send_raw(slot, out, encode(o, out, sizeof(out)))) return;
        if (o.status == kOfferSame) return;  // the regular poll of a client that is up to date: no log line
        if (o.status != kOfferOk) {
            if (o.status == kOfferRefused) return;  // logged once per address with its status
            say("net: peer %u asked for the mission: %s", static_cast<unsigned>(slot + 1),
                o.status == kOfferNone ? "none yet" : "too big to send");
            return;
        }
        size_t sent = 0;
        for (uint16_t i = 0; i < o.chunk_count; ++i)
            if (send_raw(slot, out, encode_mission_chunk(o.mission_id, i, b->packed.data(), b->packed.size(), out,
                                                         sizeof(out))))
                ++sent;
        n_missions_.fetch_add(1, std::memory_order_relaxed);
        say("net: mission 0x%08x sent to peer %u: %u bytes in %u of %u chunks (seat %u, host seat %u)",
            static_cast<unsigned>(o.mission_id), static_cast<unsigned>(slot + 1), static_cast<unsigned>(o.packed_bytes),
            static_cast<unsigned>(sent), static_cast<unsigned>(o.chunk_count), static_cast<unsigned>(o.seat),
            static_cast<unsigned>(o.host_seat));
    };

    auto send_bye = [&](int slot, uint8_t reason) {
        ByeMsg bye{};
        bye.client_id = 0;
        bye.reason = reason;
        uint8_t out[sizeof(ByeMsg)];
        send_raw(slot, out, encode(bye, out, sizeof(out)));
        enet_peer_disconnect_later(peers[slot], 0);
    };
    auto refuse_auth = [&](int slot, const char* why) {
        auth_refused[slot] = true;
        auth_deadline[slot] = 0;
        refused_at[slot] = now_ms();
        char ip[24] = "?";
        if (peers[slot]) ip_text(peers[slot], ip, sizeof(ip));
        const bool blocked = peers[slot] && limiter.failed(peers[slot]->address.host, refused_at[slot]);
        say("net: peer %u (%s) refused: %s%s", static_cast<unsigned>(slot + 1), ip, why,
            blocked ? "; that address is blocked for a while" : "");
        if (peers[slot]) send_bye(slot, kByeWrongPassword);
    };
    // Before the answer only the answer counts (and a version refusal, so an older build hears why).
    auto handle_auth = [&](int slot, uint8_t channel, const uint8_t* data, size_t len) {
        MsgType type{};
        const Status ps = peek_type(data, len, type);
        if (ps == Status::BadVersion && channel == kChannelReliable && !version_refused[slot] && peers[slot]) {
            version_refused[slot] = true;
            say("net: client %u speaks another protocol version (this host is v%u); refused", static_cast<unsigned>(slot + 1),
                static_cast<unsigned>(kVersion));
            send_bye(slot, kByeWrongVersion);
            return;
        }
        if (auth_refused[slot]) return drop(n_state_);
        AuthAnswerMsg a;
        if (ps != Status::Ok || type != MsgType::AuthAnswer || channel != kChannelReliable ||
            decode(data, len, a) != Status::Ok)
            return drop(n_state_);  // anything else before the answer is dropped unread
        if (!auth_verify(key_, nonce[slot], a)) return refuse_auth(slot, "wrong session password");
        // The host proves the password too, before anything else reaches the client.
        AuthProofMsg proof;
        uint8_t pb[sizeof(AuthProofMsg)];
        TrafficKeys tk;
        const bool keyed = derive_traffic_keys(key_, nonce[slot], a.client_nonce, &tk) &&
                           links[slot].start(tk.h2c, tk.c2h, true);
        auth_wipe(tk);
        if (!keyed) return refuse_auth(slot, "could not derive the traffic keys");
        // The proof itself goes in clear (the link is already started, so it bypasses it).
        ENetPacket* pp = nullptr;
        if (auth_host_proof(key_, nonce[slot], a, &proof) && peers[slot])
            pp = enet_packet_create(pb, encode(proof, pb, sizeof(pb)), ENET_PACKET_FLAG_RELIABLE);
        if (!pp) return refuse_auth(slot, "could not send the host's proof");
        if (enet_peer_send(peers[slot], kChannelReliable, pp) != 0) {
            enet_packet_destroy(pp);
            return refuse_auth(slot, "could not send the host's proof");
        }
        limiter.succeeded(peers[slot]->address.host);
        authed[slot] = true;
        auth_deadline[slot] = 0;
        // No log line: the client's mission fetch connects every few seconds.
    };

    auto handle_packet = [&](int slot, uint8_t channel, const uint8_t* data, size_t len) {
        n_received_.fetch_add(1, std::memory_order_relaxed);
        // Inventory chunks are answered on this thread and never queued: the only message over the queue's size.
        if (len > kMaxPacket && !(len == sizeof(LobbyInventoryMsg) &&
                                  peek_world_type(data, len) == static_cast<uint8_t>(WorldType::LobbyInventory)) &&
            !(len <= kAircraftLoadoutMax && peek_world_type(data, len) == static_cast<uint8_t>(WorldType::AircraftLoadout)) &&
            !(len <= kRouteEditMax && peek_world_type(data, len) == static_cast<uint8_t>(WorldType::RouteEdit)))
            return drop(n_format_);
        if (!authed[slot]) return handle_auth(slot, channel, data, len);
        if (const uint8_t wt = peek_world_type(data, len)) return handle_world(slot, channel, wt, data, len);
        MsgType type{};
        const Status ps = peek_type(data, len, type);
        if (ps == Status::BadVersion && channel == kChannelReliable && !version_refused[slot] && peers[slot]) {
            // A peer of another protocol version (a v1 build): say why once, send a Bye it can read if it is
            // v2-framed, and end the connection. Nothing from it reaches the game thread.
            version_refused[slot] = true;
            say("net: client %u speaks another protocol version (this host is v%u); refused", static_cast<unsigned>(slot + 1),
                static_cast<unsigned>(kVersion));
            ByeMsg bye{};
            bye.client_id = 0;
            bye.reason = kByeWrongVersion;
            uint8_t out[sizeof(ByeMsg)];
            const size_t n = encode(bye, out, sizeof(out));
            if (n) send_raw(slot, out, n);
            enet_peer_disconnect_later(peers[slot], 0);
        }
        if (ps != Status::Ok) return drop(n_format_);
        const uint16_t id = static_cast<uint16_t>(slot + 1);
        switch (type) {
            case MsgType::Hello: {
                HelloMsg m;
                if (channel != kChannelReliable || decode(data, len, m) != Status::Ok) return drop(n_format_);
                if (hello_seen[slot]) return drop(n_state_);
                const int to = take_session_slot(slot);
                if (to < 0) {
                    hello_seen[slot] = true;
                    say("net: peer %u refused: all %d session slots are taken", static_cast<unsigned>(slot + 1), kMaxClients);
                    send_bye(slot, 1);  // "the host is busy (... or no room)"
                    return;
                }
                slot = to;
                hello_seen[slot] = true;
                slot_tag[slot] = m.world_tag;  // the session holds its seat until it closes
                break;
            }
            case MsgType::Ping: {
                PingMsg m;
                if (channel != kChannelUnreliable || decode(data, len, m) != Status::Ok) return drop(n_format_);
                if (!finite(m.client_send_time)) return drop(n_range_);
                if (++pings[slot] > kMaxPingsPerSecond) return drop(n_state_);
                // Answered here, with the host game time the game thread last published (it does not advance
                // while the game is paused, which is the truth for a clock the clients stamp States in).
                PongMsg pong{};
                pong.client_send_time = m.client_send_time;
                if (!host_time_valid_.load(std::memory_order_acquire)) return drop(n_state_);  // no time to give yet
                pong.host_game_time = host_time_.load(std::memory_order_relaxed);
                uint8_t out[sizeof(PongMsg)];
                const size_t n = encode(pong, out, sizeof(out));
                if (n && peers[slot]) {
                    if (ENetPacket* p = make_packet(&links[slot], kChannelUnreliable, out, n, 0)) {
                        if (enet_peer_send(peers[slot], kChannelUnreliable, p) != 0) enet_packet_destroy(p);
                    }
                }
                return;  // never queued: the game thread has nothing to do with it
            }
            case MsgType::State: {
                StateMsg m;
                if (channel != kChannelUnreliable || decode(data, len, m) != Status::Ok || m.client_id != id)
                    return drop(n_format_);
                if (!welcomed_now(slot) ||
                    !host_time_valid_.load(std::memory_order_acquire))
                    return drop(n_state_);
                if (!state_in_range(m, host_time_.load(std::memory_order_relaxed))) return drop(n_range_);
                break;
            }
            case MsgType::Bye: {
                ByeMsg m;
                if (channel != kChannelReliable || decode(data, len, m) != Status::Ok || m.client_id != id)
                    return drop(n_format_);
                if (bye_seen[slot]) return drop(n_state_);
                bye_seen[slot] = true;
                break;
            }
            default:  // Welcome, Pong, PeerInfo, PeerLeft and AuthChallenge only travel from the host to a client;
                return drop(n_format_);  // a second AuthAnswer is dropped too
        }
        HostEvent e;
        e.kind = HostEvent::Message;
        e.slot = static_cast<uint8_t>(slot);
        e.gen = gens[slot];
        e.channel = channel;
        e.is_state = type == MsgType::State ? 1 : 0;
        e.len = static_cast<uint16_t>(len);
        std::memcpy(e.data, data, len);
        // Control events (Hello and Bye included: once per connection each) may use the reserve; States may not, and
        // each slot has a quota of them. A Hello or Bye that still cannot be queued (practically unreachable: the
        // reserve is sized for all of them) would leave a connection the game never hears about, so it is ended.
        if (!push_msg(e, type != MsgType::State) && type != MsgType::State && peers[slot]) {
            say("net: client %u connection ended: %s could not be queued", static_cast<unsigned>(slot + 1),
                type == MsgType::Hello ? "Hello" : "Bye");
            enet_peer_disconnect(peers[slot], 0);
        }
    };

    auto handle_event = [&](ENetEvent& ev) {
        switch (ev.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                // Before any challenge: an address waiting after wrong answers is cut at once (logged once per wait),
                // and one address has at most kMaxPendingPerAddress unanswered connections (a player's session and its
                // mission fetch). When every slot is taken, the oldest unanswered connection of another address makes
                // room (ENet keeps spare peers for this), but only once it had time to answer (or was refused), and
                // one address makes room only every evict_gap_ms: strangers holding slots cannot starve a player, and
                // a flood of newcomers cannot cut a player whose answer is on its way.
                const uint64_t t = now_ms();
                bool first = false;
                char ip[24];
                if (!limiter.allow(ev.peer->address.host, t, &first)) {
                    if (first)
                        say("net: refusing %s for %llu s after wrong session passwords", ip_text(ev.peer, ip, sizeof(ip)),
                            static_cast<unsigned long long>((limiter.until(ev.peer->address.host) - t + 999) / 1000));
                    enet_peer_disconnect_now(ev.peer, 0);
                    break;
                }
                const uint32_t from_ip = ev.peer->address.host;
                int slot = -1, oldest = -1;
                {
                    const uint32_t c = ++connects;
                    if (c <= 12 || why_log(from_ip, 7)) {
                        char ipc[24];
                        say("net: connection #%u from %s:%u", c, ip_of(from_ip, ipc, sizeof(ipc)), static_cast<unsigned>(ev.peer->address.port));
                    }
                }
                int same_ip_pending = 0, same_net_pending = 0;
                for (int i = 0; i < kConns; ++i) {
                    if (!peers[i]) {
                        if (slot < 0) slot = i;  // the session slots first; a Hello in a fetch slot moves (take_session_slot)
                    } else if (!authed[i]) {
                        // address.host is in network order: its low three bytes are the /24.
                        if (net24(peers[i]->address.host) == net24(from_ip)) ++same_net_pending;
                        if (peers[i]->address.host == from_ip) {
                            ++same_ip_pending;
                            continue;  // never one of the newcomer's own address
                        }
                        const bool old_enough =
                            auth_refused[i] || t >= challenged_at[i] + static_cast<uint64_t>(auth_limits_.evict_after_ms);
                        if (!old_enough) continue;
                        // Refused ones first (they are on their way out), then the one challenged longest ago.
                        const uint64_t age_key = auth_refused[i] ? 0 : challenged_at[i];
                        const uint64_t best = oldest < 0 ? ~0ull : (auth_refused[oldest] ? 0 : challenged_at[oldest]);
                        if (oldest < 0 || age_key < best) oldest = i;
                    }
                }
                if ((same_ip_pending >= kMaxPendingPerAddress && !(auth_limits_.loopback_any && loopback_v4(from_ip))) ||
                    (!private_v4(from_ip) && same_net_pending >= kMaxPendingPerNet)) {
                    const bool by_ip = same_ip_pending >= kMaxPendingPerAddress;
                    if (why_log(from_ip, by_ip ? 1 : 2)) {
                        say("net: connection from %s turned away: %s (same address pending %d of %d, same /24 pending %d of %d, "
                            "free slot %d)",
                            ip_of(from_ip, ip, sizeof(ip)), by_ip ? "too many unanswered connections from this address" : "too many unanswered connections from this /24",
                            same_ip_pending, kMaxPendingPerAddress, same_net_pending, kMaxPendingPerNet, slot);
                    }
                    enet_peer_disconnect_now(ev.peer, 0);
                    break;
                }
                if (slot < 0) {
                    // The newcomer's /24 entry, else the least recently used one (so a network not seen lately can
                    // always make room); a /24 makes room once per evict_gap_ms.
                    const uint32_t net = net24(from_ip);
                    Evictor* rec = &evictors[0];
                    for (Evictor& x : evictors) {
                        if (x.at && x.ip == net) {
                            rec = &x;
                            break;
                        }
                        if (x.at < rec->at) rec = &x;
                    }
                    const bool too_soon =
                        rec->at && rec->ip == net && t < rec->at + static_cast<uint64_t>(auth_limits_.evict_gap_ms);
                    if (oldest < 0 || too_soon) {  // no connection that may make room, or this network just made some
                        if (why_log(from_ip, 3)) {
                            say("net: connection from %s turned away: all %d slots taken, %s (same address pending %d, same /24 "
                                "pending %d)",
                                ip_of(from_ip, ip, sizeof(ip)), kConns,
                                oldest < 0 ? "no unanswered connection of another address may make room yet" : "this /24 made room less than evict_gap ago",
                                same_ip_pending, same_net_pending);
                        }
                        enet_peer_disconnect_now(ev.peer, 0);
                        break;
                    }
                    rec->ip = net;
                    rec->at = t;
                    enet_peer_disconnect_now(peers[oldest], 0);
                    peers[oldest]->data = nullptr;
                    free_slot(oldest);
                    slot = oldest;
                }
                peers[slot] = ev.peer;
                gens[slot] = next_gen++;
                if (next_gen == 0) next_gen = 1;
                if (slot < kMaxClients) slot_state_[slot].store(static_cast<uint64_t>(gens[slot]) << 1, std::memory_order_release);
                ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(slot + 1));
                hello_seen[slot] = false;
                bye_seen[slot] = false;
                last_rx[slot] = now_ms();
                pings[slot] = 0;
                lobby_msgs[slot] = 0;
                authed[slot] = false;
                auth_refused[slot] = false;
                // The Connect event waits for the answer (handle_auth). A fresh nonce per connection: an answer
                // recorded from another one does not fit.
                AuthChallengeMsg ch{};
                uint8_t out[sizeof(AuthChallengeMsg)];
                if (!auth_challenge(key_, &ch) || !send_raw(slot, out, encode(ch, out, sizeof(out)))) {
                    say("net: peer %u: could not send the password challenge; connection ended", static_cast<unsigned>(slot + 1));
                    enet_peer_disconnect_now(ev.peer, 0);
                    ev.peer->data = nullptr;
                    free_slot(slot);
                    break;
                }
                std::memcpy(nonce[slot], ch.nonce, kAuthNonce);
                challenged_at[slot] = now_ms();
                auth_deadline[slot] = now_ms() + static_cast<uint64_t>(auth_limits_.deadline_ms);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT: {  // the peer left, or ENet's own timeout fired
                const uintptr_t tag = reinterpret_cast<uintptr_t>(ev.peer->data);
                ev.peer->data = nullptr;
                if (tag >= 1 && tag <= kConns && peers[tag - 1] == ev.peer) {
                    const int slot = static_cast<int>(tag) - 1;
                    HostEvent e;
                    e.kind = HostEvent::Disconnect;
                    e.slot = static_cast<uint8_t>(slot);
                    e.gen = gens[slot];
                    const bool known = connect_queued[slot];  // the game heard of it only with its first message
                    if (why_log(ev.peer->address.host, 6)) {
                        char ip[24];
                        say("net: peer %d (%s) disconnected (event data %u, last heard %llu ms ago, authed %d, refused %d, hello %d)",
                            slot + 1, ip_of(ev.peer->address.host, ip, sizeof(ip)), static_cast<unsigned>(ev.data),
                            static_cast<unsigned long long>(now_ms() - last_rx[slot]), authed[slot] ? 1 : 0,
                            auth_refused[slot] ? 1 : 0, hello_seen[slot] ? 1 : 0);
                    }
                    free_slot(slot);
                    if (known) push_in(e, true);
                }
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                const uintptr_t tag = reinterpret_cast<uintptr_t>(ev.peer->data);
                if (tag >= 1 && tag <= kConns && peers[tag - 1] == ev.peer) {
                    const int slot = static_cast<int>(tag) - 1;
                    const uint8_t* pd = nullptr;
                    size_t pn = 0;
                    if (open_packet(&links[slot], ev.channelID, ev.packet, open_buf, sizeof(open_buf), &pd, &pn)) {
                        last_rx[slot] = now_ms();  // only a datagram that opened shows the peer alive
                        handle_packet(slot, ev.channelID, pd, pn);
                    } else {
                        // Forged, damaged, replayed or sent in clear: dropped without an answer, counted, logged once.
                        n_sealed_.fetch_add(1, std::memory_order_relaxed);
                        if (!sealed_logged) {
                            sealed_logged = true;
                            say("net: a datagram that does not open (forged, damaged, replayed or not sealed) was dropped; "
                                "further ones are only counted");
                        }
                    }
                }
                enet_packet_destroy(ev.packet);
                break;
            }
            default:
                break;
        }
    };

    auto drain_out = [&] {
        OutMsg batch[32];
        for (;;) {
            size_t n = 0;
            {
                std::lock_guard<std::mutex> lock(out_mx_);
                while (n < 32 && out_n_ > 0) {
                    batch[n++] = out_[out_head_];
                    out_head_ = (out_head_ + 1) % kOutCap;
                    --out_n_;
                }
            }
            if (n == 0) return;
            for (size_t i = 0; i < n; ++i) {
                const OutMsg& m = batch[i];
                ENetPeer* peer = peers[m.slot];
                if (!peer || m.gen != gens[m.slot]) continue;  // a command for a connection that is gone
                if (m.op == OutMsg::Disconnect) {
                    // _later: enet_peer_disconnect would discard what is still queued for the peer (a Bye just sent).
                    enet_peer_disconnect_later(peer, 0);
                } else if (ENetPacket* p = make_packet(&links[m.slot], m.channel, m.data, m.len,
                                                       m.reliable ? ENET_PACKET_FLAG_RELIABLE : 0)) {
                    if (enet_peer_send(peer, m.channel, p) != 0) enet_packet_destroy(p);
                }
            }
        }
    };

    auto drain_world = [&] {
        for (;;) {
            WorldOut m;
            {
                std::lock_guard<std::mutex> lock(world_mx_);
                WorldRing& r = world_events_.n ? world_events_ : peer_frames_.n ? peer_frames_ : world_states_;  // events, then jets
                if (r.n == 0) return;
                m = r.buf[r.head];
                r.head = (r.head + 1) % r.cap;
                --r.n;
            }
            ENetPeer* peer = peers[m.slot];
            if (!peer || m.gen != gens[m.slot]) continue;
            const uint8_t ch = m.reliable ? kChannelReliable : kChannelUnreliable;
            if (ENetPacket* p = make_packet(&links[m.slot], ch, m.data, m.len, m.reliable ? ENET_PACKET_FLAG_RELIABLE : 0))
                if (enet_peer_send(peer, ch, p) != 0) enet_packet_destroy(p);
        }
    };

    while (!stop_.load(std::memory_order_relaxed)) {
        drain_out();
        drain_world();
        ENetEvent ev;
        int r = enet_host_service(host, &ev, 5);  // waits up to 5 ms for traffic, then returns
        for (size_t guard = 0; r > 0 && guard < kMaxServiceLoop; ++guard) {
            handle_event(ev);
            r = enet_host_service(host, &ev, 0);
        }
        drain_out();
        enet_host_flush(host);

        const uint64_t now = now_ms();
        {
            TrafficPeer tp[kConns];
            size_t tn = 0;
            for (int i = 0; i < kConns; ++i)
                if (peers[i])
                    tp[tn++] = {static_cast<unsigned>(i + 1), peers[i]->roundTripTime, static_cast<unsigned>(peers[i]->totalWaitingData)};
            open_peers_.store(static_cast<int>(tn), std::memory_order_relaxed);
            char tline[256];
            if (traffic.tick(now, host->totalSentData, host->totalReceivedData, host->totalSentPackets,
                             n_sealed_.load(std::memory_order_relaxed), tp, tn, tline, sizeof(tline)))
                say("%s", tline);
        }
        for (int i = 0; i < kConns; ++i) {
            if (!peers[i]) continue;
            if (i < kMaxClients) rtt_[i].store(peers[i]->roundTripTime, std::memory_order_relaxed);
            if (auth_deadline[i] && now >= auth_deadline[i]) refuse_auth(i, "no password answer in time");
            if (auth_refused[i] && now - refused_at[i] >= static_cast<uint64_t>(auth_limits_.grace_ms)) {
                // Cut now rather than wait for ENet's own timeout: the slot is free for the next player at once.
                if (why_log(peers[i]->address.host, 4)) {
                    char ip[24];
                    say("net: peer %d (%s) cut: refused %llu ms ago", i + 1, ip_of(peers[i]->address.host, ip, sizeof(ip)),
                        static_cast<unsigned long long>(now - refused_at[i]));
                }
                enet_peer_disconnect_now(peers[i], 0);
                peers[i]->data = nullptr;
                free_slot(i);
                continue;
            }
            const bool welcomed = welcomed_now(i);
            if (welcomed && !welcomed_seen[i]) {
                // The client was quiet while it waited (its last packet is its Hello, perhaps a minute old): the 5 s
                // quiet timer starts again from its Welcome.
                welcomed_seen[i] = true;
                last_rx[i] = now;
            }
            const bool awaiting = hello_seen[i] && !welcomed;
            if (now - last_rx[i] >= (awaiting ? kAwaitWelcomeMs : kTimeoutMs)) {
                if (why_log(peers[i]->address.host, 5)) {
                    char ip[24];
                    say("net: peer %d (%s) dropped: nothing heard for %llu ms (%s, authed %d, hello %d)", i + 1,
                        ip_of(peers[i]->address.host, ip, sizeof(ip)), static_cast<unsigned long long>(now - last_rx[i]),
                        awaiting ? "waiting for the Welcome" : "silent", authed[i] ? 1 : 0, hello_seen[i] ? 1 : 0);
                }
                // Reset, not disconnect_now: a silent remote has usually dropped this connection already (a lobby fetch
                // that reset its end), and a stray DISCONNECT then stops its later connects from completing.
                enet_peer_reset(peers[i]);
                peers[i]->data = nullptr;
                HostEvent e;
                e.kind = HostEvent::Disconnect;
                e.slot = static_cast<uint8_t>(i);
                e.gen = gens[i];
                e.reason = 1;
                const bool known = connect_queued[i];
                free_slot(i);
                if (known) push_in(e, true);
            }
        }
        if (now >= next_report) {
            next_report = now + 1000;
            if (lobby_) {
                std::lock_guard<std::mutex> lock(mission_mx_);
                // Inventories go with their pilots' rows.
                for (size_t i = inventories_.size(); i > 0; --i) {
                    int seat = 0;
                    uint64_t seen = 0;
                    if (!book_.info(inventories_[i - 1].tag, &seat, &seen)) inventories_.erase(inventories_.begin() + static_cast<long>(i - 1));
                }
                // A pilot with an open session is in the flight: its row stays, whatever its fetch rounds do.
                uint32_t open_tags[kMaxClients];
                size_t n_open = 0;
                for (int i = 0; i < kMaxClients; ++i)
                    if (peers[i] && hello_seen[i] && slot_tag[i]) open_tags[n_open++] = slot_tag[i];
                if (const int gone = book_.expire(now, open_tags, n_open))
                    say("lobby: %d pilot(s) not heard of for %llu s; their rows and seats dropped", gone,
                        static_cast<unsigned long long>(LobbyBook::kExpireMs / 1000));
            }
            for (uint32_t& p : pings) p = 0;
            for (uint32_t& m : lobby_msgs) m = 0;
            for (uint32_t& m : loadout_msgs) m = 0;
            for (uint32_t& m : route_msgs) m = 0;
            for (uint32_t& m : building_msgs) m = 0;
            loadout_logged = 0;
            route_logged = 0;
            const HostCounters c = counters();
            uint32_t quota_now = 0, quota_before = 0;
            for (int i = 0; i < kMaxClients; ++i) {
                quota_now += c.dropped_quota[i];
                quota_before += reported.dropped_quota[i];
            }
            if (c.dropped_format != reported.dropped_format || c.dropped_range != reported.dropped_range ||
                c.dropped_state != reported.dropped_state || c.dropped_queue != reported.dropped_queue ||
                c.dropped_control != reported.dropped_control) {
                say("net: dropped packets in the last second: %u malformed, %u out of range, %u wrong phase or rate, "
                    "%u States refused (%u of them over a slot's quota; the game is not draining), %u control events lost (queue full)",
                    c.dropped_format - reported.dropped_format, c.dropped_range - reported.dropped_range,
                    c.dropped_state - reported.dropped_state, c.dropped_queue - reported.dropped_queue, quota_now - quota_before,
                    c.dropped_control - reported.dropped_control);
                reported = c;
            }
        }
    }

    for (int i = 0; i < kConns; ++i)
        if (peers[i]) enet_peer_disconnect_now(peers[i], 0);
    enet_host_flush(host);
    enet_host_destroy(host);
    enet_deinitialize();
    say("net: host stopped");
    finished_.store(true);
}

}  // namespace LazyWorks::SF2Patch::net
