#include "net/mission_fetch.h"

#include <algorithm>

#include "net/name_lookup.h"
#include "net/sealed_io.h"

#include <enet/enet.h>

#include <chrono>
#include <cstdio>

namespace LazyWorks::SF2Patch::net {

namespace {

using Clock = std::chrono::steady_clock;
uint64_t ms_now() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}
constexpr uint64_t kConnectMs = 5000, kRetryMs = 5000, kSilenceMs = 10000;

}  // namespace

bool MissionFetch::start(const char* host, uint16_t port, uint32_t tag, const AuthClient& auth, LogFn log,
                         uint32_t poll_ms) {
    if (!host || !*host || port == 0 || tag == 0 || !auth.has_password()) return false;
    // One caller takes the Idle slot, atomically; the others (and a fetch that ran or failed) get false. The lock keeps
    // stop() from reading the thread while it is being created.
    std::lock_guard<std::mutex> lock(thread_mx_);
    State idle = State::Idle;
    if (!state_.compare_exchange_strong(idle, State::Running, std::memory_order_acq_rel) || thread_.joinable()) return false;
    auth_ = auth;
    host_ = host;
    port_ = port;
    tag_ = tag;
    poll_ms_ = poll_ms ? poll_ms : 5000;
    log_ = log;
    try {
        thread_ = std::thread([this] { run(); });
    } catch (...) {
        state_.store(State::Stopped);
        return false;
    }
    return true;
}

void MissionFetch::enable_lobby(const char* callsign, uint32_t content_hash) {
    lobby_ = true;
    set_str(callsign_, callsign);
    content_hash_ = content_hash;
}

void MissionFetch::set_ready(bool ready, uint32_t mission_id) {
    ready_mission_.store(ready ? mission_id : 0);
    ready_.store(ready);
    poke_.store(true);
}

void MissionFetch::set_briefing(bool briefing) {
    briefing_.store(briefing);
    poke_.store(true);
}

bool MissionFetch::wish_answer(int* seat, uint8_t* result) {
    const uint32_t a = wish_answer_.exchange(0);
    if (!a) return false;
    *seat = static_cast<int>((a >> 8) & 0xff);
    *result = static_cast<uint8_t>(a & 0xff);
    return true;
}

void MissionFetch::want_seat(int seat) {
    want_.store(seat);
    poke_.store(true);
}

void MissionFetch::send_loadout(const AircraftLoadout& m) {
    {
        std::lock_guard<std::mutex> lock(lo_mx_);
        bool replaced = false;
        for (AircraftLoadout& o : lo_out_)
            if (o.flight == m.flight && o.member == m.member) {
                o = m;
                replaced = true;
            }
        if (!replaced && lo_out_.size() < kMaxOutLoadouts) lo_out_.push_back(m);
    }
    poke_.store(true);
}

std::vector<AircraftLoadout> MissionFetch::loadouts_after(uint32_t after, uint32_t* mission, uint32_t* seq) const {
    std::lock_guard<std::mutex> lock(lo_mx_);
    *mission = lo_in_.mission();
    *seq = lo_in_.seq();
    return lo_in_.since(after);
}

bool MissionFetch::send_route(const RouteEdit& m) {
    const size_t bytes = route_edit_size(m);
    if (bytes == 0 || bytes > kRouteEditMax) return false;
    {
        std::lock_guard<std::mutex> lock(lo_mx_);
        if (rt_out_.size() >= kMaxOutRoutes) return false;
        rt_out_.push_back(m);
    }
    poke_.store(true);
    return true;
}

bool MissionFetch::route_refusal(RouteResult* result, uint32_t* base_seq) {
    std::lock_guard<std::mutex> lock(lo_mx_);
    if (!rt_refusal_) return false;
    *result = static_cast<RouteResult>(rt_refusal_);
    *base_seq = rt_refused_base_;
    rt_refusal_ = 0;
    return true;
}

std::vector<RouteEdit> MissionFetch::routes_after(uint32_t after, uint32_t* mission, uint32_t* seq) const {
    std::lock_guard<std::mutex> lock(lo_mx_);
    *mission = rt_in_.mission();
    *seq = rt_in_.seq();
    return rt_in_.since(after);
}

bool MissionFetch::roster(LobbyRosterMsg* out, uint32_t* rtt_ms, uint64_t* age_ms) const {
    std::lock_guard<std::mutex> lock(roster_mx_);
    if (!have_roster_) return false;
    *out = roster_;
    if (age_ms) *age_ms = ms_now() - roster_ms_;
    *rtt_ms = rtt_.load();
    return true;
}

void MissionFetch::leave(int wait_ms) {
    if (!lobby_ || state_.load() != State::Running) return;
    leaving_.store(true);
    poke_.store(true);
    for (int i = 0; i < wait_ms / 10 && !left_.load() && state_.load() == State::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

void MissionFetch::stop() {
    stop_.store(true);
    std::lock_guard<std::mutex> lock(thread_mx_);
    if (thread_.joinable()) thread_.join();
}

void MissionFetch::set_inventory(std::vector<InventoryEntry> entries) {
    if (entries.size() > kMaxInventory) entries.resize(kMaxInventory);
    std::lock_guard<std::mutex> lock(inv_mx_);
    inventory_ = std::move(entries);
}

bool MissionFetch::has_fresh() const {
    std::lock_guard<std::mutex> lock(mx_);
    return fresh_;
}

bool MissionFetch::take(std::vector<uint8_t>* packed, MissionOfferMsg* offer) {
    std::lock_guard<std::mutex> lock(mx_);
    if (!fresh_) return false;
    fresh_ = false;
    *packed = packed_;
    *offer = offer_;
    return true;
}

void MissionFetch::run() {
    char line[256];
    auto say = [&](const char* fmt, auto... args) {
        std::snprintf(line, sizeof(line), fmt, args...);
        if (log_) log_(line);
    };
    auto finish = [&] { state_.store(State::Stopped, std::memory_order_release); };
    if (enet_initialize() != 0) {
        say("net: mission fetch failed: enet_initialize");
        return finish();
    }
    ENetAddress addr{};
    if (enet_address_set_host_ip(&addr, host_.c_str()) != 0) {
        // A name: looked up on a thread of its own, so stop() (on the game thread) never waits for the resolver.
        uint32_t ip = 0;
        const LookupResult r = lookup_name(host_.c_str(), &ip, stop_, kLookupMs);
        if (r != LookupResult::Resolved) {
            if (r != LookupResult::Stopped) {
                say("net: mission fetch failed: cannot resolve %s%s", host_.c_str(),
                    r == LookupResult::TimedOut ? " (no answer in time)" : "");
                host_unknown_.store(true, std::memory_order_release);
            }
            enet_deinitialize();
            return finish();
        }
        addr.host = ip;
    }
    addr.port = port_;
    ENetHost* host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    if (!host) {
        say("net: mission fetch failed: enet_host_create");
        enet_deinitialize();
        return finish();
    }
    host->maximumPacketSize = kEnetMaxLobbyPacket;  // a sealed route edit is 6024 bytes
    say("net: mission fetch from %s:%u, asking every %u ms", host_.c_str(), static_cast<unsigned>(port_),
        static_cast<unsigned>(poll_ms_));

    uint32_t have = 0;  // the id of the newest mission received
    uint8_t open_buf[kEnetMaxLobbyPacket];
    bool sealed_logged = false;
    bool logged_none = false, logged_lost = false, refused = false;
    while (!stop_.load() && !refused) {
        ENetPeer* peer = enet_host_connect(host, &addr, kChannelCount, 0);
        if (!peer) break;
        MissionAssembly as;
        bool connected = false, round_done = false;
        bool answered = false, proved = false;  // per connection: nothing from the host counts before its proof
        bool offer_done = false, roster_done = !lobby_;
        const bool leaving = leaving_.load();
        const int wish = want_.load();
        AuthChallengeMsg challenge{};
        AuthAnswerMsg answer{};
        AuthKey key{};
        SecureLink link;  // started with the host's proof; before it nothing is sealed
        auto send = [&](const uint8_t* src, size_t len) {
            if (ENetPacket* p = make_packet(&link, kChannelReliable, src, len, ENET_PACKET_FLAG_RELIABLE))
                if (enet_peer_send(peer, kChannelReliable, p) != 0) enet_packet_destroy(p);
        };
        uint64_t t0 = ms_now(), last_rx = t0;
        uint64_t status_sent = t0;
        bool inventory_sent = false;
        std::vector<AircraftLoadout> sent_edits;  // lo_out_ entries sent this round
        size_t sent_routes = 0;                   // rt_out_ entries sent this round (the front ones)
        while (!stop_.load() && !round_done && !refused) {
            ENetEvent ev;
            const int r = enet_host_service(host, &ev, 10);
            const uint64_t now = ms_now();
            if (r > 0 && ev.type == ENET_EVENT_TYPE_CONNECT) {
                connected = true;  // the request goes out with the answer to the host's password challenge
                last_rx = now;
            } else if (r > 0 && ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                break;
            } else if (r > 0 && ev.type == ENET_EVENT_TYPE_RECEIVE) {
                const uint8_t* d = nullptr;
                size_t n = 0;
                if (!open_packet(&link, ev.channelID, ev.packet, open_buf, sizeof(open_buf), &d, &n)) {
                    // Forged, damaged, replayed or in clear after the proof: dropped, logged once, and it does not
                    // count as the host being alive.
                    if (!sealed_logged) {
                        sealed_logged = true;
                        say("net: mission fetch: a datagram that does not open was dropped; further ones are not logged");
                    }
                    enet_packet_destroy(ev.packet);
                    continue;
                }
                last_rx = now;
                const uint8_t wt = peek_world_type(d, n);
                MissionOfferMsg o;
                MissionChunkHead ch;
                const uint8_t* payload = nullptr;
                AuthChallengeMsg chal;
                AuthProofMsg proof;
                ByeMsg bye;
                if (!wt && decode(d, n, chal) == Status::Ok) {
                    if (answered) {
                        enet_packet_destroy(ev.packet);
                        continue;
                    }
                    answered = true;
                    challenge = chal;
                    uint8_t ab[sizeof(AuthAnswerMsg)];
                    // This thread only fetches: a key derivation (cached per host session) may take its time here.
                    if (auth_.key_for(chal, &key) && auth_answer(key, chal, &answer)) {
                        send(ab, encode(answer, ab, sizeof(ab)));  // the requests follow the host's proof
                    } else {
                        say("net: mission fetch: cannot answer the host's challenge (iterations %u); not asking again",
                            static_cast<unsigned>(chal.iterations));
                        refused = true;
                    }
                } else if (!wt && decode(d, n, proof) == Status::Ok) {
                    TrafficKeys tk;
                    const bool keyed = answered && !proved && auth_check_host(key, challenge, answer, proof) &&
                                       derive_traffic_keys(key, challenge.nonce, answer.client_nonce, &tk) &&
                                       link.start(tk.c2h, tk.h2c, false);
                    auth_wipe(tk);
                    if (keyed) {
                        proved = true;
                        auth_wipe(key);
                        // Nothing about this pilot (tag, callsign) goes out before the host proved the password. The
                        // lobby status first: the host then knows this pilot's seat when it answers the request.
                        if (lobby_) {
                            LobbyStatusMsg ls{};
                            ls.tag = tag_;
                            set_str(ls.callsign, callsign_);
                            ls.ready = static_cast<uint8_t>((ready_.load() ? kStatusReady : 0) | (briefing_.load() ? kStatusBriefing : 0));
                            ls.ready_mission = ready_mission_.load();
                            ls.want_seat = wish >= 0 && wish < 255 ? static_cast<uint8_t>(wish) : kLobbyNoWish;
                            ls.leaving = leaving ? 1 : 0;
                            ls.content_hash = content_hash_;
                            std::vector<AircraftLoadout> out_edits;
                            std::vector<RouteEdit> out_routes;
                            {
                                std::lock_guard<std::mutex> lock(lo_mx_);
                                ls.loadout_seq = lo_in_.seq();
                                ls.route_seq = rt_in_.seq();
                                out_edits = lo_out_;
                                out_routes = rt_out_;
                                for (RouteEdit& e : out_routes) e.epoch = rt_in_.epoch();
                            }
                            uint8_t lb[sizeof(LobbyStatusMsg)];
                            send(lb, encode(ls, lb, sizeof(lb)));
                            status_sent = ms_now();
                            // The pilot's own edits follow its status (the host binds the connection to the pilot by it).
                            uint8_t eb[kAircraftLoadoutMax];
                            for (const AircraftLoadout& e : out_edits) send(eb, encode(e, eb, sizeof(eb)));
                            sent_edits = std::move(out_edits);
                            uint8_t rb2[kRouteEditMax];
                            for (const RouteEdit& e : out_routes) send(rb2, encode(e, rb2, sizeof(rb2)));
                            sent_routes = out_routes.size();
                        }
                        MissionRequestMsg rq{};
                        rq.have_id = refetch_.exchange(false) ? 0 : have;  // 0: send it all again
                        rq.tag = tag_;
                        uint8_t rb[sizeof(MissionRequestMsg)];
                        send(rb, encode(rq, rb, sizeof(rb)));
                    } else if (!proved) {
                        say("net: mission fetch: the host could not prove the session password; not asking again");
                        wrong_password_.store(true, std::memory_order_release);
                        refused = true;
                    }
                } else if (!wt && decode(d, n, bye) == Status::Ok && bye.reason == kByeWrongPassword) {
                    say("net: mission fetch: the host refused the session password; not asking again");
                    wrong_password_.store(true, std::memory_order_release);
                    refused = true;
                } else if (!wt && n >= sizeof(Header) && d[0] == 'L' && d[1] == 'Z' && d[2] != kVersion) {
                    say("net: mission fetch: the host speaks protocol v%u (this client is v%u); not asking again",
                        static_cast<unsigned>(d[2]), static_cast<unsigned>(kVersion));
                    host_version_.store(d[2], std::memory_order_release);
                    refused = true;
                } else if (!proved) {
                    // An offer, a chunk or anything else from a host that has not proven the password: unread.
                } else if (wt == static_cast<uint8_t>(WorldType::AircraftLoadout)) {
                    AircraftLoadout am;
                    if (decode(d, n, am) == Status::Ok) {
                        std::lock_guard<std::mutex> lock(lo_mx_);
                        lo_in_.store_remote(am);
                    }
                } else if (wt == static_cast<uint8_t>(WorldType::RouteEdit)) {
                    RouteEdit rm;
                    if (decode(d, n, rm) == Status::Ok) {
                        std::lock_guard<std::mutex> lock(lo_mx_);
                        rt_in_.store_remote(rm);
                    }
                } else if (wt == static_cast<uint8_t>(WorldType::LobbyRoster)) {
                    LobbyRosterMsg rr;
                    if (decode(d, n, rr) == Status::Ok) {
                        {
                            // A host that cleared its table (a new mission, even back to an earlier one) or started a new session counts its edits from the start again.
                            std::lock_guard<std::mutex> lock(lo_mx_);
                            if (rr.session != lo_session_) {
                                if (lo_session_) {
                                    lo_in_.clear_all();
                                    rt_in_.clear_all();
                                }
                                lo_session_ = rr.session;
                            }
                            lo_in_.adopt_epoch(static_cast<uint8_t>(rr.loadout_epoch));
                            rt_in_.adopt_epoch(rr.route_epoch);
                            if (rr.route_refusal) {
                                rt_refusal_ = rr.route_refusal;
                                rt_refused_base_ = rr.route_refused_base;
                            }
                        }
                        {
                            std::lock_guard<std::mutex> lock(roster_mx_);
                            roster_ = rr;
                            have_roster_ = true;
                            roster_ms_ = now;
                        }
                        // The inventory, while the host holds less of it than there is (chunks, reliable, in order).
                        {
                            std::lock_guard<std::mutex> lock(inv_mx_);
                            const size_t total = inventory_.size();
                            if (total && rr.inventory_have != total && !inventory_sent) {
                                inventory_sent = true;
                                LobbyInventoryMsg im{};
                                im.tag = tag_;
                                im.total = static_cast<uint16_t>(total);
                                uint8_t ib[sizeof(LobbyInventoryMsg)];
                                for (size_t first = 0; first < total; first += kInventoryPerChunk) {
                                    im.first = static_cast<uint16_t>(first);
                                    im.count = static_cast<uint8_t>(std::min<size_t>(kInventoryPerChunk, total - first));
                                    for (int i = 0; i < im.count; ++i) im.e[i] = inventory_[first + static_cast<size_t>(i)];
                                    send(ib, encode(im, ib, sizeof(ib)));
                                }
                                say("net: mission fetch: sent this PC's inventory (%zu types) to the host", total);
                            }
                        }
                        rtt_.store(static_cast<uint32_t>(now - status_sent));
                        if (wish >= 0) {
                            int expected = wish;
                            want_.compare_exchange_strong(expected, -1);  // answered (granted or refused)
                            // Kept until read: later rounds (no wish) answer kLobbyOk and would hide a refusal.
                            wish_answer_.store((static_cast<uint32_t>(wish) << 8) | rr.result | 0x10000u);
                        }
                        if (leaving) left_.store(true);
                        roster_done = true;
                    }
                } else if (wt == static_cast<uint8_t>(WorldType::MissionOffer) && decode(d, n, o) == Status::Ok) {
                    latest_seat_.store(o.seat, std::memory_order_release);
                    if (o.status == kOfferOk || o.status == kOfferSame) {
                        latest_id_.store(o.mission_id, std::memory_order_release);
                        logged_none = false;
                    }
                    if (o.status == kOfferOk && as.begin(o)) {
                        say("net: mission offer 0x%08x: %u bytes in %u chunks (seat %u assigned, host seat %u)",
                            static_cast<unsigned>(o.mission_id), static_cast<unsigned>(o.packed_bytes),
                            static_cast<unsigned>(o.chunk_count), static_cast<unsigned>(o.seat),
                            static_cast<unsigned>(o.host_seat));
                    } else {
                        if (o.status != kOfferSame && !logged_none)
                            say("net: the host has %s; asking again",
                                o.status == kOfferNone      ? "no mission yet"
                                : o.status == kOfferRefused ? "a mission it does not send us (our game content differs)"
                                                            : "a mission it cannot send");
                        if (o.status != kOfferSame) logged_none = true;
                        offer_done = true;
                    }
                } else if (wt == static_cast<uint8_t>(WorldType::MissionChunk) &&
                           decode_mission_chunk(d, n, ch, &payload) == Status::Ok) {
                    if (as.add(ch, payload) == MissionAssembly::Add::Done) {
                        {
                            std::lock_guard<std::mutex> lock(mx_);
                            packed_ = as.bytes();
                            offer_ = as.offer();
                            fresh_ = true;
                        }
                        have = as.offer().mission_id;
                        say("net: mission 0x%08x received (%u bytes)", static_cast<unsigned>(have),
                            static_cast<unsigned>(as.offer().packed_bytes));
                        offer_done = true;
                    }
                }
                enet_packet_destroy(ev.packet);
            }
            round_done = offer_done && roster_done;
            if ((!connected && now - t0 > kConnectMs) || (connected && now - last_rx > kSilenceMs)) break;
        }
        if (round_done && !sent_edits.empty()) {  // only what went out: a newer edit of the same aircraft stays
            std::lock_guard<std::mutex> lock(lo_mx_);
            for (const AircraftLoadout& e : sent_edits)
                lo_out_.erase(std::remove_if(lo_out_.begin(), lo_out_.end(), [&](const AircraftLoadout& o) { return o.same_stores(e); }),
                              lo_out_.end());
        }
        if (round_done && sent_routes) {  // the front ones went out; later ones stay
            std::lock_guard<std::mutex> lock(lo_mx_);
            rt_out_.erase(rt_out_.begin(), rt_out_.begin() + static_cast<std::ptrdiff_t>((std::min)(sent_routes, rt_out_.size())));
        }
        // Leave between asks: a waiting client holds no host slot (the host keeps its seat by tag while free).
        if (connected) {
            enet_peer_disconnect_later(peer, 0);  // _later: what is still queued (inventory chunks) goes first
            // Wait for the host's acknowledgement, so the host does not keep a stale connection: queued data goes
            // first, so on a slow link (an inventory upload at 200 ms rtt) this takes several round trips.
            const uint64_t wait_ms = (std::min<uint64_t>)(2000, 3ull * peer->roundTripTime + 500);
            const uint64_t until_bye = ms_now() + wait_ms;
            while (ms_now() < until_bye && !stop_.load()) {
                ENetEvent ev;
                const int r = enet_host_service(host, &ev, 10);
                if (r > 0 && ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
                if (r > 0 && ev.type == ENET_EVENT_TYPE_DISCONNECT) break;
            }
        }
        enet_peer_reset(peer);
        if (!round_done && !refused && !stop_.load()) {
            if (!logged_lost)
                say("net: mission fetch: %s; trying again", connected ? "connection lost" : "no answer from the host");
            logged_lost = true;
        } else if (round_done) {
            logged_lost = false;
        }
        if (left_.load()) break;  // the host knows this pilot left: nothing more to ask
        const uint64_t until = ms_now() + (round_done ? poll_ms_ : lobby_ ? 1000 : kRetryMs);  // the lobby retries soon
        while (!stop_.load() && !refused && ms_now() < until && !poke_.exchange(false))
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    enet_host_destroy(host);
    enet_deinitialize();
    finish();
}

}  // namespace LazyWorks::SF2Patch::net
