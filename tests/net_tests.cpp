// Console tests for the network protocol and an ENet loopback. Not shipped, no game needed.
#include <enet/enet.h>
#include <tlhelp32.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdarg>
#include <source_location>
#include <set>
#include <atomic>
#include <map>
#include <numeric>
#include <memory>
#include <chrono>
#include <cmath>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

#include "hooks/player_epoch.h"
#include "acmi/acmi_convert.h"
#include "acmi/net_report.h"
#include "acmi/acmi_format.h"
#include "acmi/airfields.h"
#include "tacview_addon_lua.h"
#include "acmi/ini.h"
#include "acmi/acmi_zip.h"
#include "acmi/tacview_core.h"
#include "acmi/tacview_terrain.h"
#include "acmi/tacview_writer.h"
#include "acmi/terrain_texture.h"
#include "net/traffic_line.h"
#include "hooks/lobby_logic.h"
#include "hooks/pilot_head_logic.h"
#include "hooks/mission_content.h"
#include "hooks/perf_card.h"
#include "hooks/gen_filter.h"
#include "hooks/spawn_draws_logic.h"
#include "hooks/lobby_geometry.h"
#include "hooks/lobby_splice.h"
#include "hooks/lobby_picker.h"
#include "hooks/lobby_brief.h"
#include "hooks/route_plan.h"
#include "hooks/brief_deco.h"
#include "hooks/brief_map.h"
#include "hooks/route_absorb.h"
#include "hooks/route_check.h"
#include "hooks/brief_modal.h"
#include "hooks/brief_v2_state.h"
#include "hooks/map_tips.h"
#include "hooks/map_units.h"
#include "hooks/popup_request.h"
#include "hooks/route_edit.h"
#include "hooks/route_lineup.h"
#include "hooks/route_text.h"
#include "hooks/route_wire.h"
#include "hooks/options_gameplay_splice.h"
#include "hooks/weapon_class.h"
#include "hooks/probe_snap_logic.h"
#include "hooks/world_walk_logic.h"
#include "hooks/world_files.h"
#include "hooks/world_logic.h"
#include "hooks/aircraft_side.h"
#include "hooks/jet_layout.h"
#include "hooks/jet_mirror.h"
#include "hooks/cursor_clip_logic.h"
#include "hooks/flip_logic.h"
#include "hooks/focus_logic.h"
#include "hooks/remote_avatar_logic.h"
#include "hooks/pilot_head_logic.h"
#include "hooks/pilot_twist_math.h"
#include "hooks/briefing_seat_logic.h"
#include "config_parse.h"
#include "bot_client.h"
#include "bot_serve.h"
#include "net/receiver_math.h"
#include "net/rate_policy.h"
#include "net/remote_jet.h"
#include <miniz.h>

#include "acmi/object_types.h"
#include "bot_core.h"
#include "net/aead.h"
#include "net/clock_sync.h"
#include "net/sealed_io.h"
#include "net/client_core.h"
#include "net/client_logic.h"
#include "net/host_core.h"
#include "net/host_session.h"
#include "net/protocol.h"
#include "net/stream_format.h"
#include "net/stream_record.h"
#include "net/mission_fetch.h"
#include "net/lobby_book.h"
#include "net/name_lookup.h"
#include "net/world_proto.h"
#include "net/world_stream_logic.h"
#include "net/hit_logic.h"
#include "net/handover_format.h"
#include "net/cm_logic.h"
#include <deque>

using namespace LazyWorks::SF2Patch::net;

constexpr char kTestPassword[] = "test-password";
constexpr uint32_t kTestIterations = kAuthMinIterations;  // cheap, still accepted by clients
// The test hosts' key: the test password over a fixed salt.
const AuthKey& test_key() {
    static const AuthKey k = [] {
        static const uint8_t salt[kAuthSalt] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        AuthKey a;
        derive_auth_key(kTestPassword, salt, kTestIterations, &a);
        return a;
    }();
    return k;
}
AuthClient test_auth() { return AuthClient(kTestPassword); }

namespace {

int g_fail = 0;
const auto g_run_start = std::chrono::steady_clock::now();
// LAZYSF2_TEST_VERBOSE=1 prints the context notes as they are taken; otherwise only a failed check shows them.
const bool g_verbose = [] {
    char* v = nullptr;
    size_t n = 0;
    const bool on = _dupenv_s(&v, &n, "LAZYSF2_TEST_VERBOSE") == 0 && v && *v && *v != '0';
    std::free(v);
    return on;
}();
std::string g_group;                 // the last unindented line printed: the test group
std::string g_root;                  // the root cause logged in this group, if any
std::vector<std::string> g_failed;   // one line per failed check, for the summary
std::vector<std::string> g_roots;
std::vector<std::string> g_notes;    // context of the current group
size_t g_notes_shown = 0;

double run_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_run_start).count(); }

std::string vformat(const char* fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    const int n = std::vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n) + 1, '\0');
    std::vsnprintf(out.data(), out.size(), fmt, ap);
    out.resize(static_cast<size_t>(n));
    return out;
}

/// printf that also tracks the test group (the last line that does not start with a space).
void tprintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string out = vformat(fmt, ap);
    va_end(ap);
    std::fwrite(out.data(), 1, out.size(), stdout);
    if (!out.empty() && out[0] != ' ' && out[0] != '\n') {
        g_group = out.substr(0, out.find('\n'));
        g_notes.clear();
        g_notes_shown = 0;
        g_root.clear();
    }
}

/// Context for a timing-sensitive check: shown at once with LAZYSF2_TEST_VERBOSE=1, else when a check in the group fails.
void note(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::string line = vformat(fmt, ap);
    va_end(ap);
    if (g_verbose) std::printf("    [ctx t=%.1f] %s\n", run_seconds(), line.c_str());
    g_notes.push_back(std::move(line));
    if (g_notes.size() > 60) {
        g_notes.erase(g_notes.begin());
        if (g_notes_shown) --g_notes_shown;
    }
    if (g_verbose) g_notes_shown = g_notes.size();
}

const char* base_name(const char* path) {
    const char* a = std::strrchr(path, '\\');
    const char* b = std::strrchr(path, '/');
    const char* c = a > b ? a : b;
    return c ? c + 1 : path;
}

/// A step several checks depend on failed: logged once, with its cause; later failures in the group point back to it.
void root_cause(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string line = vformat(fmt, ap);
    va_end(ap);
    std::printf("  [ROOT] %s (group: %s, t=%.1f s)\n", line.c_str(), g_group.c_str(), run_seconds());
    g_root = line;
    g_roots.push_back(g_group + ": " + line);
}

void expect(bool ok, const char* what, std::source_location loc = std::source_location::current()) {
    if (ok) {
        std::printf("  [ok] %s\n", what);
        return;
    }
    ++g_fail;
    char where[160];
    std::snprintf(where, sizeof(where), "%s:%u", base_name(loc.file_name()), loc.line());
    std::printf("  [FAIL] %s  {group: %s; %s; t=%.1f s%s}\n", what, g_group.c_str(), where, run_seconds(),
                g_root.empty() ? "" : "; after the root cause above");
    char tail[64];
    std::snprintf(tail, sizeof(tail), " (%s, t=%.1f s)%s", where, run_seconds(), g_root.empty() ? "" : " [after root cause]");
    g_failed.push_back("[" + g_group + "] " + what + tail);
    if (g_notes_shown < g_notes.size()) {
        for (size_t i = g_notes_shown; i < g_notes.size(); ++i) std::printf("    [ctx] %s\n", g_notes[i].c_str());
        g_notes_shown = g_notes.size();
    }
}

void print_failures() {
    if (!g_roots.empty()) {
        std::printf("root causes:\n");
        for (const std::string& r : g_roots) std::printf("  - %s\n", r.c_str());
    }
    if (g_failed.empty()) return;
    std::printf("failed checks:\n");
    for (const std::string& f : g_failed) std::printf("  - %s\n", f.c_str());
}

int finish() {
    print_failures();
    std::printf(g_fail ? "FAILED (%d)\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}

uint16_t local_port(ENetHost* h) {
    ENetAddress a{};
    return h && enet_socket_get_address(h->socket, &a) == 0 ? a.port : 0;
}

/// Notes the client's local port, and whether an earlier client of this run used it (a reused port can let a late packet of the old peer in).
void note_port(const char* who, ENetHost* h) {
    static std::map<uint16_t, int> seen;
    const uint16_t port = local_port(h);
    const int times = port ? ++seen[port] : 0;
    note("%s: local port %u%s", who, port, times > 1 ? " (REUSED by an earlier client of this run)" : "");
}

bool send_msg(ENetPeer* peer, const uint8_t* data, size_t n, uint8_t channel, bool reliable) {
    ENetPacket* p = enet_packet_create(data, n, reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    if (!p) return false;
    return enet_peer_send(peer, channel, p) == 0;
}

void loopback() {
    tprintf("loopback\n");
    const bool inited = enet_initialize() == 0;
    expect(inited, "enet_initialize");
    if (!inited) return;

    // Cleans up on every exit path.
    struct Cleanup {
        ENetHost* host = nullptr;
        ENetHost* client = nullptr;
        ~Cleanup() {
            if (client) enet_host_destroy(client);
            if (host) enet_host_destroy(host);
            enet_deinitialize();
        }
    } cleanup;

    ENetAddress addr{};
    enet_address_set_host(&addr, "127.0.0.1");
    addr.port = 0;  // let the OS pick a free port
    ENetHost* host = cleanup.host = enet_host_create(&addr, 4, kChannelCount, 0, 0);
    ENetHost* client = cleanup.client = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    expect(host && client, "host and client created");
    if (!host || !client) return;
    addr.port = host->address.port;
    expect(addr.port != 0, "host bound to an actual port");
    if (addr.port == 0) return;

    ENetPeer* cpeer = enet_host_connect(client, &addr, kChannelCount, 0);
    expect(cpeer != nullptr, "connect started");
    if (!cpeer) return;

    ENetPeer* hpeer = nullptr;
    bool got_hello = false, got_welcome = false, host_connected = false, client_connected = false;
    uint32_t states_sent = 0, states_got = 0, states_bad = 0, last_seq = 0;
    bool seq_ordered = true;

    for (int iter = 0; iter < 2000 && (!got_welcome || states_got < states_sent || states_sent < 100); ++iter) {
        ENetEvent ev;
        while (enet_host_service(host, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                host_connected = true;
                hpeer = ev.peer;
            } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                if (ev.channelID == kChannelReliable) {
                    HelloMsg h{};
                    if (decode(ev.packet->data, ev.packet->dataLength, h) == Status::Ok &&
                        std::strcmp(h.callsign, "Bot") == 0 && std::strcmp(h.aircraft, "F-4E") == 0) {
                        got_hello = true;
                        WelcomeMsg w{};
                        w.client_id = 1;
                        w.spawn_pos[0] = 10;
                        w.spawn_heading = 0.5f;
                        w.host_game_time = 77.0;
                        uint8_t buf[64];
                        size_t n = encode(w, buf, sizeof(buf));
                        send_msg(ev.peer, buf, n, kChannelReliable, true);
                    }
                } else if (ev.channelID == kChannelUnreliable) {
                    StateMsg s{};
                    if (decode(ev.packet->data, ev.packet->dataLength, s) == Status::Ok && s.client_id == 1) {
                        if (states_got && s.seq <= last_seq) seq_ordered = false;
                        last_seq = s.seq;
                        ++states_got;
                    } else {
                        ++states_bad;
                    }
                }
                enet_packet_destroy(ev.packet);
            }
        }
        while (enet_host_service(client, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                client_connected = true;
                HelloMsg h{};
                set_str(h.callsign, "Bot");
                set_str(h.aircraft, "F-4E");
                uint8_t buf[64];
                size_t n = encode(h, buf, sizeof(buf));
                send_msg(ev.peer, buf, n, kChannelReliable, true);
            } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                WelcomeMsg w{};
                if (ev.channelID == kChannelReliable &&
                    decode(ev.packet->data, ev.packet->dataLength, w) == Status::Ok && w.client_id == 1 &&
                    w.host_game_time == 77.0)
                    got_welcome = true;
                enet_packet_destroy(ev.packet);
            }
        }
        // After the welcome, send one State per iteration until 100 are out.
        if (got_welcome && states_sent < 100) {
            StateMsg s{};
            s.client_id = 1;
            s.seq = ++states_sent;
            s.game_time = 78.0 + 0.01 * s.seq;
            s.pos[0] = s.seq;
            uint8_t buf[96];
            size_t n = encode(s, buf, sizeof(buf));
            send_msg(cpeer, buf, n, kChannelUnreliable, false);
        }
        enet_host_flush(client);
    }

    expect(host_connected && client_connected, "connected");
    expect(got_hello, "host got Hello");
    expect(got_welcome, "client got Welcome");
    expect(states_sent == 100, "100 State packets sent");
    // Loopback is lossless in practice, but unreliable delivery is not guaranteed; require all here.
    tprintf("  states received %u of %u (bad %u)\n", states_got, states_sent, states_bad);
    expect(states_got == 100 && states_bad == 0, "100 State packets received intact");
    expect(seq_ordered, "State sequence numbers increase");
    (void)hpeer;

    enet_peer_disconnect_now(cpeer, 0);
    enet_host_flush(client);
}

void parse_tests() {
    tprintf("parse_host_spec\n");
    char a[48];
    uint16_t port = 0;
    expect(parse_host_spec("7777", a, sizeof(a), &port) && port == 7777 && !std::strcmp(a, "127.0.0.1"),
           "a bare port defaults to 127.0.0.1");
    expect(parse_host_spec("0.0.0.0:65535", a, sizeof(a), &port) && port == 65535 && !std::strcmp(a, "0.0.0.0"),
           "address and port");
    const char* bad[] = {"",          "0",           "65536",       "-1",           "12a",
                         ":7777",     "127.0.0.1:",  "localhost:7777", "1.2.3:5",    "1.2.3.4.5:5",
                         "1111.2.3.4:5", "1..2.3:5", "127.0.0.1:0", "::1",          "127.0.0.1:99999999999999"};
    bool all_bad = true;
    for (const char* b : bad) {
        if (parse_host_spec(b, a, sizeof(a), &port)) {
            tprintf("    accepted '%s'\n", b);
            all_bad = false;
        }
    }
    expect(all_bad, "malformed specs are rejected");
}

// A client, and helpers that stand in for the game thread.
struct TestClient {
    ENetHost* host = nullptr;
    ENetPeer* peer = nullptr;
    bool connected = false, disconnected = false;
    struct Got {
        uint8_t channel;
        std::vector<uint8_t> bytes;
    };
    std::vector<Got> got;
    ~TestClient() {
        if (host) enet_host_destroy(host);
    }
    void service(int ms) {
        ENetEvent ev;
        while (enet_host_service(host, &ev, ms) > 0) {
            ms = 0;
            if (ev.type == ENET_EVENT_TYPE_CONNECT) connected = true;
            if (ev.type == ENET_EVENT_TYPE_DISCONNECT) disconnected = true;
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                AuthChallengeMsg ch;
                AuthProofMsg pr;
                uint8_t plain[2048];
                const uint8_t* pd = ev.packet->data;
                size_t pn = ev.packet->dataLength;
                if (link.active() && !open_packet(&link, ev.channelID, ev.packet, plain, sizeof(plain), &pd, &pn)) {
                    ++bad_sealed;
                    enet_packet_destroy(ev.packet);
                    continue;
                }
                if (decode(pd, pn, ch) == Status::Ok) {
                    challenge = ch;
                    ++challenges;
                    if (auto_auth) answer(ch);
                } else if (decode(pd, pn, pr) == Status::Ok) {
                    proof = pr;
                    ++proofs;
                    TrafficKeys tk;
                    if (seal_enabled && derive_traffic_keys(last_key, challenge.nonce, last_answer.client_nonce, &tk))
                        link.start(tk.c2h, tk.h2c, false);
                    auth_wipe(tk);
                } else {
                    got.push_back({ev.channelID, std::vector<uint8_t>(pd, pd + pn)});
                }
                enet_packet_destroy(ev.packet);
            }
        }
    }
    bool auto_auth = true;  // answer the host's password challenge with the test password
    bool seal_enabled = true;  // false: keeps sending in clear after the proof (a peer that does not seal)
    SecureLink link;
    int bad_sealed = 0;
    AuthChallengeMsg challenge{};
    AuthProofMsg proof{};
    AuthAnswerMsg last_answer{};
    AuthKey last_key{};
    int challenges = 0, proofs = 0;
    void answer(const AuthChallengeMsg& ch, const char* password = kTestPassword) {
        AuthClient ac(password);
        ac.key_for(ch, &last_key);
        auth_answer(last_key, ch, &last_answer);
        uint8_t b[sizeof(last_answer)];
        send(b, encode(last_answer, b, sizeof(b)), kChannelReliable);
    }
    bool throttle_off = false;
    void send(const uint8_t* d, size_t n, uint8_t channel) {
        // The host's proof arrives a moment before its Connect event reaches the game side: wait for it.
        for (int i = 0; i < 500 && auto_auth && seal_enabled && challenges > 0 && proofs == 0 && !link.active(); ++i) service(1);
        if (connected && !throttle_off) {  // a starved machine inflates the RTT, and ENet's throttle would then drop unreliable States
            enet_peer_throttle_configure(peer, 5000, 0, 0);
            throttle_off = true;
        }
        ENetPacket* p = make_packet(&link, channel, d, n, channel == kChannelReliable ? ENET_PACKET_FLAG_RELIABLE : 0);
        if (p && enet_peer_send(peer, channel, p) != 0) enet_packet_destroy(p);
        enet_host_flush(host);
    }
    void idle(int ms) {  // service the client for ms milliseconds of wall time (the host's timers run on the wall clock too)
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        do {
            service(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < until);
    }
    void ready() {  // service until the host's proof arrived (the password handshake is done)
        for (int i = 0; i < 2000 && proofs == 0 && !disconnected; ++i) idle(1);
    }
};

// Polls the core for up to ms, until want events have arrived; the client is serviced meanwhile.
std::vector<HostEvent> collect(HostCore& core, TestClient& c, size_t want, int ms) {
    std::vector<HostEvent> out;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (out.size() < want && std::chrono::steady_clock::now() < until) {
        c.service(0);
        HostEvent ev[16];
        const size_t n = core.poll(ev, 16);
        out.insert(out.end(), ev, ev + n);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return out;
}

bool queue_empty(HostCore& core) {
    HostEvent e[4];
    return core.poll(e, 4) == 0;
}

StateMsg good_state(uint32_t seq, double t) {
    StateMsg s{};
    s.client_id = 1;
    s.seq = seq;
    s.game_time = t;
    s.pos[0] = 100.0 + seq;
    s.vel[1] = 200.0f;
    s.ang[1] = 1.0f;
    s.rates[2] = 0.1f;
    return s;
}
template <typename M>
size_t enc(const M& m, uint8_t* out) {
    return encode(m, out, 128);
}

void host_core_tests() {
    tprintf("host core\n");
    HostCore core;
    expect(core.start("127.0.0.1", 0, [](const char* l) { tprintf("    [core] %s\n", l); }, test_key()), "start");
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    expect(core.state() == HostCore::State::Running && core.port() != 0, "the network thread bound a free port");
    if (core.state() != HostCore::State::Running) return;

    TestClient c;
    c.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    expect(c.host != nullptr, "client host");
    if (!c.host) return;
    ENetAddress addr{};
    enet_address_set_host_ip(&addr, "127.0.0.1");
    addr.port = core.port();
    c.peer = enet_host_connect(c.host, &addr, kChannelCount, 0);
    auto ev = collect(core, c, 1, 500);
    expect(ev.empty(), "the game hears nothing of a connection that has said nothing");

    uint8_t buf[128];
    {  // no host time published yet: a Ping gets no Pong (a stale clock would be worse than none)
        PingMsg early_ping{};
        early_ping.client_send_time = 1.0;
        c.send(buf, enc(early_ping, buf), kChannelUnreliable);
        c.idle(100);
        expect(c.got.empty() && core.counters().dropped_state == 1, "no Pong before the host time is published");
        core.set_host_time(100.0);
    }
    HelloMsg h{};
    set_str(h.callsign, "BOT1");
    set_str(h.aircraft, "F-4E");
    c.send(buf, enc(h, buf), kChannelReliable);
    // A State before the Welcome (slot not welcomed yet) must not get through.
    c.send(buf, enc(good_state(1, 100.5), buf), kChannelUnreliable);
    ev = collect(core, c, 2, 2000);
    expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect && ev[0].slot == 0 && ev[0].gen != 0,
           "Connect event for slot 0, with a connection generation, just before the Hello");
    const uint32_t gen0 = ev.empty() ? 0 : ev[0].gen;
    if (ev.size() == 2) ev.erase(ev.begin());
    HelloMsg hd{};
    expect(ev.size() == 1 && ev[0].kind == HostEvent::Message && ev[0].channel == kChannelReliable &&
               decode(ev[0].data, ev[0].len, hd) == Status::Ok && !std::strcmp(hd.callsign, "BOT1"),
           "Hello arrives intact");
    c.idle(100);  // let the early State arrive (and be dropped)
    expect(core.counters().dropped_state == 2 && queue_empty(core), "a State before the Welcome is dropped");

    // Welcome, then Ping/Pong, as the game thread would do.
    WelcomeMsg w{};
    w.client_id = 1;
    w.spawn_pos[0] = 5.0;
    w.host_game_time = 100.0;
    core.set_welcomed(0, gen0, true);
    expect(core.send(0, gen0, buf, enc(w, buf), kChannelReliable, true), "Welcome queued");
    PingMsg ping{};
    ping.client_send_time = 12.5;
    c.send(buf, enc(ping, buf), kChannelUnreliable);
    // The network thread answers the Ping itself, with the host time published by set_host_time (100.0).
    for (int i = 0; i < 500 && c.got.size() < 2; ++i) c.idle(1);
    expect(queue_empty(core), "a Ping is answered on the network thread and never queued for the game thread");
    bool got_welcome = false, got_pong = false;
    for (auto& g : c.got) {
        WelcomeMsg wd;
        PongMsg qd;
        if (decode(g.bytes.data(), g.bytes.size(), wd) == Status::Ok && wd.client_id == 1 && wd.spawn_pos[0] == 5.0)
            got_welcome = true;
        if (decode(g.bytes.data(), g.bytes.size(), qd) == Status::Ok && qd.client_send_time == 12.5 &&
            qd.host_game_time == 100.0)
            got_pong = true;
    }
    expect(got_welcome && got_pong, "client got Welcome and Pong");

    // Good States pass.
    for (uint32_t i = 1; i <= 3; ++i) c.send(buf, enc(good_state(i, 100.0 + 0.1 * i), buf), kChannelUnreliable);
    ev = collect(core, c, 3, 2000);
    bool states_ok = ev.size() == 3;
    for (size_t i = 0; states_ok && i < ev.size(); ++i) {
        StateMsg d;
        states_ok = decode(ev[i].data, ev[i].len, d) == Status::Ok && d.seq == i + 1 && d.pos[0] == 101.0 + i;
    }
    expect(states_ok, "3 good States arrive in order and intact");

    // Bad packets: every one must be dropped, none may reach the game thread.
    const HostCounters before = core.counters();
    const double inf = std::numeric_limits<double>::infinity();
    const float nanf = std::numeric_limits<float>::quiet_NaN();
    auto send_state = [&](const StateMsg& m) { c.send(buf, enc(m, buf), kChannelUnreliable); };
    StateMsg s = good_state(10, 100.5);
    s.pos[2] = 1.0e7;
    send_state(s);  // position out of range
    s = good_state(11, 100.5);
    s.vel[0] = 2000.0f;
    send_state(s);  // velocity out of range
    s = good_state(12, 100.5);
    s.ang[0] = nanf;
    send_state(s);  // NaN angle
    s = good_state(13, 100.5);
    s.rates[1] = static_cast<float>(inf);
    send_state(s);  // infinite rate
    send_state(good_state(14, 100.0 + 3601.0));  // time more than an hour from the host's
    s = good_state(15, 100.5);
    s.client_id = 2;
    send_state(s);  // someone else's client id
    {
        const size_t n = enc(good_state(16, 100.5), buf);
        c.send(buf, n - 1, kChannelUnreliable);  // truncated
        buf[n] = 0;
        c.send(buf, n + 1, kChannelUnreliable);  // oversized
        enc(good_state(17, 100.5), buf);
        buf[0] = 'X';
        c.send(buf, n, kChannelUnreliable);  // wrong magic
        enc(good_state(18, 100.5), buf);
        buf[2] = 1;
        c.send(buf, n, kChannelUnreliable);  // wrong version (v1)
        enc(good_state(19, 100.5), buf);
        c.send(buf, n, kChannelReliable);  // a State on the reliable channel
    }
    c.send(buf, enc(w, buf), kChannelUnreliable);  // a Welcome from a client
    c.send(buf, enc(h, buf), kChannelUnreliable);  // a Hello on the unreliable channel
    {
        PeerInfoMsg pi{};
        c.send(buf, enc(pi, buf), kChannelReliable);  // PeerInfo only travels host to client
        PeerLeftMsg pl{};
        c.send(buf, enc(pl, buf), kChannelReliable);  // PeerLeft likewise
    }
    c.send(buf, enc(h, buf), kChannelReliable);    // a second Hello
    PingMsg nanping{};
    nanping.client_send_time = std::numeric_limits<double>::quiet_NaN();
    c.send(buf, enc(nanping, buf), kChannelUnreliable);  // NaN in a Ping
    // And a good one after them all, which must still get through.
    c.send(buf, enc(good_state(20, 101.0), buf), kChannelUnreliable);
    ev = collect(core, c, 1, 3000);
    StateMsg last{};
    expect(ev.size() == 1 && decode(ev[0].data, ev[0].len, last) == Status::Ok && last.seq == 20,
           "only the good State after the bad ones reaches the game thread");
    c.idle(200);
    const HostCounters after = core.counters();
    const uint32_t range = after.dropped_range - before.dropped_range;
    const uint32_t format = after.dropped_format - before.dropped_format;
    const uint32_t state = after.dropped_state - before.dropped_state;
    tprintf("  dropped: %u out of range, %u malformed, %u wrong phase\n", range, format, state);
    expect(range == 6 && format == 10 && state == 1 && queue_empty(core),
           "6 out of range, 10 malformed, 1 repeated Hello, and nothing else queued");

    // Bye: the game thread frees the slot and asks for the disconnect.
    ByeMsg bye{};
    bye.client_id = 1;
    c.send(buf, enc(bye, buf), kChannelReliable);
    ev = collect(core, c, 1, 2000);
    expect(ev.size() == 1 && ev[0].kind == HostEvent::Message && ev[0].channel == kChannelReliable, "Bye arrives");
    const uint32_t state_before_bye2 = core.counters().dropped_state;
    c.send(buf, enc(bye, buf), kChannelReliable);  // a repeated Bye
    c.idle(100);
    expect(core.counters().dropped_state == state_before_bye2 + 1 && queue_empty(core),
           "a repeated Bye is dropped as wrong phase and not queued");
    expect(core.disconnect(0, gen0), "disconnect queued");
    for (int i = 0; i < 2000 && !c.disconnected; ++i) c.idle(1);
    ev = collect(core, c, 1, 2000);
    expect(c.disconnected && ev.size() == 1 && ev[0].kind == HostEvent::Disconnect && ev[0].slot == 0,
           "disconnect: the client sees it, and the game thread gets a Disconnect event");

    {  // a v1 Hello: refused with a Bye (wrong version) and a disconnect, nothing queued for the game thread
        TestClient v;
        v.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        v.peer = enet_host_connect(v.host, &addr, kChannelCount, 0);
        HelloMsg v1{};
        enc(v1, buf);
        buf[2] = 1;
        for (int i = 0; i < 2000 && !v.connected; ++i) v.idle(1);
        v.send(buf, 52, kChannelReliable);
        for (int i = 0; i < 2000 && !v.disconnected; ++i) v.idle(1);
        bool bye6 = false;
        for (const auto& g : v.got) {
            ByeMsg bm;
            if (decode(g.bytes.data(), g.bytes.size(), bm) == Status::Ok && bm.reason == kByeWrongVersion) bye6 = true;
        }
        expect(v.disconnected && bye6, "a v1 Hello is refused with Bye 6 and a disconnect");
        HostEvent drain[16];
        for (int i = 0; i < 50; ++i) {
            core.poll(drain, 16);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        enet_host_destroy(v.host);
        v.host = nullptr;
    }
    // A command for a connection that is gone must not reach the client that took its slot.
    TestClient b;
    b.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    b.peer = enet_host_connect(b.host, &addr, kChannelCount, 0);
    {
        HelloMsg hb{};
        set_str(hb.callsign, "BOT2");
        set_str(hb.aircraft, "F-4E");
        b.ready();
        b.send(buf, enc(hb, buf), kChannelReliable);  // the game hears of a connection with its Hello
    }
    ev = collect(core, b, 2, 2000);
    expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect && ev[0].slot == 0 && ev[0].gen > gen0 &&
               ev[1].kind == HostEvent::Message,
           "second client takes slot 0 with a new generation");
    const uint32_t gen_b = ev.empty() ? 0 : ev[0].gen;
    ByeMsg stale{};
    stale.client_id = 1;
    stale.reason = 9;
    core.send(0, gen0, buf, enc(stale, buf), kChannelReliable, true);  // meant for the first client
    core.disconnect(0, gen0);
    b.idle(300);
    expect(!b.disconnected && b.got.empty(), "stale-generation Bye and disconnect do not reach the new client");
    expect(core.send(0, gen_b, buf, enc(stale, buf), kChannelReliable, true), "a current-generation Bye is queued");
    {  // wait for the Bye itself rather than for a fixed time: the network thread may be starved
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (b.got.empty() && !b.disconnected && std::chrono::steady_clock::now() < until) b.idle(1);
        b.idle(100);
    }
    {
        ByeMsg got_bye{};
        const bool one = b.got.size() == 1;
        tprintf("  Bye wait: %zu received, disconnected %d\n", b.got.size(), b.disconnected ? 1 : 0);
        expect(!b.disconnected && one && b.got[0].channel == kChannelReliable &&
                   decode(b.got[0].bytes.data(), b.got[0].bytes.size(), got_bye) == Status::Ok && got_bye.reason == 9,
               "the current-generation Bye is delivered, with its content (reason 9)");
    }

    // Control events survive a flood of States while the game does not drain the queue (b's Hello was read above: the
    // Hello's own survival is checked with clients A and B below).
    core.set_welcomed(0, gen_b, true);
    b.idle(100);
    const HostCounters pre_flood = core.counters();
    uint32_t sent = 0;
    for (int round = 0; round < 40; ++round) {  // 40 x 20 = 800 States, more than the 512-entry ring holds
        for (int k = 0; k < 20; ++k) {
            StateMsg fs = good_state(++sent, 100.5);
            fs.client_id = 1;
            b.send(buf, enc(fs, buf), kChannelUnreliable);
        }
        b.idle(5);
    }
    b.send(buf, enc(bye, buf), kChannelReliable);
    b.idle(100);
    enet_peer_disconnect(b.peer, 0);
    b.idle(300);
    std::vector<HostEvent> all;
    for (;;) {  // the game thread wakes up and drains everything
        HostEvent e3[64];
        const size_t n = core.poll(e3, 64);
        if (n == 0) break;
        all.insert(all.end(), e3, e3 + n);
    }
    size_t states = 0, byes = 0, hellos = 0, discs = 0;
    for (const HostEvent& e : all) {
        if (e.kind == HostEvent::Disconnect) ++discs;
        if (e.kind != HostEvent::Message) continue;
        MsgType t{};
        peek_type(e.data, e.len, t);
        if (t == MsgType::State) ++states;
        if (t == MsgType::Bye) ++byes;
        if (t == MsgType::Hello) ++hellos;
    }
    const HostCounters post_flood = core.counters();
    tprintf("  flood: %u sent, %zu States queued, %u refused; Hello %zu, Bye %zu, Disconnect %zu\n", sent, states,
                post_flood.dropped_queue - pre_flood.dropped_queue, hellos, byes, discs);
    const size_t flood_quota = (1024 - 128) / kMaxClients;
    const uint32_t flood_refused = post_flood.dropped_queue - pre_flood.dropped_queue;
    // The quota is exact; how many were refused depends on how many States ENet delivered.
    expect(states == flood_quota && flood_refused >= 1 && flood_refused <= sent - flood_quota,
           "one client's States are held to its quota");
    expect(hellos == 0 && byes == 1 && discs == 1 && post_flood.dropped_control == 0,
           "after the flood: Bye and Disconnect arrive, no control event lost");

    // One client's flood cannot crowd out another client's join: Client A floods States and repeats Byes while the game
    // does not drain; client B then connects, sends its Hello and leaves. B's Connect, Hello and Disconnect all arrive,
    // B is not kicked, and A's States are held to its quota.
    {
        constexpr size_t kQuota = (1024 - 128) / kMaxClients;  // HostCore's per-slot State quota
        TestClient x;
        x.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        x.peer = enet_host_connect(x.host, &addr, kChannelCount, 0);
        x.ready();
        x.send(buf, enc(h, buf), kChannelReliable);  // A's Hello: the game hears of A with it
        ev = collect(core, x, 2, 2000);
        expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect && ev[1].kind == HostEvent::Message,
               "flooding client A connects");
        const uint8_t xslot = ev.empty() ? 0 : ev[0].slot;
        core.set_welcomed(xslot, ev.empty() ? 0 : ev[0].gen, true);
        ByeMsg xb{};
        xb.client_id = static_cast<uint16_t>(xslot + 1);
        const HostCounters pre = core.counters();
        uint32_t xs = 100000;
        for (int round = 0; round < 40; ++round) {  // 800 States
            for (int k = 0; k < 20; ++k) {
                StateMsg fs = good_state(++xs, 100.5);
                fs.client_id = xb.client_id;
                x.send(buf, enc(fs, buf), kChannelUnreliable);
            }
            x.idle(5);
        }
        for (int k = 0; k < 500; ++k) {  // and 500 Byes on the reliable channel
            x.send(buf, enc(xb, buf), kChannelReliable);
            if (k % 25 == 0) x.idle(2);
        }
        x.idle(200);
        const HostCounters mid = core.counters();

        TestClient y;
        y.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        y.peer = enet_host_connect(y.host, &addr, kChannelCount, 0);
        for (int i = 0; i < 2000 && y.challenges == 0; ++i) {  // connected, and answered the password challenge
            x.service(0);
            y.service(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        y.send(buf, enc(h, buf), kChannelReliable);  // B's Hello
        for (int i = 0; i < 200; ++i) {
            x.service(0);
            y.service(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const bool y_kicked = y.disconnected;
        enet_peer_disconnect(y.peer, 0);
        enet_peer_disconnect(x.peer, 0);
        for (int i = 0; i < 300; ++i) {
            x.service(0);
            y.service(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        size_t connects = 0, disconnects = 0, a_states = 0, bye_count = 0, hello_count = 0;
        for (;;) {
            HostEvent e4[64];
            const size_t n = core.poll(e4, 64);
            if (n == 0) break;
            for (size_t i = 0; i < n; ++i) {
                if (e4[i].kind == HostEvent::Connect) ++connects;
                if (e4[i].kind == HostEvent::Disconnect) ++disconnects;
                if (e4[i].kind != HostEvent::Message) continue;
                MsgType t{};
                peek_type(e4[i].data, e4[i].len, t);
                if (t == MsgType::State && e4[i].slot == xslot) ++a_states;
                if (t == MsgType::Bye) ++bye_count;
                if (t == MsgType::Hello) ++hello_count;
            }
        }
        const HostCounters post = core.counters();
        tprintf("  flood: A's States queued %zu (quota %zu), refused over quota %u; Bye %zu; B: Connect %zu, "
                    "Hello %zu, kicked %d; Disconnects %zu; wrong-phase drops %u; control lost %u\n",
                    a_states, kQuota, mid.dropped_quota[xslot] - pre.dropped_quota[xslot], bye_count, connects, hello_count,
                    y_kicked ? 1 : 0, disconnects, mid.dropped_state - pre.dropped_state, post.dropped_control);
        const size_t a_refused = mid.dropped_quota[xslot] - pre.dropped_quota[xslot];
        expect(a_states == kQuota && a_refused >= 1 && a_refused <= 800 - kQuota,
               "A's States are held to its quota, and the rest are counted as refused for A's slot");
        expect(connects == 1 && hello_count == 1 && !y_kicked, "B's Connect and Hello arrive and B is not kicked");
        expect(bye_count == 1 && mid.dropped_state - pre.dropped_state == 499 && disconnects == 2 && post.dropped_control == 0,
               "one Bye queued, 499 repeats dropped, both Disconnects arrive, no control event lost");
    }

    // Silence: a client that is serviced (so ENet itself is happy) but sends no application packets is dropped by
    // the core after 5 s, with reason 1.
    TestClient d;
    d.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    d.peer = enet_host_connect(d.host, &addr, kChannelCount, 0);
    d.ready();
    d.send(buf, enc(h, buf), kChannelReliable);  // the game hears of a connection with its Hello
    ev = collect(core, d, 2, 2000);
    expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect, "third client connects (slot reused)");
    if (ev.size() == 2) core.set_welcomed(ev[0].slot, ev[0].gen, true);  // welcomed: the plain quiet timer applies
    tprintf("  waiting for the 5 s silence timeout...\n");
    const auto t0 = std::chrono::steady_clock::now();  // timed from the events collected just above
    std::vector<HostEvent> gone;
    double max_poll_gap = 0;
    auto prev_poll = t0;
    for (int i = 0; i < 14000 && gone.empty(); ++i) {
        const auto tnow = std::chrono::steady_clock::now();
        max_poll_gap = std::fmax(max_poll_gap, std::chrono::duration<double>(tnow - prev_poll).count());
        prev_poll = tnow;
        d.service(0);
        HostEvent e2[4];
        const size_t n = core.poll(e2, 4);
        gone.insert(gone.end(), e2, e2 + n);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    tprintf("  Disconnect after %.1f s, reason %d\n", secs, gone.empty() ? -1 : gone[0].reason);
    note("silence timeout: %.2f s (bound 4.5..12), reason %d (want 1), %zu events, longest gap between polls %.0f ms, host port %u, "
         "client port %u", secs, gone.empty() ? -1 : gone[0].reason, gone.size(), max_poll_gap * 1000.0, core.port(),
         local_port(d.host));
    expect(!gone.empty() && gone[0].kind == HostEvent::Disconnect && gone[0].reason == 1 && secs >= 4.5 && secs < 12.0,
           "a silent client times out after about 5 s, by the core's timer (reason 1)");

    core.stop(false);
    expect(core.state() == HostCore::State::Idle, "stopped cleanly");
}

}  // namespace

namespace bot = LazyWorks::SF2Patch::bot;
namespace perf = LazyWorks::SF2Patch::perf;

void bot_flight_tests() {
    tprintf("bot flight scripts\n");
    const double spawn[3] = {500.0, -300.0, 1200.0};
    const double g = bot::kG, V = bot::kSpeed;

    {  // straight: nothing changes but the position
        bot::Flight f;
        f.start(bot::Script::Straight, spawn, 3.1, 0.0);
        f.advance_to(10.0);
        const auto s = f.sample();
        const double dist = std::hypot(s.pos[0] - spawn[0], s.pos[1] - spawn[1]);
        expect(std::fabs(dist - 2200.0) < 1e-6 && s.pos[2] == spawn[2] && s.ang[2] == 0.0f && s.rates[1] == 0.0f,
               "straight: 2200 m in 10 s, level, no turn");
        expect(std::fabs(s.vel[0] - static_cast<float>(V * std::sin(3.1))) < 1e-3 && s.vel[1] < 0,
               "straight: velocity follows the heading (3.1 rad is almost due south)");
    }
    {  // orbit: constant 3 g turn, right
        bot::Flight f;
        f.start(bot::Script::Orbit, spawn, 3.1, 0.0);
        f.advance_to(1.0);
        auto s = f.sample();
        const double bank = std::acos(1.0 / 3.0), w = g * std::tan(bank) / V, R = V / w;
        expect(std::fabs(s.ang[2] - bank) < 1e-5 && std::fabs(s.rates[1] - w) < 1e-5 && s.rates[1] > 0,
               "orbit: bank acos(1/3), turn rate g*tan(bank)/V, right turn positive");
        const double h = s.ang[1];
        const double cx = s.pos[0] + R * std::cos(h), cy = s.pos[1] - R * std::sin(h);  // centre is to the right
        double worst = 0, max_ang = 0;
        for (double t = 1.0; t < 40.0; t += 0.0137) {
            f.advance_to(t);
            s = f.sample();
            worst = std::fmax(worst, std::fabs(std::hypot(s.pos[0] - cx, s.pos[1] - cy) - R));
            max_ang = std::fmax(max_ang, std::fabs(s.ang[1]));
            if (std::fabs(std::hypot(s.vel[0], s.vel[1]) - V) > 1e-3) worst = 1e9;
        }
        tprintf("    radius %.0f m, worst deviation from the circle over 39 s: %.4f m\n", R, worst);
        expect(worst < 0.5, "orbit: the path is a circle of radius V/w, and the speed stays 220 m/s");
        expect(max_ang <= bot::kPi, "orbit: heading stays in (-pi, pi] across the wrap");
    }
    {  // breaks: alternating direction every 8 s, roll at 180 deg/s
        bot::Flight f;
        f.start(bot::Script::Breaks, spawn, 0.0, 0.0);
        const double bank6 = std::acos(1.0 / 6.0);
        bool alt = true, rate_ok = true;
        double max_roll_rate = 0, prev_hdg = 0;
        double seg_dh[5] = {};
        for (double t = 0.01; t <= 40.0; t += 0.01) {
            f.advance_to(t);
            const auto s = f.sample();
            max_roll_rate = std::fmax(max_roll_rate, std::fabs(static_cast<double>(s.rates[2])));
            rate_ok = rate_ok && std::fabs(s.rates[1] - g * std::tan(s.ang[2]) / V) < 1e-4;
            double dh = s.ang[1] - prev_hdg;
            if (dh > bot::kPi) dh -= 2 * bot::kPi;
            if (dh < -bot::kPi) dh += 2 * bot::kPi;
            prev_hdg = s.ang[1];
            const int seg = static_cast<int>(std::floor((t - 0.005) / bot::kBreakPeriod));
            if (seg >= 0 && seg < 5) seg_dh[seg] += dh;
            const double ph = std::fmod(t, bot::kBreakPeriod);
            if (ph > 3.9 && ph < 4.1) {
                const double want = (seg % 2 == 0 ? 1.0 : -1.0) * bank6;
                if (std::fabs(s.ang[2] - want) > 1e-4) alt = false;
            }
        }
        tprintf("    heading change per 8 s segment (rad): %.2f %.2f %.2f %.2f %.2f, max roll rate %.3f rad/s\n",
                    seg_dh[0], seg_dh[1], seg_dh[2], seg_dh[3], seg_dh[4], max_roll_rate);
        expect(alt, "breaks: bank is +acos(1/6), -acos(1/6), +, -, + in successive 8 s segments");
        expect(seg_dh[0] > 1.5 && seg_dh[1] < -1.5 && seg_dh[2] > 1.5 && seg_dh[3] < -1.5 && seg_dh[4] > 1.5,
               "breaks: the heading turns right, left, right, left, right");
        expect(max_roll_rate <= bot::kRollRate + 1e-3 && max_roll_rate > 0.9 * bot::kRollRate,
               "breaks: roll rate is limited to 180 deg/s, and reaches it");
        expect(rate_ok, "breaks: the heading rate is g*tan(bank)/V all the time (coordinated)");
    }
    {  // climb: 30 deg for 10 s, then level
        bot::Flight f;
        f.start(bot::Script::Climb, spawn, 0.0, 5.0);
        f.advance_to(5.0 + 5.0);
        auto s = f.sample();
        expect(std::fabs(s.ang[0] - bot::kClimbPitch) < 1e-5 && std::fabs(s.vel[2] - V * std::sin(bot::kClimbPitch)) < 1e-3,
               "climb: 30 degrees nose-up, vz = V sin(30 deg)");
        f.advance_to(5.0 + 12.0);
        s = f.sample();
        const double gain = s.pos[2] - spawn[2];
        tprintf("    altitude gained %.0f m\n", gain);
        expect(std::fabs(s.ang[0]) < 1e-6 && std::fabs(s.vel[2]) < 1e-3 && gain > 900 && gain < 1200,
               "climb: level again after 10 s, having gained about 1000 m");
    }
}

void bot_clock_tests() {
    tprintf("bot clock sync\n");
    {
        bot::ClockSync c;
        expect(!c.on_pong(1.0, 1.1, 50.0) && c.pongs() == 0, "a Pong before the Welcome is ignored");
        c.on_welcome(10.0, 100.0, 0.01);
        expect(std::fabs(c.now(10.0) - 100.01) < 1e-9, "the Welcome seeds the offset (host time + half the RTT)");
        expect(!c.on_pong(10.0, 9.0, 100.0), "a Pong that arrives before it was sent is ignored");
    }
    {  // windowed lowest RTT
        bot::ClockSync c;
        c.on_welcome(10.0, 100.0, 0.0);
        double wall = 10.0;
        auto pong = [&](double rtt, double off_error) {  // the host time is the true one plus an RTT-asymmetry error
            wall += 0.25;
            c.on_pong(wall - rtt, wall, (wall - 0.5 * rtt) + 90.0 + off_error);
        };
        pong(0.050, 0.020);
        pong(0.004, 0.001);  // the best sample
        for (int i = 0; i < 10; ++i) pong(0.040, 0.015);
        expect(std::fabs(c.best_rtt() - 0.004) < 1e-9 && std::fabs(c.offset() - (90.0 + 0.001)) < 1e-6,
               "the offset comes from the lowest-RTT sample in the window");
        for (int i = 0; i < 32; ++i) pong(0.040, 0.015);
        expect(std::fabs(c.best_rtt() - 0.040) < 1e-9 && std::fabs(c.offset() - (90.0 + 0.015)) < 1e-6,
               "the lucky sample leaves the window after 32 Pongs, it does not stick");
    }
    {  // freeze and resume
        bot::ClockSync c;
        c.on_welcome(10.0, 100.0, 0.0);
        double wall = 10.0, host = 100.0;
        auto pong = [&](bool advance) {
            wall += 0.25;
            if (advance) host += 0.25;
            c.on_pong(wall - 0.002, wall, host);
        };
        pong(true);
        pong(true);
        expect(!c.frozen() && c.resets() == 0, "a running host is not frozen");
        const double before = host;
        pong(false);
        expect(c.frozen() && c.on_hold(wall), "a Pong with no host advance while wall time passed freezes the clock");
        expect(std::fabs(c.now(wall + 5.0) - before) < 1e-9, "the frozen clock does not extrapolate");
        pong(false);
        pong(false);
        expect(c.frozen(), "it stays frozen");
        pong(true);
        expect(!c.frozen() && c.resets() == 1, "host time advancing again resumes it, with the window cleared");
        expect(std::fabs(c.now(wall) - host) < 0.01, "after the resume the clock matches the host again");
    }
    {  // a pause shorter than a ping interval shows up as an offset jump: reset, no hold needed
        bot::ClockSync c;
        c.on_welcome(10.0, 100.0, 0.0);
        double wall = 10.0;
        for (int i = 0; i < 4; ++i) {
            wall += 0.25;
            c.on_pong(wall - 0.002, wall, wall - 0.001 + 90.0);
        }
        wall += 0.25;
        c.on_pong(wall - 0.002, wall, wall - 0.001 + 90.0 - 0.8);  // the host lost 0.8 s
        expect(c.resets() == 1 && std::fabs(c.offset() - (90.0 - 0.8)) < 1e-6, "an offset jump resets the window");
    }
    {  // silence: no Pong for 3 s holds, too
        bot::ClockSync c;
        c.on_welcome(10.0, 100.0, 0.0);
        c.on_pong(10.25 - 0.002, 10.25, 100.25);
        expect(!c.on_hold(12.0) && c.on_hold(13.5), "no Pong for 3 s puts the sender on hold");
    }
    {  // silence from the start: no Pong ever, the Welcome's clock goes stale, too
        bot::ClockSync c;
        c.on_welcome(10.0, 100.0, 0.0);
        expect(!c.on_hold(12.0) && c.on_hold(13.5), "no Pong since the Welcome for 3 s puts the sender on hold");
    }
}

// A synthetic network between a client and a host whose game clock runs at `rate` of wall time (and can freeze).
// Pings leave every 0.25 s; delays are one-way constants plus uniform jitter from a fixed-seed generator.
struct ClockNet {
    double rate = 1.0, base = 500.0;
    double up = 0.15, down = 0.15, jitter = 0.010;
    double freeze_at = 1e9, freeze_len = 0.0;
    uint32_t seed = 12345;
    double rnd() {  // uniform in (-1, 1)
        seed = seed * 1664525u + 1013904223u;
        return (static_cast<double>(seed >> 8) / 8388608.0) - 1.0;
    }
    double host(double w) const {
        if (w <= freeze_at) return base + rate * w;
        if (w < freeze_at + freeze_len) return base + rate * freeze_at;
        return base + rate * (w - freeze_len);
    }
    struct Flight {
        double send, rx, host;
    };
    Flight ping(double send) {
        const double u = up + jitter * rnd(), d = down + jitter * rnd();
        return {send, send + u + d, host(send + u)};
    }
};

// Runs the client over the model from wall 10 (the Welcome) to `end` in 10 ms steps, delivering Pongs as they arrive,
// and calls on_step(wall) each step.
template <class F>
void run_clock(ClockNet& n, ClockSync& c, double end, F on_step) {
    c.on_welcome(10.0, n.host(10.0 - n.down), 0.5 * (n.up + n.down));
    std::vector<ClockNet::Flight> pending;
    double next_ping = 10.0;
    for (int i = 0; 10.0 + i * 0.01 <= end; ++i) {
        const double w = 10.0 + i * 0.01;
        if (w >= next_ping - 1e-9) {
            pending.push_back(n.ping(next_ping));
            next_ping += 0.25;
        }
        for (size_t k = 0; k < pending.size();) {
            if (pending[k].rx <= w) {
                c.on_pong(pending[k].send, pending[k].rx, pending[k].host);
                pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(k));
            } else {
                ++k;
            }
        }
        on_step(w);
    }
}

void clock_sync_tests() {
    tprintf("shared clock (synthetic network)\n");
    {  // symmetric 150 ms one way, +-10 ms jitter
        ClockNet n;
        ClockSync c;
        double worst = 0;
        run_clock(n, c, 26.0, [&](double w) {
            if (w >= 10.0 + 8.0) worst = (std::max)(worst, std::fabs(c.now(w) - n.host(w)));
        });
        tprintf("    symmetric: worst offset error from 8 s on %.2f ms\n", worst * 1e3);
        expect(worst < 0.010, "symmetric 150 ms +-10 ms: the offset error stays under 10 ms from 8 s on (the window is full), over 8 s");
    }
    {  // asymmetric 150 ms up, 0 down: half the asymmetry is the limit
        ClockNet n;
        n.up = 0.15;
        n.down = 0.0;
        ClockSync c;
        double lo = 1e9, hi = -1e9;
        run_clock(n, c, 14.0, [&](double w) {
            if (w >= 10.0 + 4.0) {
                const double e = c.now(w) - n.host(w);
                lo = (std::min)(lo, e);
                hi = (std::max)(hi, e);
            }
        });
        tprintf("    asymmetric 150/0: error %.1f..%.1f ms\n", lo * 1e3, hi * 1e3);
        expect(lo > 0.070 && hi < 0.080, "asymmetric 150/0 ms: the error is 75 ms +-5 ms (the limit of the method)");
    }
    for (double rate : {0.99, 1.01}) {  // a host clock that runs slow or fast
        ClockNet n;
        n.rate = rate;
        ClockSync c;
        double worst = 0;
        run_clock(n, c, 26.0, [&](double w) {
            if (w >= 10.0 + 8.0) worst = (std::max)(worst, std::fabs(c.now(w) - n.host(w)));
        });
        tprintf("    host clock at %.2f of wall: worst error over 8 s %.2f ms, skew %.4f\n", rate, worst * 1e3,
                    c.skew());
        expect(worst < 0.010, "with 1 % skew (+-10 ms jitter) the prediction error stays under 10 ms over 8 s");
        expect(std::fabs(c.skew() - (rate - 1.0)) < 0.002, "the fitted skew matches the host's rate");
    }
    {  // the skew is clamped to +-2 %
        ClockNet n;
        n.rate = 1.05;
        ClockSync c;
        run_clock(n, c, 18.0, [&](double) {});
        expect(std::fabs(c.skew()) <= ClockSync::kMaxSkew + 1e-12, "the skew is clamped to +-2 %");
    }
    {  // HostClock: monotonic, and a 50 ms correction closes in about 1 s of wall time without a step
        ClockSync c;
        HostClock h;
        c.on_welcome(10.0, 100.0, 0.0);  // now(w) = w + 90
        double wall = 10.0, prev = h.read(wall, c), max_step = 0, closed_at = -1, sent = -1;
        bool backwards = false;
        for (int i = 1; i <= 400; ++i) {
            wall = 10.0 + i * 0.01;
            if (i == 100) {  // a Pong that moves the estimate by +50 ms (no reset: under kJump)
                c.on_pong(wall - 0.002, wall, wall - 0.001 + 90.0 + 0.05);
                sent = wall;
            }
            const double v = h.read(wall, c);
            if (v < prev) backwards = true;
            max_step = (std::max)(max_step, v - prev - 0.01);
            prev = v;
            if (sent > 0 && closed_at < 0 && std::fabs(v - c.now(wall)) < 1e-4) closed_at = wall - sent;
        }
        tprintf("    slew: 50 ms closed in %.2f s, largest step beyond the elapsed time %.2f ms\n", closed_at,
                    max_step * 1e3);
        expect(!backwards, "HostClock never goes backwards");
        expect(closed_at > 0.9 && closed_at < 1.1, "a 50 ms correction closes in about 1 s of wall time");
        expect(max_step < 0.01 * 0.05 + 1e-9, "the slew adds at most 5 % of the elapsed time per read (no step)");
    }
    {  // a 1 s freeze holds, and the resume resets
        ClockNet n;
        n.freeze_at = 16.0;
        n.freeze_len = 1.0;
        ClockSync c;
        HostClock h;
        double prev = 0, held_value = 0, worst_after = 0;
        bool backwards = false, held_seen = false, held_const = true, resumed = false, hold_flags = true;
        run_clock(n, c, 24.0, [&](double w) {
            const double v = h.read(w, c);
            if (c.frozen()) {
                if (!held_seen) held_value = v;
                else if (v != held_value) held_const = false;
                held_seen = true;
                if (!(h.held() && c.on_hold(w))) hold_flags = false;
            } else if (held_seen) {
                resumed = true;
                if (w > 19.0) worst_after = (std::max)(worst_after, std::fabs(v - n.host(w)));
            }
            if (!held_seen && prev != 0 && v < prev) backwards = true;
            prev = v;
        });
        tprintf("    freeze: resets %d, worst error from 2 s after the resume %.2f ms\n", c.resets(),
                    worst_after * 1e3);
        expect(held_seen && held_const && hold_flags && !backwards, "a freeze holds the clock still, and the sender on hold");
        expect(resumed && c.resets() == 1 && !h.held(), "the resume resets the window, once");
        expect(worst_after < 0.010, "after the resume the clock matches the host again");
    }
}

struct BotSession {
    bot::BotResult res;
    std::vector<StateMsg> states;
    std::vector<double> host_at_rx;
    HostCounters counters;
    bool got_hello = false, got_bye = false;
    uint8_t bye_reason = 255;
    double wall = 0, first_state_at = -1, max_rx_gap = 0, max_loop_gap = 0;  // wall seconds / worst stall seen
    uint16_t port = 0;
};

// Runs the bot on its own thread against a HostCore, and plays the game thread: publishes a host clock, answers
// Hello with Welcome, and collects what the host would hand to the game. pause_at/pause_len freeze the host clock
// for a while, as a paused game does.
BotSession run_bot_session(bot::Script script, double rate, double duration, double pause_at, double pause_len,
                           double loss, bool drop = false, double jitter_ms = 0.0) {
    BotSession out;
    HostCore core;
    core.start("127.0.0.1", 0, [](const char* l) { tprintf("    [core] %s\n", l); }, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (core.state() != HostCore::State::Running) {
        expect(false, "host core running");
        return out;
    }
    using Clk = std::chrono::steady_clock;
    const auto start = Clk::now();
    auto secs = [&] { return std::chrono::duration<double>(Clk::now() - start).count(); };
    double host_time = 1000.0, last = 0;
    core.set_host_time(host_time);

    bot::BotConfig cfg;
    cfg.password = kTestPassword;
    cfg.host = "127.0.0.1:" + std::to_string(core.port());
    cfg.script = script;
    cfg.rate = rate;
    cfg.duration = duration;
    cfg.loss_pct = loss;
    cfg.jitter_ms = jitter_ms;
    cfg.drop = drop;
    cfg.callsign = "BOTTEST";
    cfg.log = [](const char* l) { tprintf("    [bot] %s\n", l); };
    std::atomic<bool> done{false};
    std::thread th([&] {
        out.res = bot::run_bot(cfg);
        done = true;
    });

    const double spawn[3] = {500.0, -300.0, 1200.0};
    double finished_at = 0;
    double first_state_at = -1;  // the pause is scheduled from the first State received, not from the test start
    double prev_loop = secs(), prev_rx = -1;
    while (finished_at == 0 || secs() - finished_at < 0.4) {
        const double now = secs();
        out.max_loop_gap = std::fmax(out.max_loop_gap, now - prev_loop);
        prev_loop = now;
        const bool paused = pause_len > 0 && first_state_at >= 0 && now - first_state_at >= pause_at &&
                            now - first_state_at < pause_at + pause_len;
        if (!paused) host_time += now - last;
        last = now;
        core.set_host_time(host_time);
        HostEvent ev[16];
        const size_t n = core.poll(ev, 16);
        for (size_t i = 0; i < n; ++i) {
            const HostEvent& e = ev[i];
            if (e.kind != HostEvent::Message) continue;
            if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::JetFrame)) {  // the bot's jet (v9)
                JetFrame f{};
                if (decode(e.data, e.len, f) != Status::Ok) continue;
                if (first_state_at < 0) first_state_at = now;
                if (prev_rx >= 0) out.max_rx_gap = std::fmax(out.max_rx_gap, now - prev_rx);
                prev_rx = now;
                out.states.push_back(state_from_frame(f, f.seq, host_time));
                out.host_at_rx.push_back(host_time);
                continue;
            }
            MsgType t{};
            if (peek_type(e.data, e.len, t) != Status::Ok) continue;
            if (t == MsgType::Hello) {
                out.got_hello = true;
                core.set_welcomed(e.slot, e.gen, true);
                WelcomeMsg w{};
                w.client_id = static_cast<uint16_t>(e.slot + 1);
                for (int k = 0; k < 3; ++k) w.spawn_pos[k] = spawn[k];
                w.spawn_heading = 0.5f;
                w.host_game_time = host_time;
                uint8_t b[64];
                core.send(e.slot, e.gen, b, encode(w, b, sizeof(b)), kChannelReliable, true);
            } else if (t == MsgType::State) {
                StateMsg s{};
                if (decode(e.data, e.len, s) == Status::Ok) {
                    if (first_state_at < 0) first_state_at = now;
                    out.states.push_back(s);
                    out.host_at_rx.push_back(host_time);
                }
            } else if (t == MsgType::Bye) {
                ByeMsg b{};
                if (decode(e.data, e.len, b) == Status::Ok) {
                    out.got_bye = true;
                    out.bye_reason = b.reason;
                }
            }
        }
        if (done && finished_at == 0) finished_at = secs();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    th.join();
    out.counters = core.counters();
    out.wall = secs();
    out.first_state_at = first_state_at;
    out.port = core.port();
    core.stop(false);
    return out;
}

// A session is "clean" when the bot never reset its clock and held at most the one slot it always holds at take-off
// (the first tick has no host time ahead of the flight clock yet): only then is the sent rate exact.
bool session_clean(const BotSession& r) { return r.res.held_ticks <= 1 && r.res.clock_resets == 0; }

// Runs a session that is expected to be clean, and retries it up to 3 times when a scheduling hiccup on a loaded
// machine made the bot hold or reset its clock (the result of the last attempt is what gets checked).
template <class... A>
BotSession run_clean_session(A... args) {
    BotSession r;
    for (int attempt = 1; attempt <= 3; ++attempt) {
        r = run_bot_session(args...);
        if (session_clean(r)) break;
        tprintf("    (attempt %d held %u slots and reset the clock %d times: %s)\n", attempt, r.res.held_ticks,
                    r.res.clock_resets, attempt < 3 ? "retrying" : "giving up");
    }
    return r;
}

void check_session(const BotSession& r, double rate, double lo_seconds, double hi_seconds, const char* label) {
    char what[160];
    tprintf("  session: %s\n", label);
    note("session %s: wall %.2f s, first State at %.2f s, host port %u, %zu States (sent %u, wanted %.0f..%.0f), max gap between "
         "States %.0f ms, max host-loop gap %.0f ms, held %u, clock resets %d",
         label, r.wall, r.first_state_at, r.port, r.states.size(), r.res.sent, rate * lo_seconds, rate * hi_seconds + 1,
         r.max_rx_gap * 1000.0, r.max_loop_gap * 1000.0, r.res.held_ticks, r.res.clock_resets);
    tprintf("    bot: %u made, %u sent, %u lost, %u held slots, %u Pongs, %d clock resets; host got %zu States\n",
                r.res.generated, r.res.sent, r.res.lost, r.res.held_ticks, r.res.pongs, r.res.clock_resets, r.states.size());
    expect(r.got_hello && r.res.code == 0 && r.res.client_id == 1, "Hello sent, Welcome received, bot exited 0");
    // Loopback loses nothing: what the bot handed to ENet is what the host got.
    std::snprintf(what, sizeof(what), "every State the bot sent arrived: sent %u, got %zu", r.res.sent, r.states.size());
    expect(r.states.size() == r.res.sent, what);
    std::snprintf(what, sizeof(what), "States arrive at the requested rate: %.0f..%.0f expected, got %zu", rate * lo_seconds,
                  rate * hi_seconds, r.states.size());
    expect(static_cast<double>(r.states.size()) >= rate * lo_seconds &&
               static_cast<double>(r.states.size()) <= rate * hi_seconds + 1,
           what);
    expect(r.counters.dropped_range == 0 && r.counters.dropped_format == 0 && r.counters.dropped_state == 0 &&
               r.counters.dropped_queue == 0,
           "the host dropped nothing: zero range, format, phase or queue drops");
    // Between consecutive States the position change must match the mean velocity times dt.
    double worst = 0, worst_dt = 0, max_ahead = -1e9, vmax = 0;
    bool mono = true, headings_ok = true;
    for (size_t i = 0; i < r.states.size(); ++i) {
        const StateMsg& s = r.states[i];
        max_ahead = std::fmax(max_ahead, s.game_time - r.host_at_rx[i]);
        if (std::fabs(static_cast<double>(s.ang[1])) > bot::kPi + 1e-4) headings_ok = false;
        if (i == 0) continue;
        const StateMsg& p = r.states[i - 1];
        const double dt = s.game_time - p.game_time;
        if (!(dt > 0)) mono = false;
        if (dt > 0.25) continue;  // across a hold the path is still exact, but the trapezoid is coarser
        vmax = std::fmax(vmax, std::hypot(std::hypot(s.vel[0], s.vel[1]), s.vel[2]));
        for (int k = 0; k < 3; ++k) {
            const double e = std::fabs((s.pos[k] - p.pos[k]) - 0.5 * (static_cast<double>(s.vel[k]) + p.vel[k]) * dt);
            if (e > worst) {
                worst = e;
                worst_dt = dt;
            }
        }
    }
    note("session %s: worst |dpos - vel*dt| %.4f m (bound %.4f, dt %.3f s), max State stamp ahead of the host clock %.3f s "
         "(bound 0.6), strictly increasing %d",
         label, worst, 0.05 + 0.001 * vmax, worst_dt, max_ahead, mono ? 1 : 0);
    tprintf("    worst |dpos - mean(vel)*dt| %.4f m (dt %.3f s); no State was more than %.3f s ahead of the host clock\n",
                worst, worst_dt, max_ahead);
    // The stamps are whole milliseconds (JetFrame): dt is off by up to 1 ms, which at speed is vmax / 1000 of a metre.
    expect(worst < 0.05 + 0.001 * vmax, "consecutive States are consistent: |dpos - vel*dt| < 5 cm plus a millisecond at speed");
    expect(mono, "State game times strictly increase");
    expect(headings_ok, "headings stay in (-pi, pi]");
    expect(max_ahead < 0.6, "no State is stamped far beyond the host's game time");
}

void bot_loopback_tests() {
    bot_flight_tests();
    bot_clock_tests();
    clock_sync_tests();
    {  // warm-up: the first session after a build pays for cold caches and thread start-up; it is not measured
        const BotSession w = run_bot_session(bot::Script::Straight, 20.0, 0.3, 0, 0, 0);
        tprintf("  warm-up session: %zu States\n", w.states.size());
    }
    tprintf("bot against the host core (loopback)\n");
    {
        const BotSession r = run_clean_session(bot::Script::Breaks, 50.0, 3.0, 0.0, 0.0, 0.0);
        check_session(r, 50.0, 2.7, 3.2, "breaks, 50 Hz, 3 s");
        expect(r.got_bye && r.bye_reason == 0, "the host got Bye");
        bool coordinated = !r.states.empty();
        for (const StateMsg& s : r.states)
            if (s.ang[2] * s.rates[1] < 0) coordinated = false;
        expect(coordinated && !r.states.empty() && r.states.back().ang[2] > 1.0f && r.states.back().rates[1] > 0.2f,
               "received stream: roll right-wing-down with a positive heading rate in the first (right) break");
    }
    {
        // The host clock freezes for 1 s, 1.5 s after the first State arrived. The bot notices within a ping interval, holds, and after the resume
        // waits until the host catches up with what it already sent. About 4 s - 1 s - 0.7 s of flying at 30 Hz, less 10% loss.
        const BotSession r = run_bot_session(bot::Script::Orbit, 30.0, 4.0, 1.5, 1.0, 10.0);
        check_session(r, 30.0, 1.0, 3.1, "orbit, 30 Hz, 10% loss, host paused for 1 s");
        expect(r.res.lost > 0 && r.res.held_ticks > 0 && r.res.clock_resets >= 1,
               "the bot lost some States on purpose, held during the pause, and re-synced after it");
    }
    {
        const BotSession r = run_clean_session(bot::Script::Straight, 20.0, 1.0, 0.0, 0.0, 0.0, true);
        check_session(r, 20.0, 0.8, 1.2, "straight, 20 Hz, --drop");
        expect(!r.got_bye, "with --drop the bot leaves without a Bye");
    }
    {
        // Jitter holds States back; every one must have been handed to ENet before the Bye (none left in the queue).
        const BotSession r = run_bot_session(bot::Script::Straight, 20.0, 1.0, 0, 0, 0, false, 400.0);
        expect(r.got_bye && r.res.generated > 0 && r.res.sent == r.res.generated - r.res.lost,
               "jitter: the delayed States are flushed before the Bye");
    }
    {  // argument checks that return before any network use
        auto code = [](double rate, double dur, double loss, double jit, const char* host) {
            bot::BotConfig c;
            c.password = kTestPassword;
            c.rate = rate;
            c.duration = dur;
            c.loss_pct = loss;
            c.jitter_ms = jit;
            c.host = host;
            return bot::run_bot(c).code;
        };
        const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
        expect(code(30, 5, 0, 0, "127.0.0.1:7777abc") == 1 && code(30, 5, 0, 0, "127.0.0.1:") == 1 &&
                   code(nan, 5, 0, 0, "127.0.0.1:7777") == 1 && code(30, inf, 0, 0, "127.0.0.1:7777") == 1 &&
                   code(30, 5, nan, 0, "127.0.0.1:7777") == 1 && code(30, 5, 0, inf, "127.0.0.1:7777") == 1,
               "the bot rejects non-finite numbers and a port with trailing characters");
    }
    {  // hosts that go quiet: no listener (code 3 at 4 s), a connected host without a Welcome (code 3 after the bot's
       // welcome_wait, 15 s here), a Welcome then silence (code 4 at 4 s), and the real core, which keeps a client that
       // waits for its Welcome (code 3: the bot gives up first)
        using Clk = std::chrono::steady_clock;
        struct Run {
            int code = -1;
            double secs = 0;
            bool welcomed = false;
        };
        auto timed = [](const std::string& host) {
            bot::BotConfig c;
            c.password = kTestPassword;
            c.host = host;
            c.duration = 20.0;
            c.welcome_wait = 15.0;  // the game's 60 s would make these checks slow
            Run r;
            const auto t0 = Clk::now();
            r.code = bot::run_bot(c).code;
            r.secs = std::chrono::duration<double>(Clk::now() - t0).count();
            return r;
        };
        // A bare ENet server that never answers a Ping, and sends the Welcome to the first Hello only if asked to.
        auto raw_host = [&](bool send_welcome) {
            Run r;
            if (enet_initialize() != 0) return r;
            ENetAddress sa{};
            enet_address_set_host(&sa, "127.0.0.1");
            sa.port = 0;
            ENetHost* srv = enet_host_create(&sa, 2, kChannelCount, 0, 0);
            if (srv) {
                std::atomic<bool> done{false};
                Run res;
                AuthChallengeMsg ch{};
                SecureLink lk;
                const std::string host = "127.0.0.1:" + std::to_string(srv->address.port);
                std::thread th([&] {
                    res = timed(host);
                    done = true;
                });
                while (!done) {
                    ENetEvent ev;
                    while (enet_host_service(srv, &ev, 1) > 0) {
                        if (ev.type == ENET_EVENT_TYPE_CONNECT) {  // a v5 host challenges first and proves it on any answer
                            auth_challenge(test_key(), &ch);
                            uint8_t cb[sizeof(ch)];
                            ENetPacket* p = enet_packet_create(cb, encode(ch, cb, sizeof(cb)), ENET_PACKET_FLAG_RELIABLE);
                            if (p && enet_peer_send(ev.peer, kChannelReliable, p) != 0) enet_packet_destroy(p);
                            enet_host_flush(srv);
                        }
                        if (ev.type != ENET_EVENT_TYPE_RECEIVE) continue;
                        uint8_t ob[2048];
                        const uint8_t* pd = nullptr;
                        size_t pn = 0;
                        if (!open_packet(&lk, ev.channelID, ev.packet, ob, sizeof(ob), &pd, &pn)) {
                            enet_packet_destroy(ev.packet);
                            continue;
                        }
                        AuthAnswerMsg ans;
                        if (decode(pd, pn, ans) == Status::Ok) {
                            AuthProofMsg pr;
                            auth_host_proof(test_key(), ch.nonce, ans, &pr);
                            uint8_t pb[sizeof(pr)];
                            ENetPacket* p = enet_packet_create(pb, encode(pr, pb, sizeof(pb)), ENET_PACKET_FLAG_RELIABLE);
                            if (p && enet_peer_send(ev.peer, kChannelReliable, p) != 0) enet_packet_destroy(p);
                            enet_host_flush(srv);
                            TrafficKeys tk;
                            if (derive_traffic_keys(test_key(), ch.nonce, ans.client_nonce, &tk)) lk.start(tk.h2c, tk.c2h, true);
                        }
                        MsgType t{};
                        if (send_welcome && !res.welcomed && peek_type(pd, pn, t) == Status::Ok &&
                            t == MsgType::Hello) {
                            WelcomeMsg w{};
                            w.client_id = 1;
                            w.host_game_time = 1000.0;
                            uint8_t wb[64];
                            ENetPacket* p = make_packet(&lk, kChannelReliable, wb, encode(w, wb, sizeof(wb)), ENET_PACKET_FLAG_RELIABLE);
                            if (p && enet_peer_send(ev.peer, kChannelReliable, p) != 0) enet_packet_destroy(p);
                            enet_host_flush(srv);
                            r.welcomed = true;
                        }
                        enet_packet_destroy(ev.packet);
                    }
                }
                th.join();
                r.code = res.code;
                r.secs = res.secs;
                enet_host_destroy(srv);
            }
            enet_deinitialize();
            return r;
        };
        const Run none = timed("127.0.0.1:9");  // nothing listens there
        const Run no_welcome = raw_host(false);
        const Run silent = raw_host(true);
        Run kicked;
        {
            HostCore core;  // accepts the connection, but no game thread ever sends the Welcome
            core.start("127.0.0.1", 0, [](const char*) {}, test_key());
            for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (core.state() == HostCore::State::Running) kicked = timed("127.0.0.1:" + std::to_string(core.port()));
            core.stop(false);
        }
        tprintf("  quiet hosts: no listener %d/%.1f s; no Welcome %d/%.1f s; silent after Welcome %d/%.1f s; kicked by the core "
                    "%d/%.1f s\n",
                    none.code, none.secs, no_welcome.code, no_welcome.secs, silent.code, silent.secs, kicked.code, kicked.secs);
        note("quiet hosts (bounds in s): no listener %.2f (3.5..9), no Welcome %.2f (14..22), silent after Welcome %.2f (3.5..9, "
             "welcomed %d), kicked %.2f (14..22); run t=%.1f s", none.secs, no_welcome.secs, silent.secs, silent.welcomed ? 1 : 0,
             kicked.secs, run_seconds());
        expect(none.code == 3 && none.secs > 3.5 && none.secs < 9.0, "no answer to connect: exit code 3 after about 4 s");
        expect(no_welcome.code == 3 && no_welcome.secs > 14.0 && no_welcome.secs < 22.0,
               "connected but no Welcome: exit code 3 after about 15 s");
        expect(silent.welcomed && silent.code == 4 && silent.secs > 3.5 && silent.secs < 9.0,
               "host silent after the Welcome: exit code 4 after about 4 s");
        expect(kicked.code == 3 && kicked.secs > 14.0 && kicked.secs < 22.0,
               "the core keeps a client waiting for its Welcome (the host may be loading): the bot gives up after 15 s");
    }
    {
        const BotSession r = run_clean_session(bot::Script::Climb, 20.0, 1.0, 0.0, 0.0, 0.0);
        check_session(r, 20.0, 0.8, 1.2, "climb, 20 Hz, 1 s");
        expect(r.got_bye && !r.states.empty() && r.states.back().ang[0] > 0.3f && r.states.back().vel[2] > 50.0f,
               "climb: the stream pitches up and climbs");
    }
}

void stream_log(const char* line) { tprintf("    log: %s\n", line); }

std::vector<uint8_t> read_file(const std::wstring& path) {
    std::vector<uint8_t> out;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return out;
    uint8_t tmp[4096];
    size_t n;
    while ((n = std::fread(tmp, 1, sizeof(tmp), f)) > 0) out.insert(out.end(), tmp, tmp + n);
    std::fclose(f);
    return out;
}

std::wstring make_temp_dir() {
    wchar_t base[MAX_PATH];
    GetTempPathW(MAX_PATH, base);
    for (unsigned n = GetTickCount() ^ GetCurrentProcessId();; ++n) {
        wchar_t name[MAX_PATH];
        swprintf_s(name, L"%slzst_test_%08x", base, n);
        if (CreateDirectoryW(name, nullptr)) return name;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return L"";
    }
}

void remove_dir(const std::wstring& dir) {
    for (unsigned n = 1; n < 20; ++n) {
        wchar_t f[16];
        swprintf_s(f, L"stream_%03u.lzst", n);
        DeleteFileW((dir + L"\\" + f).c_str());
    }
    RemoveDirectoryW(dir.c_str());
}

StateMsg make_state(uint16_t id, uint32_t seq, double t) {
    StateMsg s{};
    s.client_id = id;
    s.seq = seq;
    s.game_time = t;
    s.pos[0] = 100.0 + seq;
    s.pos[2] = 1500.0;
    s.vel[1] = 200.0f;
    s.ang[1] = 0.5f;
    return s;
}

void stream_tests() {
    tprintf("stream format and writer\n");
    const std::wstring dir = make_temp_dir();
    expect(!dir.empty(), "temp dir");
    if (dir.empty()) return;

    // Write through the writer: every kind, with timestamps.
    auto w = std::make_unique<StreamWriter>();
    expect(w->open(dir.c_str(), 12.5, "Europe", stream_log), "open");
    expect(w->is_open(), "is_open");
    uint8_t buf[96];
    ClientJoinedPayload jp{};
    jp.client_id = 1;
    set_str(jp.callsign, "Bot");
    set_str(jp.aircraft, "F-4E");
    w->record(StreamKind::ClientJoined, 12.5, &jp, sizeof(jp));
    WelcomeMsg wm{};
    wm.client_id = 1;
    wm.host_game_time = 12.5;
    w->record(StreamKind::WelcomeSent, 12.5, buf, encode(wm, buf, sizeof(buf)));
    const int kStates = 3000;  // more than a flush buffer's worth, so the writer flushes more than once
    for (int i = 1; i <= kStates; ++i) {
        const StateMsg hs = make_state(0, static_cast<uint32_t>(i), 13.0 + 0.01 * i);
        w->record(StreamKind::HostState, 13.0 + 0.01 * i, buf, encode(hs, buf, sizeof(buf)));
        const StateMsg cs = make_state(1, static_cast<uint32_t>(i), 13.0 + 0.01 * i - 0.05);
        w->record(StreamKind::StateReceived, 13.0 + 0.01 * i, buf, encode(cs, buf, sizeof(buf)));
        if (i % 500 == 0) Sleep(30);  // let the writer keep up: nothing may be dropped
    }
    ByeMsg bm{};
    bm.client_id = 1;
    w->record(StreamKind::ByeReceived, 99.0, buf, encode(bm, buf, sizeof(buf)));
    ClientLeftPayload lp{1, static_cast<uint8_t>(LeaveReason::Left)};
    w->record(StreamKind::ClientLeft, 99.0, &lp, sizeof(lp));
    expect(w->dropped() == 0, "no records dropped");
    w->close(false);
    w.reset();  // the destructor waits for the writer thread (up to 1 s) and detaches it

    const std::vector<uint8_t> file = read_file(dir + L"\\stream_001.lzst");
    expect(file.size() > sizeof(StreamHeader), "stream_001.lzst written");

    StreamReader r(file.data(), file.size());
    StreamHeader h{};
    expect(r.read_header(h) == StreamStatus::Ok, "header parses");
    expect(std::memcmp(h.magic, "LZST", 4) == 0 && h.version == 1 && h.header_len == 48, "magic, version, header length");
    expect(h.start_game_time == 12.5 && std::strcmp(h.theatre, "Europe") == 0, "start time and theatre round-trip");
    int counts[8] = {};
    int bad = 0;
    bool times_ok = true, states_ok = true;
    double last_time = 0;
    StreamRecord rec;
    StreamStatus st;
    while ((st = r.next(rec)) == StreamStatus::Ok) {
        if (rec.kind < 8) ++counts[rec.kind];
        if (rec.time < last_time) times_ok = false;  // written in host-time order
        last_time = rec.time;
        if (rec.kind == 1 || rec.kind == 2) {
            StateMsg s{};
            if (decode(rec.payload, rec.payload_len, s) != Status::Ok) {
                ++bad;
            } else if (s.client_id != (rec.kind == 1 ? 1 : 0) || s.pos[0] != 100.0 + s.seq ||
                       std::fabs(rec.time - (13.0 + 0.01 * s.seq)) > 1e-9) {
                states_ok = false;
            }
        } else if (rec.kind == 3) {
            WelcomeMsg m{};
            if (decode(rec.payload, rec.payload_len, m) != Status::Ok || m.host_game_time != 12.5) ++bad;
        } else if (rec.kind == 4) {
            ByeMsg m{};
            if (decode(rec.payload, rec.payload_len, m) != Status::Ok || m.client_id != 1 || rec.time != 99.0) ++bad;
        } else if (rec.kind == 5) {
            ClientJoinedPayload p;
            if (rec.payload_len != sizeof(p)) {
                ++bad;
            } else {
                std::memcpy(&p, rec.payload, sizeof(p));
                if (p.client_id != 1 || std::strcmp(p.callsign, "Bot") != 0 || std::strcmp(p.aircraft, "F-4E") != 0) ++bad;
            }
        } else if (rec.kind == 6) {
            ClientLeftPayload p;
            if (rec.payload_len != sizeof(p)) {
                ++bad;
            } else {
                std::memcpy(&p, rec.payload, sizeof(p));
                if (p.client_id != 1 || p.reason != 0 || rec.time != 99.0) ++bad;
            }
        }
    }
    expect(st == StreamStatus::End, "the file ends at a record boundary");
    expect(counts[1] == kStates && counts[2] == kStates && counts[3] == 1 && counts[4] == 1 && counts[5] == 1 &&
               counts[6] == 1,
           "every kind round-trips with its count");
    expect(bad == 0 && states_ok, "payloads and timestamps round-trip");
    expect(times_ok, "timestamps are non-decreasing");

    // The next stream gets the next number, and a size cap stops it cleanly.
    {
        auto w2 = std::make_unique<StreamWriter>();
        expect(w2->open(dir.c_str(), 1.0, nullptr, stream_log, 1000), "second open (1000 byte cap)");
        for (int i = 1; i <= 100; ++i) {
            const StateMsg s = make_state(1, static_cast<uint32_t>(i), i);
            w2->record(StreamKind::StateReceived, i, buf, encode(s, buf, sizeof(buf)));
            if (i % 10 == 0) Sleep(30);
        }
        w2->close(false);
        w2.reset();
        const std::vector<uint8_t> f2 = read_file(dir + L"\\stream_002.lzst");
        expect(!f2.empty() && f2.size() <= 1000, "the cap holds");
        StreamReader r2(f2.data(), f2.size());
        StreamHeader h2{};
        int n = 0;
        StreamRecord rc;
        const bool ok2 = r2.read_header(h2) == StreamStatus::Ok && h2.theatre[0] == '\0';
        while (r2.next(rc) == StreamStatus::Ok) ++n;
        expect(ok2 && n > 0 && n < 100, "a capped file is still a valid stream with a prefix of the records");
    }

    // Reader defences, on the good file.
    {
        // Every truncation point near the start: the heap copy is exactly the prefix, so an over-read would be
        // a crash or garbage under a debugger; here we check that the statuses are right and only whole records come out.
        bool prefix_ok = true;
        for (size_t cut = 0; cut < 400 && cut < file.size(); ++cut) {
            std::vector<uint8_t> part(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(cut));
            StreamReader tr(part.data(), part.size());
            StreamHeader th{};
            const StreamStatus hs = tr.read_header(th);
            if (cut < sizeof(StreamHeader)) {
                if (hs != StreamStatus::Truncated) prefix_ok = false;
                continue;
            }
            if (hs != StreamStatus::Ok) {
                prefix_ok = false;
                continue;
            }
            StreamRecord tc;
            StreamStatus ts;
            while ((ts = tr.next(tc)) == StreamStatus::Ok) {
            }
            if (ts != StreamStatus::End && ts != StreamStatus::Truncated) prefix_ok = false;
        }
        expect(prefix_ok, "every truncation ends as Truncated or End");
    }
    {
        StreamHeader hh{};
        std::vector<uint8_t> bad_magic = file;
        bad_magic[0] = 'X';
        StreamReader a(bad_magic.data(), bad_magic.size());
        expect(a.read_header(hh) == StreamStatus::BadMagic, "bad magic rejected");
        std::vector<uint8_t> bad_ver = file;
        bad_ver[4] = 2;
        StreamReader b(bad_ver.data(), bad_ver.size());
        expect(b.read_header(hh) == StreamStatus::BadVersion, "bad version rejected");
        std::vector<uint8_t> bad_hlen = file;
        bad_hlen[6] = 8;
        StreamReader c(bad_hlen.data(), bad_hlen.size());
        expect(c.read_header(hh) == StreamStatus::BadHeader, "short header_len rejected");
        std::vector<uint8_t> big_hlen(file.begin(), file.begin() + 100);
        big_hlen[6] = 0xff;
        big_hlen[7] = 0xff;
        StreamReader d(big_hlen.data(), big_hlen.size());  // 0xffff claimed, 100 bytes present
        expect(d.read_header(hh) == StreamStatus::Truncated, "header_len beyond the data is Truncated, not an over-read");

        // A record length that is too small, too large or wild stops the reader, and it stays stopped.
        const uint32_t lens[] = {0, 8, kStreamRecordMax + 1, 0x7fffffffu, 0xffffffffu};
        bool all_bad = true, sticky = true;
        for (const uint32_t len : lens) {
            std::vector<uint8_t> f = file;
            std::memcpy(&f[sizeof(StreamHeader)], &len, 4);
            StreamReader e(f.data(), f.size());
            StreamHeader eh{};
            StreamRecord er;
            if (e.read_header(eh) != StreamStatus::Ok || e.next(er) != StreamStatus::BadLength) all_bad = false;
            if (e.next(er) != StreamStatus::BadLength) sticky = false;
        }
        expect(all_bad, "record lengths below 9 and above 105 are rejected");
        expect(sticky, "a failed reader keeps failing");
        // A valid length that claims more than the file holds.
        std::vector<uint8_t> f(file.begin(), file.begin() + sizeof(StreamHeader) + 4 + 20);
        const uint32_t claim = 100;
        std::memcpy(&f[sizeof(StreamHeader)], &claim, 4);
        StreamReader g(f.data(), f.size());
        StreamHeader gh{};
        StreamRecord gr;
        expect(g.read_header(gh) == StreamStatus::Ok && g.next(gr) == StreamStatus::Truncated,
               "a record longer than the data is Truncated");
        StreamReader hdrless(file.data(), file.size());
        expect(hdrless.next(gr) == StreamStatus::BadHeader, "next() before read_header() fails");
        StreamReader empty(nullptr, 0);
        expect(empty.read_header(gh) == StreamStatus::Truncated, "an empty file is Truncated");
        // Unknown kinds are passed through, for forward compatibility.
        uint8_t rbuf[kStreamRecordTotalMax];
        std::vector<uint8_t> u(file.begin(), file.begin() + sizeof(StreamHeader));
        const uint8_t pl[2] = {1, 2};
        const size_t rn = encode_stream_record(static_cast<StreamKind>(200), 5.0, pl, 2, rbuf, sizeof(rbuf));
        u.insert(u.end(), rbuf, rbuf + rn);
        StreamReader ur(u.data(), u.size());
        expect(ur.read_header(gh) == StreamStatus::Ok && ur.next(gr) == StreamStatus::Ok && gr.kind == 200 &&
                   gr.payload_len == 2 && ur.next(gr) == StreamStatus::End,
               "an unknown kind is returned, not an error");
        uint8_t big[kStreamMaxPayload + 1] = {};
        expect(encode_stream_record(StreamKind::HostState, 0, big, sizeof(big), rbuf, sizeof(rbuf)) == 0,
               "an oversized payload is refused by the encoder");
    }

    // A file that cannot be created (the folder is missing) fails cleanly.
    {
        StreamWriter wbad;
        expect(!wbad.open((dir + L"\\missing").c_str(), 0, nullptr, stream_log), "open in a missing folder fails");
        wbad.record(StreamKind::HostState, 0, buf, 10);  // a no-op, not a crash
        expect(!wbad.is_open(), "and stays closed");
    }
    // A full ring drops and counts instead of blocking.
    {
        auto w3 = std::make_unique<StreamWriter>();
        expect(w3->open(dir.c_str(), 0, nullptr, stream_log), "third open");
        const StateMsg s = make_state(0, 1, 1);
        const size_t n = encode(s, buf, sizeof(buf));
        for (int i = 0; i < 200000; ++i) w3->record(StreamKind::HostState, i, buf, n);
        w3->close(false);
        const uint32_t dropped = w3->dropped();
        w3.reset();
        tprintf("    200000 records in a tight loop: %u dropped\n", dropped);
        const std::vector<uint8_t> f3 = read_file(dir + L"\\stream_003.lzst");
        StreamReader r3(f3.data(), f3.size());
        StreamHeader h3{};
        StreamRecord rc3;
        uint32_t n3 = 0;
        const bool ok3 = r3.read_header(h3) == StreamStatus::Ok;
        StreamStatus end3 = StreamStatus::Ok;
        while ((end3 = r3.next(rc3)) == StreamStatus::Ok) ++n3;
        expect(ok3 && end3 == StreamStatus::End && n3 + dropped == 200000, "written + dropped = recorded; the file is valid");
    }
    remove_dir(dir);
}

void acmi_tests() {
    tprintf("acmi export\n");
    std::vector<uint8_t> f(48 + 100000);
    size_t n = encode_stream_header(10.0, "", f.data(), f.size());
    auto add = [&](StreamKind k, double t, const void* p, size_t len) {
        n += encode_stream_record(k, t, static_cast<const uint8_t*>(p), len, f.data() + n, f.size() - n);
    };
    uint8_t buf[96];
    ClientJoinedPayload jp{};
    jp.client_id = 2;
    set_str(jp.callsign, "Bo,t");
    set_str(jp.aircraft, "F-4E");
    std::vector<size_t> starts;  // offset of each record in the file, for the corrupt-length test
    starts.push_back(n);
    add(StreamKind::ClientJoined, 10.0, &jp, sizeof(jp));
    // 100 Hz host samples for 1 s, flying east (heading +90 deg), pitch 0.1, roll 0.2 rad. The client's
    // game_time stamps run 50 ms before the arrival time, so the two kinds interleave out of order.
    for (int i = 0; i < 100; ++i) {
        StateMsg hs{};
        hs.client_id = 0;
        hs.game_time = 10.0 + 0.01 * i;
        hs.pos[0] = 1000.0 + i;
        hs.pos[1] = 2000.0;
        hs.pos[2] = 3000.0;
        hs.ang[0] = 0.1f;
        hs.ang[1] = 1.5707964f;
        hs.ang[2] = 0.2f;
        starts.push_back(n);
        add(StreamKind::HostState, hs.game_time, buf, encode(hs, buf, sizeof(buf)));
        StateMsg cs{};
        cs.client_id = 2;
        cs.game_time = 10.0 + 0.01 * i - 0.05;
        cs.pos[0] = -500.0;
        cs.pos[1] = 111320.0;  // 1 degree north
        cs.pos[2] = 100.0;
        cs.ang[1] = -1.5707964f;  // west: 270 deg
        if (i == 50) cs.pos[0] = std::numeric_limits<double>::quiet_NaN();
        starts.push_back(n);
        add(StreamKind::StateReceived, 10.0 + 0.01 * i, buf, encode(cs, buf, sizeof(buf)));
    }
    ClientLeftPayload lp{2, 0};
    add(StreamKind::ClientLeft, 11.0, &lp, sizeof(lp));
    const size_t full = n;
    char* dump = nullptr;
    size_t dump_len = 0;
    if (_dupenv_s(&dump, &dump_len, "LAZYSF2_ACMI_TEST_DUMP") == 0 && dump) {  // for trying lazysf2-acmi by hand
        FILE* df = nullptr;
        if (fopen_s(&df, dump, "wb") == 0 && df) {
            std::fwrite(f.data(), 1, full, df);
            std::fclose(df);
        }
        std::free(dump);
    }

    LazyWorks::SF2Patch::acmi::Options opt;
    std::string out;
    LazyWorks::SF2Patch::acmi::Info info;
    expect(LazyWorks::SF2Patch::acmi::convert_stream(f.data(), full, opt, out, info), "converts");
    expect(info.end == StreamStatus::End, "reads to the end");
    expect(out.rfind("FileType=text/acmi/tacview\nFileVersion=2.2\n0,ReferenceTime=", 0) == 0, "header and global object");
    expect(out.find("ReferenceLongitude=0,ReferenceLatitude=0") != std::string::npos, "reference point");
    auto line_of = [&](const std::string& prefix) {
        const size_t p = out.find("\n" + prefix);
        if (p == std::string::npos) return std::string();
        const size_t e = out.find('\n', p + 1);
        return out.substr(p + 1, e - p - 1);
    };
    const std::string host1 = line_of("1,T=");
    // lon = 1000 / 111320, lat = 2000 / 111320 (offsets from the reference), alt 3000, roll 11.46, pitch 5.73,
    // yaw 90 (east), U 1000, V 2000, heading 90.
    expect(host1 == "1,T=0.008983112|0.017966223|3000|11.46|5.73|90|1000|2000|90,Pilot=Host,Type=Air+FixedWing,Coalition=Allies,Color=Blue",
           "host line: transform and properties (east = 90)");
    const std::string cl = line_of("102,T=");
    expect(cl.find(",T=-0.004491556|1|100|0|0|270|-500|111320|270,") != std::string::npos &&
               cl.find("Name=F-4E,Pilot=Bo\\,t,Type=Air+FixedWing,Coalition=Enemies,Color=Red") != std::string::npos,
           "client line: id 0x100+2, 1 degree north, west = 270, escaped callsign");
    // Frames: monotonic.
    double last = -1;
    bool mono = true;
    int frames = 0, host_lines = 0, nan_lines = 0;
    for (size_t p = 0; p < out.size();) {
        const size_t e = out.find('\n', p);
        const std::string l = out.substr(p, e - p);
        if (!l.empty() && l[0] == '#') {
            const double t = std::atof(l.c_str() + 1);
            if (t <= last) mono = false;
            last = t;
            ++frames;
        } else if (l.rfind("1,T=", 0) == 0) {
            ++host_lines;
        }
        if (l.find("nan") != std::string::npos || l.find("inf") != std::string::npos) ++nan_lines;
        p = e + 1;
    }
    expect(mono && frames > 0, "frames strictly increase");
    expect(host_lines >= 29 && host_lines <= 31, "30 Hz default rate limit (100 Hz in gives about 30 lines, not 25)");
    expect(nan_lines == 0 && info.skipped_bad == 1, "the non-finite sample is skipped");
    const size_t rm = out.find("\n-102\n");
    expect(rm != std::string::npos && out.find("\n102,", rm) == std::string::npos, "client removed on leave, nothing after");
    expect(out.find("\n#1.000\n-102\n") != std::string::npos, "removal is at the leave time");

    LazyWorks::SF2Patch::acmi::Options all;
    all.max_rate = 0;
    std::string out_all;
    LazyWorks::SF2Patch::acmi::convert_stream(f.data(), full, all, out_all, info);
    int c = 0;
    for (size_t p = out_all.find("\n1,T="); p != std::string::npos; p = out_all.find("\n1,T=", p + 1)) ++c;
    expect(c == 100, "--max-rate 0 keeps every sample");

    // Reference point: lat/lon are offsets from it, and x is scaled by cos(lat).
    LazyWorks::SF2Patch::acmi::Options ro;
    ro.ref_lat = 60;
    ro.ref_lon = 10;
    std::string out_ref;
    LazyWorks::SF2Patch::acmi::convert_stream(f.data(), full, ro, out_ref, info);
    expect(out_ref.find("ReferenceLongitude=10,ReferenceLatitude=60") != std::string::npos &&
               out_ref.find("\n1,T=0.017966223|0.017966223|") != std::string::npos,
           "reference point and cos(lat) scaling");

    // Truncated tail: cut in the middle of a record. What was read is converted, the status says Truncated.
    std::string out_t;
    LazyWorks::SF2Patch::acmi::Info it;
    expect(LazyWorks::SF2Patch::acmi::convert_stream(f.data(), full - 20, opt, out_t, it) && it.end == StreamStatus::Truncated &&
               out_t.find("\n1,T=") != std::string::npos,
           "truncated tail: converted, reported");
    // A corrupt length stops reading, the earlier records stay.
    {
        std::vector<uint8_t> g(f.begin(), f.begin() + static_cast<std::ptrdiff_t>(full));
        const size_t fourth = starts[3];  // from the real record sizes: the 4th record
        g[fourth + 3] = 0xff;  // top byte of its length
        std::string o2;
        LazyWorks::SF2Patch::acmi::Info i2;
        expect(LazyWorks::SF2Patch::acmi::convert_stream(g.data(), g.size(), opt, o2, i2) && i2.end == StreamStatus::BadLength &&
                   o2.find("\n1,T=") != std::string::npos,
               "corrupt length: stops, keeps the earlier records");
    }
    {  // A v3 recording (before Phase 5): its States are not read as bad samples, and the version is named.
        std::vector<uint8_t> g(48 + 2000);
        size_t m = encode_stream_header(10.0, "", g.data(), g.size());
        for (int k = 0; k < 3; ++k) {
            StateMsg hs{};
            hs.game_time = 10.0 + 0.1 * k;
            const size_t len = encode(hs, buf, sizeof(buf));
            buf[2] = 3;
            m += encode_stream_record(StreamKind::HostState, hs.game_time, buf, len, g.data() + m, g.size() - m);
        }
        std::string o3;
        LazyWorks::SF2Patch::acmi::Info i3;
        LazyWorks::SF2Patch::acmi::convert_stream(g.data(), m, opt, o3, i3);
        expect(i3.other_protocol == 3 && i3.other_version == 3 && i3.samples_in == 0 && i3.skipped_bad == 0,
               "a v3 recording: its records are counted as another protocol version, not as bad samples");
        LazyWorks::SF2Patch::acmi::ReportOptions ro3;
        LazyWorks::SF2Patch::acmi::Report r3;
        expect(!LazyWorks::SF2Patch::acmi::make_report(g.data(), m, g.data(), m, ro3, r3) &&
                   r3.error.find("protocol v3; this build reads v23") != std::string::npos,
               "a v3 recording: the report refuses it and names both versions");
    }
    {  // A client joins again while its object is still shown: the old one is removed first. Headings that print as 360 or -0 are 0.
        std::vector<uint8_t> g(48 + 4000);
        size_t m = encode_stream_header(10.0, "", g.data(), g.size());
        auto put = [&](StreamKind k, double t, const void* p, size_t len) {
            m += encode_stream_record(k, t, static_cast<const uint8_t*>(p), len, g.data() + m, g.size() - m);
        };
        put(StreamKind::ClientJoined, 10.0, &jp, sizeof(jp));
        const float angs[3] = {-0.0f, -1e-5f, 3.14159265f};  // -0, a hair below 0 (359.9994 deg), and 180 deg
        for (int k = 0; k < 3; ++k) {
            StateMsg cs{};
            cs.client_id = 2;
            cs.game_time = 10.1 + 0.1 * k;
            cs.ang[1] = angs[k];
            put(StreamKind::StateReceived, cs.game_time, buf, encode(cs, buf, sizeof(buf)));
        }
        put(StreamKind::ClientJoined, 10.5, &jp, sizeof(jp));  // again, no ClientLeft in between
        std::string o4;
        LazyWorks::SF2Patch::acmi::Info i4;
        LazyWorks::SF2Patch::acmi::Options all2;
        all2.max_rate = 0;
        expect(LazyWorks::SF2Patch::acmi::convert_stream(g.data(), m, all2, o4, i4), "rejoin stream converts");
        expect(o4.find("\n#0.500\n-102\n") != std::string::npos, "a rejoin removes the object that is still shown");
        int zero_heading = 0, bad360 = 0, neg0 = 0;
        for (size_t p = o4.find("\n102,T="); p != std::string::npos; p = o4.find("\n102,T=", p + 1)) {
            const std::string l = o4.substr(p + 1, o4.find('\n', p + 1) - p - 1);
            if (l.find("|360|") != std::string::npos) ++bad360;
            if (l.find("|-0|") != std::string::npos) ++neg0;
            if (l.find(",T=0|0|0|0|0|0|0|0|0") != std::string::npos) ++zero_heading;
        }
        expect(bad360 == 0 && neg0 == 0 && zero_heading >= 2, "a heading of -0 or one that rounds to 360 is written as 0");
    }
    std::string o3;
    LazyWorks::SF2Patch::acmi::Info i3;
    expect(!LazyWorks::SF2Patch::acmi::convert_stream(f.data(), 20, opt, o3, i3) && o3.empty(), "short header: rejected");
    std::vector<uint8_t> bad(f.begin(), f.begin() + 60);
    bad[0] = 'X';
    expect(!LazyWorks::SF2Patch::acmi::convert_stream(bad.data(), bad.size(), opt, o3, i3), "bad magic: rejected");
}

void flip_logic_tests() {
    namespace h = LazyWorks::SF2Patch::hooks;
    std::printf("flip logic\n");
    h::FlipCandidate c;
    c.format = 28, c.buffer_count = 2, c.flags = 0x2;
    expect(h::can_use_flip(c), "flip: the game's swap chain (fmt 28, 2 buffers, ALLOW_MODE_SWITCH) qualifies");
    auto with = [&](auto change) { h::FlipCandidate d = c; change(d); return h::can_use_flip(d); };
    expect(with([](auto& d) { d.format = 87; }) && with([](auto& d) { d.format = 10; }), "flip: BGRA8 and RGBA16F qualify");
    expect(!with([](auto& d) { d.format = 29; }) && !with([](auto& d) { d.format = 91; }), "flip: sRGB formats do not");
    expect(!with([](auto& d) { d.sample_count = 4; }), "flip: MSAA does not");
    expect(!with([](auto& d) { d.buffer_count = 1; }), "flip: one buffer does not");
    expect(!with([](auto& d) { d.flags |= 0x4; }), "flip: GDI_COMPATIBLE does not");
    expect(!with([](auto& d) { d.swap_effect = 3; }), "flip: an already flip effect is left alone");
    auto plan = [&](auto change) { h::FlipCandidate d = c; change(d); return h::flip_plan(d); };
    expect(h::flip_plan(c) == h::FlipPlan::Flip, "flip plan: one sample -> flip");
    expect(plan([](auto& d) { d.sample_count = 2; }) == h::FlipPlan::FlipMsaaProxy &&
               plan([](auto& d) { d.sample_count = 8; }) == h::FlipPlan::FlipMsaaProxy,
           "flip plan: MSAA -> flip with an MSAA proxy");
    expect(plan([](auto& d) { d.sample_count = 4; d.format = 29; }) == h::FlipPlan::None, "flip plan: MSAA with sRGB -> none");
    expect(plan([](auto& d) { d.sample_count = 4; d.buffer_count = 1; }) == h::FlipPlan::None, "flip plan: MSAA, one buffer -> none");
    expect(plan([](auto& d) { d.sample_count = 4; d.flags |= 0x4; }) == h::FlipPlan::None, "flip plan: MSAA, GDI -> none");
    expect(plan([](auto& d) { d.sample_count = 4; d.swap_effect = 3; }) == h::FlipPlan::None, "flip plan: MSAA, flip effect -> none");
}

void focus_logic_tests() {
    using LazyWorks::SF2Patch::config::BackgroundMode;
    using LazyWorks::SF2Patch::config::DisplayMode;
    using LazyWorks::SF2Patch::config::parse_choice_setting;
    namespace h = LazyWorks::SF2Patch::hooks;
    tprintf("focus logic\n");
    constexpr DisplayMode B = DisplayMode::Borderless, F = DisplayMode::Fullscreen;
    static_assert(h::keep_running(true, false, B));
    expect(h::bg_decision(false, false, B) == h::BgDecision::NoReason, "bg: Pause and no other reason -> stock pause");
    expect(h::bg_decision(false, false, F) == h::BgDecision::NoReason, "bg: Pause in Fullscreen -> stock, no Fullscreen log");
    expect(h::bg_decision(true, false, F) == h::BgDecision::Fullscreen, "bg: option in Fullscreen -> Borderless only");
    expect(h::bg_decision(false, true, F) == h::BgDecision::Fullscreen, "bg: other reason in Fullscreen -> Borderless only");
    expect(h::keep_running(false, true, B), "bg: another reason (network session) alone keeps running");
    int keeping = 0;
    for (int m = 0; m < 8; ++m) {
        const bool option = (m & 1) != 0, reason = (m & 2) != 0;
        const DisplayMode mode = (m & 4) ? B : F;
        if (h::keep_running(option, reason, mode)) {
            ++keeping;
            expect(mode == B && (option || reason), "bg: keeps running only in Borderless with a reason");
        }
    }
    expect(keeping == 3, "bg: three of eight combinations keep running");

    // GLOBALFOCUS: mode 2 only, never the primary buffer or the position-notify music stream.
    constexpr BackgroundMode S2 = BackgroundMode::KeepRunningWithSound;
    expect(h::wants_global_focus(S2, B, 0x88), "sound: plain secondary buffer gets it");
    expect(h::wants_global_focus(S2, B, 0x400b0), "sound: 3D (LOCDEFER) buffer with pitch gets it");
    expect(!h::wants_global_focus(S2, B, 0x11), "sound: primary buffer never");
    expect(!h::wants_global_focus(S2, B, 0x10188), "sound: music stream never");
    expect(!h::wants_global_focus(S2, F, 0x88), "sound: Fullscreen at creation: stock buffer");
    expect(!h::wants_global_focus(BackgroundMode::KeepRunning, B, 0x88) && !h::wants_global_focus(BackgroundMode::Pause, B, 0x88),
           "sound: modes 0 and 1 leave buffers stock");
    expect(h::needs_pacing(true, true, false) && h::needs_pacing(true, false, true), "pace: minimised or occluded");
    expect(!h::needs_pacing(true, false, false) && !h::needs_pacing(false, true, true), "pace: only while kept running");
    expect(h::pace_paced_period(6944) == h::kPaceFloorUs && h::pace_paced_period(20000) == 20000,
           "pace: paced at most 60 Hz, slower measured periods kept");

    // BackgroundMode parsing: 0, 1, 2; anything else is stock (-1).
    expect(parse_choice_setting(L"0", 2) == 0 && parse_choice_setting(L"1", 2) == 1 && parse_choice_setting(L" 2 ", 2) == 2,
           "setting: 0, 1, 2 (blanks allowed)");
    expect(parse_choice_setting(nullptr, 2) == -1 && parse_choice_setting(L"", 2) == -1, "setting: missing -> stock");
    expect(parse_choice_setting(L"3", 2) == -1 && parse_choice_setting(L"-1", 2) == -1 && parse_choice_setting(L"99", 2) == -1,
           "setting: out of range -> stock (not clamped)");
    expect(parse_choice_setting(L"1.5", 2) == -1 && parse_choice_setting(L"on", 2) == -1 && parse_choice_setting(L"1x", 2) == -1,
           "setting: not a whole number -> stock");

    // Period estimate: 1/8 weight, clamped to 30..240 Hz, hitches ignored.
    expect(h::pace_update_period(16667, 16667) == 16667, "pace: steady 60 Hz stays");
    expect(h::pace_update_period(16000, 24000) == 17000, "pace: one slow frame moves 1/8 of the way");
    expect(h::pace_update_period(16667, 250000) == 16667 && h::pace_update_period(16667, 0) == 16667 &&
               h::pace_update_period(16667, -5) == 16667,
           "pace: loading hitches and bad samples are ignored");
    expect(h::pace_update_period(h::kPaceMinPeriodUs, 1) == h::kPaceMinPeriodUs, "pace: never faster than 240 Hz");
    expect(h::pace_update_period(h::kPaceMaxPeriodUs, 99000) == h::kPaceMaxPeriodUs, "pace: never slower than 30 Hz");
    int64_t p = h::kPaceDefaultPeriodUs;
    for (int i = 0; i < 200; ++i) p = h::pace_update_period(p, 6944);  // 144 Hz monitor
    expect(p >= 6944 && p <= 6960, "pace: converges on the measured 144 Hz period");

    // Deadlines: first frame free, then one period apart; small lateness catches up, large lateness restarts.
    constexpr int64_t P = 16667;
    static_assert(h::pace_step(1000, 0, P).wait_us == 0 && h::pace_step(1000, 0, P).deadline_us == 1000);
    h::PaceStep s = h::pace_step(1000, 0, P);
    s = h::pace_step(2000, s.deadline_us, P);
    expect(s.deadline_us == 1000 + P && s.wait_us == P - 1000, "pace: waits the rest of the period");
    s = h::pace_step(s.deadline_us + 5000, s.deadline_us, P);  // woke 5 ms late
    expect(s.deadline_us == 1000 + 2 * P && s.wait_us == P - 5000, "pace: oversleep is taken from the next wait");
    const int64_t d = s.deadline_us;
    s = h::pace_step(d + P + 3000, d, P);  // a frame took a period plus 3 ms
    expect(s.deadline_us == d + P && s.wait_us == 0, "pace: late by less than a period: no wait, catches up");
    s = h::pace_step(d + 10 * P, d + P, P);  // a long stall
    expect(s.deadline_us == d + 10 * P && s.wait_us == 0, "pace: late by more than a period: schedule restarts");
    int64_t now = 1000, dl = 0;  // 0 is the "not started" deadline
    for (int i = 0; i < 60; ++i) {
        const h::PaceStep st = h::pace_step(now, dl, P);
        dl = st.deadline_us;
        now += st.wait_us + 500;  // each frame's own work takes 0.5 ms
    }
    expect(now == 1000 + 59 * P + 500, "pace: 60 frames take 59 periods (the first is free)");
}

void cursor_clip_tests() {
    using LazyWorks::SF2Patch::hooks::ClipInputs;
    using LazyWorks::SF2Patch::hooks::want_clip;
    tprintf("cursor clip\n");
    const ClipInputs on{true, true, true, false, true};
    expect(want_clip(on), "clip: fullscreen + match cursor + foreground -> clip");
    expect(!want_clip({false, true, true, false, true}), "clip: borderless -> never");
    expect(!want_clip({true, false, true, false, true}), "clip: stock mouse -> never");
    expect(!want_clip({true, true, false, false, true}), "clip: not foreground -> release");
    expect(!want_clip({true, true, true, true, true}), "clip: minimized -> release");
    expect(!want_clip({true, true, true, false, false}), "clip: no rect -> release");
    int clipping = 0;
    for (int m = 0; m < 32; ++m) {
        const bool v = want_clip({(m & 1) != 0, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0, (m & 16) != 0});
        if (v) ++clipping;
        if (v) expect(m == 1 + 2 + 4 + 16, "clip: only one input combination clips");
    }
    expect(clipping == 1, "clip: exactly one of 32 combinations clips");
}

void focus_session_tests() {
    using LazyWorks::SF2Patch::config::DisplayMode;
    namespace h = LazyWorks::SF2Patch::hooks;
    tprintf("focus session reason\n");
    constexpr DisplayMode B = DisplayMode::Borderless, F = DisplayMode::Fullscreen;
    // BackgroundMode Pause (player_option false): the session alone decides.
    static_assert(h::keep_running(false, h::session_reason(true, true), B));
    expect(h::keep_running(false, h::session_reason(true, true), B), "bg sim: session + option + Borderless -> keep running");
    expect(h::bg_decision(false, h::session_reason(false, true), B) == h::BgDecision::NoReason, "bg sim: single-player -> stock pause");
    expect(h::bg_decision(false, h::session_reason(true, false), B) == h::BgDecision::NoReason, "bg sim: LAZYSF2_BG_SIM=0 -> stock pause");
    expect(h::bg_decision(false, h::session_reason(true, true), F) == h::BgDecision::Fullscreen, "bg sim: Fullscreen -> Borderless only");
    expect(h::keep_running(true, h::session_reason(true, false), B), "bg sim: LAZYSF2_BG_SIM=0 leaves BackgroundMode in charge");
    int keeping = 0;
    for (int m = 0; m < 8; ++m) {
        const bool v = h::keep_running(false, h::session_reason((m & 1) != 0, (m & 2) != 0), (m & 4) ? B : F);
        if (v) ++keeping;
        if (v) expect(m == 1 + 2 + 4, "bg sim: only one input combination keeps running");
    }
    expect(keeping == 1, "bg sim: exactly one of 8 combinations keeps running (BackgroundMode Pause)");
}

void tracker_logic_tests() {
    using LazyWorks::SF2Patch::hooks::AircraftSide;
    using LazyWorks::SF2Patch::hooks::classify_side;
    using LazyWorks::SF2Patch::hooks::tracking_wanted;
    tprintf("tracker logic\n");
    // The enable rule: hooks only if the probe is on or Tacview Recording is on.
    expect(!tracking_wanted(false, false), "enable rule: neither client -> nothing hooked");
    expect(tracking_wanted(true, false), "enable rule: probe -> hooked");
    expect(tracking_wanted(false, true), "enable rule: Tacview Recording -> hooked");
    expect(tracking_wanted(true, true), "enable rule: both -> hooked");
    // Side classification against three single-bit masks.
    const uint32_t fr = 0x100, en = 0x200, ne = 0x400;
    expect(classify_side(0x1 | fr, fr, en, ne) == AircraftSide::Friendly, "side: friendly bit");
    expect(classify_side(0x1 | en | 0x8000, fr, en, ne) == AircraftSide::Enemy, "side: enemy bit");
    expect(classify_side(ne, fr, en, ne) == AircraftSide::Neutral, "side: neutral bit");
    expect(classify_side(0xfffff0ff, fr, en, ne) == AircraftSide::Unknown, "side: no side bit -> unknown");
    expect(classify_side(0xffffffff, 0, 0, 0) == AircraftSide::Unknown, "side: masks not filled in yet -> unknown");
    expect(classify_side(en, 0, en, ne) == AircraftSide::Enemy, "side: a zero mask never matches, others still do");

    // The decision when a new AircraftObject.dll image appears.
    using LazyWorks::SF2Patch::hooks::LoadInput;
    using LazyWorks::SF2Patch::hooks::LoadKind;
    using LazyWorks::SF2Patch::hooks::decide_on_image;
    auto dec = [](bool hooked, bool build, bool wanted, bool old) {
        return decide_on_image(LoadInput{hooked, build, wanted, old});
    };
    expect(dec(true, true, true, true).kind == LoadKind::Keep && !dec(true, true, true, true).drop_old,
           "image: already hooked and patched -> keep");
    expect(dec(true, true, false, true).kind == LoadKind::Keep, "image: hooked image is kept even if no longer wanted");
    expect(dec(false, false, true, true).kind == LoadKind::BadBuild && !dec(false, false, true, true).drop_old,
           "image: unexpected build -> nothing touched");
    expect(dec(false, true, false, false).kind == LoadKind::Skip && !dec(false, true, false, false).drop_old,
           "image: not wanted, no old hooks -> skip");
    expect(dec(false, true, false, true).kind == LoadKind::Skip && dec(false, true, false, true).drop_old,
           "image: not wanted, old hooks -> skip and drop the old ones");
    expect(dec(false, true, true, false).kind == LoadKind::Install && !dec(false, true, true, false).drop_old,
           "image: wanted, first image -> install");
    expect(dec(false, true, true, true).kind == LoadKind::Install && dec(false, true, true, true).drop_old,
           "image: wanted, reload (hooked image replaced or unpatched) -> drop old, install");
    // The decision when an Options page is left.
    using LazyWorks::SF2Patch::hooks::OptionsExitAction;
    using LazyWorks::SF2Patch::hooks::decide_on_options_exit;
    expect(decide_on_options_exit(true, false, true) == OptionsExitAction::Install, "options exit: wanted, DLL loaded, not hooked -> install");
    expect(decide_on_options_exit(false, false, true) == OptionsExitAction::Nothing, "options exit: wanted but no DLL yet -> nothing (the load installs)");
    expect(decide_on_options_exit(true, true, true) == OptionsExitAction::Nothing, "options exit: wanted and hooked -> nothing");
    expect(decide_on_options_exit(true, true, false) == OptionsExitAction::Remove, "options exit: hooked, no longer wanted -> remove");
    expect(decide_on_options_exit(false, true, false) == OptionsExitAction::Remove, "options exit: hooked, DLL state unknown, not wanted -> remove");
    expect(decide_on_options_exit(true, false, false) == OptionsExitAction::Nothing, "options exit: not wanted, not hooked -> nothing");
}

LazyWorks::SF2Patch::acmi::TacviewRec make_rec(uint64_t seq, bool player, LazyWorks::SF2Patch::hooks::AircraftSide side, const char* name,
                                   double t, double x, double y, double z, float pitch, float heading, float roll) {
    LazyWorks::SF2Patch::acmi::TacviewRec r;
    r.kind = LazyWorks::SF2Patch::acmi::TacviewRec::kObject;
    r.seq = seq;
    r.is_player = player ? 1 : 0;
    r.side = static_cast<uint8_t>(side);
    r.t = t;
    r.pos[0] = x;
    r.pos[1] = y;
    r.pos[2] = z;
    r.ang[0] = pitch;
    r.ang[1] = heading;
    r.ang[2] = roll;
    strncpy_s(r.name, sizeof(r.name), name, _TRUNCATE);
    return r;
}

size_t count_of(const std::string& s, const std::string& what) {
    size_t n = 0;
    for (size_t p = s.find(what); p != std::string::npos; p = s.find(what, p + 1)) ++n;
    return n;
}

std::vector<std::string> lines_of(const std::string& s) {
    std::vector<std::string> v;
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find('\n', a);
        if (b == std::string::npos) b = s.size();
        v.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return v;
}

std::string tv_logged;
void tv_log(const char* l) {
    tv_logged += l;
    tv_logged += '\n';
}

// The one entry of a .zip.acmi, read through miniz; empty (and entry_name empty) when it is not a one-entry zip.
std::string read_zip_entry(const std::wstring& p, std::string& entry_name) {
    std::string r;
    entry_name.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"rb") != 0 || !f) return r;
    mz_zip_archive z{};
    if (mz_zip_reader_init_cfile(&z, f, 0, 0)) {
        mz_zip_archive_file_stat st{};
        if (mz_zip_reader_get_num_files(&z) == 1 && mz_zip_reader_file_stat(&z, 0, &st)) {
            size_t n = 0;
            void* heap = mz_zip_reader_extract_to_heap(&z, 0, &n, 0);
            if (heap) {
                r.assign(static_cast<const char*>(heap), n);
                mz_free(heap);
                entry_name = st.m_filename;
            }
        }
        mz_zip_reader_end(&z);
    }
    std::fclose(f);
    return r;
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::string read_whole(const std::wstring& p) {
    std::string s;
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"rb") != 0 || !f) return s;
    char b[4096];
    size_t n;
    while ((n = std::fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
    std::fclose(f);
    return s;
}

void terrain_tests() {
    using namespace LazyWorks::SF2Patch::acmi;
    tprintf("tacview terrain\n");
    expect(terrain_id(L"DESERT") == "LazySF2Patch.DESERT", "terrain id: plain name");
    expect(terrain_id(std::wstring(L"Angola v1/") + wchar_t(0xe9) + L",x") == "LazySF2Patch.Angola_v1___x", "terrain id: other characters become _");
    expect(terrain_id(L"A-b_9") == "LazySF2Patch.A-b_9", "terrain id: dash and underscore kept");
    expect(terrain_id(L"").empty(), "terrain id: empty in, empty out");
    expect(terrain_id(std::wstring(100, L'X')).size() == 48, "terrain id: capped at 48 chars");

    const uint16_t g[6] = {1, 2, 3, 0x0104, 5, 0xabcd};  // 3x2, south row first
    std::vector<uint8_t> raw;
    terrain_raw_north_first(g, 3, 2, raw);
    const uint8_t want[12] = {0x04, 0x01, 5, 0, 0xcd, 0xab, 1, 0, 2, 0, 3, 0};
    expect(raw.size() == 12 && std::memcmp(raw.data(), want, 12) == 0, "terrain raw: north row first, little-endian");

    expect(terrain_file_stem("LazySF2Patch.T") == "LazySF2Patch-T" && terrain_file_stem("LazySF2Patch.A_b-1") == "LazySF2Patch-A_b-1" &&
               terrain_file_stem("").empty(),
           "terrain file stem: dots become dashes");

    const std::string xml = terrain_xml("LazySF2Patch.T", "LazySF2Patch-T.raw", 2000, 2000, 500.0, -25.0, -4.5, -4.5);
    const auto m = make_mapping(-4.5);
    const std::string east = num(-25.0 + 1999 * 500.0 * m.lon_scale, 9);
    const std::string north = num(-4.5 + 1999 * 500.0 * m.lat_scale, 9);
    auto has = [&](const std::string& piece) { return xml.find(piece) != std::string::npos; };
    auto corner = [&](const char* tag, const std::string& lon, const std::string& lat) {
        return has(std::string("<") + tag + ">\n\t\t\t\t<Longitude>" + lon + "</Longitude>\n\t\t\t\t<Latitude>" + lat +
                   "</Latitude>");
    };
    expect(has("<CustomHeightmap Layer=\"Real World\" Id=\"LazySF2Patch.T\">") && has("<File>LazySF2Patch-T.raw</File>") &&
               has("<Width>2000</Width>") && has("<Height>2000</Height>") && has("<BigEndian>0</BigEndian>") &&
               has("<AltitudeFactor>1</AltitudeFactor>") && has("<Projection>Quad</Projection>"),
           "terrain xml: structure");
    expect(corner("BottomLeft", "-25", "-4.5") && corner("BottomRight", east, "-4.5") && corner("TopRight", east, north) &&
               corner("TopLeft", "-25", north),
           "terrain xml: corners");
    expect(std::atof(east.c_str()) > -16.0 && std::atof(east.c_str()) < -15.9 && std::atof(north.c_str()) > 4.4 &&
               std::atof(north.c_str()) < 4.5,
           "terrain xml: 1000 km square sits over the Atlantic");

    TacviewCoreConfig cfg;
    cfg.theater = "LazySF2Patch.DESERT";
    cfg.title = "Strike Fighters 2 - Desert";
    std::string h1, h2;
    TacviewCore{cfg}.header(h1, "2026-11-24T20:15:00Z");
    expect(h1 == "FileType=text/acmi/tacview\nFileVersion=2.2\n0,ReferenceTime=2026-11-24T20:15:00Z,"
                 "ReferenceLongitude=0,ReferenceLatitude=0,Title=Strike Fighters 2 - Desert,DataSource=Strike Fighters 2,DataRecorder=Lazy SF2 Patch,Theater=LazySF2Patch.DESERT,LazySF2PatchTheater=LazySF2Patch.DESERT\n",
           "header: Theater= and LazySF2PatchTheater= after the title");
    TacviewCore{TacviewCoreConfig{}}.header(h2, "2026-11-24T20:15:00Z");
    expect(h2.find("Theater") == std::string::npos && h2.find("Title=Strike Fighters 2,DataSource=") != std::string::npos,
           "header: no Theater= by default");
}

void addon_embed_test() {
    const std::string lua = kTacviewAddonLua;
    expect(!lua.empty() && lua.rfind("-- Lazy SF2 Patch terrain switch", 0) == 0, "tacview add-on: embedded text is non-empty and has its header line");
    expect(lua.find("LazySF2PatchTheater") != std::string::npos && lua.find("SetTitle(\"Lazy SF2 Patch\")") != std::string::npos,
           "tacview add-on: embedded text reads LazySF2PatchTheater and sets the add-on title");
}

void tacview_tests() {
    addon_embed_test();
    using namespace LazyWorks::SF2Patch::acmi;
    using LazyWorks::SF2Patch::hooks::AircraftSide;
    tprintf("tacview recorder\n");

    // Header, ids, properties, sides, angles.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.header(out, "2026-11-24T20:15:00Z");
        expect(out == "FileType=text/acmi/tacview\nFileVersion=2.2\n0,ReferenceTime=2026-11-24T20:15:00Z,"
                      "ReferenceLongitude=0,ReferenceLatitude=0,Title=Strike Fighters 2,DataSource=Strike Fighters 2,DataRecorder=Lazy SF2 Patch\n",
               "tacview: header");
        core.add(make_rec(1, true, AircraftSide::Friendly, "F-4E,lead", 100.0, 1000, 2000, 3000, 0.1f, -1.5707964f, 0.2f));
        core.add(make_rec(2, false, AircraftSide::Enemy, "MiG-21", 100.0, 5, 6, 7, 0, 0, 0));
        core.add(make_rec(3, false, AircraftSide::Neutral, "Cessna", 100.0, 5, 6, 7, 0, 0, 0));
        core.add(make_rec(4, false, AircraftSide::Unknown, "Mystery", 100.0, 5, 6, 7, 0, 0, 0));
        core.end_frame(100.0, out);
        const auto ls = lines_of(out);
        expect(ls.size() == 8 && ls[3] == "#0.000", "tacview: frame 0 starts at #0.000");
        expect(ls[4].rfind("1,T=", 0) == 0 &&
                   ls[4].find("|11.46|5.73|270|1000|2000|270,Name=F-4E\\,lead,Pilot=Player,"
                              "Type=Air+FixedWing,Coalition=Allies,Color=Blue") != std::string::npos,
               "tacview: player id 1, Pilot=Player, escaped name, Allies/Blue, angles in degrees");
        expect(ls[5].rfind("10002,T=", 0) == 0 &&
                   ls[5].find(",Name=MiG-21,Pilot=MiG-21,Type=Air+FixedWing,Coalition=Enemies,Color=Red") !=
                       std::string::npos,
               "tacview: other id 0x10000+seq, Pilot=name, Enemies/Red");
        expect(ls[6].find("Coalition=Neutrals,Color=Grey") != std::string::npos, "tacview: neutral is Neutrals/Grey");
        expect(ls[7].rfind("10004,T=", 0) == 0 && ls[7].find("Coalition") == std::string::npos &&
                   ls[7].find("Color") == std::string::npos,
               "tacview: unknown side leaves coalition and colour unset");
        // Lat/lon from the flat mapping at reference 0/0: 1000 m east is 1000/111320 degrees, 2000 m north 2000/111320.
        expect(ls[4].find("T=0.008983112|0.017966223|3000|") != std::string::npos, "tacview: local lon/lat mapping");
    }

    // Aircraft type name: Name=type, Pilot=callsign (the player too); unknown type keeps the old output.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.header(out, "2026-11-25T00:00:00Z");
        auto with_type = [](TacviewRec r, const char* type) {
            strncpy_s(r.type, sizeof(r.type), type, _TRUNCATE);
            return r;
        };
        core.add(with_type(make_rec(1, true, AircraftSide::Friendly, "GUNSLINGER", 1.0, 1, 2, 3, 0, 0, 0), "F-100D"));
        core.add(with_type(make_rec(2, false, AircraftSide::Enemy, "CRAB 12", 1.0, 1, 2, 3, 0, 0, 0), "MiG-17,F"));
        core.add(make_rec(3, false, AircraftSide::Enemy, "MiG-21", 1.0, 1, 2, 3, 0, 0, 0));  // type unknown
        core.add(with_type(make_rec(4, false, AircraftSide::Friendly, "", 1.0, 1, 2, 3, 0, 0, 0), "A-4E"));  // empty callsign
        core.end_frame(1.0, out);
        const auto ls = lines_of(out);
        expect(ls.size() >= 7 && ls[4].find(",Name=F-100D,Pilot=GUNSLINGER,Type=Air+FixedWing,") != std::string::npos,
               "tacview type: player with a known type gets Name=type, Pilot=callsign");
        expect(ls[4].rfind("1,T=", 0) == 0, "tacview type: the player keeps id 1");
        expect(ls[5].find(",Name=MiG-17\\,F,Pilot=CRAB 12,") != std::string::npos,
               "tacview type: the type name is escaped like any property");
        expect(ls[6].find(",Name=MiG-21,Pilot=MiG-21,Type=Air+FixedWing,") != std::string::npos,
               "tacview type: unknown type keeps Name=callsign, Pilot=callsign");
        expect(ls[7].find("Name=A-4E,") != std::string::npos && ls[7].find("Pilot") == std::string::npos,
               "tacview type: an empty callsign writes no Pilot");
    }
    {  // a player whose type is unknown keeps Pilot=Player (unchanged output)
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.add(make_rec(1, true, AircraftSide::Friendly, "GUNSLINGER", 1.0, 1, 2, 3, 0, 0, 0));
        core.end_frame(1.0, out);
        expect(out.find("Name=GUNSLINGER,Pilot=Player,") != std::string::npos, "tacview type: unknown type, player keeps Pilot=Player");
    }

    // 10 Hz limit, monotonic frames, removal, non-finite input, seeded continuation.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.header(out, "2026-11-24T20:15:00Z");
        // 60 Hz for 2 s; object 2 is there until t = 51.0 and then gone; one frame whose time goes back.
        for (int i = 0; i <= 120; ++i) {
            const double t = 50.0 + i / 60.0;
            core.add(make_rec(1, true, AircraftSide::Friendly, "P", t, i, 0, 100, 0, 0, 0));
            if (t < 51.0) core.add(make_rec(2, false, AircraftSide::Enemy, "E", t, 0, i, 100, 0, 0, 0));
            core.end_frame(i == 90 ? t - 5.0 : t, out);
        }
        const size_t player_lines = count_of(out, "\n1,T=");
        expect(player_lines >= 20 && player_lines <= 21, "tacview: player limited to 10 Hz over 2 s");
        expect(count_of(out, "\n-10002\n") == 1, "tacview: removal written once, when the object leaves");
        expect(count_of(out, "10002,T=") >= 9 && count_of(out, "10002,T=") <= 11,
               "tacview: other object also limited to 10 Hz");
        double prev = -1;
        bool mono = true, any = false;
        for (const std::string& l : lines_of(out)) {
            if (l.empty() || l[0] != '#') continue;
            any = true;
            const double v = std::atof(l.c_str() + 1);
            if (v < prev) mono = false;
            prev = v;
        }
        expect(any && mono, "tacview: frame times never go backwards (clamped)");
        expect(core.stats().rate_limited > 100 && core.live_objects() == 1, "tacview: rate-limited count, one object left");

        // Non-finite input never reaches the file.
        std::string o2;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 60.0, std::nan(""), 0, 0, 0, 0, 0));
        core.end_frame(60.0, o2);
        expect(core.stats().bad_samples == 1 && o2.find("nan") == std::string::npos, "tacview: NaN sample skipped");

        // A fresh core seeded with the origin continues without going back and without a header.
        const double last_t = core.origin() + static_cast<double>(core.last_ms()) / 1000.0;
        TacviewCore b{TacviewCoreConfig{}};
        b.seed_time(core.origin(), core.last_ms());
        std::string o3, o4;
        b.add(make_rec(1, true, AircraftSide::Friendly, "P", last_t - 1.0, 0, 0, 0, 0, 0, 0));  // earlier than the last frame
        b.end_frame(last_t - 1.0, o3);
        expect(o3.rfind("1,T=", 0) == 0, "tacview: a seeded core clamps an earlier frame to the last one (no # line)");
        b.add(make_rec(1, true, AircraftSide::Friendly, "P", last_t + 0.5, 1, 0, 0, 0, 0, 0));  // moved: a delta line
        b.end_frame(last_t + 0.5, o4);
        expect(o4.rfind("#", 0) == 0 && std::atof(o4.c_str() + 1) > static_cast<double>(core.last_ms()) / 1000.0 + 0.49 &&
                   o4.find("FileType") == std::string::npos,
               "tacview: a seeded core continues the time line");
    }

    // Weapons: type by class, name, parent, side from the parent, 20 Hz, its own id series, removal.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.header(out, "2026-11-24T20:15:00Z");
        auto weapon = [](uint64_t seq, uint8_t cls, uint64_t parent, AircraftSide side, const char* name, double t, double x) {
            TacviewRec r = make_rec(seq, false, side, name, t, x, 0, 500, 0.1f, 0.5f, 0);
            r.obj_class = cls;
            r.parent_seq = parent;
            return r;
        };
        // Aircraft seq 1 (the player, friendly) and seq 2 (enemy); weapons have their own seq series.
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.0, 0, 0, 100, 0, 0, 0));
        core.add(make_rec(2, false, AircraftSide::Enemy, "E", 10.0, 0, 0, 100, 0, 0, 0));
        core.add(weapon(1, TacviewRec::kMissile, 1, AircraftSide::Unknown, "AIM-9B", 10.0, 10));
        core.add(weapon(2, TacviewRec::kBomb, 2, AircraftSide::Unknown, "Mk82", 10.0, 20));
        core.add(weapon(3, TacviewRec::kRocket, 0, AircraftSide::Enemy, "Zuni", 10.0, 30));
        core.end_frame(10.0, out);
        const auto ls = lines_of(out);
        expect(ls.size() == 9, "tacview weapons: header, frame and five objects");
        expect(ls[6].rfind("1000001,T=", 0) == 0 &&
                   ls[6].find(",Name=AIM-9B,Type=Weapon+Missile,Coalition=Allies,Color=Blue,Parent=1") != std::string::npos &&
                   ls[6].find("Pilot") == std::string::npos,
               "tacview weapons: missile id, name, type, the player parent as 1, coalition from the parent");
        expect(ls[7].rfind("1000002,T=", 0) == 0 &&
                   ls[7].find(",Name=Mk82,Type=Weapon+Bomb,Coalition=Enemies,Color=Red,Parent=10002") != std::string::npos,
               "tacview weapons: bomb type, parent id 0x10000+seq, enemy coalition from the parent");
        expect(ls[8].find(",Name=Zuni,Type=Weapon+Rocket,Coalition=Enemies,Color=Red") != std::string::npos &&
                   ls[8].find("Parent") == std::string::npos,
               "tacview weapons: rocket type, own side, no parent when parent_seq is 0");
        // An unknown class value is written as a missile (never as an aircraft); an unseen parent still gets an id.
        {
            TacviewCore c2{TacviewCoreConfig{}};
            std::string o2;
            c2.add(weapon(9, 77, 5, AircraftSide::Unknown, "X", 1.0, 0));
            c2.end_frame(1.0, o2);
            expect(o2.find(",Name=X,Type=Weapon+Missile,Parent=10005") != std::string::npos,
                   "tacview weapons: unknown class is a missile; unseen parent falls back to its aircraft id");
        }

        // 20 Hz for a weapon, 10 Hz for an aircraft, over 2 s of 100 Hz frames; then the weapon is destroyed.
        TacviewCore c3{TacviewCoreConfig{}};
        std::string o3;
        for (int i = 0; i <= 200; ++i) {
            const double t = 50.0 + i / 100.0;
            c3.add(make_rec(1, true, AircraftSide::Friendly, "P", t, i, 0, 100, 0, 0, 0));
            if (i < 200) c3.add(weapon(1, TacviewRec::kMissile, 1, AircraftSide::Unknown, "AIM-9B", t, i));
            c3.end_frame(t, o3);
        }
        const size_t w_lines = count_of(o3, "\n1000001,T=");
        expect(w_lines >= 39 && w_lines <= 41, "tacview weapons: a weapon is written at 20 Hz");
        const size_t a_lines = count_of(o3, "\n1,T=");
        expect(a_lines >= 20 && a_lines <= 21, "tacview weapons: the aircraft stays at 10 Hz");
        expect(count_of(o3, "\n-1000001\n") == 1, "tacview weapons: removal line when the weapon is gone");
        expect(c3.live_objects() == 1, "tacview weapons: only the aircraft is left");
        // Weapon seq 1 and aircraft seq 1 are different objects with different ids.
        expect(count_of(o3, "\n10001,T=") == 0, "tacview weapons: no id collision with aircraft");
    }

    // Delta encoding: only the changed T components are written, every '|' is kept, a re-created id is complete, and
    // a decoder that reapplies the deltas reproduces the full values.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string o1, o2, o3;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.0, 1000, 2000, 3000, 0.1f, 1.0f, 0.2f));
        core.end_frame(10.0, o1);
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.2, 2000, 2000, 3000, 0.1f, 1.0f, 0.2f));
        core.end_frame(10.2, o2);
        expect(o2 == "#0.200\n1,T=0.017966223||||||2000||\n", "tacview delta: a longitude-only change writes lon and U, nine fields");
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.4, 2000, 2000, 3000, 0.1f, 1.0f, 0.2f));
        core.end_frame(10.4, o3);
        expect(o3.empty() && core.stats().unchanged == 1, "tacview delta: an unchanged sample writes no line");

        std::string o4, o5;
        core.end_frame(10.6, o4);  // the player is gone
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.8, 2000, 2000, 3000, 0.1f, 1.0f, 0.2f));
        core.end_frame(10.8, o5);
        const auto l5 = lines_of(o5);
        expect(o4.find("-1\n") != std::string::npos && l5.size() == 2 && l5[1].rfind("1,T=0.017966223|0.017966223|3000|", 0) == 0 &&
                   l5[1].find("||") == std::string::npos && l5[1].find(",Name=") != std::string::npos,
               "tacview delta: a re-created id is written in full, with its properties");

        // Round trip over several objects, with a removal and a re-creation.
        TacviewCore rc{TacviewCoreConfig{}};
        std::map<uint32_t, std::vector<std::string>> state;
        bool round_ok = true;
        int checked = 0;
        for (int i = 0; i < 60; ++i) {
            const double t = 100.0 + i * 0.2;
            std::vector<std::pair<uint32_t, TacviewRec>> in;
            in.push_back({1, make_rec(1, true, AircraftSide::Friendly, "P", t, i * 37.5, 500 + i % 7, 3000 + i, 0.01f * i, 0.05f * i, 0)});
            if (i % 3) in.push_back({0x10002, make_rec(2, false, AircraftSide::Enemy, "E", t, 90000, -i * 11.25, 1200, 0, 1.5f, (i / 5) * 0.1f)});
            if (i < 20 || i >= 40) in.push_back({0x10003, make_rec(3, false, AircraftSide::Neutral, "N", t, 5, 6, 7, 0, 0, 0)});
            for (auto& e : in) rc.add(e.second);
            std::string out;
            rc.end_frame(t, out);
            for (const std::string& l : lines_of(out)) {
                if (!l.empty() && l[0] == '-') {
                    state.erase(static_cast<uint32_t>(std::strtoul(l.c_str() + 1, nullptr, 16)));
                    continue;
                }
                const size_t tp = l.find(",T=");
                if (tp == std::string::npos) continue;
                const uint32_t id = static_cast<uint32_t>(std::strtoul(l.c_str(), nullptr, 16));
                const size_t end = l.find(',', tp + 3);
                const std::string body = l.substr(tp + 3, end == std::string::npos ? std::string::npos : end - tp - 3);
                std::vector<std::string> f;
                size_t a = 0;
                for (;;) {
                    const size_t b = body.find('|', a);
                    f.push_back(body.substr(a, b == std::string::npos ? std::string::npos : b - a));
                    if (b == std::string::npos) break;
                    a = b + 1;
                }
                if (f.size() != 9) {
                    round_ok = false;
                    continue;
                }
                auto& st = state[id];
                if (st.empty()) st.assign(9, "");
                for (int k = 0; k < 9; ++k)
                    if (!f[k].empty()) st[k] = f[k];
            }
            for (auto& e : in) {
                TransformText full;
                format_transform(full, e.second.pos, e.second.ang, Mapping{1.0 / 111320.0, 1.0 / 111320.0});
                auto it = state.find(e.first);
                if (it == state.end()) {
                    round_ok = false;
                    continue;
                }
                for (int k = 0; k < 9; ++k) round_ok = round_ok && it->second[k] == full.f[k];
                ++checked;
            }
        }
        expect(round_ok && checked > 100, "tacview delta: a decoder reapplying the deltas reproduces the full values");
    }

    // NaN sample of an existing object; end_frame after an empty frame.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 5.0, 0, 0, 100, 0, 0, 0));
        core.add(make_rec(2, false, AircraftSide::Enemy, "E", 5.0, 0, 0, 100, 0, 0, 0));
        core.end_frame(5.0, out);
        std::string o2;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 6.0, 1, 0, 100, 0, 0, 0));
        core.add(make_rec(2, false, AircraftSide::Enemy, "E", 6.0, std::nan(""), 0, 100, 0, 0, 0));
        core.end_frame(6.0, o2);
        expect(o2.find("-") == std::string::npos && core.live_objects() == 2 && core.stats().bad_samples == 1,
               "tacview: an existing object with a NaN record gets no removal line");
        std::string o3;
        core.end_frame(7.0, o3);  // an empty frame: nothing added, so both objects are gone
        expect(o3.find("-1\n") != std::string::npos && o3.find("-10002\n") != std::string::npos &&
                   o3.find("#2.000") != std::string::npos && core.live_objects() == 0,
               "tacview: end_frame with no objects writes the removal lines");
        std::string o4;
        core.end_frame(8.0, o4);
        expect(o4.empty(), "tacview: a second empty frame writes nothing");
    }

    // A finished object: it leaves the frame (removal), and a destroyed marker adds the Destroyed event before it.
    {
        auto marker = [](uint64_t seq, uint8_t cls, double t) {
            TacviewRec r = make_rec(seq, false, AircraftSide::Unknown, "", t, 0, 0, 0, 0, 0, 0);
            r.obj_class = cls;
            r.destroyed = 1;
            return r;
        };
        auto weapon = [](uint64_t seq, double t) {
            TacviewRec r = make_rec(seq, false, AircraftSide::Friendly, "AIM-9B", t, 0, 0, 500, 0, 0, 0);
            r.obj_class = TacviewRec::kMissile;
            return r;
        };
        TacviewCore core{TacviewCoreConfig{}};
        std::string o1, o2, o3, o4;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.0, 0, 0, 100, 0, 0, 0));
        core.add(make_rec(2, false, AircraftSide::Enemy, "E", 1.0, 0, 0, 100, 0, 0, 0));
        core.add(weapon(1, 1.0));
        core.end_frame(1.0, o1);
        // Aircraft 2 and the weapon are no longer listed (inactive); only aircraft 2 gets a marker.
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.1, 1, 0, 100, 0, 0, 0));
        core.add(marker(2, TacviewRec::kAircraft, 1.1));
        core.end_frame(1.1, o2);
        const size_t ev = o2.find("0,Event=Destroyed|10002|\n");
        const size_t rm = o2.find("-10002\n");
        expect(ev != std::string::npos && rm != std::string::npos && ev < rm,
               "tacview destroyed: the event is written before the removal");
        expect(count_of(o2, "-1000001\n") == 1 && count_of(o2, "Event=") == 1,
               "tacview destroyed: an unlisted weapon is removed with no event");
        expect(core.live_objects() == 1, "tacview destroyed: only the player is left");
        // The marker again (the aircraft stays inactive for the rest of the flight), and one for an unknown object.
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.2, 2, 0, 100, 0, 0, 0));
        core.add(marker(2, TacviewRec::kAircraft, 1.2));
        core.add(marker(77, TacviewRec::kAircraft, 1.2));
        core.end_frame(1.2, o3);
        expect(o3.find("Event=") == std::string::npos && o3.find("-1") == std::string::npos,
               "tacview destroyed: a repeated or unknown marker writes nothing");
        // A marker never keeps the object alive: the player's marker removes id 1 too.
        core.add(marker(1, TacviewRec::kAircraft, 1.3));
        core.end_frame(1.3, o4);
        expect(o4.find("0,Event=Destroyed|1|\n") != std::string::npos && o4.find("-1\n") != std::string::npos &&
                   core.live_objects() == 0 && core.stats().destroyed_events == 2,
               "tacview destroyed: the player's id is 1, and the event count is kept");
        std::string ev_line;
        append_event_destroyed(ev_line, 0x2000a1f);
        expect(ev_line == "0,Event=Destroyed|2000a1f|\n", "acmi format: Destroyed event line");
    }

    // An unchanged ground pose is not written again; a change is.
    {
        using LazyWorks::SF2Patch::hooks::AircraftSide;
        TacviewCore core{TacviewCoreConfig{}};
        auto site = [](double t, double x) {
            TacviewRec r = make_rec(1, false, AircraftSide::Enemy, "SA-2 Site", t, x, 200, 5, 0.0f, 1.0f, 0.0f);
            r.obj_class = TacviewRec::kGroundStatic;
            return r;
        };
        std::string o1, o2, o3, o4;
        core.add(site(1.0, 100));
        core.end_frame(1.0, o1, TacviewRec::kSeriesGroundStatic);
        core.add(site(2.0, 100));
        core.end_frame(2.0, o2, TacviewRec::kSeriesGroundStatic);
        core.add(site(3.0, 101));
        core.end_frame(3.0, o3, TacviewRec::kSeriesGroundStatic);
        core.add(site(4.0, 101));
        core.end_frame(4.0, o4, TacviewRec::kSeriesGroundStatic);
        expect(count_of(o1, "2000001,T=") == 1 && count_of(o2, "2000001,T=") == 0 && count_of(o3, "2000001,T=") == 1 &&
                   count_of(o4, "2000001,T=") == 0 && core.live_objects() == 1 && core.stats().unchanged == 2,
               "tacview world: an unchanged static is written once, a change is written again, and it stays alive");
        std::string o5;
        core.end_frame(5.0, o5, TacviewRec::kSeriesGroundStatic);
        expect(o5.find("-2000001") != std::string::npos, "tacview world: a skipped static is still removed when it is gone");
    }

    // Explosions: for a detonated weapon, a destroyed aircraft and a destroyed ground object; not for a plain removal.
    {
        using LazyWorks::SF2Patch::hooks::AircraftSide;
        TacviewCore core{TacviewCoreConfig{}};
        auto obj = [](uint8_t cls, uint64_t seq, double t, double x) {
            TacviewRec r = make_rec(seq, false, AircraftSide::Friendly, "X", t, x, 50, 300, 0, 0, 0);
            r.obj_class = cls;
            return r;
        };
        auto marker = [](uint8_t cls, uint64_t seq, double t, uint8_t kind) {
            TacviewRec r = make_rec(seq, false, AircraftSide::Unknown, "", t, 0, 0, 0, 0, 0, 0);
            r.obj_class = cls;
            r.destroyed = kind;
            return r;
        };
        std::string o1, o2, o3, o4, o5;
        core.add(obj(TacviewRec::kBomb, 1, 1.0, 100));
        core.add(obj(TacviewRec::kRocket, 2, 1.0, 110));
        core.add(obj(TacviewRec::kMissile, 3, 1.0, 120));
        core.add(obj(TacviewRec::kBullet, 1, 1.0, 130));
        core.add(obj(TacviewRec::kGroundStatic, 1, 1.0, 140));
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.0, 150, 50, 300, 0, 0, 0));
        core.end_frame(1.0, o1, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        // The bomb and the rocket detonate (no event); the bullet is just gone; the building and the player die.
        core.add(marker(TacviewRec::kBomb, 1, 2.0, TacviewRec::kDetonated));
        core.add(marker(TacviewRec::kRocket, 2, 2.0, TacviewRec::kDetonated));
        core.add(marker(TacviewRec::kGroundStatic, 1, 2.0, TacviewRec::kDestroyed));
        core.add(marker(TacviewRec::kAircraft, 1, 2.0, TacviewRec::kDestroyed));
        core.add(obj(TacviewRec::kMissile, 3, 2.0, 121));
        core.end_frame(2.0, o2, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        const auto ls = lines_of(o2);
        auto line_with = [&](const std::string& piece) {
            for (const std::string& l : ls)
                if (l.find(piece) != std::string::npos) return l;
            return std::string();
        };
        expect(count_of(o2, "Type=Misc+Explosion") == 4 && count_of(o2, "Event=Destroyed") == 2,
               "explosion: one per detonated weapon, destroyed aircraft and destroyed ground object; events only for kills");
        const std::string bomb = line_with("5000001,T=");
        expect(bomb.find(",Type=Misc+Explosion,Radius=30") != std::string::npos, "explosion: bomb radius 30");
        expect(bomb.find("T=0.000898311|0.000449156|300") != std::string::npos,
               "explosion: at the bomb's last written position, position only");
        expect(line_with("5000002,T=").find("Radius=8") != std::string::npos, "explosion: rocket radius 8");
        expect(line_with("5000003,T=").find("Radius=25") != std::string::npos, "explosion: ground radius 25");
        expect(line_with("5000004,T=").find("Radius=20") != std::string::npos, "explosion: aircraft radius 20");
        expect(count_of(o2, "|Pitch") == 0 && bomb.find("Name=") == std::string::npos, "explosion: no name, no angles");
        expect(core.stats().explosions == 4, "explosion: counted");
        // Not due at 3.0; due at 4.0 (2 s after 2.0). A missile was removed with no marker: no explosion.
        core.add(obj(TacviewRec::kMissile, 3, 3.0, 122));
        core.end_frame(3.0, o3, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        expect(o3.find("-5000001") == std::string::npos, "explosion: still there after 1 s");
        core.add(obj(TacviewRec::kMissile, 3, 4.0, 123));
        core.end_frame(4.0, o4, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        expect(count_of(o4, "-500000") == 4 && count_of(o4, "-5000001" + std::string(1, 10)) == 1,
               "explosion: removed 2 s later");
        core.end_frame(5.0, o5, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);  // the missile vanishes with no reason: a removal and no explosion
        expect(o5.find("-1000003") != std::string::npos && o5.find("Explosion") == std::string::npos,
               "explosion: a plain removal writes none");
        // A frame listing every series removes explosions still pending.
        TacviewCore c2{TacviewCoreConfig{}};
        std::string p1, p2, p3;
        c2.add(obj(TacviewRec::kBomb, 1, 1.0, 100));
        c2.end_frame(1.0, p1, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        c2.add(marker(TacviewRec::kBomb, 1, 2.0, TacviewRec::kDetonated));
        c2.end_frame(2.0, p2, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        c2.end_frame(2.5, p3);
        expect(p3.find("-5000001") != std::string::npos, "explosion: the last frame removes pending explosions");
        // A core that continues a file after a crash exit numbers its explosions after the lost core's.
        TacviewCore c3{TacviewCoreConfig{}};
        c3.seed_explosions(c2.next_explosion());
        std::string q1, q2;
        c3.add(obj(TacviewRec::kBomb, 2, 3.0, 100));
        c3.end_frame(3.0, q1, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        c3.add(marker(TacviewRec::kBomb, 2, 3.5, TacviewRec::kDetonated));
        c3.end_frame(3.5, q2, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon | TacviewRec::kSeriesGroundStatic);
        expect(q2.find("5000002,T=") != std::string::npos && q2.find("5000001,T=") == std::string::npos,
               "explosion: a seeded core does not reuse the lost core's ids");
    }

    // The world walker's identity rules, over synthetic slot snapshots.
    {
        using namespace LazyWorks::SF2Patch::hooks;
        uint64_t next = 1;
        SlotMem m;
        GroundStep s = ground_step(m, 0x1000, true, -1, next);
        expect(s.present && s.is_new && m.seq == 1 && next == 2, "ground identity: a first sighting gets seq 1");
        s = ground_step(m, 0x1000, true, -1, next);
        expect(s.present && !s.is_new && m.seq == 1 && next == 2, "ground identity: the same pointer keeps its seq");
        s = ground_step(m, 0x2000, true, -1, next);
        expect(s.present && s.is_new && m.seq == 2, "ground identity: a new pointer in the slot gets a new seq");
        s = ground_step(m, 0x2000, false, 5, next);
        expect(!s.present && s.destroyed && s.dead_seq == 2 && !m.live,
               "ground identity: live to inactive at damage 5 writes the destroyed event");
        s = ground_step(m, 0x2000, false, 5, next);
        expect(!s.present && !s.destroyed, "ground identity: the event is written once");
        s = ground_step(m, 0x2000, true, -1, next);
        expect(s.present && s.is_new && m.seq == 3, "ground identity: inactive to live again gets a new seq");
        s = ground_step(m, 0x2000, false, 3, next);
        expect(!s.present && !s.destroyed, "ground identity: inactive at a lower damage level is only a removal");
        s = ground_step(m, 0x2000, true, -1, next);
        s = ground_step(m, 0x3000, false, 5, next);
        expect(!s.destroyed && !m.live, "ground identity: a replaced object gives no event");

        uint64_t cm_next = 1;
        SlotMem c;
        CounterMeasureStep cs = counter_measure_step(c, true, 3.5f, cm_next);
        expect(cs.present && cs.is_new && c.seq == 1, "counter-measure: first sighting");
        cs = counter_measure_step(c, true, 3.1f, cm_next);
        expect(cs.present && !cs.is_new && c.seq == 1, "counter-measure: life going down keeps the seq");
        cs = counter_measure_step(c, true, 3.8f, cm_next);
        expect(cs.present && cs.is_new && c.seq == 2, "counter-measure: life going up is a new instance in the same object");
        cs = counter_measure_step(c, false, 0.0f, cm_next);
        expect(!cs.present && !c.live, "counter-measure: inactive is not present");
        cs = counter_measure_step(c, true, 0.5f, cm_next);
        expect(cs.present && cs.is_new && c.seq == 3, "counter-measure: live again after a gap is new, even with less life");
    }

    // New classes in the core: ids, types, no rate limit, and series that are only removed in their own frames.
    {
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        auto rec = [](uint8_t cls, uint64_t seq, AircraftSide side, const char* name, double t) {
            TacviewRec r = make_rec(seq, false, side, name, t, 100, 200, 5, 0.1f, 1.0f, 0.0f);
            r.obj_class = cls;
            return r;
        };
        core.add(rec(TacviewRec::kGroundStatic, 1, AircraftSide::Enemy, "SA-2 Site", 10.0));
        core.add(rec(TacviewRec::kGroundVehicle, 2, AircraftSide::Friendly, "M113,APC", 10.0));
        core.add(rec(TacviewRec::kShip, 3, AircraftSide::Neutral, "Frigate", 10.0));
        core.add(rec(TacviewRec::kFlare, 1, AircraftSide::Friendly, "", 10.0));
        core.add(rec(TacviewRec::kChaff, 2, AircraftSide::Unknown, "", 10.0));
        core.end_frame(10.0, out, TacviewRec::kSeriesGroundStatic | TacviewRec::kSeriesGroundMobile |
                                      TacviewRec::kSeriesCounterMeasure);
        const auto ls = lines_of(out);
        expect(ls.size() == 6, "tacview world: five objects");
        expect(ls[1].rfind("2000001,T=", 0) == 0 &&
                   ls[1].find(",Name=SA-2 Site,Type=Ground+AntiAircraft,Coalition=Enemies,Color=Red") != std::string::npos &&
                   ls[1].find("Pilot") == std::string::npos,
               "tacview world: building id 0x2000000+seq, type name, coalition");
        expect(ls[2].rfind("2000002,T=", 0) == 0 &&
                   ls[2].find(",Name=M113" + std::string(1, 92) + ",APC,Type=Ground+Heavy+Armor+Vehicle,Coalition=Allies") != std::string::npos,
               "tacview world: vehicle type and escaped name");
        expect(ls[3].find(",Name=Frigate,Type=Sea+Watercraft+Warship,Coalition=Neutrals") != std::string::npos &&
                   ls[3].rfind("2000003,T=", 0) == 0,
               "tacview world: ship type");
        expect(ls[4].rfind("3000001,T=", 0) == 0 && ls[4].find("Type=Misc+Decoy+Flare") != std::string::npos &&
                   ls[4].find("Name=") == std::string::npos && ls[4].find("Coalition") == std::string::npos,
               "tacview world: flare id 0x3000000+seq, no name, no coalition");
        expect(ls[5].rfind("3000002,T=", 0) == 0 && ls[5].find("Type=Misc+Decoy+Chaff") != std::string::npos,
               "tacview world: chaff type");
        // Same seq in different families are different objects; there is no rate limit in the core for these.
        std::string o2;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.01, 0, 0, 100, 0, 0, 0));
        TacviewRec moved = rec(TacviewRec::kGroundStatic, 1, AircraftSide::Enemy, "SA-2 Site", 10.01);
        moved.pos[0] += 1;  // an unchanged pose would not be written again
        core.add(moved);
        core.end_frame(10.01, o2, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesGroundStatic);
        expect(o2.find("2000001,T=") != std::string::npos && o2.find("10001") == std::string::npos &&
                   o2.find("-2000002") == std::string::npos && o2.find("-3000001") == std::string::npos,
               "tacview world: the same seq in two families; unlisted series are not removed");
        // An aircraft frame (aircraft and weapons only) does not remove the ground objects.
        std::string o3;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 10.1, 0, 0, 100, 0, 0, 0));
        core.end_frame(10.1, o3, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon);
        expect(o3.find("-") == std::string::npos && core.live_objects() == 6, "tacview world: an aircraft frame keeps the rest");
        // A ground frame that lacks the ship removes it.
        std::string o4;
        core.add(rec(TacviewRec::kGroundVehicle, 2, AircraftSide::Friendly, "M113,APC", 11.0));
        core.end_frame(11.0, o4, TacviewRec::kSeriesGroundStatic | TacviewRec::kSeriesGroundMobile);
        expect(count_of(o4, "-2000003" + std::string(1, 10)) == 1 && count_of(o4, "-2000001" + std::string(1, 10)) == 1 &&
                   o4.find("-3000001") == std::string::npos,
               "tacview world: objects missing from a frame of their series are removed");
        // A destroyed building: event, then removal.
        std::string o5;
        TacviewRec d = rec(TacviewRec::kGroundVehicle, 2, AircraftSide::Unknown, "", 12.0);
        d.destroyed = 1;
        core.add(d);
        core.end_frame(12.0, o5, TacviewRec::kSeriesGroundStatic | TacviewRec::kSeriesGroundMobile);
        expect(o5.find("0,Event=Destroyed|2000002|") != std::string::npos && o5.find("-2000002") != std::string::npos,
               "tacview world: a destroyed vehicle gets the event and the removal");
    }

    // Tracer rounds: identity by prediction, angles from the velocity, the core's bullet type and parent.
    {
        using namespace LazyWorks::SF2Patch::hooks;
        uint64_t next = 1;
        SlotMem m;
        const float vel[3] = {800.0f, 0.0f, 0.0f};
        double pos[3] = {0, 0, 100};
        BulletStep s = bullet_step(m, true, pos, vel, 10.0, next);
        expect(s.present && s.is_new && m.seq == 1, "bullet identity: first sighting");
        pos[0] = 40.0;  // 0.05 s at 800 m/s
        s = bullet_step(m, true, pos, vel, 10.05, next);
        expect(s.present && !s.is_new && m.seq == 1, "bullet identity: on the predicted path keeps the seq");
        pos[0] = 40.0 + 100.0 + 250.0;  // gravity and drag are small: 350 m off is another round
        s = bullet_step(m, true, pos, vel, 10.10, next);
        expect(s.present && s.is_new && m.seq == 2, "bullet identity: more than 300 m from the prediction is a new round");
        pos[0] = 0;
        s = bullet_step(m, false, pos, vel, 10.15, next);
        expect(!s.present && !m.live, "bullet identity: inactive is not present");
        s = bullet_step(m, true, pos, vel, 10.20, next);
        expect(s.is_new && m.seq == 3, "bullet identity: live again after a gap is new");
        const double nanpos[3] = {std::nan(""), 0, 0};
        s = bullet_step(m, true, nanpos, vel, 10.25, next);
        s = bullet_step(m, true, pos, vel, 10.30, next);
        expect(s.is_new, "bullet identity: a non-finite position counts as a jump");

        float ang[3];
        const float north_up[3] = {0.0f, 100.0f, 100.0f};
        angles_from_velocity(north_up, ang);
        expect(std::fabs(ang[0] - 0.785398f) < 1e-4f && std::fabs(ang[1]) < 1e-5f && ang[2] == 0.0f,
               "bullet angles: north and climbing 45 degrees");
        const float east_down[3] = {50.0f, 0.0f, -50.0f};
        angles_from_velocity(east_down, ang);
        expect(std::fabs(ang[0] + 0.785398f) < 1e-4f && std::fabs(ang[1] - 1.570796f) < 1e-4f,
               "bullet angles: heading east, diving 45 degrees");
    }
    {
        using LazyWorks::SF2Patch::hooks::AircraftSide;
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        auto bullet = [](uint64_t seq, uint64_t parent, uint8_t parent_cls, double t) {
            TacviewRec r = make_rec(seq, false, AircraftSide::Unknown, "", t, 10, 20, 30, 0.1f, 1.0f, 0.0f);
            r.obj_class = TacviewRec::kBullet;
            r.parent_seq = parent;
            r.parent_class = parent_cls;
            return r;
        };
        TacviewRec site = make_rec(7, false, AircraftSide::Enemy, "ZSU-23", 5.0, 0, 0, 0, 0, 0, 0);
        site.obj_class = TacviewRec::kGroundStatic;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 5.0, 0, 0, 100, 0, 0, 0));
        core.add(site);
        core.add(bullet(1, 1, TacviewRec::kAircraft, 5.0));
        core.add(bullet(2, 7, TacviewRec::kGroundStatic, 5.0));
        core.add(bullet(3, 0, TacviewRec::kAircraft, 5.0));
        core.add(bullet(4, 9, TacviewRec::kGroundStatic, 5.0));
        core.end_frame(5.0, out);
        const auto ls = lines_of(out);
        expect(ls.size() == 7, "tacview bullets: header-less frame with six objects");
        expect(ls[3].rfind("4000001,T=", 0) == 0 &&
                   ls[3].find(",Type=Projectile+Bullet,Coalition=Allies,Color=Blue,Parent=1") != std::string::npos &&
                   ls[3].find("Name=") == std::string::npos,
               "tacview bullets: id 0x4000000+seq, type, the player as parent, side from the parent");
        expect(ls[4].find(",Type=Projectile+Bullet,Coalition=Enemies,Color=Red,Parent=2000007") != std::string::npos,
               "tacview bullets: a ground object parent has an id in the ground range");
        expect(ls[5].find("Parent") == std::string::npos, "tacview bullets: no Parent when it could not be resolved");
        expect(ls[6].find("Parent=2000009") != std::string::npos, "tacview bullets: an unseen ground parent still gets an id");
        // Bullets are removed only by a frame of their series.
        std::string o2;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 5.1, 1, 0, 100, 0, 0, 0));
        core.end_frame(5.1, o2, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon);
        expect(o2.find("-4000001") == std::string::npos, "tacview bullets: an aircraft frame does not remove them");
        std::string o3;
        core.add(bullet(1, 1, TacviewRec::kAircraft, 5.2));
        core.end_frame(5.2, o3, TacviewRec::kSeriesBullet);
        expect(o3.find("-4000002") != std::string::npos && o3.find("-4000001") == std::string::npos &&
                   o3.find("-4000003") != std::string::npos,
               "tacview bullets: a bullet frame removes the rounds that are gone");
    }

    // Weapon type classification and the ring slot size.
    {
        using LazyWorks::SF2Patch::hooks::WeaponClass;
        using LazyWorks::SF2Patch::hooks::classify_weapon;
        expect(classify_weapon(0, 0) == WeaponClass::Bomb && classify_weapon(0, 4) == WeaponClass::Bomb &&
                   classify_weapon(1, 4) == WeaponClass::Bomb && classify_weapon(1, 5) == WeaponClass::Bomb &&
                   classify_weapon(1, 0) == WeaponClass::Rocket && classify_weapon(1, 10) == WeaponClass::Missile &&
                   classify_weapon(1, 13) == WeaponClass::Missile && classify_weapon(7, 0) == WeaponClass::Missile &&
                   classify_weapon(7, 9) == WeaponClass::Missile && classify_weapon(-5, 0) == WeaponClass::Missile,
               "weapon class: type 0 bomb, type 1 guidance 0 rocket, guided bombs bombs, other guided a missile");
        expect(sizeof(TacviewRec) == 168, "tacview: ring slot is 168 bytes");
    }

    // The writer, into a temp folder: folder creation, the file name, the name clash, content, drop and cap.
    {
        wchar_t base[MAX_PATH];
        GetTempPathW(MAX_PATH, base);
        const std::wstring root = std::wstring(base) + L"lzsf2_tv_" + std::to_wstring(GetCurrentProcessId());
        const std::wstring dir = root + L"\\Tacview";  // the writer creates this one (root must exist)
        CreateDirectoryW(root.c_str(), nullptr);
        SYSTEMTIME st{};
        st.wYear = 2026;
        st.wMonth = 11;
        st.wDay = 24;
        st.wHour = 10;
        st.wMinute = 11;
        st.wSecond = 12;
        tv_logged.clear();
        TacviewWriter w(64);
        expect(w.ready(), "tacview writer: ring allocated");
        TacviewCoreConfig cfg;
        expect(w.open(dir, st, "2026-11-24T20:15:00Z", cfg, tv_log, nullptr), "tacview writer: opens");
        for (int i = 0; i < 30; ++i) {
            if (!w.begin_frame(2)) {  // the thread is still draining the small ring
                Sleep(5);
                --i;
                continue;
            }
            w.slot(0) = make_rec(1, true, AircraftSide::Friendly, "P", i * 0.1, i, 0, 100, 0, 0, 0);
            w.slot(1) = make_rec(2, false, AircraftSide::Enemy, "E", i * 0.1, 0, i, 100, 0, 0, 0);
            w.commit_frame(i < 20 ? 2 : 1, i * 0.1);
        }
        const uint32_t dropped_before = w.dropped_frames();
        expect(!w.begin_frame(100) && w.dropped_frames() == dropped_before + 1,
               "tacview writer: a frame that cannot fit is dropped and counted");
        w.close_and_join("test");
        expect(zip_queue_wait_idle(10000), "tacview writer: the compressor finishes");
        std::string entry1;
        const std::string c1 = read_zip_entry(dir + L"\\SF2 2026-11-24 10-11-12.zip.acmi", entry1);
        {
            char* dump = nullptr;
            size_t dump_len = 0;
            FILE* df = nullptr;
            if (_dupenv_s(&dump, &dump_len, "LAZYSF2_TACVIEW_TEST_DUMP") == 0 && dump && _wfopen_s(&df, std::wstring(dump, dump + std::strlen(dump)).c_str(), L"wb") == 0 && df) {
                std::fwrite(c1.data(), 1, c1.size(), df);  // for looking at the output by hand
                std::fclose(df);
            }
            std::free(dump);
        }
        expect(c1.rfind("FileType=text/acmi/tacview\nFileVersion=2.2\n0,ReferenceTime=2026-11-24T20:15:00Z", 0) == 0,
               "tacview writer: the file is named SF2 <date time>.zip.acmi and starts with the header");
        expect(entry1 == "SF2 2026-11-24 10-11-12.acmi" && !exists(dir + L"\\SF2 2026-11-24 10-11-12.acmi"),
               "tacview writer: one entry named <name>.acmi, and the plain file is gone");
        expect(tv_logged.find("tacview: packed the recording as ") != std::string::npos, "tacview writer: the compressor logs the packed file");
        expect(count_of(c1, "\n1,T=") == 30 && count_of(c1, "\n10002,T=") == 20 && count_of(c1, "\n-10002\n") == 1,
               "tacview writer: all frames and the removal reach the file");
        expect(tv_logged.find("tacview: recording to ") != std::string::npos &&
                   count_of(tv_logged, "tacview: stopped (test)") == 1 && tv_logged.find("50 transforms") != std::string::npos,
               "tacview writer: one start line and one stop line with the counts");

        // Same second again: " (2)".
        tv_logged.clear();
        TacviewWriter w2(64);
        expect(w2.open(dir, st, "2026-11-24T20:15:00Z", cfg, tv_log, nullptr), "tacview writer: second open");
        w2.close_and_join("test");
        zip_queue_wait_idle(10000);
        expect(exists(dir + L"\\SF2 2026-11-24 10-11-12 (2).zip.acmi"),
               "tacview writer: a name clash appends (2)");

        // Size cap: stops, keeps a whole-line prefix, accepting() turns false.
        tv_logged.clear();
        SYSTEMTIME st3 = st;
        st3.wSecond = 40;
        TacviewWriter w3(64);
        expect(w3.open(dir, st3, "2026-11-24T20:15:00Z", cfg, tv_log, nullptr, 600), "tacview writer: opens with a small cap");
        for (int i = 0; i < 40 && w3.accepting(); ++i) {
            if (!w3.begin_frame(1)) {
                Sleep(5);
                continue;
            }
            w3.slot(0) = make_rec(1, true, AircraftSide::Friendly, "P", i * 0.1, i, 0, 100, 0, 0, 0);
            w3.commit_frame(1, i * 0.1);
            Sleep(2);
        }
        for (int i = 0; i < 100 && w3.accepting(); ++i) Sleep(10);
        expect(!w3.accepting(), "tacview writer: the size cap stops the recording");
        w3.close_and_join("cap test");
        zip_queue_wait_idle(10000);
        std::string entry3;
        const std::string c3 = read_zip_entry(dir + L"\\SF2 2026-11-24 10-11-40.zip.acmi", entry3);
        expect(!c3.empty() && c3.size() <= 600 && c3.back() == '\n' && count_of(tv_logged, "byte cap") == 1,
               "tacview writer: capped file is a whole-line prefix, logged once");

        // A folder that cannot be created: the failure is logged once and accepting() is false.
        tv_logged.clear();
        TacviewWriter w4(64);
        expect(w4.open(root + L"\\no\\such\\parent\\Tacview", st, "2026-11-24T20:15:00Z", cfg, tv_log, nullptr),
               "tacview writer: open returns (the thread reports the failure)");
        for (int i = 0; i < 100 && w4.accepting(); ++i) Sleep(10);
        expect(!w4.accepting() && count_of(tv_logged, "not recording") == 1,
               "tacview writer: folder failure logged once, recording off");
        w4.close_and_join("test");

        // close(true) (shutdown) never zips: the plain file stays. A stale temp file is deleted at the next start.
        {
            tv_logged.clear();
            SYSTEMTIME st5 = st;
            st5.wSecond = 50;
            const std::wstring stale = dir + L"\\old.zip.acmi.tmp";
            FILE* sf = nullptr;
            _wfopen_s(&sf, stale.c_str(), L"wb");
            if (sf) std::fclose(sf);
            TacviewWriter w5(64);
            expect(w5.open(dir, st5, "2026-11-24T20:15:00Z", cfg, tv_log, nullptr), "tacview shutdown: opens");
            while (w5.begin_frame(1) == false) Sleep(5);
            w5.slot(0) = make_rec(1, true, AircraftSide::Friendly, "P", 0.0, 1, 0, 100, 0, 0, 0);
            w5.commit_frame(1, 0.0);
            for (int i = 0; i < 200 && tv_logged.find("recording to") == std::string::npos; ++i) Sleep(10);
            expect(tv_logged.find("deleted 1 unfinished") != std::string::npos && !exists(stale),
                   "tacview zip: a stale .zip.acmi.tmp is deleted when a recording starts");
            w5.close(true, "shutdown test");
            for (int i = 0; i < 200 && !w5.idle(); ++i) Sleep(10);
            zip_queue_wait_idle(5000);
            expect(w5.idle() && exists(dir + L"\\SF2 2026-11-24 10-11-50.acmi") &&
                       !exists(dir + L"\\SF2 2026-11-24 10-11-50.zip.acmi"),
                   "tacview zip: close(true) skips the zip and keeps the plain file");
        }

        // Two recordings closing back to back: the writer is free at once, the compressor queue packs both.
        {
            tv_logged.clear();
            TacviewWriter w6(64);
            bool all_ok = true;
            for (unsigned k = 0; k < 2; ++k) {
                SYSTEMTIME s6 = st;
                s6.wSecond = static_cast<WORD>(20 + k);
                all_ok = all_ok && w6.open(dir, s6, "2026-11-24T20:15:00Z", cfg, tv_log, nullptr);
                for (int i = 0; i < 50; ++i) {
                    while (!w6.begin_frame(1)) Sleep(1);
                    w6.slot(0) = make_rec(1, true, AircraftSide::Friendly, "P", i * 0.1, i, 0, 100, 0, 0, 0);
                    w6.commit_frame(1, i * 0.1);
                }
                w6.close(false, "back to back");
                for (int i = 0; i < 500 && !w6.idle(); ++i) Sleep(2);
                all_ok = all_ok && w6.idle();
            }
            expect(all_ok, "tacview zip: the writer is idle again without waiting for the compressor");
            expect(zip_queue_wait_idle(10000), "tacview zip: the queue drains");
            std::string e1, e2;
            const std::string z1 = read_zip_entry(dir + L"\\SF2 2026-11-24 10-11-20.zip.acmi", e1);
            const std::string z2 = read_zip_entry(dir + L"\\SF2 2026-11-24 10-11-21.zip.acmi", e2);
            expect(!z1.empty() && !z2.empty() && e1 == "SF2 2026-11-24 10-11-20.acmi" && e2 == "SF2 2026-11-24 10-11-21.acmi" &&
                       !exists(dir + L"\\SF2 2026-11-24 10-11-20.acmi") && !exists(dir + L"\\SF2 2026-11-24 10-11-21.acmi") &&
                       count_of(tv_logged, "packed the recording as") == 2,
                   "tacview zip: two back-to-back recordings are both packed and logged");
        }

        // A zip that fails midway (the read stops after 1000 bytes): the plain file stays and the temp file is removed.
        {
            const std::wstring plain = dir + L"\\zt4.acmi";
            std::string big(300000, 'x');
            FILE* pf = nullptr;
            _wfopen_s(&pf, plain.c_str(), L"wb");
            if (pf) {
                std::fwrite(big.data(), 1, big.size(), pf);
                std::fclose(pf);
            }
            zip_test_fail_after(1000);
            std::wstring zp;
            uint64_t zb = 0;
            std::string err;
            const bool ok = compress_acmi(plain, zp, zb, err);
            zip_test_fail_after(0);
            expect(!ok && !err.empty() && exists(plain) && !exists(dir + L"\\zt4.zip.acmi") && !exists(dir + L"\\zt4.zip.acmi.tmp"),
                   "tacview zip: a mid-stream failure keeps the plain file and removes the temp file");
        }

        // The zip step on its own: streamed (a file larger than the read chunk), exact bytes, plain file gone.
        {
            std::string big;
            for (int i = 0; i < 120000; ++i) big += "#" + std::to_string(i) + "\n1,T=" + std::to_string(i * 7 % 1000) + "||\n";
            const std::wstring plain = dir + L"\\zt1.acmi";
            FILE* pf = nullptr;
            _wfopen_s(&pf, plain.c_str(), L"wb");
            if (pf) {
                std::fwrite(big.data(), 1, big.size(), pf);
                std::fclose(pf);
            }
            std::wstring zp;
            uint64_t zb = 0;
            std::string err;
            const bool ok = compress_acmi(plain, zp, zb, err);
            std::string en;
            const std::string back = ok ? read_zip_entry(zp, en) : std::string();
            expect(ok && zp == dir + L"\\zt1.zip.acmi" && en == "zt1.acmi" && back == big && !exists(plain) && zb > 0 && zb < big.size(),
                   "tacview zip: one entry named like the plain file, exact bytes, smaller, plain file deleted");

            // Failure: the temp name is taken by a folder. The plain file stays, an error is reported.
            const std::wstring plain2 = dir + L"\\zt2.acmi";
            _wfopen_s(&pf, plain2.c_str(), L"wb");
            if (pf) {
                std::fwrite("abc\n", 1, 4, pf);
                std::fclose(pf);
            }
            CreateDirectoryW((dir + L"\\zt2.zip.acmi.tmp").c_str(), nullptr);
            std::wstring zp2;
            expect(!compress_acmi(plain2, zp2, zb, err) && !err.empty() && exists(plain2) && !exists(dir + L"\\zt2.zip.acmi"),
                   "tacview zip: an unwritable target keeps the plain file and reports why");
            RemoveDirectoryW((dir + L"\\zt2.zip.acmi.tmp").c_str());

            // An existing zip with the target's name is never overwritten.
            const std::wstring plain3 = dir + L"\\zt3.acmi";
            _wfopen_s(&pf, plain3.c_str(), L"wb");
            if (pf) {
                std::fwrite("abc\n", 1, 4, pf);
                std::fclose(pf);
            }
            _wfopen_s(&pf, (dir + L"\\zt3.zip.acmi").c_str(), L"wb");
            if (pf) std::fclose(pf);
            expect(!compress_acmi(plain3, zp2, zb, err) && exists(plain3) && !exists(dir + L"\\zt3.zip.acmi.tmp"),
                   "tacview zip: an existing target keeps the plain file, no temp file left");
        }

        // Clean up.
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(dir.c_str());
        RemoveDirectoryW(root.c_str());
    }

    // The shared formatter: escaping and heading normalisation.
    {
        std::string s;
        append_escaped(s, "a,b\nc\xE9");
        expect(s == "a\\,b?c?", "acmi format: comma escaped, control and non-ASCII bytes replaced");
        expect(norm_deg(-90.0) == 270.0 && norm_deg(360.0) == 0.0 && norm_deg(359.999) == 0.0,
               "acmi format: heading normalised");
    }
    // Lock lines: the formatter, then change-only writing in the core.
    {
        std::string s;
        append_lock(s, 0x10002, 1);
        append_lock(s, 0x1000005, 0);
        expect(s == "10002,LockedTarget=1,LockedTargetMode=1\n1000005,LockedTargetMode=0,LockedTarget=\n",
               "acmi format: lock and lock-lost lines");
    }
    {
        TacviewCore core{TacviewCoreConfig{}};
        auto locked = [](TacviewRec r, uint64_t target) {
            r.lock_mode = 1;
            r.lock_seq = static_cast<uint32_t>(target);
            return r;
        };
        auto frame = [&](double t, uint64_t ai_target, bool with_second) {
            std::string o;
            core.add(make_rec(1, true, AircraftSide::Friendly, "P", t, 0, 0, 1000, 0, 0, 0));
            TacviewRec ai = make_rec(2, false, AircraftSide::Enemy, "E", t, 0, 3000, 1000, 0, 0, 0);
            core.add(ai_target ? locked(ai, ai_target) : ai);
            if (with_second) core.add(make_rec(3, false, AircraftSide::Enemy, "E2", t, 0, 5000, 1000, 0, 0, 0));
            core.end_frame(t, o);
            return o;
        };
        const std::string f1 = frame(1.0, 1, false);
        expect(f1.find("10002,LockedTarget=1,LockedTargetMode=1\n") != std::string::npos,
               "tacview locks: an AI's lock on the player names id 1");
        expect(f1.rfind("10002,LockedTarget") > f1.rfind("10002,T="), "tacview locks: the lock line follows the transforms");
        expect(frame(1.1, 1, false).find("LockedTarget") == std::string::npos, "tacview locks: an unchanged lock writes nothing");
        expect(frame(1.2, 3, true).find("10002,LockedTarget=10003,LockedTargetMode=1\n") != std::string::npos,
               "tacview locks: a new target is written once described (same frame, later in the list)");
        expect(frame(1.3, 0, true).find("10002,LockedTargetMode=0,LockedTarget=\n") != std::string::npos,
               "tacview locks: a lost lock is cleared");
        expect(frame(1.4, 0, true).find("LockedTarget") == std::string::npos, "tacview locks: no lock, nothing more");
        expect(frame(1.5, 99, true).find("LockedTarget") == std::string::npos, "tacview locks: an unknown target counts as no lock");
        expect(frame(1.6, 2, true).find("LockedTarget") == std::string::npos, "tacview locks: a lock on itself is ignored");
        expect(core.stats().lock_changes == 3, "tacview locks: three lock changes counted");
    }
    {  // a missile's target
        TacviewCore core{TacviewCoreConfig{}};
        std::string out;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.0, 0, 0, 1000, 0, 0, 0));
        core.add(make_rec(2, false, AircraftSide::Enemy, "E", 1.0, 0, 3000, 1000, 0, 0, 0));
        TacviewRec m = make_rec(7, false, AircraftSide::Unknown, "AIM-9B", 1.0, 0, 100, 1000, 0, 0, 0);
        m.obj_class = TacviewRec::kMissile;
        m.parent_seq = 1;
        m.lock_mode = 1;
        m.lock_seq = 2;
        core.add(m);
        core.end_frame(1.0, out);
        expect(out.find("1000007,LockedTarget=10002,LockedTargetMode=1\n") != std::string::npos,
               "tacview locks: a missile's target is written on the weapon");
    }
    {  // the target leaves while the locker still names it; a frame of other series keeps the lock
        TacviewCore core{TacviewCoreConfig{}};
        auto ai = [](double t, uint64_t target) {
            TacviewRec r = make_rec(2, false, AircraftSide::Enemy, "E", t, 0, 3000, 1000, 0, 0, 0);
            r.lock_mode = target ? 1 : 0;
            r.lock_seq = static_cast<uint32_t>(target);
            return r;
        };
        std::string o1;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.0, 0, 0, 1000, 0, 0, 0));
        core.add(make_rec(3, false, AircraftSide::Enemy, "E2", 1.0, 0, 5000, 1000, 0, 0, 0));
        core.add(ai(1.0, 3));
        core.end_frame(1.0, o1);
        expect(o1.find("10002,LockedTarget=10003,LockedTargetMode=1\n") != std::string::npos, "tacview locks: lock written");
        std::string o2;  // a weapons-only frame: aircraft not sampled
        core.end_frame(1.05, o2, TacviewRec::kSeriesWeapon);
        expect(o2.find("LockedTarget") == std::string::npos, "tacview locks: a frame of other series keeps the lock");
        std::string o3;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.1, 0, 0, 1000, 0, 0, 0));
        core.add(ai(1.1, 3));
        core.end_frame(1.1, o3, TacviewRec::kSeriesAircraft);
        expect(o3.find("-10003\n") != std::string::npos && o3.find("10002,LockedTargetMode=0,LockedTarget=\n") != std::string::npos,
               "tacview locks: the target removed while still named writes a clear");
        std::string o4;
        core.add(make_rec(1, true, AircraftSide::Friendly, "P", 1.2, 0, 0, 1000, 0, 0, 0));
        core.add(ai(1.2, 3));
        core.end_frame(1.2, o4, TacviewRec::kSeriesAircraft);
        expect(o4.find("LockedTarget") == std::string::npos, "tacview locks: the clear is written once");
    }
}

// The Gameplay row splice, on a miniature of the stock OptionsScreen.ini shape.
void gameplay_row_splice_tests() {
    tprintf("gameplay_row_splice\n");
    const std::wstring ini =
        L"[OptionsScreen]\r\nMenuItem009=GameplayOptionsSubMenu\r\nMenuItem014=OtherOptionsSubMenu\r\n\r\n"
        L"[OtherOptionsButton]\r\nMenuItemType=TEXTBUTTON\r\nTextPosition=\r\nActive=FALSE\r\n\r\n"
        L"[GameplayOptionsSubMenu]\r\nMenuItemType=SUBMENU\r\nMenuItem001=MissionStartList\r\n"
        L"MenuItem016=GameplayTitleText\r\nMenuItem032=FuelUsageText\r\n"
        L"Position=550,180\r\nWidth=450\r\nHeight=460\r\nHasBackground=FALSE\r\nActive=FALSE\r\n\r\n"
        L"[MissionStartList]\r\nMenuItemType=LIST\r\nPosition=200,0\r\n\r\n"
        L"[OtherOptionsSubMenu]\r\nMenuItemType=SUBMENU\r\nMenuItem001=OtherTitleText\r\nMenuItem002=SectionVITitleText\r\n"
        L"Position=565,130\r\nWidth=362\r\nHeight=480\r\n";
    std::wstring t = ini;
    const int id = LazyWorks::SF2Patch::hooks::splice_gameplay_row(t);
    expect(id == 33, "row takes the next free Gameplay MenuItem ID");
    auto has = [&](const wchar_t* needle) { return t.find(needle) != std::wstring::npos; };
    expect(has(L"MenuItem032=FuelUsageText\r\nMenuItem033=TacviewRecordingList\r\nMenuItem034=TacviewRecordingText\r\n"
               L"Position=550,180\r\n"),
           "row items appended after the last Gameplay item, ids unique");
    expect(has(L"[TacviewRecordingList]\r\nMenuItemType=LIST\r\nPosition=200,400\r\nWidth=240\r\nHeight=22\r\n"
               L"ListFieldSetting=MediumListField\r\n") &&
               has(L"InfoTextStringID=TXT_LAZY_TACVIEW_INFO\r\n"),
           "list at 200,400, styled like the top rows");
    expect(has(L"[TacviewRecordingText]\r\nMenuItemType=TEXT\r\nTextSetting=MediumTextLeft\r\n"
               L"TextStringID=TXT_LAZY_TACVIEW_RECORDING\r\nTextPosition=0,403\r\n"),
           "text at 0,403");
    expect(has(L"[OtherOptionsSubMenu]\r\nMenuItemType=SUBMENU\r\nMenuItem001=OtherTitleText\r\nMenuItem002="
               L"SectionVITitleText\r\nPosition=565,130\r\n") &&
               has(L"[OtherOptionsButton]\r\nMenuItemType=TEXTBUTTON\r\nTextPosition=\r\nActive=FALSE\r\n") &&
               has(L"Position=550,180\r\nWidth=450\r\nHeight=460\r\n"),
           "Other tab, Other page and Gameplay geometry stay stock");
    const std::wstring once = t;
    expect(LazyWorks::SF2Patch::hooks::splice_gameplay_row(t) == 0 && t == once, "second splice is refused, text unchanged");
    std::wstring bad = L"[OptionsScreen]\r\n";
    expect(LazyWorks::SF2Patch::hooks::splice_gameplay_row(bad) == 0 && bad == L"[OptionsScreen]\r\n", "unexpected file left unchanged");
    std::wstring empty_page = L"[GameplayOptionsSubMenu]\r\nMenuItemType=SUBMENU\r\nPosition=550,180\r\n";
    const std::wstring empty_copy = empty_page;
    expect(LazyWorks::SF2Patch::hooks::splice_gameplay_row(empty_page) == 0 && empty_page == empty_copy,
           "page without MenuItem lines left unchanged");
}

// The lobby ini as a file: prepared, decoded, resolved by item name, spliced with the menu code forced.
void lobby_ini_tests() {
    tprintf("lobby ini\n");
    using namespace LazyWorks::SF2Patch::hooks;
    const std::wstring dll = L"C:/Games/SF2/winmm.dll";
    const std::wstring def = lobby_ini_default();
    const std::wstring prepared = lobby_ini_prepare(def);
    bool ascii = !def.empty();
    for (wchar_t c : def) ascii = ascii && c < 0x80;
    expect(ascii, "the embedded lobby ini is ASCII");
    auto count = [](const std::wstring& t, const std::wstring& what) {
        size_t n = 0;
        for (size_t p = t.find(what); p != std::wstring::npos; p = t.find(what, p + what.size())) ++n;
        return n;
    };
    auto swap_names = [](std::wstring t, const std::wstring& a, const std::wstring& b) {
        const std::wstring la = L"=" + a + L"\r\n", lb = L"=" + b + L"\r\n", tmp = L"=@swap@\r\n";
        const size_t pa = t.find(la), pb = t.find(lb);
        if (pa == std::wstring::npos || pb == std::wstring::npos) return std::wstring();
        t.replace(pa, la.size(), tmp);
        t.replace(t.find(lb), lb.size(), la);
        t.replace(t.find(tmp), tmp.size(), lb);
        return t;
    };

    // lobby_ini_prepare_comments_and_lf
    const std::wstring prep = lobby_ini_prepare(L"; header\n  ; indented\n[A]\nk=1 ; kept\n\r\n\t;x\r[B]\nj=2");
    expect(prep == L"[A]\r\nk=1 ; kept\r\n\r\n[B]\r\nj=2\r\n", "lobby_ini_prepare_comments_and_lf: comment lines dropped, every line ends CRLF");
    expect(prepared.find(L"\n;") == std::wstring::npos && prepared.find(L'\n') != std::wstring::npos && count(prepared, L"\r\n") == count(prepared, L"\n"),
           "the prepared default has no comment lines and only CRLF");

    // lobby_ini_decode_*
    std::wstring out;
    const std::vector<uint8_t> u16 = {0xff, 0xfe, '[', 0, 'A', 0, ']', 0};
    expect(lobby_ini_decode(u16, out) && out == L"[A]", "lobby_ini_decode_utf16_bom");
    expect(!lobby_ini_decode({0xff, 0xfe, '[', 0, 'A'}, out) && !lobby_ini_decode({}, out), "odd-length UTF-16 and an empty file are refused");
    const std::vector<uint8_t> u8 = {0xef, 0xbb, 0xbf, '[', 'A', ']', 0xc3, 0xa9};
    expect(lobby_ini_decode(u8, out) && out == L"[A]\x00e9", "lobby_ini_decode_utf8_bom");
    expect(lobby_ini_decode({'[', 'A', ']', 0xc3, 0xa9}, out) && out == L"[A]\x00e9", "UTF-8 without a BOM");
    expect(lobby_ini_decode({'[', 'A', ']', '\n'}, out) && out == L"[A]\n", "lobby_ini_decode_ascii");
    expect(lobby_ini_decode({'[', 'A', ']', 0xe9}, out) && out == L"[A]\x00e9", "bytes that are not UTF-8 read as Latin-1");

    // lobby_items_default
    LobbyItemNumbers it;
    std::wstring missing;
    expect(resolve_lobby_items(def, it, &missing), "lobby_items_default: the default resolves");
    bool eq = true;
    auto same = [&](int a, int b) { eq = eq && a == b; };
    same(it.connect.kBack, lobby_item::kBack);
    same(it.connect.kHost, lobby_item::kHost);
    same(it.connect.kJoin, lobby_item::kJoin);
    same(it.connect.kCallsign, lobby_item::kCallsign);
    same(it.connect.kAddress, lobby_item::kAddress);
    same(it.connect.kStatus, lobby_item::kStatus);
    same(it.connect.kPassword, lobby_item::kPassword);
    for (const LobbyItemNumbers::Session* s : {&it.host, &it.join}) {
        same(s->kLeave, session_item::kLeave);
        same(s->kAction, session_item::kAction);
        same(s->kMissionButton, session_item::kMissionButton);
        same(s->kHeader, session_item::kHeader);
        same(s->kSummary, session_item::kSummary);
        same(s->kTabFlights, session_item::kTabFlights);
        same(s->kTabPilots, session_item::kTabPilots);
        same(s->kListHint, session_item::kListHint);
        same(s->kColHead, session_item::kColHead);
        same(s->kList, session_item::kList);
        same(s->kStatus, session_item::kStatus);
        same(s->kYouFly, session_item::kYouFly);
        same(s->kPaneTitle, session_item::kPaneTitle);
        same(s->kPaneInfo, session_item::kPaneInfo);
        same(s->kPaneNote, session_item::kPaneNote);
        same(s->kPaneLoadout, session_item::kPaneLoadout);
        same(s->kRowFirst, session_item::kRowFirst);
        for (int r = 0; r < session_item::kSeatRows; ++r) {
            for (int c = 0; c < 3; ++c) {
                same(s->row_label(r, c), session_item::row_label(r, c));
                same(s->row_status(r, c), session_item::row_status(r, c));
            }
            same(s->row_button(r), session_item::row_button(r));
            same(s->row_of_button(session_item::row_button(r)), r);
        }
    }
    same(it.host.kHostBriefing, session_item::kHostBriefing);
    same(it.join.kReadyLabel, session_item::kReadyLabel);
    same(it.join.kReadyOn, session_item::kReadyOn);
    namespace BI = brief_item::v2;
    const LobbyItemNumbers::Brief& b = it.brief;
    same(b.kBack, BI::kBack); same(b.kReady, BI::kReady); same(b.kReadyLabel, BI::kReadyLabel); same(b.kReadyOn, BI::kReadyOn);
    same(b.kTitle, BI::kTitle); same(b.kMission, BI::kMission); same(b.kTab, BI::kTab); same(b.kTabText, BI::kTabText);
    same(b.kTabSel, BI::kTabSel); same(b.kFlight, BI::kFlight); same(b.kFlightHead, BI::kFlightHead); same(b.kPerf, BI::kPerf);
    same(b.kLegHead, BI::kLegHead); same(b.kLeg, BI::kLeg); same(b.kScrollBar, BI::kScrollBar); same(b.kSpare, BI::kSpare);
    same(b.kRange, BI::kRange); same(b.kReason, BI::kReason); same(b.kLoadout, BI::kLoadout); same(b.kChanges, BI::kChanges);
    same(b.kHint, BI::kHint); same(b.kMapNote, BI::kMapNote); same(b.kProbe, BI::kProbe); same(b.kToHost, BI::kToHost);
    same(b.kToJoin, BI::kToJoin); same(b.kNewWp, BI::kNewWp); same(b.kTrash, BI::kTrash); same(b.kEdit, BI::kEdit);
    same(b.kPrev, BI::kPrev); same(b.kNext, BI::kNext); same(b.kZoomIn, BI::kZoomIn); same(b.kZoomOut, BI::kZoomOut);
    same(b.flight_item(3, BI::kFlTotWarn), BI::flight_item(3, BI::kFlTotWarn));
    same(b.leg_item(6, BI::kLgArriveWarn), BI::leg_item(6, BI::kLgArriveWarn));
    namespace BP = brief_item::popup;
    const LobbyItemNumbers::Popup& u = it.popup;
    same(u.kTitle, BP::kTitle); same(u.kSub, BP::kSub); same(u.kSpeedLabel, BP::kSpeedLabel); same(u.kSpeed, BP::kSpeed);
    same(u.kSpeedUnit, BP::kSpeedUnit); same(u.kAltLabel, BP::kAltLabel); same(u.kAlt, BP::kAlt); same(u.kAltUnit, BP::kAltUnit);
    same(u.kHoldLabel, BP::kHoldLabel); same(u.kHold, BP::kHold); same(u.kHoldUnit, BP::kHoldUnit); same(u.kUseCruise, BP::kUseCruise);
    same(u.kUseCruiseTick, BP::kUseCruiseTick); same(u.kApplyAlt, BP::kApplyAlt); same(u.kApplyAltTick, BP::kApplyAltTick);
    same(u.kTakeoffLabel, BP::kTakeoffLabel); same(u.kTakeoff, BP::kTakeoff); same(u.kTakeoffUnit, BP::kTakeoffUnit);
    same(u.kTotLabel, BP::kTotLabel); same(u.kTot, BP::kTot); same(u.kTotUnit, BP::kTotUnit); same(u.kEffect, BP::kEffect);
    same(u.kEffectValue, BP::kEffectValue); same(u.kNote, BP::kNote); same(u.kError, BP::kError); same(u.kReset, BP::kReset);
    same(u.kClose, BP::kClose); same(u.kAccept, BP::kAccept);
    namespace BC = brief_item::changes;
    const LobbyItemNumbers::Changes& c = it.changes;
    same(c.kTitle, BC::kTitle); same(c.kSub, BC::kSub); same(c.kRow, BC::kRow); same(c.kUp, BC::kUp); same(c.kDown, BC::kDown);
    same(c.kRange, BC::kRange); same(c.kEmpty, BC::kEmpty); same(c.kError, BC::kError); same(c.kProbe, BC::kProbe); same(c.kClose, BC::kClose);
    same(c.row_item(7, BC::kUndo), BC::row_item(7, BC::kUndo));
    expect(eq, "lobby_items_default: every resolved item number equals today's constant");
    expect(lobby_items().brief.kNewWp == BI::kNewWp && lobby_items().connect.kStatus == lobby_item::kStatus, "lobby_items() starts as the default's numbers");

    // lobby_ini_forces_menu_code
    std::wstring other = prepared;
    for (size_t p = other.find(kLobbyMenuCodeToken); p != std::wstring::npos; p = other.find(kLobbyMenuCodeToken, p + 1))
        other.replace(p, std::wstring(kLobbyMenuCodeToken).size(), L"X");
    expect(count(other, L"MenuCodeDLL=X\r\n") == 6, "the override carries its own MenuCodeDLL in all six screens");
    const std::wstring sys = L"[MenuSystem]\r\nStartMenu=MainScreen\r\n";
    std::wstring s = sys, why;
    LobbyItemNumbers got;
    expect(splice_lobby_screen(s, dll, other, &got, &why), "lobby_ini_forces_menu_code: the override splices");
    expect(count(s, L"MenuCodeDLL=" + dll + L"\r\n") == 6 && s.find(L"MenuCodeDLL=X") == std::wstring::npos,
           "the spliced text has the mod's menu code in each of the six screens and none of the override's");
    expect(got.brief.kNewWp == BI::kNewWp && got.host.kHostBriefing == session_item::kHostBriefing, "the splice returns the item numbers");
    std::wstring bare = sys;
    expect(splice_lobby_screen(bare, dll, prepared, nullptr, nullptr), "a null items and why are fine");
    {  // lobby_system_menu_conditional: the icon is the last item of the four full screens, and only with [SystemPopupMenu] to open
        std::wstring with = sys + L"\r\n[SystemPopupMenu]\r\nMenuType=PULLDOWN_MENU\r\n", without = sys;
        LobbyItemNumbers w, wo;
        expect(splice_lobby_screen(with, dll, prepared, &w, nullptr) && splice_lobby_screen(without, dll, prepared, &wo, nullptr),
               "lobby_system_menu_conditional: both splice");
        expect(count(with, L"=LazyLobbySystemMenu\r\n") == 4 && count(without, L"=LazyLobbySystemMenu\r\n") == 0,
               "the four full screens list the icon with the popup section, and none without it");
        expect(w.connect.kSysMenu == lobby_item::kCount + 1 && w.host.kSysMenu == session_item::kHostBriefing + 1 &&
                   w.join.kSysMenu == session_item::kReadyOn + 1 && w.brief.kSysMenu == BI::kCount + 1,
               "the icon is last on each screen, so no other number moves");
        expect(wo.connect.kSysMenu == 0 && wo.host.kSysMenu == 0 && wo.join.kSysMenu == 0 && wo.brief.kSysMenu == 0 &&
                   wo.brief.kNewWp == BI::kNewWp && wo.connect.kBack == lobby_item::kBack,
               "without the popup section the icon is 0 and the other numbers are unchanged");
        LobbyItemNumbers d;
        expect(resolve_lobby_items(prepared, d, nullptr) && d.connect.kSysMenu == lobby_item::kCount + 1, "the default ini resolves the icon as an optional item");
    }
    std::wstring nokey = prepared;  // a screen without a MenuCodeDLL line gets one
    for (size_t p = nokey.find(L"MenuCodeDLL="); p != std::wstring::npos; p = nokey.find(L"MenuCodeDLL=", p)) nokey.erase(p, nokey.find(L"\r\n", p) + 2 - p);
    std::wstring added = sys;
    expect(splice_lobby_screen(added, dll, nokey, nullptr, nullptr) && count(added, L"MenuCodeDLL=" + dll + L"\r\n") == 6, "a missing MenuCodeDLL line is added");

    // lobby_ini_missing_item_falls_back
    std::wstring gone = prepared;
    const size_t sb = gone.find(L"\r\n[LazyLobbyStatus]\r\n");
    const size_t se = gone.find(L"\r\n\r\n", sb + 2);
    const size_t line = gone.find(L"MenuItem011=LazyLobbyStatus\r\n");
    expect(sb != std::wstring::npos && se != std::wstring::npos && line != std::wstring::npos, "the default has the status item");
    gone.erase(sb + 2, se - sb);
    gone.erase(gone.find(L"MenuItem011=LazyLobbyStatus\r\n"), 29);
    std::wstring t = sys;
    why.clear();
    expect(!splice_lobby_screen(t, dll, gone, nullptr, &why) && t == sys && why.find(L"LazyLobbyStatus") != std::wstring::npos,
           "lobby_ini_missing_item_falls_back: a missing item rejects the override and names it");
    expect(!resolve_lobby_items(gone, it, &missing) && missing == L"LazyLobbyStatus", "resolve_lobby_items names the missing item");

    // lobby_ini_missing_item_section: the MenuItem line stays, its section goes
    std::wstring nosect = prepared;
    const size_t nb = nosect.find(L"\r\n[LazyLobbyStatus]\r\n");
    const size_t ne = nosect.find(L"\r\n\r\n", nb + 2);
    expect(nb != std::wstring::npos && ne != std::wstring::npos, "the default has the status section");
    nosect.erase(nb + 2, ne - nb);
    t = sys;
    why.clear();
    expect(!splice_lobby_screen(t, dll, nosect, nullptr, &why) && t == sys && why.find(L"LazyLobbyStatus") != std::wstring::npos,
           "lobby_ini_missing_item_section: a MenuItem line without its section rejects the override and names it");

    // lobby_ini_range_order
    const std::wstring swapped = swap_names(prepared, L"LazyHostRowLabel1Own", L"LazyHostRowLabel1Other");
    expect(!swapped.empty(), "the default has the seat row names");
    t = sys;
    why.clear();
    expect(!splice_lobby_screen(t, dll, swapped, nullptr, &why) && t == sys && !why.empty(), "lobby_ini_range_order: two seat-row names swapped reject the override");
    const std::wstring swapped_tabs = swap_names(prepared, L"LazyBriefV2Tab1", L"LazyBriefV2Tab2");
    t = sys;
    expect(!swapped_tabs.empty() && !splice_lobby_screen(t, dll, swapped_tabs, nullptr, nullptr), "the brief's tab range must stay in order");

    // lobby_ini_over_budget
    t = sys;
    why.clear();
    expect(!splice_lobby_screen(t, dll, prepared + std::wstring(100001, L' '), nullptr, &why) && t == sys && !why.empty(),
           "lobby_ini_over_budget: text over the budget is refused");
    // a section missing
    std::wstring nosec = prepared;
    nosec.replace(nosec.find(L"[LazyChgClose]"), 14, L"[LazyChgClosed]");
    t = sys;
    expect(!splice_lobby_screen(t, dll, nosec, nullptr, nullptr), "a renamed item section leaves its MenuItem line without one: refused");
    t = sys;
    expect(splice_lobby_screen(t, dll, prepared + L"[Unused]\r\nX=1\r\n", nullptr, nullptr), "a stray section nothing names is harmless");
    std::wstring noscreen = prepared;
    noscreen.replace(noscreen.find(L"[LazyLobbyBriefChanges]"), 23, L"[LazyLobbyBriefChangeX]");
    t = sys;
    why.clear();
    expect(!splice_lobby_screen(t, dll, noscreen, nullptr, &why) && why.find(L"LazyLobbyBriefChanges") != std::wstring::npos, "a missing screen section is named");
}

// The lobby geometry: [LazySF2LobbyLayout] of the lobby ini, read at run time (defaults = the compiled constants).
void lobby_geometry_tests() {
    tprintf("lobby geometry\n");
    using namespace LazyWorks::SF2Patch::hooks;
    const std::vector<std::wstring> keys = lobby_geometry_keys();
    {
        std::vector<std::wstring> defaulted;
        expect(lobby_geometry_has_section(L"[Other]\r\n [lazysf2lobbylayout] \r\nMap=1,2,3,4\r\n") && !lobby_geometry_has_section(L"[Other]\r\nMap=1,2,3,4\r\n") &&
                   lobby_geometry_has_section(lobby_ini_default()),
               "geometry: the layout section is found by its header, any case");
        const LobbyGeometry g = parse_lobby_geometry(L"[LazySF2LobbyLayout]\r\n", &defaulted);
        expect(!keys.empty() && defaulted == keys, "lobby_geometry_defaults: an empty section lists every key");
        expect(g.brief.kMap.x == 16 && g.brief.kMap.y == 146 && g.brief.kMap.w == 660 && g.brief.kMap.h == 470, "an empty section gives the default map");
        defaulted.clear();
        const LobbyGeometry bad = parse_lobby_geometry(L"[LazySF2LobbyLayout]\r\nMap=abc\r\n", &defaulted);
        expect(bad.brief.kMap.x == 16 && bad.brief.kMap.w == 660 && std::find(defaulted.begin(), defaulted.end(), L"Map") != defaulted.end() &&
                   defaulted.size() == keys.size(),
               "Map=abc keeps the default and is listed");
        defaulted.clear();
        parse_lobby_geometry(L"[LazySF2LobbyLayout]\r\nMap=1,2,3\r\nBack=1,2,300\r\nLegStep=x\r\nToolX=1,2\r\n", &defaulted);
        expect(std::count(defaulted.begin(), defaulted.end(), L"Map") == 1 && std::count(defaulted.begin(), defaulted.end(), L"Back") == 1 &&
                   std::count(defaulted.begin(), defaulted.end(), L"LegStep") == 1 && std::count(defaulted.begin(), defaulted.end(), L"ToolX") == 1,
               "a short rect, a colour over 255, a non-number and a short list are all refused");
    }
    {
        std::vector<std::wstring> defaulted;
        const LobbyGeometry g = parse_lobby_geometry(lobby_ini_default(), &defaulted);
        const LobbyGeometry d;
        expect(defaulted.empty(), "lobby_geometry_default_ini: the embedded default names every key");
        expect(lobby_geometry_section(g) == lobby_geometry_section(d), "the embedded default equals the defaults");
        const std::wstring prepared = lobby_ini_prepare(lobby_ini_default());
        std::vector<std::wstring> again;
        parse_lobby_geometry(prepared, &again);
        expect(again.empty(), "the prepared default parses too");
        std::vector<std::wstring> back;
        const LobbyGeometry rt = parse_lobby_geometry(lobby_geometry_section(d), &back);
        expect(back.empty() && lobby_geometry_section(rt) == lobby_geometry_section(d), "the section text reads back");
        expect(std::set<std::wstring>(keys.begin(), keys.end()).size() == keys.size(), "no key is listed twice");
    }
    {
        std::vector<std::wstring> defaulted;
        const LobbyGeometry g = parse_lobby_geometry(
            L"[Other]\r\nMap=1,1,1,1\r\n[LazySF2LobbyLayout]\r\nMap=40,72,620,564\r\n map = 1, 2, 3, 4 \r\nBack=1,2,3\r\nSessionTabY=200\r\nToolX=1,2,3,4,5,6,7\r\n",
            &defaulted);
        expect(g.brief.kMap.x == 40 && g.brief.kMap.y == 72 && g.brief.kMap.w == 620 && g.brief.kMap.h == 564, "lobby_geometry_override: Map is the override");
        expect(g.deco.kBack == 0x010203 && g.session.kTabY == 200 && g.brief.kTabY == 60 && g.brief.kToolX[6] == 7, "colour, session key, a brief key of the same name and a list");
        expect(std::find(defaulted.begin(), defaulted.end(), L"Map") == defaulted.end() && defaulted.size() == keys.size() - 4, "the keys given are not listed as defaulted");
    }
    {
        const LobbyGeometry g;
        const auto& b = g.brief;
        const auto& s = g.session;
        auto is = [](const LobbyGeometry::Rect& r, int x, int y, int w, int h) { return r.x == x && r.y == y && r.w == w && r.h == h; };
        // Literal values of the built-in layout: a change here is a visible change of the lobby screens.
        expect(s.kTabY == 168 && s.kTabFlightsX == 380 && s.kTabPilotsX == 480 && s.kHintX == 590 && s.kHintY == 172 && s.kHeadY == 192 &&
                   s.kListX == 380 && s.kListY == 214 && s.kListW == 560 && s.kListH == 330 && s.kRowStep == 22 && s.kListRows() == 15 &&
                   s.kPaneX == 108 && s.kPaneTitleY == 282 && s.kPaneInfoY == 312 && s.kSeatY == 340 && s.kSeatStep == 22 &&
                   s.kSeatStatusX == 290 && s.kPaneNoteY == 432 && s.kPaneLoadoutY == 454,
               "geometry defaults: session_layout");
        expect(s.kTabRuleDy == 18 && s.kTabRuleH == 2 && s.kTabFlightsW == 79 && s.kTabPilotsW == 65 && s.kTabRule == 0xbfbe86, "geometry defaults: the tab rules");
        expect(s.kColOffset[0] == 0 && s.kColOffset[1] == 160 && s.kColOffset[2] == 240 && s.kColOffset[3] == 325 && s.kColOffset[4] == 410 &&
                   s.kColLimit[0] == 0 && s.kColLimit[1] == 78 && s.kColLimit[2] == 80 && s.kColLimit[3] == 80 && s.kColLimit[4] == 130,
               "geometry defaults: the picker's columns");
        expect(is(b.kTopBar, 0, 0, 1024, 50) && is(b.kBar, 0, 672, 1024, 46) && is(b.kHintStrip, 0, 718, 1024, 50) && is(b.kToolbar, 16, 100, 660, 40) &&
                   is(b.kMap, 16, 146, 660, 470) && is(b.kFlights, 688, 100, 320, 184) && is(b.kLegs, 688, 292, 320, 326) &&
                   is(b.kLegRowsBox, 688, 324, 320, 196) && is(b.kScrollRow, 688, 522, 320, 30) && is(b.kReasonBox, 694, 556, 308, 58) &&
                   is(b.kLoadoutBox, 688, 626, 154, 38) && is(b.kChangesBox, 854, 626, 154, 38) && is(b.kModal, 272, 150, 480, 400) &&
                   is(b.kChangesModal, 232, 150, 560, 400),
               "geometry defaults: every Rect of the briefing");
        expect(b.kTopBarH == 50 && b.kBarY == 672 && b.kBarH == 46 && b.kHintY == 718 && b.kHintH == 50 && b.kBarTextY == 694 && b.kBackX == 48 &&
                   b.kRightX == 976 && b.kMissionX == 52 && b.kMissionY == 17 && b.kHintTextX == 512 && b.kHintTextY == 743 && b.kTabX == 16 &&
                   b.kTabY == 60 && b.kTabStep == 198 && b.kTabW == 194 && b.kTabH == 32 && b.kTabTextDx == 14 && b.kTabTextDy == 8 &&
                   b.kTabEdgeH == 2 && b.kTabChars() == 20 && b.kToolY == 100 && b.kToolSize == 40 && b.kToolIcon == 32,
               "geometry defaults: the frame and tabs");
        expect(b.kToolX[0] == 16 && b.kToolX[1] == 62 && b.kToolX[2] == 108 && b.kToolX[3] == 169 && b.kToolX[4] == 215 && b.kToolX[5] == 276 &&
                   b.kToolX[6] == 322,
               "geometry defaults: the toolbar's icons");
        expect(b.kColX == 688 && b.kColW == 320 && b.kPadX == 10 && b.kFlightHeadY == 108 && b.kFlightRuleY == 128 && b.kFlightY == 130 &&
                   b.kFlightStep == 32 && b.kFlightTextDy == 8 && b.kFlightNameX == 716 && b.kFlightTakeoffX == 858 && b.kFlightTotX == 928 &&
                   b.kFlightNameChars() == 17 && b.kFlightClickX == 696 && b.kPerfY == 262 && b.kPerfChars() == 37 && b.kFlightTimesX() == 854,
               "geometry defaults: the flight table");
        expect(b.kLegHeadY == 300 && b.kLegRuleY == 320 && b.kLegY == 324 && b.kLegStep == 28 && b.kLegTextDy == 5 && b.kLegNameX == 698 &&
                   b.kLegSpeedX == 810 && b.kLegAltX == 858 && b.kLegArriveX == 926 && b.kLegNameChars() == 13 && b.kLegClickX == 696 &&
                   b.kScrollY == 526 && b.kRangeX == 815 && g.kBarSpacing() == 5 && b.kScrollBarW == 16 && b.kReasonX == 700 && b.kReasonY == 560 &&
                   b.kReasonStep == 18 && b.kReasonChars() == 37 && b.kRowInset == 4 && b.kRowGap == 2 && b.kSwatchW == 14 && b.kSwatchH == 4 &&
                   b.kSwatchDy == 14 && b.kHintChars == 100,
               "geometry defaults: the legs panel and the rows");
        expect(b.kModalTitleX == 292 && b.kModalTitleY == 166 && b.kModalSubX == 732 && b.kModalFieldY == 212 && b.kModalFieldStep == 42 &&
                   b.kModalLabelX == 292 && b.kModalInputX == 462 && b.kModalInputW == 130 && b.kModalInputH == 32 && b.kModalUnitX == 602 &&
                   b.kModalEffectY == 348 && b.kModalEffectStep == 24 && b.kModalNoteY == 424 && b.kModalNoteStep == 18 && b.kModalButtonY == 486 &&
                   b.kModalButton == 48 && b.kModalCloseX == 626 && b.kModalAcceptX == 684 && b.kModalLabelDy == 8 && b.kModalInputDy == 5 &&
                   b.kModalSubDy == 10 && b.kModalCruiseDx == 24 && b.kModalCloseIcon == 24 && b.kModalAcceptIcon == 32 &&
                   b.kModalTitleChars == 28 && b.kModalErrorChars == 27 && b.kModalApplyY == 330 && b.kModalTickDx == 24 && b.kModalErrorX == 402 &&
                   b.kModalResetX == 292 && b.kModalLineY() == 502,
               "geometry defaults: the edit popup");
        expect(b.kChangesTitleX == 252 && b.kChangesTitleY == 166 && b.kChangesSubX == 772 && b.kChangesRowY == 208 && b.kChangesRowStep == 28 &&
                   b.kChangesRowDy == 4 && b.kChangesTextX == 252 && b.kChangesUndoX == 728 && b.kChangesRowChars() == 58 && b.kChangesScrollY == 444 &&
                   b.kChangesUpX == 252 && b.kChangesDownX == 760 && b.kChangesRangeX == 440 && b.kChangesCloseX == 724 && b.kChangesErrorX == 252 &&
                   b.kChangesErrorChars() == 58,
               "geometry defaults: the changes popup");
        const auto& d = g.deco;
        expect(d.kBack == 0x1b2026 && d.kPanel == 0x232a31 && d.kEdge == 0x4a5563 && d.kAmber == 0xe8b04a && d.kAmberFill == 0x3a2f18 &&
                   d.kBarBack == 0x14181d && d.kGood == 0x9ad08a && d.kWarn == 0xe8b04a && d.kTab == 0x2a3038 && d.kTextSelected == 0x3008dc &&
                   d.kTextRed == 0xf0a8a0 && d.kTextDefault == 0xb8c0c9 && d.kBlackBar == 0x050607 && d.kIssueFill == 0x3a1f1f &&
                   d.kIssueEdge == 0xe5534b,
               "geometry defaults: the deco palette");
    }
}

void lobby_splice_tests() {
    tprintf("lobby splice\n");
    using namespace LazyWorks::SF2Patch::hooks;
    // Synthetic fragments shaped like the stock files (no game text).
    const std::wstring main =
        L"[MainScreen]\r\nMenuItem005=MultiplayerHotspot\r\n\r\n"
        L"[MultiplayerHotspot]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=NetworkConnectScreen\r\n"
        L"TextSetting=MainMenuText\r\nTextPosition=790,438\r\nActive=FALSE\r\nEnabled=FALSE\r\n\r\n"
        L"[PilotRecordHotspot]\r\nTextPosition=790,513\r\nActive=FALSE\r\n\r\n"
        L"[OptionsHotspot]\r\nTextPosition=790,568\r\n\r\n"
        L"[QuitHotspot]\r\nTextPosition=894,654\r\n";
    std::wstring m = main;
    expect(splice_main_screen_button(m), "main screen button spliced");
    expect(m.find(L"[MultiplayerHotspot]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=NetworkConnectScreen\r\n"
                  L"TextSetting=MainMenuText\r\nTextPosition=790,478\r\nActive=TRUE\r\nEnabled=TRUE\r\n\r\n") !=
               std::wstring::npos,
           "button active, enabled, large style one step below Campaign; keys changed in place");
    expect(m.find(L"[PilotRecordHotspot]\r\nTextPosition=790,545\r\nActive=FALSE\r\n") != std::wstring::npos &&
               m.find(L"[OptionsHotspot]\r\nTextPosition=790,600\r\n") != std::wstring::npos &&
               m.find(L"[QuitHotspot]\r\nTextPosition=894,654\r\n") != std::wstring::npos,
           "Pilot Record and Options move down, EXIT stays");

    std::wstring last = L"[MultiplayerHotspot]\r\nDestinationMenu=NetworkConnectScreen";  // no newline, missing keys
    expect(splice_main_screen_button(last) &&
               last == L"[MultiplayerHotspot]\r\nDestinationMenu=NetworkConnectScreen\r\nActive=TRUE\r\nEnabled=TRUE\r\n"
                       L"TextSetting=MainMenuText\r\nTextPosition=790,478\r\n",
           "missing keys are added at the end of the last section");
    std::wstring other = L"[MultiplayerHotspot]\r\nDestinationMenu=SomeOtherScreen\r\nActive=FALSE\r\n";
    const std::wstring other_copy = other;
    expect(!splice_main_screen_button(other) && other == other_copy, "a button going elsewhere is left hidden");
    std::wstring none = L"[MainScreen]\r\nMenuItem001=X\r\n";
    expect(!splice_main_screen_button(none) && none == L"[MainScreen]\r\nMenuItem001=X\r\n", "no button section: unchanged");

    const std::wstring sys = L"[MenuSystem]\r\nStartMenu=MainScreen\r\n\r\n#include \"MenuSetting.ini\"\r\n";
    const std::wstring dll = L"C:\\Games\\Strike Fighters 2 (x86)\\winmm.dll";
    const std::wstring prepared = lobby_ini_prepare(lobby_ini_default());
    auto splice = [&](std::wstring& text, const std::wstring& d) { return splice_lobby_screen(text, d, prepared, nullptr, nullptr); };
    std::wstring s = sys;
    expect(splice(s, dll), "lobby screens spliced");
    expect(s.rfind(sys, 0) == 0, "stock text kept in front");

    // A section's text, from its header to the blank line that ends it.
    auto section = [&](const std::wstring& name) {
        const size_t b = s.find(L"\r\n[" + name + L"]\r\n");
        if (b == std::wstring::npos) return std::wstring();
        const size_t e = s.find(L"\r\n\r\n", b + 2);
        return s.substr(b + 2, (e == std::wstring::npos ? s.size() : e) - b - 2);
    };
    auto item_name = [&](const std::wstring& screen, int n) {
        wchar_t key[24];
        swprintf_s(key, L"MenuItem%03d=", n);
        const std::wstring sec = section(screen);
        const size_t p = sec.find(key);
        if (p == std::wstring::npos) return std::wstring();
        const size_t v = p + 12;
        return sec.substr(v, sec.find(L"\r\n", v) - v);
    };
    auto items = [&](const std::wstring& screen) {
        int n = 0;
        while (!item_name(screen, n + 1).empty()) ++n;
        return n;
    };
    auto has = [&](const std::wstring& screen, int n, const std::wstring& line) {
        return section(item_name(screen, n)).find(line + L"\r\n") != std::wstring::npos;
    };

    const std::wstring c = kLobbyScreen, h = kLobbyHostScreen, j = kLobbyJoinScreen;
    expect(section(c).find(L"MenuCodeDLL=" + dll + L"\r\n") != std::wstring::npos &&
               section(h).find(L"MenuCodeDLL=" + dll + L"\r\n") != std::wstring::npos &&
               section(j).find(L"MenuCodeDLL=" + dll + L"\r\n") != std::wstring::npos,
           "three screens, each with this DLL as menu code");
    expect(items(c) == lobby_item::kCount && items(h) == session_item::kHostBriefing && items(j) == session_item::kReadyOn,
           "contiguous item counts: connect 16, join 53 (with its Ready label and tick), host 53");
    expect(has(c, lobby_item::kBack, L"DestinationMenu=MainScreen") &&
               has(c, lobby_item::kHost, L"DestinationMenu=" + h) && has(c, lobby_item::kJoin, L"DestinationMenu=" + j),
           "connect: Back to the main menu, Host and Join to their screens");
    expect(has(c, lobby_item::kAddress, L"MenuItemType=EDIT") && has(c, lobby_item::kAddress, L"TextBufferSize=64") &&
               has(c, lobby_item::kCallsign, L"MenuItemType=TEXT") && has(c, lobby_item::kStatus, L"MenuItemType=TEXT"),
           "connect: callsign text, 63-character address field, status text at the menu code's numbers");
    bool one_edit = true;
    for (const std::wstring& screen : {h, j}) {
        for (int n = 1; n <= items(screen); ++n) one_edit &= !has(screen, n, L"MenuItemType=EDIT");
    }
    expect(one_edit, "the connect screen is the only one with an EDIT field");
    bool session = true;
    for (const std::wstring& screen : {h, j}) {
        session &= has(screen, session_item::kLeave, L"DestinationMenu=" + c) &&
                   has(screen, session_item::kAction, L"MenuItemType=TEXTBUTTON") &&
                   has(screen, session_item::kMissionButton, L"MenuItemType=TEXTBUTTON") &&
                   has(screen, session_item::kHeader, L"MenuItemType=TEXT") &&
                   has(screen, session_item::kSummary + 2, L"MenuItemType=TEXT") &&
                   has(screen, session_item::kStatus, L"MenuItemType=TEXT") &&
                   has(screen, session_item::kYouFly, L"MenuItemType=TEXT");
        for (int r = 0; r < session_item::kSeatRows; ++r)
            session &= has(screen, session_item::row_button(r), L"MenuItemType=TEXTBUTTON") &&
                       has(screen, session_item::row_button(r), L"DestinationMenu=") &&
                       has(screen, session_item::row_button(r), L"TextStringID=" + std::wstring(session_item::kLobbyRowBlankKey)) &&
                       has(screen, session_item::row_label(r, session_item::kRowOwn), L"TextSetting=LazyRowOwnText") &&
                       has(screen, session_item::row_label(r, session_item::kRowOther), L"TextSetting=LazyRowOtherText") &&
                       has(screen, session_item::row_label(r, session_item::kRowOpen), L"TextSetting=LazyRowOpenText") &&
                       has(screen, session_item::row_status(r, session_item::kRowOpen), L"TextSetting=LazyRowOpenText") &&
                       session_item::row_of_button(session_item::row_button(r)) == r &&
                       session_item::row_of_button(session_item::row_status(r, 0)) == -1 &&
                       has(screen, session_item::row_status(r, 0), L"MenuItemType=TEXT") &&
                       has(screen, session_item::row_status(r, 0), L"TextStringID=" + std::wstring(kLobbyBlankKey));
    }
    expect(session, "host and join: Leave, buttons, header, summary lines, status, 4 seat rows (3 coloured labels, a button, 3 coloured statuses)");
    {
        // The picker: two tab buttons, five column headings, one TEXTLIST whose selection stays and which posts no events,
        // laid out from session_layout (the one place the positions live).
        namespace L = session_layout;
        const LobbyGeometry geo0;
        const auto& SL = geo0.session;
        bool picker_ok = true;
        for (const std::wstring& screen : {h, j}) {
            picker_ok &= has(screen, session_item::kTabFlights, L"MenuItemType=TEXTBUTTON") &&
                         has(screen, session_item::kTabPilots, L"MenuItemType=TEXTBUTTON") &&
                         has(screen, session_item::kTabFlights, L"TextPosition=380,168") &&
                         has(screen, session_item::kListHint, L"MenuItemType=TEXT") &&
                         has(screen, session_item::kList, L"MenuItemType=TEXTLIST") &&
                         has(screen, session_item::kList, L"StickySelection=TRUE") &&
                         has(screen, session_item::kList, L"GenerateEventMessage=FALSE") &&
                         has(screen, session_item::kList, L"Position=" + std::to_wstring(SL.kListX) + L"," + std::to_wstring(SL.kListY)) &&
                         has(screen, session_item::kList, L"Width=" + std::to_wstring(SL.kListW)) &&
                         has(screen, session_item::kList, L"Height=" + std::to_wstring(SL.kListH)) &&
                         has(screen, session_item::kList, L"ScrollBarSetting=ScrollBarSetting");
            for (int col = 0; col < L::kColumns; ++col) {
                wchar_t key[40];
                swprintf_s(key, L"ColumnOffset[%02d]=%d", col + 1, SL.kColOffset[col]);
                picker_ok &= has(screen, session_item::kList, key) && has(screen, session_item::kColHead + col, L"MenuItemType=TEXT");
                swprintf_s(key, L"WidthLimit[%02d]=%d", col + 1, SL.kColLimit[col]);
                picker_ok &= has(screen, session_item::kList, key) == (SL.kColLimit[col] != 0);
            }
            picker_ok &= !has(screen, session_item::kList, L"ColumnOffset[06]=0");
        }
        expect(picker_ok, "host and join: Flights and Pilots tab buttons, five column headings and the TEXTLIST (sticky selection, no events, session_layout geometry)");
        // The seats pane's four rows (and their text items) lie inside the left column, clear of the list.
        expect(SL.kSeatY + SL.kSeatStep * (session_item::kSeatRows - 1) < SL.kPaneNoteY && SL.kSeatStatusX < SL.kListX &&
                   SL.kListY + SL.kListH < 575 && session_item::row_of_button(session_item::kCount) == -1 &&
                   session_item::kRowFirst == session_item::kPaneLoadout + 1,
               "the seats pane and the list do not overlap, and the seat rows follow the pane's items");
    }
    expect(s.find(L"[LazyRowOwnText]\r\n") != std::wstring::npos && s.find(L"ForegroundColor=110,230,110\r\n") != std::wstring::npos &&
               s.find(L"[LazyRowOpenText]\r\n") != std::wstring::npos,
           "the three row colour styles are defined");
    expect(has(c, lobby_item::kPassword, L"MenuItemType=EDIT") && has(c, lobby_item::kPassword, L"TextBufferSize=32") &&
               has(c, lobby_item::kPassword, L"EditFieldSetting=EditFieldSetting"),
           "connect: the Session password field (31 characters) at the menu code's number");
    expect(has(h, session_item::kAction, L"TextStringID=TXT_LAZY_LOBBY_LAUNCH") &&
               has(j, session_item::kAction, L"TextStringID=TXT_LAZY_BRIEF_B16") && has(j, session_item::kReadyLabel, L"TextStringID=TXT_LAZY_LOBBY_READY") &&
               has(j, session_item::kReadyOn, L"TextSetting=LazyBriefReadyOn") &&
               has(h, session_item::kLeave, L"TextStringID=TXT_LAZY_LOBBY_CLOSE") &&
               has(j, session_item::kLeave, L"TextStringID=TXT_LAZY_LOBBY_LEAVE"),
           "Launch/Close session on the host screen, Ready/Leave on the join screen");

    {   // v2: one brief screen (boards 20 and 21).
        namespace BI = brief_item::v2;
        namespace BL = brief_layout::v2;
        const LobbyGeometry geo1;
        const auto& GB = geo1.brief;
        const std::wstring scr = kLobbyBriefScreen;
        size_t count = 0;
        for (size_t p = s.find(L"[" + scr + L"]\r\n"); p != std::wstring::npos; p = s.find(L"[" + scr + L"]\r\n", p + 1)) ++count;
        expect(count == 1 && s.find(L"LazyBriefOv") == std::wstring::npos && s.find(L"LazyBriefRt") == std::wstring::npos &&
                   s.find(L"LazyBriefAb") == std::wstring::npos && s.find(L"LazyBriefCh") == std::wstring::npos &&
                   s.find(L"LazyLobbyRouteScreen") == std::wstring::npos && s.find(L"LazyLobbyAbsorbScreen") == std::wstring::npos &&
                   s.find(L"LazyLobbyChangesScreen") == std::wstring::npos && std::wstring(kLobbyBriefPopup) != scr &&
                   std::wstring(kLobbyBriefChanges) != scr && std::wstring(kLobbyBriefPopup) != std::wstring(kLobbyBriefChanges) &&
                   s.find(L"[" + std::wstring(kLobbyBriefChanges) + L"]\r\n") != std::wstring::npos &&
                   section(scr).find(L"MenuCodeDLL=" + dll + L"\r\n") != std::wstring::npos && items(scr) == BI::kCount,
               "v2_splice_one_screen: one brief screen with this DLL, none of the four v1 screens, the changes list spliced as its own screen");
        const size_t v2_added = s.size() - sys.size();
        expect(v2_added < 92472u && v2_added <= static_cast<size_t>(kLobbySpliceBudget) && kLobbySpliceBudget + 20000 <= kLobbyIniHeadroom,
               "v2_splice_budget: under the four-screen splice (92472 characters) and inside the raised headroom");

        // Every item number is used once: the groups tile 1..kCount, and the spliced names are all different.
        bool tiled = true;
        int next = 1;
        for (const BI::Range& g : BI::kGroups) {
            tiled &= g.first == next && g.count > 0;
            next = g.first + g.count;
        }
        std::set<std::wstring> names;
        for (int n = 1; n <= items(scr); ++n) names.insert(item_name(scr, n));
        expect(tiled && next == BI::kCount + 1 && static_cast<int>(names.size()) == BI::kCount && BI::kSplicedCount + 7 == BI::kCount &&
                   BI::kNewWp == BI::kSplicedCount + 1 && BI::kZoomOut == BI::kCount,
               "v2_items_unique: no item number twice, the seven toolbar numbers reserved after the spliced items");

        // The toolbar: seven stock icon buttons (HOTSPOT) at the reserved numbers, the stock button inis included once each.
        {
            static const struct {
                int item;
                const wchar_t* name;
                const wchar_t* file;
                const wchar_t* anim;
                const wchar_t* disabled;
            } kTools[7] = {{BI::kNewWp, L"NewWp", L"menu_new_wp_button.ini", L"NewWpAnimation", L"NewWpDisabledAnimation"},
                           {BI::kTrash, L"Trash", L"menu_delete_button.ini", L"DeleteAnimation", L"DeleteDisabledAnimation"},
                           {BI::kEdit, L"Edit", L"menu_edit_button.ini", L"EditAnimation", L"EditDisabledAnimation"},
                           {BI::kPrev, L"Prev", L"menu_prev_button.ini", L"PrevAnimation", L"PrevDisabledAnimation"},
                           {BI::kNext, L"Next", L"menu_next_button.ini", L"NextAnimation", L"NextDisabledAnimation"},
                           {BI::kZoomIn, L"ZoomIn", L"menu_zoom_in_button.ini", L"ZoomInAnimation", L"ZoomInDisabledAnimation"},
                           {BI::kZoomOut, L"ZoomOut", L"menu_zoom_out_button.ini", L"ZoomOutAnimation", L"ZoomOutDisabledAnimation"}};
            bool ok = true;
            for (int t = 0; t < 7; ++t) {
                const auto& k = kTools[t];
                const std::wstring want_pos = L"Position=" + std::to_wstring(GB.kToolX[t] + (GB.kToolSize - 32) / 2) + L"," +
                                              std::to_wstring(GB.kToolY + (GB.kToolSize - 32) / 2);
                const std::wstring inc = L"#include \"" + std::wstring(k.file) + L"\"";
                size_t incs = 0;
                for (size_t q = s.find(inc); q != std::wstring::npos; q = s.find(inc, q + 1)) ++incs;
                ok &= item_name(scr, k.item) == L"LazyBriefV2" + std::wstring(k.name) && has(scr, k.item, L"MenuItemType=HOTSPOT") &&
                      has(scr, k.item, L"UseHotSpotImage=FALSE") && has(scr, k.item, L"GenerateEventMessage=TRUE") &&
                      has(scr, k.item, L"NormalAnimation=" + std::wstring(k.anim)) &&
                      has(scr, k.item, L"DisabledAnimation=" + std::wstring(k.disabled)) && has(scr, k.item, want_pos) &&
                      has(scr, k.item, L"DestinationMenu=") && incs == 1;
            }
            expect(ok, "v2_splice_toolbar: seven HOTSPOT items at the reserved numbers, positioned from the layout, each stock button ini included once");
        }

        // The layout: every region inside 1024x768, content between the top bar and the grey bar, no two regions meet.
        bool fits = true, apart = true;
        struct Region {
            const char* name;
            BL::Rect r;
        };
        const std::vector<Region> regions = {{"tabs", {16, 60, 992, 32}}, {"toolbar", GB.kToolbar},       {"map", GB.kMap},
                                             {"flights", GB.kFlights},    {"legs", GB.kLegs},             {"loadout", GB.kLoadoutBox},
                                             {"changes", GB.kChangesBox}};
        const std::vector<Region> leg_parts = {{"head", {688, 296, 320, 28}}, {"rows", GB.kLegRowsBox}, {"scroll", GB.kScrollRow}, {"reason", GB.kReasonBox}};
        const size_t n_regions = regions.size();
        for (size_t a = 0; a < n_regions; ++a) {
            const BL::Rect& r = regions[a].r;
            fits &= r.x >= 0 && r.y >= GB.kTopBarH && r.w > 0 && r.h > 0 && r.x + r.w <= BL::kScreenW && r.y + r.h <= GB.kBarY;
            for (size_t b2 = a + 1; b2 < n_regions; ++b2) apart &= !BL::overlaps(r, regions[b2].r);
            apart &= !BL::overlaps(GB.kTopBar, r);
        }
        for (const BL::Rect& r : {GB.kBar, GB.kHintStrip}) {
            fits &= r.x >= 0 && r.w > 0 && r.x + r.w <= BL::kScreenW && r.y + r.h <= BL::kScreenH && r.y >= GB.kBarY;
            for (size_t a = 0; a < n_regions; ++a) apart &= !BL::overlaps(r, regions[a].r);
        }
        apart &= !BL::overlaps(GB.kBar, GB.kHintStrip) && !BL::overlaps(GB.kTopBar, GB.kBar);
        // The legs panel's parts sit inside it and apart; the toolbar's seven buttons inside the toolbar and apart.
        const size_t n_parts = leg_parts.size();
        for (size_t a = 0; a < n_parts; ++a) {
            fits &= BL::inside(leg_parts[a].r, GB.kLegs);
            for (size_t b2 = a + 1; b2 < n_parts; ++b2) apart &= !BL::overlaps(leg_parts[a].r, leg_parts[b2].r);
        }
        for (int t = 0; t < 7; ++t) {
            const BL::Rect tool{GB.kToolX[t], GB.kToolY, GB.kToolSize, GB.kToolSize};
            fits &= BL::inside(tool, GB.kToolbar);
            if (t) apart &= GB.kToolX[t] >= GB.kToolX[t - 1] + GB.kToolSize;
        }
        fits &= GB.kLegY + GB.kLegStep * BL::kLegRows <= GB.kLegRowsBox.y + GB.kLegRowsBox.h &&
                GB.kFlightY + GB.kFlightStep * BL::kFlightRows <= GB.kPerfY && GB.kPerfY + 20 <= GB.kFlights.y + GB.kFlights.h &&
                GB.kTabX + GB.kTabStep * (BL::kTabs - 1) + GB.kTabW <= BL::kScreenW - GB.kTabX;
        expect(fits && apart && GB.kMap.x + GB.kMap.w < GB.kLegs.x && GB.kMap.w == 660 && GB.kMap.h == 470 &&
                   GB.kHintStrip.y == GB.kBar.y + GB.kBar.h && GB.kHintStrip.y + GB.kHintStrip.h == BL::kScreenH,
               "v2_layout_no_overlap: regions inside the screen between the bars, none touching, the map clear of the right column");
        const BL::Rect modal = GB.kModal;
        expect(modal.x >= 0 && modal.x + modal.w <= BL::kScreenW && modal.y >= GB.kTopBarH && modal.y + modal.h <= GB.kBarY && modal.w == 480 &&
                   modal.x == 272 && modal.y == 150 &&
                   BL::inside({GB.kModalCloseX, GB.kModalButtonY, GB.kModalButton, GB.kModalButton}, modal) &&
                   BL::inside({GB.kModalAcceptX, GB.kModalButtonY, GB.kModalButton, GB.kModalButton}, modal) &&
                   GB.kModalCloseX + GB.kModalButton <= GB.kModalAcceptX &&
                   GB.kModalNoteY + BL::kModalNoteLines * GB.kModalNoteStep <= GB.kModalButtonY,
               "board 21's edit box and its buttons lie inside the content area");

        {   // The edit popup: a POPUP_MENU screen of its own (recon §42.1), items relative to its Position.
            namespace PI = brief_item::popup;
            const std::wstring pop = kLobbyBriefPopup;
            size_t pcount = 0;
            for (size_t p = s.find(L"[" + pop + L"]\r\n"); p != std::wstring::npos; p = s.find(L"[" + pop + L"]\r\n", p + 1)) ++pcount;
            const std::wstring ps = section(pop);
            auto at = [&](int n) { return item_name(pop, n); };
            const std::wstring want_pos = L"Position=" + std::to_wstring(GB.kModal.x) + L"," + std::to_wstring(GB.kModal.y);
            bool ok = pcount == 1 && ps.find(L"MenuType=POPUP_MENU\r\n") != std::wstring::npos && ps.find(L"BackgroundImage=menuback1.tga\r\n") != std::wstring::npos &&
                      ps.find(want_pos + L"\r\n") != std::wstring::npos &&
                      ps.find(L"Width=" + std::to_wstring(GB.kModal.w) + L"\r\n") != std::wstring::npos &&
                      ps.find(L"Height=" + std::to_wstring(GB.kModal.h) + L"\r\n") != std::wstring::npos &&
                      ps.find(L"MenuCodeDLL=" + dll + L"\r\n") != std::wstring::npos && ps.find(L"MouseAnimation=MouseAnimation\r\n") != std::wstring::npos &&
                      items(pop) == PI::kCount && ps.find(L"RememberMenu") == std::wstring::npos;
            // Its identifying EDIT, the other two fields, and the five buttons at their numbers.
            for (int e : {PI::kSpeed, PI::kAlt, PI::kHold, PI::kTakeoff, PI::kTot}) ok &= has(pop, e, L"MenuItemType=EDIT");
            ok &= has(pop, PI::kClose, L"MenuItemType=HOTSPOT") && has(pop, PI::kAccept, L"MenuItemType=HOTSPOT") &&
                  has(pop, PI::kClose, L"NormalAnimation=CloseAnimation") && has(pop, PI::kAccept, L"NormalAnimation=AcceptAnimation") &&
                  has(pop, PI::kReset, L"MenuItemType=TEXTBUTTON") && has(pop, PI::kUseCruise, L"MenuItemType=TEXTBUTTON") &&
                  has(pop, PI::kApplyAlt, L"MenuItemType=TEXTBUTTON") && has(pop, PI::kTitle, L"MenuItemType=TEXT") &&
                  has(pop, PI::kError, L"MenuItemType=TEXT");
            // Positions are relative to the popup: the Speed input is the board's input minus the box's corner.
            ok &= has(pop, PI::kSpeed, L"Position=" + std::to_wstring(GB.kModalInputX - GB.kModal.x) + L"," +
                                            std::to_wstring(GB.kModalFieldY - GB.kModal.y + 5)) &&
                  has(pop, PI::kAccept, L"Position=" + std::to_wstring(GB.kModalAcceptX - GB.kModal.x + (GB.kModalButton - 32) / 2) + L"," +
                                             std::to_wstring(GB.kModalButtonY - GB.kModal.y + (GB.kModalButton - 32) / 2));
            for (const wchar_t* inc : {L"#include \"menu_close_button.ini\"", L"#include \"menu_accept_button.ini\""}) {
                size_t incs = 0;
                for (size_t q = s.find(inc); q != std::wstring::npos; q = s.find(inc, q + 1)) ++incs;
                ok &= incs == 1;
            }
            // Every item number is used once (names all different, the groups tile 1..kCount) and no item name is shared with the brief.
            std::set<std::wstring> pnames;
            for (int n = 1; n <= items(pop); ++n) pnames.insert(at(n));
            bool ptiled = true;
            int pnext = 1;
            for (const BI::Range& g : PI::kGroups) {
                ptiled &= g.first == pnext && g.count > 0;
                pnext = g.first + g.count;
            }
            ok &= ptiled && pnext == PI::kCount + 1 && static_cast<int>(pnames.size()) == PI::kCount;
            for (const std::wstring& nm : pnames) ok &= names.count(nm) == 0;
            expect(ok, "v2_splice_popup: the popup screen appears once, POPUP_MENU with the box's geometry, items at their numbers (relative positions, stock CLOSE/ACCEPT icons), numbers unique");
        }

        {   // The changes list: the second popup (v2_splice_changes).
            namespace CI = brief_item::changes;
            namespace PI = brief_item::popup;
            const std::wstring chg = kLobbyBriefChanges;
            size_t ccount = 0;
            for (size_t p = s.find(L"[" + chg + L"]\r\n"); p != std::wstring::npos; p = s.find(L"[" + chg + L"]\r\n", p + 1)) ++ccount;
            const std::wstring cs = section(chg);
            const BL::Rect cm = GB.kChangesModal;
            bool ok = ccount == 1 && cs.find(L"MenuType=POPUP_MENU\r\n") != std::wstring::npos && cs.find(L"BackgroundImage=menuback1.tga\r\n") != std::wstring::npos &&
                      cs.find(L"Position=" + std::to_wstring(cm.x) + L"," + std::to_wstring(cm.y) + L"\r\n") != std::wstring::npos &&
                      cs.find(L"Width=" + std::to_wstring(cm.w) + L"\r\n") != std::wstring::npos &&
                      cs.find(L"Height=" + std::to_wstring(cm.h) + L"\r\n") != std::wstring::npos &&
                      cs.find(L"MenuCodeDLL=" + dll + L"\r\n") != std::wstring::npos && items(chg) == CI::kCount && cs.find(L"RememberMenu") == std::wstring::npos;
            // The unique item that tells the two popups apart: a TEXTLIST here, and not one in the edit popup (whose EDIT is not an EDIT here).
            ok &= has(chg, CI::kProbe, L"MenuItemType=TEXTLIST") && !has(kLobbyBriefPopup, CI::kProbe, L"MenuItemType=TEXTLIST") &&
                  !has(chg, PI::kSpeed, L"MenuItemType=EDIT") && has(chg, CI::kClose, L"MenuItemType=HOTSPOT") &&
                  has(chg, CI::kClose, L"NormalAnimation=CloseAnimation") && has(chg, CI::kTitle, L"MenuItemType=TEXT") &&
                  has(chg, CI::kUp, L"MenuItemType=TEXTBUTTON") && has(chg, CI::kDown, L"MenuItemType=TEXTBUTTON");
            for (int r = 0; r < CI::kRows; ++r) {
                ok &= has(chg, CI::row_item(r, CI::kText), L"MenuItemType=TEXT") && has(chg, CI::row_item(r, CI::kMuted), L"MenuItemType=TEXT") &&
                      has(chg, CI::row_item(r, CI::kUndo), L"MenuItemType=TEXTBUTTON") && section(item_name(chg, CI::row_item(r, CI::kUndo))).ends_with(L"Active=FALSE") &&
                      section(item_name(chg, CI::row_item(r, CI::kText)))
                          .ends_with(L"TextPosition=" + std::to_wstring(GB.kChangesTextX - cm.x) + L"," +
                                     std::to_wstring(GB.kChangesRowY + GB.kChangesRowStep * r + GB.kChangesRowDy - cm.y));
            }
            // Every number once, no item name shared with the brief or the edit popup, the CLOSE icons' sections still included once.
            std::set<std::wstring> cnames;
            for (int n = 1; n <= items(chg); ++n) cnames.insert(item_name(chg, n));
            bool ctiled = true;
            int cnext = 1;
            for (const BI::Range& g : CI::kGroups) {
                ctiled &= g.first == cnext && g.count > 0;
                cnext = g.first + g.count;
            }
            ok &= ctiled && cnext == CI::kCount + 1 && static_cast<int>(cnames.size()) == CI::kCount;
            for (int n = 1; n <= items(kLobbyBriefPopup); ++n) ok &= cnames.count(item_name(kLobbyBriefPopup, n)) == 0;
            for (const std::wstring& nm : cnames) ok &= names.count(nm) == 0;
            size_t incs = 0;
            for (size_t q = s.find(L"#include \"menu_close_button.ini\""); q != std::wstring::npos; q = s.find(L"#include \"menu_close_button.ini\"", q + 1)) ++incs;
            ok &= incs == 1;
            // The box lies in the content area; the rows, the scroll line and the buttons stack without meeting.
            ok &= cm.x >= 0 && cm.x + cm.w <= BL::kScreenW && cm.y >= GB.kTopBarH && cm.y + cm.h <= GB.kBarY &&
                  GB.kChangesRowY + BL::kChangesRows * GB.kChangesRowStep <= GB.kChangesScrollY && GB.kChangesScrollY + 24 <= GB.kModalButtonY &&
                  BL::inside({GB.kChangesCloseX, GB.kModalButtonY, GB.kModalButton, GB.kModalButton}, cm) &&
                  GB.kChangesUndoX + 48 <= cm.x + cm.w && BL::kChangesRows == CI::kRows && GB.kChangesRowChars() > 40;
            expect(ok, "v2_splice_changes: the changes popup appears once, POPUP_MENU with its box, a TEXTLIST probe the edit popup lacks, rows of two texts and a hidden Undo, numbers unique and tiled, no shared names");
        }

        // The items: the stock frame's buttons at the stock y, nothing in the map, nothing beyond the screen.
        expect(has(scr, BI::kBack, L"MenuItemType=TEXTBUTTON") && has(scr, BI::kBack, L"TextPosition=48,694") &&
                   has(scr, BI::kReady, L"MenuItemType=TEXTBUTTON") && has(scr, BI::kReady, L"TextPosition=976,694") &&
                   has(scr, BI::kReady, L"TextStringID=TXT_LAZY_BRIEF_B16") && has(scr, BI::kReadyLabel, L"TextStringID=TXT_LAZY_LOBBY_READY") &&
                   has(scr, BI::kReadyOn, L"MenuItemType=TEXT") && has(scr, BI::kReadyOn, L"TextStringID=" + std::wstring(kLobbyBlankKey)) &&
                   s.find(L"ForegroundColor=232,176,74") != std::wstring::npos && s.find(L"ForegroundColor=243,201,110") == std::wstring::npos &&
                   has(scr, BI::kLoadout, L"DestinationMenu=LoadoutScreen") &&
                   has(scr, BI::kChanges, L"MenuItemType=TEXTBUTTON") && has(scr, BI::kProbe, L"MenuItemType=TEXTLIST") &&
                   has(scr, BI::kToHost, L"DestinationMenu=" + std::wstring(kLobbyHostScreen)) &&
                   has(scr, BI::kToJoin, L"DestinationMenu=" + std::wstring(kLobbyJoinScreen)) &&
                   has(scr, BI::kScrollBar, L"MenuItemType=TEXTLIST") && has(scr, BI::kScrollBar, L"ScrollBarSetting=ScrollBarSetting") &&
                   has(scr, BI::kScrollBar, L"Spacing=5") && has(scr, BI::kSpare, L"MenuItemType=TEXT") && !has(scr, BI::kSpare, L"InfoTextStringID") &&
                   !has(c, BI::kProbe, L"MenuItemType=TEXTLIST") && !has(h, BI::kProbe, L"MenuItemType=TEXTLIST") &&
                   !has(j, BI::kProbe, L"MenuItemType=TEXTLIST") && s.find(L"[LazyBriefAmber]\r\n") != std::wstring::npos &&
                   s.find(L"[LazyBriefSelected]\r\nTextFontName=Arial") != std::wstring::npos && s.find(L"ForegroundColor=48,8,220\r\n") != std::wstring::npos,
               "the brief screen's frame buttons at the stock y, Loadout to the stock screen, one TEXTLIST probe, the styles");
        bool placed = true;
        for (int n = 1; n <= BI::kSplicedCount; ++n) {
            const std::wstring item = section(item_name(scr, n));
            const size_t tp = item.find(L"TextPosition=");
            const size_t pp = item.find(L"\r\nPosition=");
            const size_t at = tp != std::wstring::npos ? tp + 13 : pp != std::wstring::npos ? pp + 11 : std::wstring::npos;
            int x = 0, y = 0;
            if (at == std::wstring::npos || n == BI::kMapNote || swscanf_s(item.c_str() + at, L"%d,%d", &x, &y) != 2 || x < 0) continue;
            placed &= x < BL::kScreenW && y < BL::kScreenH && !(x >= GB.kMap.x && x < GB.kMap.x + GB.kMap.w && y >= GB.kMap.y && y < GB.kMap.y + GB.kMap.h);
        }
        expect(placed, "no brief item but the map note starts inside the map's rectangle or outside 1024x768");

        // v2_lobby_briefing_button: "Briefing..." opens the brief screen for the host and the pilots; the Brief button is gone.
        bool brief_only = true;
        for (const std::wstring& screen : {h, j})
            for (int n = 1; n <= items(screen); ++n) brief_only &= !has(screen, n, L"TextStringID=TXT_LAZY_LOBBY_BRIEF");
        expect(has(j, session_item::kMissionButton, L"DestinationMenu=" + scr) && has(j, session_item::kMissionButton, L"TextStringID=TXT_LAZY_LOBBY_BRIEFING") &&
                   has(h, session_item::kHostBriefing, L"DestinationMenu=" + scr) && has(h, session_item::kHostBriefing, L"TextStringID=TXT_LAZY_LOBBY_BRIEFING") &&
                   has(h, session_item::kMissionButton, L"DestinationMenu=SingleMissionScreen") && brief_only &&
                   session_item::kHostBriefing == session_item::kCount + 1 &&
                   section(item_name(h, session_item::kHostBriefing)).find(L"Hangar") == std::wstring::npos,
               "v2_lobby_briefing_button: host and join Briefing... open the brief screen, no Brief button, no Hangar");
    }
    bool keys_known = true;
    for (size_t p = s.find(L"TXT_LAZY_"); p != std::wstring::npos; p = s.find(L"TXT_LAZY_", p + 1)) {
        const std::wstring key = s.substr(p, s.find_first_of(L"\r\n", p) - p);
        bool found = false;
        for (const LobbyText& t : kLobbyTexts) found |= key == t.key;
        keys_known &= found;
    }
    for (const LobbyText& t : kLobbyTexts) keys_known &= std::wcslen(t.key) <= 31;
    expect(keys_known, "every TXT_LAZY_ key used has an English text, and keys stay within 31 characters");

    // The spliced text must fit the read buffer: the file plus twice the headroom in bytes (wide characters).
    const size_t added = s.size() - sys.size();
    expect(added <= static_cast<size_t>(kLobbySpliceBudget), "the lobby splice stays under its stated budget");
    expect(kLobbySpliceBudget + 20000 <= kLobbyIniHeadroom, "the budget plus 20000 characters of other MenuSystem.ini text fits the raised headroom");
    const std::wstring once = s;
    expect(!splice(s, dll) && s == once, "second splice refused");
    std::wstring lower_case = L"[lazylobbyjoinscreen]\r\n";
    expect(!splice(lower_case, dll), "an existing screen (any case) is left alone");
    std::wstring t = sys;
    expect(!splice(t, L"winmm.dll") && t == sys, "relative path refused");
    expect(!splice(t, L"C:\\a;b\\winmm.dll") && t == sys, "path with ';' refused");
    expect(!splice(t, L"C:\\" + std::wstring(220, L'a') + L"\\winmm.dll") && t == sys,
           "overlong path refused");
    // The game draws menu text in its ANSI font: our text and the spliced ini stay ASCII (the source is not UTF-8).
    // The brief's arrows are the one exception: two triangles, written as escapes (a live check says whether the font has them).
    bool ascii = true;
    for (const LobbyText& lt : kLobbyTexts)
        for (const wchar_t* q = lt.text; *q; ++q) ascii &= (*q >= 0x20 && *q < 0x7f) || *q == L'\u25B2' || *q == L'\u25BC' || *q == L'\u2713' || *q == L'\u2026' || *q == L'\u2013';
    for (wchar_t ch : once) ascii &= ch < 0x7f;
    expect(ascii, "our menu strings and the spliced lobby screens are plain ASCII");
}

void lobby_logic_tests() {
    tprintf("lobby logic\n");
    {
        using namespace LazyWorks::SF2Patch::hooks;
        const uint32_t fly = kLaunchFlying;
        expect(launch_follow_due(3 | fly, 2, true, 5, 9, 9), "a Ready pilot follows a Launch it has not flown");
        expect(!launch_follow_due(3 | fly, 3, true, 5, 9, 9), "a Launch already flown is not followed again");
        expect(!launch_follow_due(3, 2, true, 5, 9, 9) && !launch_follow_due(3 | fly, 2, false, 5, 9, 9) && !launch_follow_due(3 | fly, 2, true, -1, 9, 9) &&
                   !launch_follow_due(3 | fly, 2, true, 5, 8, 9),
               "no follow when the host is not flying, or the pilot is not Ready, has no seat, or was Ready for another mission");
    }
    {
        // A pilot record: the picture name at +0x10 and the callsign at +0x90, 64-character wide fields.
        std::vector<uint8_t> rec(0x300, 0);
        auto put = [&](size_t off, const wchar_t* s) {
            for (size_t i = 0; s[i]; ++i) {
                rec[off + 2 * i] = static_cast<uint8_t>(s[i] & 0xff);
                rec[off + 2 * i + 1] = static_cast<uint8_t>(s[i] >> 8);
            }
        };
        put(0x10, L"PILOTPIC01");
        put(0x90, L"Viper");
        expect(LazyWorks::SF2Patch::hooks::plt_callsign(rec.data(), rec.size()) == L"Viper", "pilot record: the callsign field");
        expect(LazyWorks::SF2Patch::hooks::plt_callsign(rec.data(), 0x100).empty() && LazyWorks::SF2Patch::hooks::plt_callsign(nullptr, 0).empty(), "pilot record: too short");
        std::vector<uint8_t> unterminated = rec;
        for (size_t i = 0; i < 64; ++i) unterminated[0x90 + 2 * i] = 'A', unterminated[0x91 + 2 * i] = 0;
        expect(LazyWorks::SF2Patch::hooks::plt_callsign(unterminated.data(), unterminated.size()).empty(), "pilot record: a field without its end");
        std::vector<uint8_t> nopic = rec;
        std::fill(nopic.begin() + 0x10, nopic.begin() + 0x90, 0);
        expect(LazyWorks::SF2Patch::hooks::plt_callsign(nopic.data(), nopic.size()).empty(), "pilot record: no picture name, not a record");
        std::vector<uint8_t> ctrl = rec;
        ctrl[0x92] = 1;
        expect(LazyWorks::SF2Patch::hooks::plt_callsign(ctrl.data(), ctrl.size()).empty(), "pilot record: control characters");
    }
    using namespace LazyWorks::SF2Patch::hooks;
    char host[64] = {};
    uint16_t port = 0;
    expect(parse_lobby_address(L"10.0.0.5", host, sizeof(host), &port) && std::strcmp(host, "10.0.0.5") == 0 &&
               port == kLobbyPort,
           "an address without a port joins the lobby port 7777");
    expect(parse_lobby_address(L"my-pc.example:1234", host, sizeof(host), &port) &&
               std::strcmp(host, "my-pc.example") == 0 && port == 1234,
           "a name with a port");
    expect(!parse_lobby_address(L"", host, sizeof(host), &port), "empty refused");
    expect(!parse_lobby_address(L"my pc", host, sizeof(host), &port), "a space refused");
    expect(!parse_lobby_address(L"host:0", host, sizeof(host), &port) &&
               !parse_lobby_address(L"host:70000", host, sizeof(host), &port) &&
               !parse_lobby_address(L"host:", host, sizeof(host), &port),
           "bad ports refused");
    expect(!parse_lobby_address(L"höst", host, sizeof(host), &port), "non-ASCII refused");
    expect(lobby_callsign(L"  Phantom ", "PLAYER") == "Phantom", "callsign trimmed");
    expect(lobby_callsign(L"Ünïcode", "PLAYER") == "ncode", "non-ASCII letters dropped");
    expect(lobby_callsign(L"ABCDEFGHIJKLMNOPQRST", "PLAYER") == "ABCDEFGHIJKLMNO", "at most 15 characters");
    expect(lobby_callsign(L"   ", "PLAYER") == "PLAYER" && lobby_callsign(L"", "PLAYER") == "PLAYER",
           "empty uses the fallback");
}

// Threads of this process (Toolhelp), to see that a session's threads are all gone after it closes.
int process_threads() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    int n = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        if (te.th32OwnerProcessID == GetCurrentProcessId()) ++n;
    CloseHandle(snap);
    return n;
}

DWORD process_handles() {
    DWORD n = 0;
    GetProcessHandleCount(GetCurrentProcess(), &n);
    return n;
}

// The lobby's session cycle: a new core per session (host: HostCore; client: ClientCore and a MissionFetch against it),
// started, used, stopped and deleted on one thread, three times. No thread or handle may be left over.
void session_lifecycle_tests() {
    tprintf("session lifecycle\n");
    auto quiet = [](const char*) {};
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int threads0 = process_threads();
    const DWORD handles0 = process_handles();
    bool all_ran = true, all_fetched = true;
    for (int round = 0; round < 3; ++round) {
        auto* host = new HostCore;
        all_ran &= host->start("127.0.0.1", 0, quiet, test_key());
        for (int i = 0; i < 2000 && host->state() == HostCore::State::Starting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        all_ran &= host->state() == HostCore::State::Running;
        const uint16_t port = host->port();
        auto* fetch = new MissionFetch;
        all_fetched &= fetch->start("127.0.0.1", port, 0x1234u + round, test_auth(), quiet, 200);
        auto* client = new ClientCore;
        HelloMsg hello{};
        set_str(hello.callsign, "LIFECYCLE");
        all_ran &= client->start("127.0.0.1", port, hello, quiet, test_auth());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        client->stop(false);
        delete client;
        delete fetch;  // stops and joins
        host->stop(false);
        all_ran &= host->state() == HostCore::State::Idle;
        delete host;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int threads1 = process_threads();
    const DWORD handles1 = process_handles();
    tprintf("    threads %d -> %d, handles %lu -> %lu\n", threads0, threads1, handles0, handles1);
    expect(all_ran, "three host/client sessions start, run and stop");
    expect(all_fetched, "a mission fetch starts in each session and is deleted with it");
    expect(threads1 <= threads0, "no thread left after three sessions");
    expect(handles1 <= handles0 + 8, "no handles leaked (within the CRT's own slack)");
}

void session_password_tests() {
    tprintf("session password (v5: PBKDF2 key, mutual challenge and answer, limits)\n");
    const uint8_t salt[kAuthSalt] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
    AuthKey none, right, right2, wrong, other_salt;
    expect(!derive_auth_key("", salt, kTestIterations, &none) && !none.set, "an empty password gives no key");
    {
        // RFC 7914 section 11: PBKDF2-HMAC-SHA256("passwd", "salt", 1, 64), first 32 bytes.
        static const uint8_t kRfc[32] = {0x55, 0xac, 0x04, 0x6e, 0x56, 0xe3, 0x08, 0x9f, 0xec, 0x16, 0x91,
                                         0xc2, 0x25, 0x44, 0xb6, 0x05, 0xf9, 0x41, 0x85, 0x21, 0x6d, 0xde,
                                         0x04, 0x65, 0xe6, 0x8b, 0x9d, 0x57, 0xc2, 0x0d, 0xac, 0xbc};
        uint8_t s16[kAuthSalt] = {'s', 'a', 'l', 't'};
        // derive_auth_key takes a 16-byte salt; check the CNG call itself against the RFC with a 4-byte salt.
        BCRYPT_ALG_HANDLE alg = nullptr;
        uint8_t k[32] = {};
        const bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0 &&
                        BCryptDeriveKeyPBKDF2(alg, reinterpret_cast<PUCHAR>(const_cast<char*>("passwd")), 6, s16, 4, 1, k,
                                              32, 0) >= 0;
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
        expect(ok && std::memcmp(k, kRfc, 32) == 0, "PBKDF2-HMAC-SHA256 matches RFC 7914 (the CNG call the key uses)");
    }
    const auto t0 = std::chrono::steady_clock::now();
    AuthKey full;
    expect(make_host_key(kTestPassword, &full), "a host key over a fresh salt");
    const double derive_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    tprintf("    PBKDF2 with %u iterations: %.0f ms\n", static_cast<unsigned>(kAuthIterations), derive_ms);
    expect(full.iterations == kAuthIterations && derive_ms > 5.0 && derive_ms < 2000.0,
           "the host key costs real work once per session");
    expect(derive_auth_key(kTestPassword, salt, kTestIterations, &right) &&
               derive_auth_key(kTestPassword, salt, kTestIterations, &right2) &&
               derive_auth_key("not-the-password", salt, kTestIterations, &wrong) &&
               derive_auth_key(kTestPassword, full.salt, kTestIterations, &other_salt) &&
               std::memcmp(right.k, right2.k, 32) == 0 && std::memcmp(right.k, wrong.k, 32) != 0 &&
               std::memcmp(right.k, other_salt.k, 32) != 0,
           "the key depends on the password and the salt");

    AuthChallengeMsg c1{}, c2{};
    expect(auth_challenge(right, &c1) && auth_challenge(right, &c2) && std::memcmp(c1.nonce, c2.nonce, kAuthNonce) != 0 &&
               std::memcmp(c1.salt, salt, kAuthSalt) == 0 && c1.iterations == kTestIterations,
           "a challenge carries a fresh nonce, the session's salt and iterations");
    AuthClient client(kTestPassword);
    AuthKey ck;
    AuthAnswerMsg a1{}, bad{};
    expect(client.key_for(c1, &ck) && auth_answer(ck, c1, &a1) && auth_verify(right, c1.nonce, a1),
           "the right password's answer verifies");
    expect(auth_answer(wrong, c1, &bad) && !auth_verify(right, c1.nonce, bad), "a wrong password's answer is refused");
    AuthAnswerMsg tampered = a1;
    tampered.mac[31] ^= 1;
    expect(!auth_verify(right, c1.nonce, tampered), "a changed answer is refused");
    expect(!auth_verify(right, c2.nonce, a1), "an old answer does not verify for another connection's nonce (replay)");
    AuthProofMsg p1{}, reflected{};
    expect(auth_host_proof(right, c1.nonce, a1, &p1) && auth_check_host(ck, c1, a1, p1), "the host's proof checks out");
    std::memcpy(reflected.mac, a1.mac, kAuthMac);
    expect(!auth_check_host(ck, c1, a1, reflected), "the client's own answer reflected back is not a host proof");
    AuthProofMsg wrong_proof{};
    auth_host_proof(wrong, c1.nonce, a1, &wrong_proof);
    expect(!auth_check_host(ck, c1, a1, wrong_proof), "a host without the password cannot prove it");
    AuthChallengeMsg greedy = c1;
    greedy.iterations = kAuthMaxIterations + 1;
    AuthKey gk;
    expect(!client.key_for(greedy, &gk), "a challenge asking for too much work is refused");
    uint8_t wire[sizeof(AuthAnswerMsg)];
    expect(encode(a1, wire, sizeof(wire)) == 52 &&
               std::search(wire, wire + sizeof(wire), kTestPassword, kTestPassword + sizeof(kTestPassword) - 1) ==
                   wire + sizeof(wire),
           "the answer on the wire does not contain the password");
    HostCore idle;
    HelloMsg hh{};
    ClientCore cc;
    MissionFetch mf;
    expect(!idle.start("127.0.0.1", 0, [](const char*) {}, none) && !cc.start("127.0.0.1", 7777, hh, nullptr, AuthClient()) &&
               !mf.start("127.0.0.1", 7777, 1, AuthClient(), nullptr),
           "host, client and mission fetch refuse to start without a password");

    // The limiter: exponential backoff per address, a block after block_after failures, reset by a success.
    {
        AuthLimits lim;
        lim.cooldown_ms = 100;
        lim.block_after = 3;
        lim.block_ms = 10000;
        AuthLimiter L(lim);
        bool first = false;
        const uint32_t ip = 0x0100007f, ip2 = 0x0200007f;
        expect(L.allow(ip, 0, &first), "a new address may try");
        L.failed(ip, 1000);
        const bool held = !L.allow(ip, 1050, &first) && first && !L.allow(ip, 1060, &first) && !first;
        expect(held && L.allow(ip, 1100, &first) && L.allow(ip2, 1050, &first),
               "after a failure the address waits its cooldown (logged once); others are free");
        L.failed(ip, 1200);
        expect(!L.allow(ip, 1350, &first) && L.allow(ip, 1400, &first), "the second failure doubles the wait");
        const bool blocked = L.failed(ip, 1500);
        expect(blocked && !L.allow(ip, 5000, &first) && L.allow(ip, 11500, &first), "the third failure blocks the address");
        L.succeeded(ip);
        expect(L.until(ip) == 0, "a correct answer clears the address");
    }

    AuthLimits fast;
    fast.deadline_ms = 400;
    fast.grace_ms = 100;
    fast.cooldown_ms = 0;     // most checks below reconnect at once from 127.0.0.1
    fast.block_after = 1000;  // and fail many times on purpose
    fast.evict_after_ms = 200;
    fast.loopback_any = false;  // the per-address cap is checked from 127.0.0.1 below
    HostCore core;
    core.set_auth_limits(fast);
    static std::atomic<int> refusals{0};
    refusals = 0;
    core.start("127.0.0.1", 0, [](const char* l) {
        if (std::strstr(l, "refused")) refusals.fetch_add(1);
    }, right);
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (core.state() != HostCore::State::Running) {
        expect(false, "password host runs");
        return;
    }
    core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{4, 1});
    ENetAddress addr{};
    enet_address_set_host_ip(&addr, "127.0.0.1");
    addr.port = core.port();
    auto connect = [&](TestClient& c) {
        c.auto_auth = false;
        c.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        c.peer = enet_host_connect(c.host, &addr, kChannelCount, 0);
        for (int i = 0; i < 1000 && c.challenges == 0 && !c.disconnected; ++i) c.idle(1);
    };
    auto events = [&](int ms) {
        std::vector<HostEvent> all;
        for (int i = 0; i < ms; ++i) {
            HostEvent e[16];
            const size_t n = core.poll(e, 16);
            all.insert(all.end(), e, e + n);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return all;
    };
    auto bye_reason = [](const TestClient& c) {
        for (const auto& g : c.got) {
            ByeMsg b;
            if (decode(g.bytes.data(), g.bytes.size(), b) == Status::Ok) return static_cast<int>(b.reason);
        }
        return -1;
    };
    uint8_t buf[128];

    // Before the answer nothing counts: a Hello and a mission request are dropped unread.
    TestClient early;
    connect(early);
    HelloMsg h{};
    set_str(h.callsign, "EARLY");
    early.send(buf, encode(h, buf, sizeof(buf)), kChannelReliable);
    MissionRequestMsg rq{};
    rq.tag = 0x55u;
    early.send(buf, encode(rq, buf, sizeof(buf)), kChannelReliable);
    early.idle(100);
    std::vector<HostEvent> ev = events(30);
    expect(early.challenges == 1 && ev.empty() && early.got.empty(),
           "before the answer: no Connect, no Hello for the game, and no mission offer");
    early.answer(early.challenge);
    early.idle(150);
    ev = events(30);
    expect(ev.empty() && early.proofs == 1 &&
               auth_check_host(early.last_key, early.challenge, early.last_answer, early.proof),
           "the right answer: the host proves the password too, and the game hears nothing until the Hello");
    early.send(buf, encode(h, buf, sizeof(buf)), kChannelReliable);
    early.idle(150);
    ev = events(30);
    expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect && ev[1].kind == HostEvent::Message,
           "the Hello after the answer: the game hears of the connection, then of the Hello");
    early.send(buf, encode(rq, buf, sizeof(buf)), kChannelReliable);
    early.idle(200);
    MissionOfferMsg offer{};
    bool offered = false;
    for (const auto& g : early.got) offered = offered || decode(g.bytes.data(), g.bytes.size(), offer) == Status::Ok;
    expect(offered && offer.mission_id == 77, "after the answer the mission request is answered");
    const AuthChallengeMsg old_challenge = early.challenge;
    const AuthAnswerMsg recorded = early.last_answer;

    // A wrong password: Bye 9, cut after the grace, and the game never hears of it.
    TestClient w;
    connect(w);
    w.answer(w.challenge, "not-the-password");
    for (int i = 0; i < 1000 && !w.disconnected; ++i) w.idle(1);
    ev = events(30);
    expect(bye_reason(w) == kByeWrongPassword && w.disconnected && w.proofs == 0 && ev.empty(),
           "a wrong password: Bye 9, no host proof, disconnected, no Connect or Disconnect for the game");

    // A replayed answer (valid for another connection's nonce) is refused the same way.
    TestClient r;
    connect(r);
    r.send(buf, encode(recorded, buf, sizeof(buf)), kChannelReliable);
    for (int i = 0; i < 1000 && !r.disconnected; ++i) r.idle(1);
    ev = events(30);
    expect(std::memcmp(r.challenge.nonce, old_challenge.nonce, kAuthNonce) != 0 && bye_reason(r) == kByeWrongPassword &&
               r.disconnected && ev.empty(),
           "a replayed answer from another connection is refused (a fresh nonce per connection)");

    // No answer: refused at the (short) deadline and cut, so the slot is free again.
    TestClient silent;
    connect(silent);
    for (int i = 0; i < 2000 && !silent.disconnected; ++i) silent.idle(1);
    expect(silent.challenges == 1 && silent.disconnected && bye_reason(silent) == kByeWrongPassword,
           "no answer in time: Bye 9 and disconnected (the 3 s deadline, shortened here)");

    // Slots are recycled: more refused strangers than slots, one after another, are each challenged.
    int challenged = 0;
    for (int k = 0; k < 6; ++k) {
        TestClient s;
        connect(s);
        challenged += s.challenges;
        s.answer(s.challenge, "guess");
        for (int i = 0; i < 1000 && !s.disconnected; ++i) s.idle(1);
    }
    expect(challenged == 6, "refused connections free their slot at once: six strangers in a row are each challenged");

    // One address has at most kMaxPendingPerAddress (2) unanswered connections.
    TestClient p1c, p2c, p3c;
    connect(p1c);
    connect(p2c);
    p3c.auto_auth = false;
    p3c.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    p3c.peer = enet_host_connect(p3c.host, &addr, kChannelCount, 0);
    for (int i = 0; i < 500 && !p3c.disconnected; ++i) {
        p1c.idle(1);
        p2c.idle(1);
        p3c.idle(1);
    }
    expect(p1c.challenges == 1 && p2c.challenges == 1 && p3c.challenges == 0 && p3c.disconnected,
           "a third unanswered connection from the same address is cut before any challenge");
    p1c.answer(p1c.challenge);
    p2c.answer(p2c.challenge);
    p1c.idle(100);
    p2c.idle(50);
    events(30);

    // Every slot taken (proven fillers from 127.0.0.3 make it so, whatever earlier checks left open). A newcomer may cut an unanswered connection of another
    // address only once that one had time to answer (evict_after_ms, 200 here); never one of its own address; and
    // proven ones never.
    {
        TestClient w1, w4, w5, w6, w7, w8;
        TestClient burst[3];
        TestClient fill[HostCore::kConnSlots + 1];
        // Wall-clock waits that service every client often: a sleep lasts a whole timer tick here, and the
        // timings below are a few hundred ms.
        auto service_all = [&] {
            for (TestClient* c : {&p1c, &p2c, &w1, &w4, &w5, &w6, &w7, &w8, &burst[0], &burst[1], &burst[2]})
                if (c->host) c->service(0);
            for (TestClient& c : fill)
                if (c.host) c.service(0);
            std::this_thread::yield();
        };
        auto idle_all = [&](int ms) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < until) service_all();
        };
        auto open_from = [&](TestClient& c, const char* ip) {
            c.auto_auth = false;
            ENetAddress local{};
            enet_address_set_host_ip(&local, ip);
            local.port = 0;
            c.host = enet_host_create(&local, 1, kChannelCount, 0, 0);
            c.peer = c.host ? enet_host_connect(c.host, &addr, kChannelCount, 0) : nullptr;
        };
        auto wait_for = [&](auto pred, int ms) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (!pred() && std::chrono::steady_clock::now() < until) service_all();
        };
        idle_all(700);  // unanswered connections left by earlier checks reach their deadline and are cut
        int filled = 0;
        for (TestClient& c : fill) {
            open_from(c, "127.0.0.3");
            wait_for([&] { return c.challenges > 0 || c.disconnected; }, 500);
            if (!c.challenges) break;  // full
            c.answer(c.challenge);
            wait_for([&] { return c.proofs > 0 || c.disconnected; }, 500);
            ++filled;
        }
        // Free exactly one slot.
        if (filled > 0) {
            enet_peer_disconnect(fill[filled - 1].peer, 0);
            wait_for([&] { return fill[filled - 1].disconnected; }, 500);
        }
        // A player (127.0.0.2) is challenged in the last slot; a burst from 127.0.0.1 arrives while its answer is
        // being made: the burst is refused and the player gets in.
        open_from(w1, "127.0.0.2");
        wait_for([&] { return w1.challenges > 0 || w1.disconnected; }, 500);
        for (TestClient& b : burst) open_from(b, "127.0.0.1");
        wait_for([&] {
            bool all = true;
            for (TestClient& b : burst) all = all && (b.disconnected || b.challenges > 0);
            return all;
        }, 300);
        // (A refused newcomer may not see its disconnect yet: it is cut before ENet acknowledged it.)
        const bool burst_cut = burst[0].challenges + burst[1].challenges + burst[2].challenges == 0;
        w1.answer(w1.challenge);
        wait_for([&] { return w1.proofs > 0 || w1.disconnected; }, 500);
        expect(w1.host && burst_cut && w1.proofs == 1 && !w1.disconnected,
               "a burst of newcomers does not cut a player whose answer is on its way");
        // Every slot proven: a newcomer is cut before any challenge.
        open_from(w8, "127.0.0.1");
        wait_for([&] { return w8.disconnected; }, 300);
        expect(w8.challenges == 0 && w8.disconnected && !w1.disconnected, "every slot proven: a newcomer is cut before any challenge");
        enet_peer_disconnect(w1.peer, 0);
        wait_for([&] { return w1.disconnected; }, 300);
        // An unanswered connection past evict_after_ms makes room for another address's newcomer.
        open_from(w4, "127.0.0.2");
        wait_for([&] { return w4.challenges > 0; }, 500);
        idle_all(250);
        open_from(w5, "127.0.0.1");
        wait_for([&] { return w5.challenges > 0 || w5.disconnected; }, 500);
        expect(w4.disconnected && w5.challenges == 1 && !w5.disconnected && !p1c.disconnected && !p2c.disconnected,
               "all slots taken: an unanswered connection that had its time is cut for the newcomer; proven ones stay");
        enet_peer_disconnect(w5.peer, 0);
        wait_for([&] { return w5.disconnected; }, 300);
        // Never one of the newcomer's own address.
        open_from(w6, "127.0.0.1");
        wait_for([&] { return w6.challenges > 0; }, 500);
        idle_all(250);
        open_from(w7, "127.0.0.1");
        wait_for([&] { return w7.disconnected; }, 300);
        expect(w6.challenges == 1 && !w6.disconnected && w7.challenges == 0 && w7.disconnected,
               "an address never cuts its own unanswered connection to make room");
        wait_for([&] { return w6.disconnected; }, 1000);  // refused at the deadline
        for (int i = 0; i + 1 < filled; ++i) enet_peer_disconnect(fill[i].peer, 0);
        idle_all(200);
        events(30);
    }

    // The mission fetch with the wrong password stops asking and gets no mission bytes; with the right one it does.
    MissionFetch bad_fetch;
    bad_fetch.start("127.0.0.1", core.port(), 0x99u, AuthClient("not-the-password"), nullptr, 200);
    for (int i = 0; i < 300 && !bad_fetch.wrong_password(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::vector<uint8_t> packed;
    MissionOfferMsg o{};
    expect(bad_fetch.wrong_password() && !bad_fetch.take(&packed, &o), "a fetch with the wrong password is refused, no mission");
    {
        LobbyRosterMsg lm{};
        uint32_t rtt = 0;
        expect(!bad_fetch.roster(&lm, &rtt) && !bad_fetch.host_unknown(), "a fetch with the wrong password gets no roster: the join stays on the connect screen");
    }
    bad_fetch.stop();
    MissionFetch good_fetch;
    good_fetch.start("127.0.0.1", core.port(), 0x9au, test_auth(), nullptr, 200);
    bool got = false;
    for (int i = 0; i < 300 && !got; ++i) {
        got = good_fetch.take(&packed, &o);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(got && o.mission_id == 77 && !good_fetch.wrong_password(), "a fetch with the right password gets the mission");
    good_fetch.stop();
    enet_peer_disconnect_now(early.peer, 0);
    enet_peer_disconnect_now(p1c.peer, 0);
    enet_peer_disconnect_now(p2c.peer, 0);
    early.idle(20);
    core.stop(false);
    expect(refusals.load() >= 9, "the host logs each refusal");

    // Backoff end to end: after a wrong answer the address is cut before any challenge until its cooldown is over.
    {
        AuthLimits slow = fast;
        slow.cooldown_ms = 600;
        HostCore bk;
        bk.set_auth_limits(slow);
        bk.start("127.0.0.1", 0, [](const char*) {}, right);
        for (int i = 0; i < 2000 && bk.state() == HostCore::State::Starting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        addr.port = bk.port();
        TestClient a;
        connect(a);
        a.answer(a.challenge, "guess");
        for (int i = 0; i < 1000 && !a.disconnected; ++i) a.idle(1);
        TestClient b;
        connect(b);
        TestClient c;
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        connect(c);
        expect(b.challenges == 0 && b.disconnected && c.challenges == 1,
               "after a wrong answer the address waits its cooldown (cut before a challenge), then may try again");
        enet_peer_disconnect_now(c.peer, 0);
        c.idle(10);
        bk.stop(false);
    }

    // A fake host without the password: the client and the fetch take nothing from it.
    {
        AuthKey fake;
        derive_auth_key("the-wrong-one", salt, kTestIterations, &fake);
        HostCore fh;
        fh.start("127.0.0.1", 0, [](const char*) {}, fake);
        for (int i = 0; i < 2000 && fh.state() == HostCore::State::Starting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        fh.set_mission(std::vector<uint8_t>(10, 3), 99, 10, SeatPlan{4, 1});
        MissionFetch ff;
        ff.start("127.0.0.1", fh.port(), 0x5au, test_auth(), nullptr, 200);
        for (int i = 0; i < 300 && !ff.wrong_password(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        expect(ff.wrong_password() && !ff.take(&packed, &o), "a fetch from a host without the password takes no mission");
        ff.stop();
        fh.stop(false);
    }
}

void fetch_lookup_tests() {
    tprintf("mission fetch name lookup\n");
    auto* f = new MissionFetch;
    f->start("no-such-host.invalid", 7777, 0x77u, test_auth(), nullptr, 200);
    for (int i = 0; i < 1300 && !f->host_unknown() && f->state() == MissionFetch::State::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    expect(f->host_unknown(), "a name that does not resolve: the fetch stops and says so");
    delete f;
    // stop() during a lookup returns at once: the lookup is abandoned, not joined.
    std::atomic<bool> stop{false};
    uint32_t ip = 0;
    std::thread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        stop = true;
    });
    const auto t0 = std::chrono::steady_clock::now();
    const LookupResult r = lookup_name("slow.example", &ip, stop, 10000, [](const char*, uint32_t*) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        return false;
    });
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    stopper.join();
    expect(r == LookupResult::Stopped && ms < 500.0, "a lookup stopped while the resolver blocks returns at once");
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));  // the abandoned lookup frees its block
}

namespace {
using LazyWorks::SF2Patch::acmi::Image;

// Synthetic images: a 2x2 picture with red top-left, green top-right, blue bottom-left, white bottom-right.
std::vector<uint8_t> make_tga(int type, int bpp, bool top_origin, bool rle) {
    const uint8_t px[4][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};  // as viewed, row by row
    std::vector<uint8_t> f = {0, 0, static_cast<uint8_t>(type), 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0,
                              static_cast<uint8_t>(bpp), static_cast<uint8_t>(top_origin ? 0x20 : 0)};
    const int order_top[4] = {0, 1, 2, 3}, order_bottom[4] = {2, 3, 0, 1};
    const int* order = top_origin ? order_top : order_bottom;
    auto put = [&](int i) {
        f.push_back(px[i][2]);
        f.push_back(px[i][1]);
        f.push_back(px[i][0]);
        if (bpp == 32) f.push_back(200);
    };
    if (!rle) {
        for (int i = 0; i < 4; ++i) put(order[i]);
    } else {
        f.push_back(0x80 | 0);  // a run of 1
        put(order[0]);
        f.push_back(0x02);  // 3 raw pixels
        for (int i = 1; i < 4; ++i) put(order[i]);
    }
    return f;
}

std::vector<uint8_t> make_bmp(int bpp, bool bottom_up, int w = 3, int h = 2) {
    // Pixel (x, y) as viewed has the value 10*y + x in the red channel (or index), green 7, blue 9.
    const int stride = ((w * bpp + 31) / 32) * 4;
    const int pal = bpp == 8 ? 256 * 4 : 0;
    const uint32_t off = 14 + 40 + pal;
    std::vector<uint8_t> f(off + static_cast<size_t>(stride) * h, 0xee);  // padding bytes are junk
    std::fill(f.begin(), f.begin() + off, uint8_t{0});
    auto w16 = [&](size_t p, uint16_t v) { f[p] = v & 0xff; f[p + 1] = v >> 8; };
    auto w32 = [&](size_t p, uint32_t v) { for (int i = 0; i < 4; ++i) f[p + i] = static_cast<uint8_t>(v >> (8 * i)); };
    f[0] = 'B';
    f[1] = 'M';
    w32(2, static_cast<uint32_t>(f.size()));
    w32(10, off);
    w32(14, 40);
    w32(18, static_cast<uint32_t>(w));
    w32(22, static_cast<uint32_t>(bottom_up ? h : -h));
    w16(26, 1);
    w16(28, static_cast<uint16_t>(bpp));
    for (int i = 0; i < pal / 4; ++i) {  // palette entry i: B=9, G=7, R=i
        f[54 + i * 4] = 9;
        f[54 + i * 4 + 1] = 7;
        f[54 + i * 4 + 2] = static_cast<uint8_t>(i);
        f[54 + i * 4 + 3] = 0;
    }
    for (int y = 0; y < h; ++y) {
        const int row = bottom_up ? h - 1 - y : y;
        uint8_t* p = &f[off + static_cast<size_t>(stride) * row];
        for (int x = 0; x < w; ++x) {
            const uint8_t v = static_cast<uint8_t>(10 * y + x);
            if (bpp == 8) {
                p[x] = v;
            } else {
                const int b = bpp / 8;
                p[x * b] = 9;
                p[x * b + 1] = 7;
                p[x * b + 2] = v;
                if (b == 4) p[x * b + 3] = 0;
            }
        }
    }
    return f;
}

Image solid(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    Image im;
    im.w = w;
    im.h = h;
    for (int i = 0; i < w * h; ++i) {
        im.px.push_back(r);
        im.px.push_back(g);
        im.px.push_back(b);
        im.px.push_back(255);
    }
    return im;
}

std::vector<uint8_t> utf16le(const std::wstring& s, bool bom = true) {
    std::vector<uint8_t> v;
    if (bom) {
        v.push_back(0xff);
        v.push_back(0xfe);
    }
    for (wchar_t c : s) {
        v.push_back(static_cast<uint8_t>(c & 0xff));
        v.push_back(static_cast<uint8_t>(c >> 8));
    }
    return v;
}

std::vector<uint8_t> ansi(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

void texture_tests() {
    using namespace LazyWorks::SF2Patch::acmi;
    tprintf("tacview texture\n");
    const auto pix = [](const Image& im, int x, int y, int c) { return im.px[(static_cast<size_t>(y) * im.w + x) * 4 + c]; };

    // TGA: both origins, uncompressed and RLE, 24 and 32 bpp. The picture as viewed is always the same.
    bool tga_ok = true;
    for (int bpp : {24, 32}) {
        for (bool top : {false, true}) {
            for (bool rle : {false, true}) {
                const auto f = make_tga(rle ? 10 : 2, bpp, top, rle);
                Image im;
                tga_ok &= decode_image(f.data(), f.size(), im) && im.w == 2 && im.h == 2 && pix(im, 0, 0, 0) == 255 &&
                          pix(im, 0, 0, 1) == 0 && pix(im, 1, 0, 1) == 255 && pix(im, 0, 1, 2) == 255 &&
                          pix(im, 1, 1, 0) == 255 && pix(im, 1, 1, 2) == 255 && pix(im, 0, 0, 3) == (bpp == 32 ? 200 : 255);
            }
        }
    }
    expect(tga_ok, "tga: uncompressed and RLE, 24 and 32 bpp, both origins decode top-down");
    {
        auto f = make_tga(2, 24, false, false);
        f[17] |= 0x10;  // right to left
        Image im;
        expect(decode_image(f.data(), f.size(), im) && pix(im, 1, 0, 0) == 255 && pix(im, 0, 0, 1) == 255,
               "tga: right-to-left origin bit");
    }
    {
        auto f = make_tga(2, 24, false, false);
        Image im;
        f.pop_back();
        expect(!decode_image(f.data(), f.size(), im), "tga: truncated pixel data rejected");
        auto r = make_tga(10, 24, true, true);
        r.resize(r.size() - 3);
        expect(!decode_image(r.data(), r.size(), im), "tga: truncated RLE rejected");
        auto big = make_tga(2, 24, true, false);
        big[12] = 0x01;
        big[13] = 0x20;  // width 8193
        expect(!decode_image(big.data(), big.size(), im), "tga: too wide rejected");
        auto z = make_tga(2, 24, true, false);
        z[12] = z[13] = 0;
        expect(!decode_image(z.data(), z.size(), im), "tga: zero width rejected");
        auto t = make_tga(3, 24, true, false);
        expect(!decode_image(t.data(), t.size(), im), "tga: unsupported type rejected");
        auto rl = make_tga(10, 24, true, true);
        rl[18] = 0x7f;  // a raw packet of 128 pixels in a 4-pixel image
        expect(!decode_image(rl.data(), rl.size(), im), "tga: RLE packet past the image rejected");
        expect(!decode_image(nullptr, 0, im) && !decode_image(f.data(), 5, im), "tga: empty and tiny input rejected");
    }

    // BMP: palettised, 24 and 32 bpp, both orientations; width 3 gives row padding.
    bool bmp_ok = true;
    for (int bpp : {8, 24, 32}) {
        for (bool up : {true, false}) {
            const auto f = make_bmp(bpp, up);
            Image im;
            bmp_ok &= decode_image(f.data(), f.size(), im) && im.w == 3 && im.h == 2 && pix(im, 0, 0, 0) == 0 &&
                      pix(im, 2, 0, 0) == 2 && pix(im, 0, 1, 0) == 10 && pix(im, 2, 1, 0) == 12 && pix(im, 1, 1, 1) == 7 &&
                      pix(im, 1, 1, 2) == 9 && pix(im, 1, 1, 3) == 255;
        }
    }
    expect(bmp_ok, "bmp: 8, 24 and 32 bpp, bottom-up and top-down, row padding");
    {
        auto f = make_bmp(24, true);
        Image im;
        f.resize(f.size() - 1);
        expect(!decode_image(f.data(), f.size(), im), "bmp: truncated pixel data rejected");
        auto c = make_bmp(24, true);
        c[30] = 1;  // RLE-compressed
        expect(!decode_image(c.data(), c.size(), im), "bmp: compressed rejected");
        auto b4 = make_bmp(24, true);
        b4[28] = 4;
        expect(!decode_image(b4.data(), b4.size(), im), "bmp: 4 bpp rejected");
        auto o = make_bmp(24, true);
        o[10] = o[11] = o[12] = 0xff;  // pixel offset far outside
        expect(!decode_image(o.data(), o.size(), im), "bmp: pixel offset outside the file rejected");
        auto hu = make_bmp(24, true);
        hu[20] = 0xff;
        hu[21] = 0x7f;  // width ~2 billion
        expect(!decode_image(hu.data(), hu.size(), im), "bmp: huge width rejected");
    }

    // rotate_cw on [a b; c d]
    {
        Image im = solid(2, 2, 0, 0, 0);
        const uint8_t v[4] = {1, 2, 3, 4};  // a b c d
        for (int i = 0; i < 4; ++i) im.px[i * 4] = v[i];
        Image r1, r2, r3, r0, r4;
        rotate_cw(im, 1, r1);
        rotate_cw(im, 2, r2);
        rotate_cw(im, 3, r3);
        rotate_cw(im, 0, r0);
        rotate_cw(im, 4, r4);
        auto at = [&](const Image& i, int x, int y) { return pix(i, x, y, 0); };
        expect(at(r1, 0, 0) == 3 && at(r1, 1, 0) == 1 && at(r1, 0, 1) == 4 && at(r1, 1, 1) == 2, "rotate_cw: one turn is [c a; d b]");
        expect(at(r2, 0, 0) == 4 && at(r2, 1, 1) == 1, "rotate_cw: two turns");
        expect(at(r3, 0, 0) == 2 && at(r3, 1, 0) == 4 && at(r3, 0, 1) == 1 && at(r3, 1, 1) == 3, "rotate_cw: three turns is [b d; a c]");
        expect(at(r0, 0, 0) == 1 && at(r4, 1, 1) == 4, "rotate_cw: zero and four turns leave it");
        Image wide = solid(3, 1, 0, 0, 0), rw;
        rotate_cw(wide, 1, rw);
        expect(rw.w == 1 && rw.h == 3, "rotate_cw: a non-square image swaps its sides");
    }

    // box_downsample
    {
        Image im = solid(4, 4, 0, 0, 0), out;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) im.px[(y * 4 + x) * 4] = static_cast<uint8_t>(x < 2 ? (y < 2 ? 10 : 20) : (y < 2 ? 30 : 40));
        box_downsample(im, 2, out);
        expect(out.w == 2 && out.h == 2 && pix(out, 0, 0, 0) == 10 && pix(out, 1, 0, 0) == 30 && pix(out, 0, 1, 0) == 20 &&
                   pix(out, 1, 1, 0) == 40,
               "box_downsample: 4x4 to 2x2");
        box_downsample(im, 1, out);
        expect(pix(out, 0, 0, 0) == 25, "box_downsample: the mean");
        box_downsample(im, 8, out);
        expect(out.w == 8 && pix(out, 0, 0, 0) == 10 && pix(out, 7, 7, 0) == 40, "box_downsample: a small source repeats pixels");
        Image none;
        box_downsample(none, 4, out);
        expect(out.w == 0 && out.px.empty(), "box_downsample: empty in, empty out");
    }

    // compose: 2x2 tiles of 2x2 pixels. Row 0 of the game's order is south.
    {
        std::vector<Image> tiles(3);
        tiles[1] = solid(2, 2, 100, 0, 0);
        tiles[2] = solid(2, 2, 0, 0, 0);
        tiles[2].px[0] = 200;  // top-left pixel red-ish: tile "2" has a marker at its top-left
        const std::vector<RGB> colours = {{9, 9, 9}, {1, 1, 1}, {2, 2, 2}, {3, 3, 3}};
        const uint16_t index[4] = {1, 2, 0, 3};  // (0,0)=1 (1,0)=2 (0,1)=0 (1,1)=3 in (tx, ty)
        const uint8_t rot[4] = {0, 1, 0, 0};     // tile (1,0) turned once
        RGBImage out;
        compose(2, 2, 2, index, rot, tiles, colours, out);
        const auto g = [&](int x, int y, int c) { return out.px[(static_cast<size_t>(y) * out.w + x) * 3 + c]; };
        expect(out.w == 4 && out.h == 4, "compose: size");
        expect(g(0, 2, 0) == 100 && g(1, 3, 0) == 100, "compose: tile (0,0) is at the bottom-left");
        expect(g(0, 0, 0) == 9 && g(3, 0, 0) == 3, "compose: tile (0,1) top-left and (1,1) top-right; no image uses its colour");
        // tile (1,0): bottom-right block (columns 2-3, rows 2-3), turned once clockwise: the top-left marker moves to the top-right.
        expect(g(3, 2, 0) == 200 && g(2, 2, 0) == 0 && g(2, 3, 0) == 0 && g(3, 3, 0) == 0, "compose: rotation r turns the tile clockwise");
        const uint16_t bad[4] = {50, 50, 50, 50};
        compose(2, 2, 2, bad, rot, tiles, colours, out);
        expect(g(0, 0, 0) == 128, "compose: an index out of range gives grey");
        compose(0, 2, 2, index, rot, tiles, colours, out);
        expect(out.px.empty(), "compose: no tiles, no image");
    }

    // paint_runway: 100 m pixels, a 100 x 100 image covering 10 km square.
    {
        RGBImage img;
        img.w = img.h = 100;
        img.px.assign(100 * 100 * 3, 200);
        // Centre (5000, 5000): row 50, column 50. Heading 90: along east-west.
        paint_runway(img, 100.0, 5000, 5000, kPi / 2, 1000, 90);
        const auto painted = [&](int x, int y) { return img.px[(static_cast<size_t>(y) * 100 + x) * 3] == 64; };
        int count = 0;
        for (size_t i = 0; i < img.px.size(); i += 3) count += img.px[i] == 64;
        expect(painted(50, 49) && painted(50, 50), "paint_runway: the centre is painted");
        expect(painted(46, 49) && painted(53, 49) && !painted(40, 49) && !painted(60, 49), "paint_runway: heading 90 is a horizontal stripe");
        expect(!painted(50, 45) && !painted(50, 55), "paint_runway: not vertical");
        expect(count >= 20 && count <= 24, "paint_runway: a 90 m runway is painted 2 pixels wide at 100 m per pixel");
        RGBImage v;
        v.w = v.h = 100;
        v.px.assign(100 * 100 * 3, 200);
        paint_runway(v, 100.0, 5000, 5000, 0.0, 1000, 90);  // heading 0: north-south
        expect(v.px[(46 * 100 + 49) * 3] == 64 && v.px[(54 * 100 + 49) * 3] == 64 && v.px[(50 * 100 + 40) * 3] == 200,
               "paint_runway: heading 0 is a vertical stripe");
        RGBImage n;
        n.w = n.h = 100;
        n.px.assign(100 * 100 * 3, 200);
        paint_runway(n, 100.0, 5000, 9500, 0.0, 2000, 90);  // runs off the north edge: row 0 is north
        expect(n.px[(0 * 100 + 49) * 3] == 64 && n.px[(99 * 100 + 49) * 3] == 200, "paint_runway: row 0 is north, clipped at the edge");
        paint_runway(n, 100.0, 1e9, 1e9, 0.0, 10, 10);
        paint_runway(n, 100.0, std::nan(""), 0, 0.0, 10, 10);
        expect(true, "paint_runway: far away and non-finite input do nothing");
    }

    // ini
    {
        const auto u16 = utf16le(L"[TargetArea001]\r\nName=Ramstein Airbase\r\nPosition=1000.5,2000\r\n; comment\r\n[Other]\r\nKey = Value  ; note\r\n");
        const Ini a = parse_ini(u16.data(), u16.size());
        const auto s1 = a.get("targetarea001", "NAME"), s2 = a.get("OTHER", "key");
        expect(s1 && *s1 == "Ramstein Airbase" && s2 && *s2 == "Value", "ini: UTF-16LE with a BOM, case-insensitive, trimmed, comments cut");
        const auto an = ansi(std::string("[A]\r\nName=Zweibr") + "ü" + "cken\r\n");
        const Ini b = parse_ini(an.data(), an.size());
        const auto s3 = b.get("a", "name");
        expect(s3 && *s3 == "Zweibr\xc3\xbc" "cken", "ini: ANSI text read as Latin-1 into UTF-8");
        const auto eu = utf16le(std::wstring(L"[A]\r\nName=Zweibr") + wchar_t(0xfc) + L"cken\r\n");
        const Ini c = parse_ini(eu.data(), eu.size());
        expect(c.get("A", "Name") && *c.get("A", "Name") == "Zweibr\xc3\xbc" "cken", "ini: UTF-16 non-ASCII becomes UTF-8");
        expect(a.get("nope", "x") == nullptr && a.get("other", "x") == nullptr, "ini: missing section or key is null");
        double v[2];
        expect(parse_numbers("-1066.00, 2392.5", v, 2) && v[0] == -1066.0 && v[1] == 2392.5 && !parse_numbers("1", v, 2) &&
                   !parse_numbers("x,2", v, 2),
               "ini: number lists");
    }

    // names: cp1252 and UTF-8 sources reach ACMI text as UTF-8
    {
        using LazyWorks::SF2Patch::acmi::append_escaped;
        const auto by = [](std::initializer_list<int> v) {
            std::string s;
            for (int c : v) s += static_cast<char>(c);
            return s;
        };
        const auto nm = [&](const std::string& cp1252) {
            const auto b = ansi(by({'[', 'A', ']', 13, 10, 'N', 'a', 'm', 'e', '='}) + cp1252 + by({13, 10}));
            const Ini i = parse_ini(b.data(), b.size());
            const std::string* v = i.get("a", "name");
            return v ? *v : std::string("<none>");
        };
        expect(nm(by({'M', 0xf6, 'n', 'c', 'h', 'h', 'o', 'f'})) == by({'M', 0xc3, 0xb6, 'n', 'c', 'h', 'h', 'o', 'f'}),
               "names: cp1252 o-umlaut becomes UTF-8");
        expect(nm(by({0xc6, 'r', 0xf8})) == by({0xc3, 0x86, 'r', 0xc3, 0xb8}), "names: cp1252 AE and o-slash become UTF-8");
        expect(nm(by({'Z', 0xfc, 'r', 'i', 'c', 'h'})) == by({'Z', 0xc3, 0xbc, 'r', 'i', 'c', 'h'}),
               "names: cp1252 u-umlaut becomes UTF-8");
        expect(nm(by({'E', 0x80})) == by({'E', 0xe2, 0x82, 0xac}), "names: cp1252 0x80 is the euro sign");
        expect(nm(by({'Z', 0xc3, 0xbc, 'r'})) == by({'Z', 0xc3, 0xbc, 'r'}), "names: UTF-8 without a BOM is not encoded twice");
        std::string o;
        append_escaped(o, by({'B', 0xc3, 0xbc, 'c', 'k', ',', ' ', 0xc3, 0x84}).c_str());
        expect(o == by({'B', 0xc3, 0xbc, 'c', 'k', 92, ',', ' ', 0xc3, 0x84}),
               "names: valid UTF-8 passes through the ACMI escape, comma escaped");
        o.clear();
        append_escaped(o, by({'a', 0xfc, 'b', 0xc3, 'c', 0xc0, 0x80, 0xed, 0xa0, 0x80, 10}).c_str());
        expect(o == "a?b?c??????", "names: invalid bytes and control characters become '?'");
        o.clear();
        append_escaped(o, by({'a', 0xc3}).c_str());
        expect(o == "a?", "names: a truncated UTF-8 sequence becomes '?'");
        o.clear();
        append_escaped(o, by({0xf0, 0x9f, 0x98, 0x80, 'x'}).c_str());
        expect(o == by({0xf0, 0x9f, 0x98, 0x80, 'x'}), "names: a 4-byte UTF-8 sequence passes through");
        o.clear();
        append_escaped(o, by({0xf0, 0x9f, 0x98}).c_str());
        expect(o == "???", "names: a truncated 4-byte sequence becomes '?' per byte");
        o.clear();
        LazyWorks::SF2Patch::acmi::append_utf8_cp(o, 0x1f600);
        LazyWorks::SF2Patch::acmi::append_utf8_cp(o, 0xd800);
        LazyWorks::SF2Patch::acmi::append_utf8_cp(o, 0xfc);
        expect(o == by({0xf0, 0x9f, 0x98, 0x80, '?', 0xc3, 0xbc}), "names: append_utf8_cp (what copy_name uses) writes 4-byte, rejects surrogates");
        expect(nm("Plain Name") == "Plain Name", "names: an ASCII-only ini is unchanged");
    }

    // airfields
    {
        const auto targets = utf16le(
            L"[TargetArea001]\r\nName=Ramstein Airbase\r\nPosition=100000,200000\r\nAirfieldDataFile=af_one.ini\r\n"
            L"Target[001].Type=Runway1\r\nTarget[001].Offset=0,0\r\nTarget[001].Heading=90\r\n"
            L"Target[002].Type=Tower1\r\nTarget[002].Heading=45\r\n\r\n"
            L"[TargetArea002]\r\nName=USS Somebody\r\nPosition=5,5\r\nAirfieldDataFile=carrier.ini\r\nCarrierStation=1\r\n\r\n"
            L"[TargetArea003]\r\nName=Far Away\r\nPosition=5,5\r\nAirfieldDataFile=off.ini\r\nOffMapAirBase=TRUE\r\n\r\n"
            L"[TargetArea004]\r\nName=Town\r\nPosition=5,5\r\n\r\n"
            L"[TargetArea005]\r\nName=Missing File\r\nPosition=300,400\r\nAirfieldDataFile=gone.ini\r\n"
            L"Target[001].Type=Runway2\r\nTarget[001].Heading=30\r\n");
        const Ini t = parse_ini(targets.data(), targets.size());
        int loads = 0;
        const AirfieldLoader loader = [&](const std::string& name) -> std::vector<uint8_t> {
            ++loads;
            if (name != "af_one.ini") return {};
            return ansi("[Runway001]\r\nHeading=0\r\nOffset=0,1000\r\nLength=2500\r\nWidth=90\r\n"
                        "[Runway002]\r\nHeading=-30\r\nOffset=100,0\r\nLength=1200\r\nWidth=60\r\n");
        };
        const auto af = airfields_from(t, loader);
        expect(af.size() == 2 && af[0].name == "Ramstein Airbase" && af[1].name == "Missing File", "airfields: carriers, off-map bases and non-airfields skipped");
        expect(loads == 2, "airfields: only airfields' inis are loaded");
        const double deg = kPi / 180;
        const Airfield& a = af[0];
        expect(a.x == 100000 && a.y == 200000 && a.runways.size() == 2, "airfields: position and two runways");
        // A = 90 degrees, offset (0, 1000): centre = position + (1000, 0).
        expect(std::fabs(a.runways[0].x - 101000) < 1e-6 && std::fabs(a.runways[0].y - 200000) < 1e-6, "airfields: the runway offset is turned by the area heading");
        expect(std::fabs(a.runways[0].heading - 90 * deg) < 1e-9 && a.runways[0].length == 2500 && a.runways[0].width == 90, "airfields: heading is area plus ini, size as given");
        // Offset (100, 0) at A = 90: (x cosA + y sinA, -x sinA + y cosA) = (0, -100).
        expect(std::fabs(a.runways[1].x - 100000) < 1e-6 && std::fabs(a.runways[1].y - 199900) < 1e-6 &&
                   std::fabs(a.runways[1].heading - 60 * deg) < 1e-9,
               "airfields: the second runway");
        expect(std::fabs(a.heading - 90 * deg) < 1e-9, "airfields: the airfield heading is the first runway's");
        expect(af[1].runways.empty() && std::fabs(af[1].heading - 30 * deg) < 1e-9 && af[1].x == 300, "airfields: an unreadable ini keeps the airfield, with the area heading");
        // height_at: a 3x2 grid, south row first, 500 m apart.
        const uint16_t grid[6] = {0, 100, 200, 1000, 1100, 1200};
        expect(height_at(grid, 3, 2, 500.0, 0, 0) == 0 && height_at(grid, 3, 2, 500.0, 1000, 500) == 1200, "height_at: the corner samples");
        expect(std::fabs(height_at(grid, 3, 2, 500.0, 250, 250) - 550) < 1e-9 && std::fabs(height_at(grid, 3, 2, 500.0, 750, 0) - 150) < 1e-9,
               "height_at: interpolates between the four nearest samples");
        expect(height_at(grid, 3, 2, 500.0, -1, 0) == 0 && height_at(grid, 3, 2, 500.0, 1001, 0) == 0 && height_at(nullptr, 3, 2, 500.0, 0, 0) == 0,
               "height_at: outside the grid, or no grid, is 0");
        const Ini none = parse_ini(nullptr, 0);
        expect(airfields_from(none, loader).empty(), "airfields: an empty ini has none");
    }

    // texture xml
    {
        const std::string xml = texture_xml("LazySF2Patch.T", "LazySF2Patch-T.jpg", 4000, 4000, 1000000.0, 1000000.0, -25.0, -4.5, -4.5);
        const auto m = make_mapping(-4.5);
        const std::string east = num(-25.0 + 1000000.0 * m.lon_scale, 9), north = num(-4.5 + 1000000.0 * m.lat_scale, 9);
        auto has = [&](const std::string& piece) { return xml.find(piece) != std::string::npos; };
        auto corner = [&](const char* tag, const std::string& lon, const std::string& lat) {
            return has(std::string("<") + tag + ">\n\t\t\t\t<Longitude>" + lon + "</Longitude>\n\t\t\t\t<Latitude>" + lat + "</Latitude>");
        };
        expect(has("<CustomTextureList>") && has("<CustomTexture Layer=\"Real World\" Id=\"LazySF2Patch.T\">") &&
                   has("<File>LazySF2Patch-T.jpg</File>") && has("<Visible>true</Visible>") && has("<Projection>Quad</Projection>"),
               "texture xml: structure");
        expect(corner("BottomLeft", "-25", "-4.5") && corner("BottomRight", east, "-4.5") && corner("TopRight", east, north) &&
                   corner("TopLeft", "-25", north),
               "texture xml: corners are the outer edges of the extent");
    }

    // runway patches
    {
        auto rwy = [](double x, double y, double heading, double len, double wid) {
            Runway r;
            r.x = x; r.y = y; r.heading = heading; r.length = len; r.width = wid;
            return r;
        };
        auto rgb = [](const RGBImage& im, int col, int row) { return &im.px[(static_cast<size_t>(row) * im.w + col) * 3]; };
        auto is = [](const uint8_t* p, int r, int g, int b) { return p[0] == r && p[1] == g && p[2] == b; };

        // patch_tiles: snapped outward to whole tiles, clamped to the field
        Airfield a;
        a.x = 5100; a.y = 5100;
        a.runways.push_back(rwy(5100, 5100, 0.0, 100, 20));
        PatchTiles pt;
        expect(patch_tiles(a, 2000.0, 10, 10, pt), "patch_tiles: an airfield with a runway has a patch");
        expect(pt.tx0 == 2 && pt.ty0 == 2 && pt.nx == 2 && pt.ny == 2 && pt.x0 == 4000 && pt.y0 == 4000 && pt.w_m == 4000 && pt.h_m == 4000,
               "patch_tiles: the 2000 m square 4100..6100 snaps outward to tiles 2 and 3");
        a.runways[0] = rwy(5100, 5100, 0.0, 6000, 20);
        expect(patch_tiles(a, 2000.0, 10, 10, pt) && pt.tx0 == 0 && pt.nx == 5 && pt.ny == 5,
               "patch_tiles: a long runway widens the patch (about 6400 m, then outward)");
        Airfield corner;
        corner.x = 500; corner.y = 19500;
        corner.runways.push_back(rwy(500, 19500, 0.0, 100, 20));
        expect(patch_tiles(corner, 2000.0, 10, 10, pt) && pt.tx0 == 0 && pt.nx == 1 && pt.ty0 == 9 && pt.ny == 1 && pt.x0 == 0 && pt.y0 == 18000,
               "patch_tiles: clamped to the tile field");
        Airfield outside;
        outside.x = -9000; outside.y = 5000;
        outside.runways.push_back(rwy(-9000, 5000, 0.0, 100, 20));
        expect(!patch_tiles(outside, 2000.0, 10, 10, pt), "patch_tiles: nothing inside the field, no patch");
        Airfield none;
        none.x = 1; none.y = 1;
        expect(!patch_tiles(none, 2000.0, 10, 10, pt), "patch_tiles: no runways, no patch");

        // compose_patch: the 2 x 2 tiles (1,1)..(2,2) of a 3 x 3 field at native size, one of them turned
        std::vector<Image> tiles(3);
        tiles[1] = solid(4, 4, 100, 0, 0);
        tiles[2] = solid(4, 4, 0, 100, 0);
        tiles[2].px[0] = 200;  // a marker at the top-left of texture 2
        const std::vector<RGB> colours = {{9, 9, 9}, {1, 1, 1}, {2, 2, 2}};
        const uint16_t field[9] = {0, 0, 0, 0, 1, 2, 0, 2, 0};  // row 0 south
        const uint8_t frot[9] = {0, 0, 0, 0, 0, 1, 0, 0, 0};
        PatchTiles reg;
        reg.tx0 = 1; reg.ty0 = 1; reg.nx = 2; reg.ny = 2;
        RGBImage patch;
        compose_patch(reg, 3, 4, field, frot, tiles, colours, patch);
        expect(patch.w == 8 && patch.h == 8, "compose_patch: native size, 2 x 2 tiles of 4 px");
        expect(rgb(patch, 0, 4)[0] == 100 && rgb(patch, 3, 7)[0] == 100, "compose_patch: tile (1,1) is bottom-left");
        expect(rgb(patch, 0, 0)[0] == 200 && rgb(patch, 1, 0)[0] == 0 && rgb(patch, 1, 0)[1] == 100, "compose_patch: tile (1,2) is top-left, unturned");
        expect(rgb(patch, 4, 0)[0] == 9 && rgb(patch, 7, 3)[0] == 9, "compose_patch: tile (2,2) has no image: its colour");
        // tile (2,1) is bottom-right, turned once clockwise: the marker moves from the top-left to the top-right
        expect(rgb(patch, 7, 4)[0] == 200 && rgb(patch, 4, 4)[0] == 0 && rgb(patch, 4, 7)[0] == 0, "compose_patch: a rotated tile");
        expect(rgb(patch, 4, 4)[1] == 100, "compose_patch: the rotated tile keeps its colour");

        // draw_runways: an opaque patch, 8 m per pixel (a 2000 m square), heading 0, 3000 m x 90 m runway
        Airfield r0;
        r0.x = 1000; r0.y = 1000;
        r0.runways.push_back(rwy(1000, 1000, 0.0, 1200, 90));
        RGBImage im;
        im.w = im.h = 250;
        im.px.assign(static_cast<size_t>(250) * 250 * 3, 77);
        draw_runways(im, r0, 0, 0, 2000, 2000);
        expect(is(rgb(im, 0, 0), 77, 77, 77) && is(rgb(im, 249, 249), 77, 77, 77), "draw_runways: the ground is left alone");
        const int cx = 125, cy = 125;
        auto asphalt = [&](int c, int r) { return is(rgb(im, c, r), 58, 58, 60); };
        expect(asphalt(cx - 3, cy - 60) && asphalt(cx + 3, cy - 60) && is(rgb(im, cx - 12, cy), 77, 77, 77) && is(rgb(im, cx + 12, cy), 77, 77, 77),
               "draw_runways: a vertical stripe about 90 m wide");
        expect(is(rgb(im, cx, cy - 80), 77, 77, 77) && is(rgb(im, cx, cy + 80), 77, 77, 77) && asphalt(cx + 2, cy - 70),
               "draw_runways: the stripe is as long as the runway");
        int edges = 0;
        for (int c = 0; c < im.w; ++c)
            if (is(rgb(im, c, cy - 40), 200, 200, 200)) ++edges;
        expect(edges == 2, "draw_runways: one edge-line pixel along each long side");
        int centre = 0, dashed = 0;
        for (int r = cy - 70; r < cy + 70; ++r) {
            bool any = false;
            for (int c = cx - 1; c <= cx; ++c) any = any || is(rgb(im, c, r), 230, 230, 230);
            (any ? centre : dashed)++;
        }
        expect(centre > 40 && dashed > 20, "draw_runways: the centre line is dashed");
        Airfield e;
        e.x = 1000; e.y = 1000;
        e.runways.push_back(rwy(1000, 1000, kPi / 2, 1000, 20));
        RGBImage ew;
        ew.w = ew.h = 250;
        ew.px.assign(static_cast<size_t>(250) * 250 * 3, 77);
        draw_runways(ew, e, 0, 0, 2000, 2000);
        expect(is(rgb(ew, cx - 40, cy - 1), 58, 58, 60) || is(rgb(ew, cx - 40, cy), 58, 58, 60),
               "draw_runways: heading 90 is a horizontal stripe (a narrow runway is drawn at least 3 px)");
        expect(is(rgb(ew, cx, cy - 10), 77, 77, 77) && is(rgb(ew, cx, cy + 10), 77, 77, 77) && is(rgb(ew, cx - 70, cy), 77, 77, 77),
               "draw_runways: heading 90 stays narrow and short");
        RGBImage nonsquare;
        nonsquare.w = 200; nonsquare.h = 100;
        nonsquare.px.assign(static_cast<size_t>(200) * 100 * 3, 77);
        Airfield ns;
        ns.runways.push_back(rwy(2000, 500, 0.0, 600, 60));
        draw_runways(nonsquare, ns, 0, 0, 4000, 1000);  // 20 m per px across, 10 m per px up
        expect(is(rgb(nonsquare, 100, 50), 58, 58, 60) && is(rgb(nonsquare, 100, 10), 77, 77, 77) && is(rgb(nonsquare, 100, 90), 77, 77, 77),
               "draw_runways: a rectangular patch has its own scale on each axis");

        // the size cap and the tile pixel budget
        int fw = 0, fh = 0;
        fit_patch_size(1024, 1024, fw, fh);
        expect(fw == 1024 && fh == 1024, "fit_patch_size: a patch that fits is unchanged");
        fit_patch_size(4096, 3072, fw, fh);
        expect(fw == 2048 && fh == 1536, "fit_patch_size: shrunk to 2048 on the long side, same shape");
        RGBImage big, shrunk;
        big.w = 4; big.h = 2;
        big.px = {10, 10, 10, 30, 30, 30, 50, 50, 50, 70, 70, 70, 10, 10, 10, 30, 30, 30, 50, 50, 50, 70, 70, 70};
        resize_box_rgb(big, 2, 1, shrunk);
        expect(shrunk.w == 2 && shrunk.h == 1 && shrunk.px[0] == 20 && shrunk.px[3] == 60, "resize_box_rgb: box mean");
        resize_box_rgb(big, 8, 8, shrunk);
        expect(shrunk.px.empty(), "resize_box_rgb: never enlarges");
        expect(patch_tile_px(1024, 4, kPatchCacheBytes) == 512, "patch_tile_px: capped at 512");
        expect(patch_tile_px(256, 4, kPatchCacheBytes) == 256, "patch_tile_px: a smaller native size is kept");
        // 64 MB holds 64 tiles of 512 px as RGBA (1 MiB each), 256 of 256 px
        expect(patch_tile_px(1024, 64, kPatchCacheBytes) == 512 && patch_tile_px(1024, 65, kPatchCacheBytes) == 256,
               "patch_tile_px: halved when the set exceeds the budget");
        expect(patch_tile_px(1024, 257, kPatchCacheBytes) == 128 && patch_tile_px(1024, 100000, kPatchCacheBytes) == 64,
               "patch_tile_px: halved again, never below 64");
        expect(patch_tile_px(32, 100000, kPatchCacheBytes) == 32, "patch_tile_px: a tiny native size is not enlarged");
        expect(patch_tile_px(512, 64, kPatchCacheBytes) * patch_tile_px(512, 64, kPatchCacheBytes) * 4u * 64u <= kPatchCacheBytes,
               "patch_tile_px: the bytes held fit the budget");
        expect(patch_compose_px(512, 3, 2) == 512 && patch_compose_px(512, 10, 10) == 204 && patch_compose_px(512, 5000, 1) == 1,
               "patch_compose_px: a big patch is composed from smaller tiles, never below 1 px");
        {
            std::vector<Image> cache(4);
            cache[0] = solid(512, 512, 10, 20, 30);
            cache[1] = solid(256, 256, 40, 50, 60);
            cache[3] = solid(512, 512, 70, 80, 90);  // [2] stays empty: a texture that did not decode
            const int sz = unify_tile_size(cache, 512);
            expect(sz == 256 && cache[0].w == 256 && cache[0].h == 256 && cache[3].w == 256 && cache[2].w == 0 && cache[1].w == 256,
                   "unify_tile_size: all tiles brought to the smallest size, an empty one stays empty");
            expect(cache[0].px[0] == 10 && cache[3].px[1] == 80 && cache[1].px[2] == 60, "unify_tile_size: the colours are kept");
            std::vector<Image> empty_cache(2);
            expect(unify_tile_size(empty_cache, 128) == 128, "unify_tile_size: nothing decoded gives the cap");
            std::vector<Image> capped(1);
            capped[0] = solid(64, 64, 1, 2, 3);
            expect(unify_tile_size(capped, 32) == 32 && capped[0].w == 32, "unify_tile_size: a tile above the cap is brought down to it");
        }

        const std::vector<PatchEntry> extra = {{"LazySF2Patch.T.AF001", "LazySF2Patch-T-AF001.jpg", 1000, 2000, 3000, 3000},
                                               {"LazySF2Patch.T.AF002", "LazySF2Patch-T-AF002.jpg", 5000, 6000, 2000, 2000}};
        const std::string xml = texture_xml("LazySF2Patch.T", "LazySF2Patch-T.jpg", 4000, 4000, 1000000.0, 1000000.0, -25.0, -4.5, -4.5, extra);
        const auto m = make_mapping(-4.5);
        auto has = [&](const std::string& piece) { return xml.find(piece) != std::string::npos; };
        const size_t base = xml.find("Id=\"LazySF2Patch.T\""), p1 = xml.find("Id=\"LazySF2Patch.T.AF001\""), p2 = xml.find("Id=\"LazySF2Patch.T.AF002\"");
        expect(base != std::string::npos && base < p1 && p1 < p2, "texture xml: base entry first, then the patches in order");
        expect(has("<File>LazySF2Patch-T-AF001.jpg</File>") && has("<File>LazySF2Patch-T-AF002.jpg</File>"), "texture xml: patch files");
        const std::string bl_lon = num(-25.0 + 1000 * m.lon_scale, 9), bl_lat = num(-4.5 + 2000 * m.lat_scale, 9);
        const std::string tr_lon = num(-25.0 + 4000 * m.lon_scale, 9), tr_lat = num(-4.5 + 5000 * m.lat_scale, 9);
        const std::string first = xml.substr(p1, xml.find("</CustomTexture>", p1) - p1);
        const size_t i_bl = first.find("<BottomLeft>"), i_br = first.find("<BottomRight>"), i_tr = first.find("<TopRight>"), i_tl = first.find("<TopLeft>");
        expect(i_bl < i_br && i_br < i_tr && i_tr < i_tl, "texture xml: patch corner order");
        expect(first.find("<Longitude>" + bl_lon + "</Longitude>\n\t\t\t\t<Latitude>" + bl_lat + "</Latitude>", i_bl) < i_br &&
                   first.find("<Longitude>" + tr_lon + "</Longitude>\n\t\t\t\t<Latitude>" + tr_lat + "</Latitude>", i_tr) < i_tl,
               "texture xml: patch corners from the world square");
        expect(has("<Visible>true</Visible>") && has("<Projection>Quad</Projection>"), "texture xml: patch structure");
    }

    // The base texture in bands of tile rows (north first), runways painted per band, is the image composed whole.
    {
        std::vector<Image> tiles(3);
        for (int k = 0; k < 3; ++k) {
            tiles[k].w = tiles[k].h = 4;
            tiles[k].px.resize(64);
            for (size_t i = 0; i < 64; ++i) tiles[k].px[i] = static_cast<uint8_t>(k * 50 + i);
        }
        const std::vector<RGB> colours = {{1, 2, 3}, {4, 5, 6}, {7, 8, 9}};
        const uint16_t field[15] = {0, 1, 2, 2, 1, 0, 1, 1, 2, 0, 0, 2, 1, 2, 0};  // 3 wide, 5 high, row 0 south
        const uint8_t frot[15] = {0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2};
        const double mpp = 2000.0 / 4;
        RGBImage whole;
        compose(3, 5, 4, field, frot, tiles, colours, whole);
        paint_runway(whole, mpp, 3000, 4100, 0.3, 3000, 600);  // crosses the band edge at 4000 m
        std::vector<uint8_t> banded;
        for (int top = 5; top > 0; top -= 2) {
            PatchTiles pt;
            pt.ty0 = (std::max)(0, top - 2);
            pt.nx = 3;
            pt.ny = top - pt.ty0;
            RGBImage band;
            compose_patch(pt, 3, 4, field, frot, tiles, colours, band);
            paint_runway(band, mpp, 3000, 4100 - pt.ty0 * 2000.0, 0.3, 3000, 600);
            banded.insert(banded.end(), band.px.begin(), band.px.end());
        }
        expect(!whole.px.empty() && banded == whole.px,
               "base texture bands: the same pixels as the whole image, runway across a band edge");
    }

    // The size of an existing texture, from its header.
    {
        const std::vector<uint8_t> j = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x04, 0x4a, 0x46, 0xff, 0xc4, 0x00, 0x03, 0x00,
                                        0xff, 0xc0, 0x00, 0x11, 0x08, 0x1f, 0x40, 0x0f, 0xa0, 0x03};
        int w = 0, h = 0;
        expect(jpeg_size(j.data(), j.size(), w, h) && w == 4000 && h == 8000, "jpeg size: from the frame header, after other segments");
        std::vector<uint8_t> prog = j;
        prog[14] = 0xc2;
        expect(jpeg_size(prog.data(), prog.size(), w, h) && w == 4000, "jpeg size: progressive");
        std::vector<uint8_t> scan = j;
        scan[14] = 0xda;
        expect(!jpeg_size(scan.data(), scan.size(), w, h), "jpeg size: a scan before any frame header");
        std::vector<uint8_t> dht = j;
        dht[14] = 0xc4;  // a Huffman table, not a frame header
        expect(!jpeg_size(dht.data(), dht.size(), w, h), "jpeg size: DHT is not a frame header");
        expect(!jpeg_size(j.data(), 18, w, h), "jpeg size: cut short");
        const uint8_t png[4] = {0x89, 'P', 'N', 'G'};
        expect(!jpeg_size(png, 4, w, h) && !jpeg_size(nullptr, 0, w, h), "jpeg size: not a JPEG");
    }

    // The files of the export before the rename: exact shapes only.
    {
        expect(is_pre_rename_file("LazySF2-GermanyCE.jpg", ".jpg") && is_pre_rename_file("lazysf2-GermanyCE-AF001.JPG", ".jpg") &&
                   is_pre_rename_file("LazySF2-GermanyCE.xml", ".xml") && is_pre_rename_file("LazySF2-GermanyCE.raw", ".raw"),
               "pre-rename: LazySF2- names with the extension, any case");
        expect(!is_pre_rename_file("LazySF2Patch-GermanyCE.jpg", ".jpg") && !is_pre_rename_file("LazySF2Patch-GermanyCE.xml", ".xml"),
               "pre-rename: LazySF2Patch- names are never matched");
        expect(!is_pre_rename_file("LazySF2-.jpg", ".jpg") && !is_pre_rename_file("LazySF2-GermanyCE.jpg", ".xml") &&
                   !is_pre_rename_file("LazySF2-GermanyCE.jpg.bak", ".jpg") && !is_pre_rename_file("MyLazySF2-x.jpg", ".jpg") &&
                   !is_pre_rename_file("LazySF2-a\\b.jpg", ".jpg") && !is_pre_rename_file("LazySF2-a/b.jpg", ".jpg") &&
                   !is_pre_rename_file("LazySF2.GermanyCE.jpg", ".jpg"),
               "pre-rename: nothing else (empty stem, other extension, suffix, prefix, path, dotted)");
    }
}
}  // namespace

void aerodrome_core_tests() {
    using namespace LazyWorks::SF2Patch::acmi;
    using LazyWorks::SF2Patch::hooks::AircraftSide;
    tprintf("tacview aerodromes\n");
    TacviewCoreConfig cfg;
    cfg.ref_lat = -4.5;
    cfg.ref_lon = -25.0;
    TacviewCore core{cfg};
    std::string out;
    auto aero = [](uint64_t seq, const char* name, double x, double y, double z, float heading) {
        TacviewRec r = make_rec(seq, false, AircraftSide::Friendly, name, 5.0, x, y, z, 0.0f, heading, 0.0f);
        r.obj_class = TacviewRec::kAerodrome;
        return r;
    };
    core.add(aero(1, "Ramstein, Airbase", 100000, 200000, 250, static_cast<float>(kPi / 2)));
    core.add(aero(2, "Sembach", 1000, 2000, 0, 0.0f));
    core.end_frame(5.0, out, TacviewRec::kSeriesAerodrome);
    auto ls = lines_of(out);
    const auto m = make_mapping(-4.5);
    expect(ls.size() == 3 && ls[0] == "#0.000", "aerodromes: one frame with both");
    expect(ls[1].rfind("6000001,T=" + num(100000 * m.lon_scale, 9) + "|" + num(200000 * m.lat_scale, 9) + "|250|", 0) == 0,
           "aerodromes: id 0x6000000+seq, position from the world metres, altitude");
    expect(ls[1].find("|250|0|0|90|100000|200000|90,Name=") != std::string::npos,
           "aerodromes: the heading is written");
    expect(ls[1].find(",Name=Ramstein" + std::string(1, 92) + ", Airbase,Type=Ground+Static+Aerodrome") != std::string::npos &&
               ls[1].find("Coalition") == std::string::npos && ls[1].find("Color") == std::string::npos,
           "aerodromes: name escaped, type Ground+Static+Aerodrome, no coalition");
    expect(ls[2].rfind("6000002,T=", 0) == 0, "aerodromes: the second id");

    // Written once: frames of other series neither repeat nor remove them.
    std::string o2;
    core.add(make_rec(1, true, AircraftSide::Friendly, "P", 6.0, 0, 0, 100, 0, 0, 0));
    core.end_frame(6.0, o2, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon);
    expect(o2.find("6000001") == std::string::npos && o2.find("-6000001") == std::string::npos, "aerodromes: other frames leave them alone");
    std::string o3;
    core.end_frame(7.0, o3, TacviewRec::kSeriesGroundStatic | TacviewRec::kSeriesGroundMobile | TacviewRec::kSeriesBullet);
    expect(o3.find("6000001") == std::string::npos, "aerodromes: a ground-only frame leaves them alone too");
    // The last frame lists every series: it removes them.
    std::string o4;
    core.end_frame(8.0, o4);
    expect(o4.find("-6000001\n") != std::string::npos && o4.find("-6000002\n") != std::string::npos,
           "aerodromes: the final frame removes them");
    expect(core.live_objects() == 0, "aerodromes: none left");
    static_assert(TacviewRec::series_of(TacviewRec::kAerodrome) == TacviewRec::kSeriesAerodrome, "series");
    static_assert(TacviewRec::kSeriesAerodrome != TacviewRec::kSeriesBullet && (TacviewRec::kSeriesAerodrome & 0x3f) == 0, "series bit is its own");
}

void structure_tests() {
    using namespace LazyWorks::SF2Patch::acmi;
    using LazyWorks::SF2Patch::hooks::AircraftSide;
    tprintf("tacview structures\n");
    const double deg = kPi / 180;
    const auto targets = utf16le(
        L"[TargetArea001]\r\nName=Base\r\nPosition=100000,200000\r\nAirfieldDataFile=af.ini\r\n"
        L"Target[001].Type=Runway1\r\nTarget[001].Offset=0,0\r\nTarget[001].Heading=90\r\n"
        L"Target[002].Type=Hangar1\r\nTarget[002].Offset=0,1000\r\nTarget[002].Heading=0\r\n"
        L"Target[003].Type=AAA\r\nTarget[003].Offset=5,5\r\nTarget[003].Heading=0\r\n"
        L"Target[004].Type=Unlisted1\r\nTarget[004].Offset=100,0\r\nTarget[004].Heading=-90\r\n\r\n"
        L"[TargetArea002]\r\nName=USS Somebody\r\nPosition=5,5\r\nCarrierStation=TRUE\r\n"
        L"Target[001].Type=Hangar1\r\nTarget[001].Offset=0,0\r\n\r\n"
        L"[TargetArea003]\r\nName=Far Away\r\nPosition=5,5\r\nOffMapAirBase=1\r\n"
        L"Target[001].Type=Hangar1\r\nTarget[001].Offset=0,0\r\n\r\n"
        L"[TargetArea004]\r\nName=River\r\nPosition=5000,6000\r\nRotateToRunwayHeading=0\r\n"
        L"Target[001].Type=Runway2\r\nTarget[001].Heading=90\r\n"
        L"Target[002].Type=vBridge1\r\nTarget[002].Offset=10,20\r\nTarget[002].Heading=45\r\n\r\n"
        L"[TargetArea005]\r\nName=Village\r\nPosition=1000,1000\r\n"
        L"Target[001].Type=hangar1\r\nTarget[001].Offset=-100,50\r\nTarget[001].Heading=30\r\n");
    const auto types = ansi(
        "[TargetType001]\r\nName=Hangar1\r\nFullName=Hangar\r\nTargetType=HANGAR\r\nUseGroundObject=FALSE\r\n"
        "[TargetType002]\r\nName=AAA\r\nFullName=AAA Site\r\nTargetType=AAA\r\nUseGroundObject=TRUE\r\n"
        "[TargetType003]\r\nName=Runway1\r\nFullName=Runway\r\nTargetType=MEDIUM_RUNWAY\r\nUseGroundObject=FALSE\r\n"
        "[TargetType004]\r\nName=vBridge1\r\nFullName=Paul Doumer Bridge\r\nTargetType=BRIDGE\r\nUseGroundObject=FALSE\r\n");
    const Ini t = parse_ini(targets.data(), targets.size());
    const Ini ty = parse_ini(types.data(), types.size());
    const auto placed = structures_from(t, ty);
    const auto& s = placed.items;
    expect(s.size() == 4, "structures: runways, live types, carriers and off-map bases left out");
    if (s.size() == 4) {
        // A = 90 (the runway's heading): offset (0, 1000) turns to (+1000, 0), the heading to 90.
        expect(s[0].name == "Hangar" && std::fabs(s[0].x - 101000) < 1e-6 && std::fabs(s[0].y - 200000) < 1e-6 &&
                   std::fabs(s[0].heading - 90 * deg) < 1e-9 && !s[0].bridge,
               "structures: an airfield's object is turned by the area heading, named by FullName");
        // Offset (100, 0) at A = 90: (0, -100); heading 90 - 90 = 0.
        expect(s[1].name == "Unlisted1" && std::fabs(s[1].x - 100000) < 1e-6 && std::fabs(s[1].y - 199900) < 1e-6 &&
                   std::fabs(s[1].heading) < 1e-9,
               "structures: a type the types ini does not list keeps its type id");
        expect(s[2].bridge && s[2].name == "Paul Doumer Bridge" && std::fabs(s[2].x - 5010) < 1e-6 && std::fabs(s[2].y - 6020) < 1e-6 &&
                   std::fabs(s[2].heading - 45 * deg) < 1e-9,
               "structures: RotateToRunwayHeading=0 keeps offsets and headings as given; a BRIDGE type is a bridge");
        expect(s[3].name == "Hangar" && std::fabs(s[3].x - 900) < 1e-6 && std::fabs(s[3].y - 1050) < 1e-6 &&
                   std::fabs(s[3].heading - 30 * deg) < 1e-9,
               "structures: an area without a runway has heading 0; type names match without case");
    }
    const Ini none = parse_ini(nullptr, 0);
    const auto bare = structures_from(t, none).items;
    expect(bare.size() == 5 && bare[1].name == "AAA" && !bare[3].bridge && bare[3].name == "vBridge1",
           "structures: without a types ini, only runways (by name) are left out");
    expect(structures_from(none, ty).items.empty() && structures_from(none, ty).areas.empty(), "structures: an empty targets ini has none");

    const auto theatre = ansi("[Terrain]\r\nTargetFile=desert_targets.ini\r\nTargetTypeFile=desert_types.ini\r\n");
    const Ini th = parse_ini(theatre.data(), theatre.size());
    expect(types_file_name(th, "x_TARGETS.INI") == "desert_types.ini", "types file: the theatre ini names it");
    expect(types_file_name(none, "GermanyCE_targets.INI") == "GermanyCE_TYPES.INI" && types_file_name(none, "foo.ini").empty(),
           "types file: else from the targets ini's name, or none");

    // The core: dedupe against live ground objects, the line format, written once, removed only by the final frame.
    TacviewCoreConfig cfg;
    cfg.ref_lat = -4.5;
    cfg.ref_lon = -25.0;
    TacviewCore core{cfg};
    auto structure = [](uint64_t seq, const char* name, double x, double y, float heading, bool bridge) {
        TacviewRec r = make_rec(seq, false, AircraftSide::Unknown, name, 2.0, x, y, 0, 0.0f, heading, 0.0f);
        r.obj_class = bridge ? TacviewRec::kBridge : TacviewRec::kStructure;
        return r;
    };
    std::string out;
    TacviewRec gun = make_rec(7, false, AircraftSide::Enemy, "AAA", 1.0, 1000, 1000, 0, 0, 0, 0);
    gun.obj_class = TacviewRec::kGroundStatic;
    TacviewRec truck = make_rec(8, false, AircraftSide::Enemy, "Truck", 1.0, 3000, 3000, 0, 0, 0, 0);
    truck.obj_class = TacviewRec::kGroundVehicle;
    core.add(gun);
    core.add(truck);
    core.end_frame(1.0, out, TacviewRec::kSeriesGroundStatic | TacviewRec::kSeriesGroundMobile);
    std::string o1;
    core.add(structure(1, "Hangar", 1010, 1000, 0.0f, false));          // 10 m from the gun: the game's own object
    core.add(structure(2, "Hangar", 1020, 1000, static_cast<float>(kPi / 2), false));  // 20 m: kept
    core.add(structure(3, "Bridge", 5000, 5000, 0.0f, true));
    core.add(structure(4, "Shed", 3005, 3000, 0.0f, false));            // next to a vehicle: kept
    core.end_frame(2.0, o1, 0);
    const auto m = make_mapping(-4.5);
    const std::string want2 = "7000002,T=" + num(1020 * m.lon_scale, 9) + "|" + num(1000 * m.lat_scale, 9) +
                              "|0|0|0|90|1020|1000|90,Name=Hangar,Type=Ground+Static+Building";
    const auto l1 = lines_of(o1);
    expect(l1.size() == 4 && l1[0] == "#1.000" && l1[1] == want2, "structures: one line each, id 0x7000000+seq, Ground+Static+Building, no coalition");
    expect(o1.find("7000001,") == std::string::npos, "structures: one within 15 m of a live ground object is skipped");
    expect(o1.find("7000003,T=") != std::string::npos && o1.find(",Name=Bridge,Type=Ground+Static+Building\n") != std::string::npos,
           "structures: a bridge is a building (the SDK has no Bridge tag)");
    expect(o1.find("7000004,T=") != std::string::npos, "structures: vehicles do not hide them");
    // The next chunk: a repeat writes nothing; a new one is added; the earlier ones stay.
    std::string o2;
    core.add(structure(2, "Hangar", 1020, 1000, static_cast<float>(kPi / 2), false));
    core.add(structure(5, "Barn", 8000, 8000, 0.0f, false));
    core.end_frame(3.0, o2, 0);
    expect(count_of(o2, "7000002") == 0 && count_of(o2, "\n7000005,T=") == 1 && o2.find("-700000") == std::string::npos,
           "structures: written once; a later chunk does not remove the earlier ones");
    expect(core.stats().structures == 4 && core.stats().structures_skipped == 1, "structures: the counts");
    // Other series' frames leave them alone, even when the gun goes.
    std::string o3;
    core.add(make_rec(1, true, AircraftSide::Friendly, "P", 4.0, 0, 0, 100, 0, 0, 0));
    core.end_frame(4.0, o3, TacviewRec::kSeriesAircraft | TacviewRec::kSeriesWeapon);
    core.end_frame(5.0, o3, TacviewRec::kSeriesGroundStatic | TacviewRec::kSeriesGroundMobile | TacviewRec::kSeriesAerodrome);
    expect(o3.find("-2000007\n") != std::string::npos && o3.find("-700000") == std::string::npos,
           "structures: frames of other series never remove them");
    std::string o4;
    core.end_frame(6.0, o4);
    expect(count_of(o4, "\n-700000") + (o4.rfind("-700000", 0) == 0 ? 1 : 0) == 4 && core.live_objects() == 0,
           "structures: the final frame removes all of them");
    static_assert(TacviewRec::series_of(TacviewRec::kStructure) == TacviewRec::kSeriesStructure &&
                      TacviewRec::series_of(TacviewRec::kBridge) == TacviewRec::kSeriesStructure,
                  "series");
    static_assert((TacviewRec::kSeriesStructure & 0x7f) == 0 && (TacviewRec::kSeriesAll & TacviewRec::kSeriesStructure) != 0,
                  "the structure series bit is its own, and the final frame names it");

    // Areas: radius, index, and the game's rotation rule (airfield areas only, targets after a runway only).
    expect(placed.areas.size() == 3 && s.size() == 4 && s[0].area == 0 && s[1].area == 0 && s[2].area == 1 && s[3].area == 2,
           "structures: each belongs to its area; carriers and off-map bases have no area");
    expect(placed.areas.size() == 3 && std::fabs(placed.areas[0].radius - 1000) < 1e-9 &&
               std::fabs(placed.areas[2].radius - std::hypot(100.0, 50.0)) < 1e-9 && placed.areas[1].x == 5000,
           "structures: an area's radius reaches its farthest placed object");
    {
        const auto t2b = utf16le(
            L"[TargetArea001]\r\nName=Strip\r\nPosition=0,0\r\nRadius=5000\r\nAirfieldDataFile=x.ini\r\n"
            L"Target[003].Type=Hangar1\r\nTarget[003].Offset=0,100\r\nTarget[003].Heading=0\r\n"
            L"Target[001].Type=Hangar1\r\nTarget[001].Offset=0,100\r\nTarget[001].Heading=0\r\n"
            L"Target[002].Type=RwyMod\r\nTarget[002].Heading=90\r\n\r\n"
            L"[TargetArea002]\r\nName=Town\r\nPosition=1000,0\r\n"
            L"Target[001].Type=Runway1\r\nTarget[001].Heading=90\r\n"
            L"Target[002].Type=Hangar1\r\nTarget[002].Offset=0,100\r\nTarget[002].Heading=0\r\n");
        const auto ty2b = ansi("[TargetType001]\r\nName=Hangar1\r\nFullName=Hangar\r\nTargetType=HANGAR\r\n"
                               "[TargetType002]\r\nName=RwyMod\r\nTargetType=SMALL_RUNWAY\r\n"
                               "[TargetType003]\r\nName=Runway1\r\nTargetType=MEDIUM_RUNWAY\r\n");
        const Ini t2 = parse_ini(t2b.data(), t2b.size());
        const Ini ty2 = parse_ini(ty2b.data(), ty2b.size());
        const auto p2 = structures_from(t2, ty2);
        const auto& i2 = p2.items;
        expect(i2.size() == 3 && p2.areas.size() == 2 && p2.areas[0].radius == 5000, "structures: a runway by category is left out; Radius kept when larger");
        if (i2.size() == 3) {
            expect(std::fabs(i2[0].x) < 1e-9 && std::fabs(i2[0].y - 100) < 1e-9 && std::fabs(i2[0].heading) < 1e-12,
                   "structures: a target before the runway is not turned (targets by number, not file order)");
            expect(std::fabs(i2[1].x - 100) < 1e-6 && std::fabs(i2[1].y) < 1e-6 && std::fabs(i2[1].heading - 90 * deg) < 1e-9,
                   "structures: a target after it is turned by its heading");
            expect(std::fabs(i2[2].x - 1000) < 1e-9 && std::fabs(i2[2].y - 100) < 1e-9 && std::fabs(i2[2].heading) < 1e-12,
                   "structures: an area without an airfield is never turned");
        }
        const AirfieldLoader none_loader = [](const std::string&) { return std::vector<uint8_t>{}; };
        const auto af2 = airfields_from(t2, none_loader, &ty2);
        const auto af3 = airfields_from(t2, none_loader);
        expect(af2.size() == 1 && std::fabs(af2[0].heading - 90 * deg) < 1e-9 && af3.size() == 1 && std::fabs(af3[0].heading) < 1e-12,
               "airfields: the runway by category with the types ini, by name without it");
    }

    // Picking areas: the game's own set, else near the player or holding a live ground object.
    {
        const TargetArea areas[3] = {{0, 0, 1000}, {50000, 0, 1000}, {100000, 0, 500}};
        uint8_t on[3] = {9, 9, 9};
        const double active[1][2] = {{50000.5, 0}};
        AreaPick pk;
        pk.use_active = true;
        pk.active = active;
        pk.n_active = 1;
        pk.have_player = true;  // ignored with the game's set
        expect(pick_areas(areas, 3, pk, on) == 1 && on[0] == 0 && on[1] == 1 && on[2] == 0, "pick: exactly the game's populated areas");
        pk.n_active = 0;
        expect(pick_areas(areas, 3, pk, on) == 0, "pick: an empty game set picks none");
        const double ground[1][2] = {{100000, 500}};
        AreaPick fb;
        fb.have_player = true;
        fb.player[0] = 0;
        fb.player[1] = 31000;  // exactly radius + range
        fb.range = 30000;
        fb.ground = ground;
        fb.n_ground = 1;
        expect(pick_areas(areas, 3, fb, on) == 2 && on[0] == 1 && on[1] == 0 && on[2] == 1,
               "pick: fallback by the player's reach and by a live ground object inside the radius");
        fb.player[1] = 31001;
        fb.n_ground = 0;
        expect(pick_areas(areas, 3, fb, on) == 0, "pick: beyond the reach, no ground objects: none");
    }

    expect(utf8_prefix("abc", 2) == 2 && utf8_prefix("a\xc3\xbc", 2) == 1 && utf8_prefix("a\xc3\xbc", 3) == 3 &&
               utf8_prefix("\xe2\x82\xac" "x", 2) == 0,
           "utf8_prefix: never cuts a character");
    expect(TacviewWriter::ring_fits(0, 0, 64, 63) && !TacviewWriter::ring_fits(0, 0, 64, 64) &&
               TacviewWriter::ring_fits(10, 0, 64, 53) && !TacviewWriter::ring_fits(10, 0, 64, 54) &&
               TacviewWriter::ring_fits(5, 0xfffffffeu, 64, 56) && !TacviewWriter::ring_fits(5, 0xfffffffeu, 64, 57),
           "tacview writer: ring_fits at the boundary, and across the index wrap");

    // The 15 m boundary, markers and repeats of a skipped one.
    {
        TacviewCore c2{cfg};
        std::string ob;
        TacviewRec g2 = make_rec(1, false, AircraftSide::Enemy, "AAA", 1.0, 0, 0, 0, 0, 0, 0);
        g2.obj_class = TacviewRec::kGroundStatic;
        c2.add(g2);
        c2.end_frame(1.0, ob, TacviewRec::kSeriesGroundStatic);
        c2.add(structure(1, "A", 15.0, 0, 0.0f, false));
        c2.add(structure(2, "B", 15.001, 0, 0.0f, false));
        TacviewRec dead = structure(3, "C", 9000, 0, 0.0f, false);
        dead.destroyed = TacviewRec::kDestroyed;
        c2.add(dead);
        std::string oc;
        c2.end_frame(2.0, oc, 0);
        c2.add(structure(1, "A", 15.0, 0, 0.0f, false));
        c2.end_frame(3.0, oc, 0);
        expect(oc.find("7000001,") == std::string::npos && oc.find("7000002,T=") != std::string::npos &&
                   oc.find("7000003") == std::string::npos && c2.stats().structures == 1,
               "structures: 15 m is still the game's object, just over it is not; a marker or a repeat writes nothing");
    }

    // A destroyed structure: the event, an explosion, its removal; only once.
    {
        TacviewCore c3{cfg};
        std::string o;
        c3.add(structure(4, "Fuel Tank", 2000, 3000, 0.0f, false));
        c3.add(structure(5, "Bridge", 2500, 3000, 0.0f, true));
        c3.end_frame(1.0, o, 0);
        std::string od;
        TacviewRec boom = structure(4, "", 0, 0, 0.0f, false);
        boom.destroyed = TacviewRec::kDestroyed;
        boom.t = 2.0;
        c3.add(boom);
        TacviewRec bridge_boom = structure(5, "", 0, 0, 0.0f, false);
        bridge_boom.obj_class = TacviewRec::kStructure;  // the marker's class need not say bridge: one family
        bridge_boom.destroyed = TacviewRec::kDestroyed;
        c3.add(bridge_boom);
        c3.end_frame(2.0, od, 0);
        const size_t ev = od.find("0,Event=Destroyed|7000004|"), rm = od.find("-7000004\n");
        expect(ev != std::string::npos && rm != std::string::npos && ev < rm && od.find("Type=Misc+Explosion") != std::string::npos &&
                   od.find("0,Event=Destroyed|7000005|") != std::string::npos && od.find("-7000005\n") != std::string::npos,
               "structures: a destroyed one gets its Destroyed event, an explosion and its removal");
        std::string oe;
        c3.add(boom);
        c3.end_frame(3.0, oe, 0);
        std::string of;
        c3.end_frame(9.0, of);
        expect(oe.find("7000004") == std::string::npos && of.find("7000004") == std::string::npos && of.find("7000005") == std::string::npos &&
                   c3.stats().structures_destroyed == 2 && c3.live_objects() == 0,
               "structures: destroyed once; the final frame does not remove it again");
    }
    {
        const double pts[4][2] = {{0, 0}, {10, 0}, {20, 0}, {10, 0.5}};
        const uint8_t taken[4] = {0, 1, 0, 0};
        expect(find_near(pts, 4, 10.4, 0, 2.0, nullptr) == 1 && find_near(pts, 4, 10.1, 0.4, 2.0, nullptr) == 3 &&
                   find_near(pts, 4, 10.4, 0, 2.0, taken) == 3 && find_near(pts, 4, 0.5, 0, 2.0, taken) == 0 &&
                   find_near(pts, 4, 50, 0, 2.0, nullptr) == 4 && find_near(pts, 0, 0, 0, 2.0, nullptr) == 0,
               "find_near: the nearest within the tolerance, never a taken one; n when none");
        // The destroy hotkey: the nearest standing structure at any distance; none when all are skipped.
        const uint8_t all[4] = {1, 1, 1, 1};
        expect(find_near(pts, 4, 1e6, 0, HUGE_VAL, nullptr) == 2 && find_near(pts, 4, 1e6, 0, HUGE_VAL, taken) == 2 &&
                   find_near(pts, 4, 9.0, 0.6, HUGE_VAL, taken) == 3 && find_near(pts, 4, 1e6, 0, HUGE_VAL, all) == 4,
               "find_near: an infinite tolerance takes the nearest free point at any distance");
    }

    TacviewWriter w(64);
    expect(!w.can_take(1), "tacview writer: can_take is false while nothing is open");
}

void placement_tests() {
    using namespace LazyWorks::SF2Patch::acmi;
    const Placement none = place_theatre(false, 10.817, 51.111, 1000000.0, 1000000.0);
    expect(none.ref_lon == -25.0 && none.ref_lat == -4.5 && none.scale_lat == -4.5, "placement: no geo is the default frame");

    const Placement p = place_theatre(true, 10.817, 51.111, 1000000.0, 1000000.0);
    const Mapping m = make_mapping(51.111);
    expect(p.scale_lat == 51.111, "placement: scale latitude is the ini latitude");
    expect(std::fabs(m.lon_scale - 1.0 / 69895.4) < 3e-9,  // 111320 * cos(51.111 deg) = 69895.4 m
           "placement: lon_scale uses cos(51.111)");
    expect(std::fabs(p.ref_lon + 500000.0 * m.lon_scale - 10.817) < 1e-6 &&
               std::fabs(p.ref_lat + 500000.0 * m.lat_scale - 51.111) < 1e-6,
           "placement: the square's centre maps back to the geo point");
    expect(p.ref_lon < 10.817 && p.ref_lat < 51.111, "placement: the corner is south-west of the centre");

    expect(geo_is_set(10.817, 51.111), "geo: a real point is set");
    expect(!geo_is_set(-96.8, 30.2) && !geo_is_set(-96.8 + 1e-7, 30.2 - 1e-7), "geo: the game default pair is not set");
    expect(!geo_is_set(static_cast<double>(-96.8f), static_cast<double>(30.2f)), "geo: the float-widened game default is not set");
    expect(geo_is_set(-96.8 + 1e-3, 30.2), "geo: near the default but not float precision is set");
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    expect(!geo_is_set(nan, 10) && !geo_is_set(10, nan) && !geo_is_set(inf, 10) && !geo_is_set(10, -inf),
           "geo: NaN and infinity are not set");
    expect(!geo_is_set(181, 10) && !geo_is_set(10, 86) && !geo_is_set(10, -86), "geo: out of range is not set");
    const Placement edge = place_theatre(true, 179.9, 85.0, 1000000.0, 1000000.0);
    expect(edge.ref_lon >= -180.0 && edge.ref_lon <= 180.0 && edge.ref_lat >= -89.0, "placement: the corner is clamped");

    const std::string txml = texture_xml("LazySF2Patch.T", "LazySF2Patch-T.jpg", 8, 8, 1000.0, 1000.0, p.ref_lon, p.ref_lat,
                                         p.scale_lat);
    expect(txml.find("<Longitude>" + num(p.ref_lon + 1000.0 * m.lon_scale, 9) + "</Longitude>") != std::string::npos &&
               txml.find("<Longitude>" + num(p.ref_lon + 1000.0 * make_mapping(p.ref_lat).lon_scale, 9) + "</Longitude>") ==
                   std::string::npos,
           "placement: texture_xml uses the scale latitude, not the corner latitude");

    const std::string xml = terrain_xml("LazySF2Patch.T", "LazySF2Patch-T.raw", 2, 2, 1000.0, p.ref_lon, p.ref_lat, p.scale_lat);
    expect(xml.find(num(p.ref_lon + 1000.0 * m.lon_scale, 9)) != std::string::npos,
           "placement: terrain_xml uses the scale latitude");
}

// RemoteJet (net/remote_jet.h): synthetic flights through a fake channel (one-way delay, jitter, loss, reordering),
// the receiver stepping at a jittered ~60 Hz, errors measured against the truth at the receiver's true time.
namespace {

namespace rmath = LazyWorks::SF2Patch::hooks::replay_math;
namespace jm = LazyWorks::SF2Patch::net::jet_math;
using Out = RemoteJet::Out;

// Level flight at bot::kSpeed that rolls (180 deg/s) into a sustained coordinated turn of `load` g at roll_at.
struct TurnTruth {
    double load = 4.0, roll_at = 2.0;
    double pos[3] = {}, heading = 0, bank = 0, roll_rate = 0, t0 = 0, t = 0;
    void start(const double spawn[3], double hdg, double start_t) {
        for (int i = 0; i < 3; ++i) pos[i] = spawn[i];
        heading = hdg;
        t0 = t = start_t;
    }
    void advance_to(double to) {
        while (to - t > 1e-9) {
            const double dt = (to - t) < bot::kStep ? (to - t) : bot::kStep;
            const double target = t - t0 >= roll_at ? bot::bank_for_load(load) : 0.0;
            const double d = target - bank, mx = bot::kRollRate * dt;
            const double nb = d > mx ? bank + mx : (d < -mx ? bank - mx : target);
            roll_rate = (nb - bank) / dt;
            const double hr = bot::turn_rate(0.5 * (bank + nb)), hm = heading + 0.5 * hr * dt;
            pos[0] += bot::kSpeed * std::sin(hm) * dt;
            pos[1] += bot::kSpeed * std::cos(hm) * dt;
            heading = bot::wrap_pi(heading + hr * dt);
            bank = nb;
            t += dt;
        }
    }
    bot::Flight::Sample sample() const {
        bot::Flight::Sample s{};
        for (int i = 0; i < 3; ++i) s.pos[i] = pos[i];
        s.vel[0] = static_cast<float>(bot::kSpeed * std::sin(heading));
        s.vel[1] = static_cast<float>(bot::kSpeed * std::cos(heading));
        s.ang[1] = static_cast<float>(heading);
        s.ang[2] = static_cast<float>(bank);
        s.rates[1] = static_cast<float>(bot::turn_rate(bank));
        s.rates[2] = static_cast<float>(roll_rate);
        return s;
    }
};

// A rigid body flying along its nose at bot::kSpeed, turned by body rates (pitch about x, roll about y):
//  - Loop: pulls a 6 g loop through the vertical from 2 s (pitch rate ramped in over 0.5 s) and holds it.
//  - Rolls: every 4 s, a full-stick 360 deg/s roll for exactly 1 s, started and stopped at once.
struct BodyTruth {
    enum Kind { Loop, Rolls } kind;
    explicit BodyTruth(Kind k) : kind(k) {}
    jm::Quat q{1, 0, 0, 0};
    double pos[3] = {}, t0 = 0, t = 0, rate[3] = {};
    void start(const double spawn[3], double hdg, double start_t) {
        for (int i = 0; i < 3; ++i) pos[i] = spawn[i];
        const double e[3] = {0.0, hdg, 0.0};
        q = jm::q_from_euler(e);
        t0 = t = start_t;
    }
    void rates_at(double tau, double w[3]) const {
        w[0] = w[1] = w[2] = 0.0;
        if (kind == Loop) {
            const double q_max = 6.0 * bot::kG / bot::kSpeed;
            w[0] = tau < 2.0 ? 0.0 : q_max * (std::min)(1.0, (tau - 2.0) / 0.5);
        } else {
            const double ph = std::fmod(tau, 4.0);
            w[1] = (tau > 1.0 && ph >= 2.0 && ph < 3.0) ? 2.0 * rmath::kPi : 0.0;
        }
    }
    void forward(double f[3]) const {
        f[0] = 2 * (q.x * q.y - q.z * q.w);
        f[1] = 1 - 2 * (q.x * q.x + q.z * q.z);
        f[2] = 2 * (q.y * q.z + q.x * q.w);
    }
    void advance_to(double to) {
        while (to - t > 1e-9) {
            const double dt = (to - t) < 0.001 ? (to - t) : 0.001;
            rates_at(t - t0 + 0.5 * dt, rate);
            const double r[3] = {rate[0] * dt * 0.5, rate[1] * dt * 0.5, rate[2] * dt * 0.5};
            q = jm::q_mul(q, jm::q_exp(r));  // body-frame rotation by half the step: q * exp(w dt / 2)
            double f[3];
            forward(f);
            for (int i = 0; i < 3; ++i) pos[i] += bot::kSpeed * f[i] * dt;  // along the midpoint direction
            q = jm::q_mul(q, jm::q_exp(r));
            t += dt;
        }
    }
    bot::Flight::Sample sample() const {
        bot::Flight::Sample s{};
        double f[3], e[3];
        forward(f);
        jm::q_to_euler(q, e);
        for (int i = 0; i < 3; ++i) {
            s.pos[i] = pos[i];
            s.vel[i] = static_cast<float>(bot::kSpeed * f[i]);
            s.ang[i] = static_cast<float>(e[i]);
            s.rates[i] = static_cast<float>(rate[i]);
        }
        return s;
    }
};

struct ScriptTruth {
    bot::Flight f;
    bot::Script script;
    explicit ScriptTruth(bot::Script s) : script(s) {}
    void start(const double spawn[3], double hdg, double t0) { f.start(script, spawn, hdg, t0); }
    void advance_to(double t) { f.advance_to(t); }
    bot::Flight::Sample sample() const { return f.sample(); }
};

struct JetRun {
    JetParams params;
    double duration = 60.0, delay = 0.15, jitter = 0.010, loss = 0.01, rate = 20.0;
    double heading = 0.3;
    double sender_phase = 0.0071, sender_jitter = 0.0;  // the first send time, and +- uniform jitter per send
    double dt_lo = 1.0 / 60.0, dt_hi = 1.0 / 60.0;     // receiver step length, uniform in [lo, hi]
    double clock_off = 0.0;                            // the receiver's host clock minus the true host time
    double vel_noise = 0.0;                            // +- uniform per axis on the sent velocity, m/s
    double gap_at = -1, gap_len = 0;    // seconds from the start: the source sends nothing
    double jump_at = -1, jump = 500.0;  // from then on the source is `jump` metres east
    double back_at = -1, back = 0.0;    // from then on the receiver's clock reads `back` seconds earlier
    double measure_from = 2.0;
    uint32_t seed = 1;
};

struct JetResult {
    std::vector<double> pos_err, ang_err;  // metres, degrees (rotation distance)
    int outs[5] = {};
    int snaps = 0, snaps_after_first = 0;
    double accel_excess = -1e9, shown_g = 0, true_g = 0;  // the worst ~1 s window: shown g minus true g
    uint32_t rejected = 0, restarts = 0, resyncs = 0;
    double delay_end = 0, delay_rate_max = 0;
    double rate_hz = 0, age_p50 = 0, age_p90 = 0, horizon_max = 0;
    bool angles_valid = true;  // every shown pitch in [-pi/2, pi/2], heading and roll in (-pi, pi]
    double min_move = 1e9;     // the smallest shown displacement between two written steps (frozen jet: 0)
};

double pct(std::vector<double> v, double q) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t k = static_cast<size_t>(std::ceil(q * static_cast<double>(v.size())));
    return v[k == 0 ? 0 : (k > v.size() ? v.size() - 1 : k - 1)];
}

// on_step(t_from_start, out, shown kin, truth sample) is called after each receiver step.
template <class Truth, class F>
JetResult run_jet(Truth truth, const JetRun& run, F on_step) {
    JetResult r;
    RemoteJet jet(run.params);
    const double t0 = 100.0, spawn[3] = {1000.0, 2000.0, 3000.0};
    truth.start(spawn, run.heading, t0);
    uint32_t seed = run.seed * 2654435761u + 12345u;
    auto rnd = [&]() {  // uniform in [0, 1)
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0;
    };
    auto sym = [&]() { return 2.0 * rnd() - 1.0; };
    struct InFlight {
        double arrival;
        StateMsg m;
    };
    std::vector<InFlight> q;
    int nominal = 0;
    auto send_time = [&](int k) { return t0 + run.sender_phase + k / run.rate; };
    double next_send = send_time(0) + run.sender_jitter * sym();
    double tr = t0, prev_delay = jet.delay();
    uint32_t seq = 0;
    double tp[2][3] = {}, tt[2] = {}, win_true = 0, win_start = t0, prev_shown[3] = {};
    int tn = 0;
    bool started = false, have_prev = false;
    while (tr <= t0 + run.duration) {
        if (next_send <= tr) {
            truth.advance_to(next_send);
            const double rel = next_send - t0;
            if (!(run.gap_at >= 0 && rel >= run.gap_at && rel < run.gap_at + run.gap_len)) {
                const bot::Flight::Sample s = truth.sample();
                StateMsg m{};
                m.seq = ++seq;
                m.game_time = next_send;
                for (int i = 0; i < 3; ++i) {
                    m.pos[i] = s.pos[i];
                    m.vel[i] = s.vel[i] + static_cast<float>(run.vel_noise * sym());
                    m.ang[i] = s.ang[i];
                    m.rates[i] = s.rates[i];
                }
                if (run.jump_at >= 0 && rel >= run.jump_at) m.pos[0] += run.jump;
                if (rnd() >= run.loss) q.push_back({next_send + run.delay + run.jitter * sym(), m});
            }
            ++nominal;
            next_send = (std::max)(next_send + 0.001, send_time(nominal) + run.sender_jitter * sym());
            continue;
        }
        truth.advance_to(tr);
        const double clock = tr + run.clock_off - (run.back_at >= 0 && tr - t0 >= run.back_at ? run.back : 0.0);
        std::stable_sort(q.begin(), q.end(), [](const InFlight& a, const InFlight& b) { return a.arrival < b.arrival; });
        size_t k = 0;
        for (; k < q.size() && q[k].arrival <= tr; ++k)
            if (!jet.push(q[k].m, clock)) ++r.rejected;
        q.erase(q.begin(), q.begin() + static_cast<std::ptrdiff_t>(k));
        RemoteJet::Kin shown{};
        const Out o = jet.shown(clock, &shown);
        ++r.outs[static_cast<int>(o)];
        bot::Flight::Sample s = truth.sample();
        if (run.jump_at >= 0 && tr - t0 >= run.jump_at) s.pos[0] += run.jump;
        if (o == Out::Snap && r.snaps++ > 0) ++r.snaps_after_first;
        const bool written = o == Out::Snap || o == Out::Blend || o == Out::Steady;
        if (written) {
            r.angles_valid = r.angles_valid && std::fabs(shown.a[0]) <= 0.5 * rmath::kPi + 1e-9;
            for (int i = 1; i < 3; ++i) r.angles_valid = r.angles_valid && shown.a[i] <= rmath::kPi && shown.a[i] > -rmath::kPi;
            if (have_prev && started && tr - t0 >= run.measure_from) {
                double d2 = 0;
                for (int i = 0; i < 3; ++i) d2 += (shown.p[i] - prev_shown[i]) * (shown.p[i] - prev_shown[i]);
                r.min_move = (std::min)(r.min_move, std::sqrt(d2));
            }
            std::memcpy(prev_shown, shown.p, sizeof(prev_shown));
            have_prev = true;
            started = true;
        } else {
            have_prev = false;
        }
        if (written && tr - t0 >= run.measure_from) {
            double d2 = 0, ta[3];
            for (int i = 0; i < 3; ++i) {
                d2 += (shown.p[i] - s.pos[i]) * (shown.p[i] - s.pos[i]);
                ta[i] = s.ang[i];
            }
            r.pos_err.push_back(std::sqrt(d2));
            r.ang_err.push_back(jm::rotation_distance(shown.a, ta) * 180.0 / rmath::kPi);
        }
        // The truth's per-step acceleration, measured as RemoteJet measures the shown path's.
        if (tn == 2) {
            const double h1 = tt[1] - tt[0], h2 = tr - tt[1];
            double a2 = 0;
            for (int i = 0; i < 3; ++i) {
                const double a = 2.0 * ((s.pos[i] - tp[1][i]) / h2 - (tp[1][i] - tp[0][i]) / h1) / (h1 + h2);
                a2 += a * a;
            }
            win_true = (std::max)(win_true, std::sqrt(a2) / RemoteJet::kG);
            std::memcpy(tp[0], tp[1], sizeof(tp[0]));
            tt[0] = tt[1];
            tn = 1;
        }
        for (int i = 0; i < 3; ++i) tp[tn][i] = s.pos[i];
        tt[tn++] = tr;
        if (run.jump_at >= 0 && std::fabs(tr - t0 - run.jump_at) < 0.1) tn = 0;  // the jump is not an acceleration
        const double dd = std::fabs(jet.delay() - prev_delay) / (std::max)(1e-3, run.dt_lo);
        r.delay_rate_max = (std::max)(r.delay_rate_max, dd);
        prev_delay = jet.delay();
        if (tr - win_start >= 1.0) {
            const JetStats st = jet.take_stats();
            r.restarts += st.restarts;
            r.resyncs += st.resyncs;
            if (started && tr - t0 >= run.measure_from) {
                if (st.accel_g_max - win_true > r.accel_excess) {
                    r.accel_excess = st.accel_g_max - win_true;
                    r.shown_g = st.accel_g_max;
                    r.true_g = win_true;
                }
                r.rate_hz = st.rate_hz;
                r.age_p50 = st.age_p50;
                r.age_p90 = st.age_p90;
                r.horizon_max = (std::max)(r.horizon_max, st.horizon_max);
            }
            win_true = 0;
            win_start = tr;
        }
        on_step(tr - t0, o, shown, s);
        tr += run.dt_lo + (run.dt_hi - run.dt_lo) * rnd();
    }
    const JetStats st = jet.take_stats();
    r.restarts += st.restarts;
    r.resyncs += st.resyncs;
    r.delay_end = jet.delay();
    return r;
}
template <class Truth>
JetResult run_jet(Truth truth, const JetRun& run) {
    return run_jet(truth, run, [](double, Out, const RemoteJet::Kin&, const bot::Flight::Sample&) {});
}

// The worst case over a sweep of runs.
struct JetWorst {
    double med = 0, p95 = 0, max = 0, ang_med = 0, ang_p95 = 0, accel_excess = -1e9;
    int snaps_after_first = 0, coast = 0, runs = 0;
    bool angles_valid = true;
    void add(const JetResult& r) {
        med = (std::max)(med, pct(r.pos_err, 0.5));
        p95 = (std::max)(p95, pct(r.pos_err, 0.95));
        max = (std::max)(max, pct(r.pos_err, 1.0));
        ang_med = (std::max)(ang_med, pct(r.ang_err, 0.5));
        ang_p95 = (std::max)(ang_p95, pct(r.ang_err, 0.95));
        accel_excess = (std::max)(accel_excess, r.accel_excess);
        snaps_after_first = (std::max)(snaps_after_first, r.snaps_after_first);
        coast += r.outs[static_cast<int>(Out::Coast)];
        angles_valid = angles_valid && r.angles_valid;
        ++runs;
    }
};

void print_worst(const char* name, const JetWorst& w) {
    tprintf("    %-24s worst of %d: pos median %5.2f p95 %6.2f max %6.2f m | ang median %5.2f p95 %6.2f deg | "
                "snaps after join %d | accel excess %+.2f g\n",
                name, w.runs, w.med, w.p95, w.max, w.ang_med, w.ang_p95, w.snaps_after_first, w.accel_excess);
}

// 20 seeds x 4 sender phases, with sender jitter, receiver steps of 14-20 ms, velocity noise and (optionally) a
// constant clock error of up to +-clock_err.
template <class Make>
JetWorst sweep(Make make, JetRun base, double clock_err) {
    JetWorst w;
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        for (int ph = 0; ph < 4; ++ph) {
            JetRun run = base;
            run.seed = seed * 7u + static_cast<uint32_t>(ph);
            run.sender_phase = 0.0013 + 0.0119 * ph;
            run.sender_jitter = 0.004;
            run.dt_lo = 0.014;
            run.dt_hi = 0.020;
            run.vel_noise = 0.3;
            run.clock_off = clock_err * (((seed * 37u + static_cast<uint32_t>(ph) * 11u) % 21u) / 10.0 - 1.0);
            w.add(run_jet(make(), run));
        }
    }
    return w;
}

StateMsg jet_state(uint32_t seq, double t, double x, double heading) {
    StateMsg m{};
    m.seq = seq;
    m.game_time = t;
    m.pos[0] = x;
    m.vel[0] = 200.0f;
    m.ang[1] = static_cast<float>(heading);
    return m;
}

constexpr double kDeg = rmath::kPi / 180.0;

}  // namespace

void remote_jet_tests() {
    tprintf("remote jet: attitude helpers\n");
    {
        bool round = true, matrix = true;
        const double cases[][3] = {{0.3, 1.2, -0.7}, {-1.2, -3.0, 2.9}, {0.0, rmath::kPi, 0.5}, {1.5, 0.2, -3.1}};
        for (const auto& e : cases) {
            double back[3];
            jm::q_to_euler(jm::q_from_euler(e), back);
            for (int i = 0; i < 3; ++i) round = round && std::fabs(rmath::angle_diff(back[i], e[i])) < 1e-9;
            float m[9];
            rmath::build_matrix(e, m);
            const jm::Quat q = jm::q_from_euler(e);
            const double f[3] = {2 * (q.x * q.y - q.z * q.w), 1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z + q.x * q.w)};
            const double u[3] = {2 * (q.x * q.z + q.y * q.w), 2 * (q.y * q.z - q.x * q.w), 1 - 2 * (q.x * q.x + q.y * q.y)};
            for (int i = 0; i < 3; ++i) matrix = matrix && std::fabs(f[i] - m[3 + i]) < 1e-6 && std::fabs(u[i] - m[6 + i]) < 1e-6;
        }
        expect(round, "Euler -> quaternion -> Euler round trip");
        expect(matrix, "quaternion forward and up axes match replay_math::build_matrix");
        const double a[3] = {89.9 * kDeg, 0.0, 0.0}, b[3] = {89.9 * kDeg, rmath::kPi, rmath::kPi};
        const double c[3] = {0.0, 0.0, 0.0}, d[3] = {0.0, 0.0, 60.0 * kDeg};
        expect(std::fabs(jm::rotation_distance(a, b) - 0.2 * kDeg) < 1e-6 &&
                   std::fabs(jm::rotation_distance(c, d) - 60.0 * kDeg) < 1e-9,
               "rotation distance: the Euler flip at the vertical is 0.2 deg, a 60 deg roll is 60 deg");
    }

    tprintf("remote jet (predict to the present; 150 ms +-10 ms one way, 1 %% loss, 20 Hz)\n");
    {  // one run each, fixed phase and 60 Hz, for the stats
        JetRun run;
        const JetResult r = run_jet(ScriptTruth(bot::Script::Straight), run);
        tprintf("    stats: rx %.1f Hz, age p50 %.0f p90 %.0f ms, horizon max %.0f ms\n", r.rate_hz, r.age_p50 * 1e3,
                    r.age_p90 * 1e3, r.horizon_max * 1e3);
        expect(r.rate_hz > 18.0 && r.rate_hz < 21.0 && r.age_p50 > 0.14 && r.age_p90 < 0.18,
               "stats: rate about 20 Hz, arrival age p50/p90 about 150-180 ms");
    }

    struct Traj {
        const char* name;
        int kind;  // 0 straight, 1 orbit, 2 climb, 3 4 g turn, 4 breaks, 5 loop, 6 rolls
        double duration, heading;
    };
    const Traj trajs[] = {{"straight", 0, 60.0, 0.3},          {"orbit (3 g, across +-pi)", 1, 60.0, 3.0},
                          {"climb", 2, 60.0, 0.3},             {"roll into 4 g turn", 3, 60.0, 0.3},
                          {"breaks (6 g reversals)", 4, 90.0, 1.0}, {"6 g loop (vertical)", 5, 30.0, 0.3},
                          {"360 deg/s roll stops", 6, 30.0, 0.3}};
    auto run_sweep = [&](const Traj& t, double clock_err) {
        JetRun run;
        run.duration = t.duration;
        run.heading = t.heading;
        switch (t.kind) {
            case 0: return sweep([] { return ScriptTruth(bot::Script::Straight); }, run, clock_err);
            case 1: return sweep([] { return ScriptTruth(bot::Script::Orbit); }, run, clock_err);
            case 2: return sweep([] { return ScriptTruth(bot::Script::Climb); }, run, clock_err);
            case 3: return sweep([] { return TurnTruth{}; }, run, clock_err);
            case 4: return sweep([] { return ScriptTruth(bot::Script::Breaks); }, run, clock_err);
            case 5: return sweep([] { return BodyTruth(BodyTruth::Loop); }, run, clock_err);
            default: return sweep([] { return BodyTruth(BodyTruth::Rolls); }, run, clock_err);
        }
    };

    tprintf("  sweep: 20 seeds x 4 sender phases, sender jitter +-4 ms, receiver steps 14-20 ms, velocity noise "
                "+-0.3 m/s\n");
    JetWorst w[7];
    for (int i = 0; i < 7; ++i) {
        w[i] = run_sweep(trajs[i], 0.0);
        print_worst(trajs[i].name, w[i]);
    }
    expect(w[0].med <= 1.0 && w[0].p95 <= 3.0 && w[1].med <= 1.0 && w[1].p95 <= 3.0,
           "straight and orbit: median <= 1 m, p95 <= 3 m (worst case)");
    // The scripted climb starts and stops pitching instantly (a 7.8 g step): the capped correction spreads the
    // catch-up, so it is held to the hard-manoeuvre limit, not the owner's "gentle" one.
    expect(w[2].med <= 1.0 && w[2].p95 <= 15.0 && w[3].p95 <= 15.0 && w[4].p95 <= 15.0 && w[5].p95 <= 15.0,
           "climb, 4 g turn, breaks, loop: p95 <= 15 m (climb median <= 1 m)");
    expect(w[6].p95 <= 3.0, "roll stops (straight path): p95 <= 3 m");
    expect(w[0].ang_p95 <= 5.0 && w[1].ang_p95 <= 5.0 && w[2].ang_p95 <= 5.0 && w[3].ang_p95 <= 5.0 && w[5].ang_p95 <= 5.0,
           "attitude p95 <= 5 deg: straight, orbit, climb, 4 g turn, loop");
    expect(w[4].ang_p95 <= 20.0, "attitude p95 <= 20 deg: breaks");
    bool no_snaps = true, smooth = true, valid = true;
    for (const JetWorst& x : w) {
        no_snaps = no_snaps && x.snaps_after_first == 0 && x.coast == 0;
        smooth = smooth && x.accel_excess <= 3.0;
        valid = valid && x.angles_valid;
    }
    expect(no_snaps, "no snaps after the join and no coasting (loop and 360 deg/s roll stops included)");
    expect(smooth, "smoothness: per ~1 s window, shown acceleration <= true + 3 g");
    expect(valid, "shown pitch within +-90 deg, heading and roll within +-180 deg");

    tprintf("  the same sweep with a constant clock error of up to +-10 ms\n");
    JetWorst wc[7];
    for (int i = 0; i < 7; ++i) {
        wc[i] = run_sweep(trajs[i], 0.010);
        print_worst(trajs[i].name, wc[i]);
    }
    bool d2 = true, no_snaps_c = true, smooth_c = true;
    for (int i = 0; i < 7; ++i) {
        d2 = d2 && wc[i].med <= 3.0 && wc[i].p95 <= ((i >= 2 && i <= 5) ? 25.0 : 10.0);
        no_snaps_c = no_snaps_c && wc[i].snaps_after_first == 0;
        smooth_c = smooth_c && wc[i].accel_excess <= 3.0;
    }
    expect(d2, "with clock error, owner targets (D2): median <= 3 m; p95 <= 10 m gentle, <= 25 m in hard turns");
    expect(no_snaps_c && smooth_c, "with clock error: no snaps after the join, shown <= true + 3 g");
    expect(wc[1].ang_p95 <= 5.0 && wc[4].ang_p95 <= 20.0, "with clock error: attitude p95 orbit <= 5 deg, breaks <= 20 deg");

    {  // LAN latency (20 ms +-2 ms one way): rot_lag makes the attitude lag between States; gated loosely
        tprintf("  the sweep at 20 ms +-2 ms one way (LAN)\n");
        JetRun lan;
        lan.delay = 0.020;
        lan.jitter = 0.002;
        lan.duration = 60.0;
        lan.heading = 3.0;
        const JetWorst o = sweep([] { return ScriptTruth(bot::Script::Orbit); }, lan, 0.0);
        print_worst("LAN orbit", o);
        lan.heading = 0.3;
        const JetWorst t4 = sweep([] { return TurnTruth{}; }, lan, 0.0);
        print_worst("LAN 4 g turn", t4);
        lan.duration = 90.0;
        lan.heading = 1.0;
        const JetWorst b = sweep([] { return ScriptTruth(bot::Script::Breaks); }, lan, 0.0);
        print_worst("LAN breaks", b);
        expect(o.ang_p95 <= 5.0 && t4.ang_p95 <= 5.0 && b.ang_p95 <= 25.0 && o.p95 <= 3.0 && b.p95 <= 15.0 &&
                   o.snaps_after_first + t4.snaps_after_first + b.snaps_after_first == 0,
               "LAN: attitude p95 orbit and 4 g <= 5 deg, breaks <= 25 deg; position as at 150 ms; no snaps");
    }

    {  // Interpolate mode at the same settings (the comparison mode)
        JetRun run;
        run.params.mode = JetParams::Mode::Interpolate;
        const JetResult r = run_jet(ScriptTruth(bot::Script::Orbit), run);
        tprintf("    interpolate, orbit: pos median %.1f m, ang p95 %.2f deg; delay at the end %.0f ms, fastest "
                    "change %.1f %% per second\n",
                    pct(r.pos_err, 0.5), pct(r.ang_err, 0.95), r.delay_end * 1e3, r.delay_rate_max * 100.0);
        expect(r.delay_end >= 0.2 && r.delay_end <= 0.3, "interpolate: the delay converges to 200-300 ms");
        expect(r.delay_rate_max <= 0.05 + 1e-9, "interpolate: the delay never steps (<= 5 % per second)");
        expect(r.snaps == 1, "interpolate: no snaps after the first sample");
        JetRun loop = run;
        loop.duration = 30.0;
        const JetResult l = run_jet(BodyTruth(BodyTruth::Loop), loop);
        expect(l.snaps == 1 && l.angles_valid, "interpolate through the vertical: no snaps, valid angles");
    }

    {  // gaps of 0.5 to 2.5 s in turns: velocity only, then one capped correction on resume
        double worst = -1e9;
        int snaps = 0, coasts = 0;
        for (double gap : {0.5, 1.0, 2.0, 2.5}) {
            for (uint32_t seed = 1; seed <= 5; ++seed) {
                JetRun run;
                run.duration = 30.0;
                run.gap_at = 10.0;
                run.gap_len = gap;
                run.seed = seed;
                run.dt_lo = 0.014;
                run.dt_hi = 0.020;
                for (int k = 0; k < 2; ++k) {
                    const JetResult r = k ? run_jet(ScriptTruth(bot::Script::Breaks), run)
                                          : run_jet(ScriptTruth(bot::Script::Orbit), run);
                    worst = (std::max)(worst, r.accel_excess);
                    snaps += r.snaps_after_first;
                    coasts += r.outs[static_cast<int>(Out::Coast)];
                }
            }
        }
        tprintf("    gaps 0.5-2.5 s (orbit, breaks): worst accel excess %+.2f g, snaps %d, coasting steps %d\n",
                    worst, snaps, coasts);
        // A snap here is the attitude only (a roll reversal missed during the gap is over 90 deg); the position
        // stays within the acceleration cap, which the next check proves.
        expect(coasts == 0, "gaps up to 2.5 s: no coasting");
        expect(worst <= 6.0 + 0.5, "gaps up to 2.5 s: shown acceleration <= true + the 6 g cap (+0.5 g noise margin)");
    }

    {  // a 2 s gap: velocity only (attitude held), then a blend on resume
        JetRun run;
        run.duration = 30.0;
        run.gap_at = 10.0;
        run.gap_len = 2.0;
        bool vel_only = true, any_coast = false, seen_gap = false;
        Out resume = Out::None;
        RemoteJet::Kin prev{};
        bool have_prev = false;
        // The last State before the gap is sent at about 9.96 s and is shown from 10.11 s; 0.5 s of second-order
        // prediction later (10.47 s) the velocity and attitude must hold until the next State lands at about 12.16 s.
        const JetResult r = run_jet(ScriptTruth(bot::Script::Orbit), run,
                                    [&](double t, Out o, const RemoteJet::Kin& k, const bot::Flight::Sample&) {
            if (o == Out::Coast) any_coast = true;
            if (t > 10.7 && t < 12.1) {
                seen_gap = true;
                if (have_prev)
                    vel_only = vel_only && std::fabs(k.v[0] - prev.v[0]) + std::fabs(k.v[1] - prev.v[1]) < 1e-3 &&
                               jm::rotation_distance(k.a, prev.a) < 1e-9;
                prev = k;
                have_prev = true;
            }
            if (t >= 12.1 && resume == Out::None && o != Out::Steady) resume = o;
        });
        expect(seen_gap && vel_only && !any_coast, "2 s gap: velocity only, attitude held, never coasting");
        expect(resume == Out::Blend && r.snaps == 1, "2 s gap: a blend on resume, not a snap");
    }

    {  // a 4 s gap: Coast, then a snap on resume
        JetRun run;
        run.duration = 30.0;
        run.gap_at = 10.0;
        run.gap_len = 4.0;
        Out after = Out::None;
        bool coast_before_resume = false;
        const JetResult r = run_jet(ScriptTruth(bot::Script::Orbit), run,
                                    [&](double t, Out o, const RemoteJet::Kin&, const bot::Flight::Sample&) {
            if (t > 13.2 && t < 14.1 && o == Out::Coast) coast_before_resume = true;
            if (coast_before_resume && after == Out::None && o != Out::Coast) after = o;
        });
        expect(coast_before_resume && r.outs[static_cast<int>(Out::Coast)] > 30, "4 s gap: Coast after 3 s");
        expect(after == Out::Snap && r.snaps == 2, "4 s gap: a snap on resume");
    }

    {  // a 500 m jump in the source
        JetRun run;
        run.duration = 30.0;
        run.jump_at = 15.0;
        double snap_at = -1;
        const JetResult r = run_jet(ScriptTruth(bot::Script::Straight), run,
                                    [&](double t, Out o, const RemoteJet::Kin&, const bot::Flight::Sample&) {
            if (o == Out::Snap && t > 1.0) snap_at = t;
        });
        expect(r.snaps == 2 && snap_at > 15.1 && snap_at < 15.4, "500 m jump in the source: one snap when it arrives");
    }

    {  // reordering on the channel (jitter wider than the interval): the late States are ignored
        JetRun run;
        run.jitter = 0.04;
        const JetResult r = run_jet(ScriptTruth(bot::Script::Orbit), run);
        expect(r.rejected > 0 && r.snaps == 1 && r.restarts == 0 && pct(r.pos_err, 0.95) <= 3.0,
               "+-40 ms jitter: reordered States are dropped; no snaps or restarts, p95 <= 3 m");
    }

    {  // the receiver's clock steps back 0.3 s (a HostClock reset the caller missed): no freeze, no snap
        JetRun run;
        run.duration = 30.0;
        run.back_at = 15.0;
        run.back = 0.3;
        const JetResult r = run_jet(ScriptTruth(bot::Script::Orbit), run);
        tprintf("    clock back 0.3 s: resyncs %u, snaps %d, coasting %d, smallest step move %.2f m, p95 %.1f m\n",
                    r.resyncs, r.snaps, r.outs[static_cast<int>(Out::Coast)], r.min_move, pct(r.pos_err, 0.95));
        expect(r.resyncs >= 1 && r.snaps == 1 && r.outs[static_cast<int>(Out::Coast)] == 0 && r.min_move > 1.0,
               "receiver clock 0.3 s back: re-anchored (resync), the jet keeps moving, no snap or coast");
    }

    {  // old, duplicate, reordered, restarted
        RemoteJet j;
        RemoteJet::Kin k{};
        expect(j.shown(1.0, &k) == Out::None, "nothing received: None");
        const bool a = j.push(jet_state(1, 1.00, 0, 0), 1.15);
        const bool b = j.push(jet_state(2, 1.05, 10, 0), 1.20);
        const bool dup = j.push(jet_state(2, 1.05, 10, 0), 1.21);
        const bool same_t = j.push(jet_state(3, 1.05, 10, 0), 1.21);
        const bool c = j.push(jet_state(5, 1.20, 40, 0), 1.35);
        const bool reordered = j.push(jet_state(4, 1.15, 30, 0), 1.36);
        const bool older_t = j.push(jet_state(6, 1.10, 30, 0), 1.37);
        expect(a && b && c && !dup && !same_t && !reordered && !older_t,
               "duplicate, same-time, reordered and older-time States are refused");
        expect(j.shown(1.37, &k) == Out::Snap, "the first shown state snaps");
        JetStats st = j.take_stats();
        expect(st.dup_or_old == 4 && st.restarts == 0, "4 refusals counted, no restart");
        // sequence wrap: 0xFFFFFFFF then 0 is newer
        RemoteJet wr;
        expect(wr.push(jet_state(0xFFFFFFFFu, 1.0, 0, 0), 1.1) && wr.push(jet_state(0u, 1.05, 10, 0), 1.15) &&
                   wr.take_stats().restarts == 0,
               "sequence wrap 0xFFFFFFFF -> 0 is newer");
        // a sender restart at seq 1 with the clock running on: one restart, then the jet carries on with one blend
        const bool r1 = j.push(jet_state(1, 1.25, 50, 0), 1.40);
        const Out o1 = j.shown(1.40, &k);
        st = j.take_stats();
        expect(r1 && st.restarts == 1 && o1 == Out::Blend && st.snaps == 0, "sequence restart: reset, then one blend");
        // a mission restart: the source's time and the receiver's clock both go back 5 s, and the jet is far away
        const bool r2 = j.push(jet_state(2, -3.75, 5000, 0), -3.70);
        const Out o2 = j.shown(-3.70, &k);
        st = j.take_stats();
        expect(r2 && st.restarts == 1 && st.resyncs == 1 && o2 == Out::Snap && std::fabs(k.p[0] - 5010.0) < 1.0,
               "source time and receiver clock 5 s back: reset, re-anchor, then a snap to the new place");
        // a sequence jump back by more than kSeqRestart with time running on
        RemoteJet sj;
        sj.push(jet_state(5000, 1.0, 0, 0), 1.15);
        sj.shown(1.15, &k);
        expect(sj.push(jet_state(3000, 1.05, 10, 0), 1.20) && sj.take_stats().restarts == 1,
               "sequence back by more than kSeqRestart: restart");
        // NaN times
        RemoteJet nn;
        nn.push(jet_state(1, 1.0, 0, 0), 1.1);
        nn.shown(1.1, &k);
        const double nan = std::numeric_limits<double>::quiet_NaN();
        expect(nn.shown(nan, &k) == Out::None && !nn.push(jet_state(2, 1.05, 10, 0), nan) &&
                   nn.shown(1.12, &k) != Out::None && std::isfinite(k.p[0]),
               "a NaN now is ignored (None / refused), and the jet carries on");
        // a 1.5 s step gap: re-anchor, not counted as a snap
        RemoteJet lg;
        lg.push(jet_state(1, 1.0, 0, 0), 1.1);
        lg.shown(1.1, &k);
        lg.push(jet_state(2, 2.5, 300, 0), 2.6);
        const Out og = lg.shown(2.6, &k);
        st = lg.take_stats();
        expect(og == Out::Snap && st.snaps == 1 && st.resyncs == 1 && st.resync_snaps == 1,
               "a 1.5 s step gap re-anchors as a resync (counted in resync_snaps, not snaps)");

        // A 360 deg/s roll with 10 States lost (0.55 s, 198 deg): the rate is held, not aliased the wrong way.
        {
            auto roll_state = [](uint32_t seq, double t) {
                StateMsg m = jet_state(seq, t, 200.0 * t, 0.0);
                m.ang[2] = static_cast<float>(rmath::wrap_pi(2.0 * rmath::kPi * t));
                return m;
            };
            RemoteJet rr;
            rr.push(roll_state(1, 1.00), 1.16);
            rr.push(roll_state(2, 1.05), 1.21);
            rr.push(roll_state(13, 1.60), 1.76);
            rr.shown(1.76, &k);
            const double r0 = k.a[2];
            rr.shown(1.78, &k);
            const double step = rmath::angle_diff(k.a[2], r0);
            tprintf("    roll held over 10 lost States: %+.1f deg in 20 ms (true +7.2)\n", step / kDeg);
            expect(step > 0.0, "360 deg/s roll after 10 lost States keeps rolling the right way");
        }

        // Heading across +-pi (rotation prediction, rate decay off so the expected value is exact).
        JetParams nodecay;
        nodecay.rot_lag = 0.0;
        RemoteJet hw(nodecay);
        const double h0 = 179.0 * kDeg, h1 = -179.0 * kDeg;
        hw.push(jet_state(1, 1.00, 0, h0), 1.0);
        hw.push(jet_state(2, 1.05, 10, h1), 1.05);
        hw.shown(1.15, &k);  // 0.1 s after the newest at +2 deg per 0.05 s: -175 deg
        expect(std::fabs(k.a[1] - (-175.0 * kDeg)) < 1e-6, "heading predicted across +-pi (179 -> -179 -> -175)");
        RemoteJet z(nodecay);
        z.push(jet_state(1, 1.00, 0, h1), 1.0);
        z.push(jet_state(2, 1.05, 10, h0), 1.05);
        z.shown(1.15, &k);
        expect(std::fabs(k.a[1] - (175.0 * kDeg)) < 1e-6, "and the other way (-179 -> 179 -> 175)");
        z.reset();
        expect(z.shown(2.0, &k) == Out::None && z.push(jet_state(1, 1.00, 0, 0), 2.0), "reset forgets everything");

        // remote_jet_coasts_250ms_gap: straight flight at 300 m/s, 20 Hz, then 250 ms with no State (a far jet's 5-tick rate)
        {
            RemoteJet cj;
            RemoteJet::Kin ck{};
            auto st300 = [&](uint32_t seq, double t) {
                StateMsg m = jet_state(seq, t, 300.0 * t, 0.0);
                m.vel[0] = 300.0f;
                return m;
            };
            double worst = 0;
            bool snapped = false;
            uint32_t seq = 0;
            double next_state = 0.0;
            for (double now = 0.0; now < 3.0; now += 1.0 / 60.0) {
                const bool gap = now >= 1.0 && now < 1.25;
                while (next_state <= now + 1e-9) {
                    if (!(next_state >= 1.0 - 1e-9 && gap)) cj.push(st300(++seq, next_state), next_state);
                    next_state += 0.05;
                }
                const Out o = cj.shown(now, &ck);
                if (o == Out::None || o == Out::Coast) continue;
                if (now > 0.3 && o == Out::Snap) snapped = true;
                if (now > 0.3) worst = std::fmax(worst, std::fabs(ck.p[0] - 300.0 * now));
            }
            const JetStats cst = cj.take_stats();
            tprintf("    250 ms gap at 300 m/s: worst error %.3f m, snaps %u, resyncs %u\n", worst, cst.snaps, cst.resyncs);
            expect(!snapped && cst.resyncs == 0 && worst < 2.0, "remote_jet_coasts_250ms_gap: no re-anchor, error < 2 m");
        }
        // A 4 g turn through a 250 ms gap, and sustained 4 Hz streams (a far jet's rate); no loss, 150 ms one way.
        {
            JetRun tg;
            tg.duration = 15.0;
            tg.loss = 0.0;
            tg.measure_from = 4.0;
            tg.gap_at = 8.0;
            tg.gap_len = 0.25;
            const JetResult rg = run_jet(TurnTruth{}, tg);
            JetRun t4 = tg;
            t4.gap_at = -1;
            t4.rate = 4.0;
            const JetResult r4 = run_jet(TurnTruth{}, t4);
            JetRun s4 = t4;
            s4.duration = 5.0;
            s4.measure_from = 1.0;
            const JetResult rs = run_jet(ScriptTruth(bot::Script::Straight), s4);
            tprintf("    4 g turn, 250 ms gap: max %.2f m, snaps after join %d; 4 Hz turn: p95 %.2f max %.2f m, snaps after join %d; 4 Hz straight 5 s: max %.2f m\n",
                        pct(rg.pos_err, 1.0), rg.snaps_after_first, pct(r4.pos_err, 0.95), pct(r4.pos_err, 1.0), r4.snaps_after_first, pct(rs.pos_err, 1.0));
            expect(rg.snaps_after_first == 0 && r4.snaps_after_first == 0 && rs.snaps_after_first == 0,
                   "remote_jet_coasts_250ms_gap: a turn through the gap and 4 Hz streams do not re-anchor");
            // Bounds with margin over the measured 0.18 / 1.71 / 6.31 / 0.00 m: the gap case is held to the 2 m of the straight case,
            // the 4 Hz turn (a 4 g turn is 0.5 s of curvature the second-order prediction cannot see between States) to p95 3 m, max 10 m.
            expect(pct(rg.pos_err, 1.0) < 2.0 && pct(r4.pos_err, 0.95) < 3.0 && pct(r4.pos_err, 1.0) < 10.0 && pct(rs.pos_err, 1.0) < 1.0,
                   "remote_jet_coasts_250ms_gap: 4 g turn through the gap < 2 m; 4 Hz turn p95 < 3 m, max < 10 m; 4 Hz straight < 1 m");
        }
    }
}

namespace {

// --- ClientCore (the client's network thread) against HostCore, a fake host game thread, or a raw ENet host ---

void cc_client_log(const char* l) { tprintf("    [client] %s\n", l); }
void cc_host_log(const char* l) { tprintf("    [core] %s\n", l); }

HelloMsg cc_hello(uint32_t theatre) {
    HelloMsg h{};
    set_str(h.callsign, "CLIENT1");
    set_str(h.aircraft, "F-4E");
    h.theatre_hash = theatre;
    return h;
}

StateMsg cc_jet(uint16_t id, uint32_t seq, double t) {
    StateMsg s{};
    s.client_id = id;
    s.seq = seq;
    s.game_time = t;
    s.pos[0] = 10.0 * seq;
    s.pos[2] = 3000.0;
    s.vel[0] = 200.0f;
    return s;
}
// The same jet as it travels (v9): a JetFrame.
JetFrame cc_frame(uint16_t id, uint32_t seq, double t) { return frame_pack(cc_jet(id, seq, t), JetAnimMsg{}); }
// A client's own jet, sent as the game client sends it (a JetFrame on the unreliable channel).
bool cc_send(ClientCore& c, const StateMsg& s) {
    uint8_t b[kJetFrameWire];
    const size_t n = encode(frame_pack(s, JetAnimMsg{}), b, sizeof(b));
    return n && c.send_world(b, n, false);
}
// A jet the client core queued (always a JetFrame) as a State: the frame's 16-bit seq, its time read near host time
// 1000 s (any test time within days of it), its position to 1/256 m.
bool cc_state(const ClientEvent& e, StateMsg& out) {
    JetFrame f{};
    if (e.kind != ClientEvent::State || decode(e.data, e.len, f) != Status::Ok) return false;
    out = state_from_frame(f, f.seq, 1000.0);
    return true;
}

// The scripted host jet of FakeHost: straight and level at heading kFhHeading and 200 m/s, at (500, -300, 1200) at host
// time 1000.
constexpr double kFhHeading = 0.5;
StateMsg fh_jet(uint32_t seq, double t) {
    StateMsg s{};
    s.client_id = 0;
    s.seq = seq;
    s.game_time = t;
    const double sh = std::sin(kFhHeading), ch = std::cos(kFhHeading);
    s.pos[0] = 500.0 + 200.0 * sh * (t - 1000.0);
    s.pos[1] = -300.0 + 200.0 * ch * (t - 1000.0);
    s.pos[2] = 1200.0;
    s.vel[0] = static_cast<float>(200.0 * sh);
    s.vel[1] = static_cast<float>(200.0 * ch);
    s.ang[1] = static_cast<float>(kFhHeading);
    return s;
}

// The game thread of a host, as host.cpp runs it but without the game, on HostPeers: answers a Hello with the Welcome
// v2 (the join position on the scripted jet's wing), the PeerInfos and the announcement to the others, or refuses a
// wrong theatre with Bye 5; sends its jet as id 0 at kSendHz of host time when asked; passes every client's jet to the
// other clients in the PeerFrames; sends PeerLeft when a client leaves. Host time runs with the wall clock, from 1000 s.
struct FakeHost {
    HostCore core;
    HostPeers peers{core};
    SendTicker tick;
    double t0 = ClientCore::wall_now();
    uint32_t theatre = 0;
    bool keep_frames = false;                        // keep every jet frame sent, for checks on the wire
    std::vector<JetFrame> frames_sent;
    std::vector<double> frame_wall;                  // wall time of each of those (seconds since the host started)
    double pump_prev = -1, max_pump_gap = 0, max_pump_gap_at = 0;
    bool answer_hello = true, send_jet = false;  // send_jet: the host's jet, in the PeerFrames (v10)
    bot::Flight* flight = nullptr;  // if set, the host's jet flies this (started at host time 1000), not fh_jet's line
    bool welcomed = false, got_hello = false, got_disconnect = false;
    uint8_t slot = 0;  // the newest connection
    uint32_t gen = 0, seq = 0;
    uint32_t gens[kMaxClients] = {};
    std::vector<StateMsg> states;  // every client's
    std::vector<ByeMsg> byes;
    unsigned send_fail = 0;  // HostPeers sends the core refused
    unsigned frame_batches = 0;  // PeerFrames datagrams queued

    bool start() {
        peers.set_host("HOST", "F-4E");
        core.start("127.0.0.1", 0, cc_host_log, test_key());
        for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        core.set_host_time(time());
        return core.state() == HostCore::State::Running;
    }
    double time() const { return 1000.0 + (ClientCore::wall_now() - t0); }
    StateMsg host_jet(uint32_t s, double t) {
        if (!flight) return fh_jet(s, t);
        flight->advance_to(t);
        const bot::Flight::Sample f = flight->sample();
        StateMsg m{};
        m.client_id = 0;
        m.seq = s;
        m.game_time = flight->time();
        for (int i = 0; i < 3; ++i) {
            m.pos[i] = f.pos[i];
            m.vel[i] = f.vel[i];
            m.ang[i] = f.ang[i];
        }
        // The game sends body rates, not Euler rates: in a banked turn most of the heading rate is about the pitch axis.
        const double hr = f.rates[1], bank = f.ang[2];
        m.rates[0] = static_cast<float>(f.rates[0] + hr * std::sin(bank));
        m.rates[1] = static_cast<float>(hr * std::cos(bank));
        m.rates[2] = f.rates[2];
        return m;
    }
    template <class M>
    void send(const M& m, bool reliable) {  // to the newest connection
        uint8_t b[128];
        core.send(slot, gen, b, encode(m, b, sizeof(b)), reliable ? kChannelReliable : kChannelUnreliable, reliable);
    }
    void bye_and_disconnect(uint8_t reason) {  // as host.cpp does: the Bye (signed by the host, id 0), then the disconnect
        ByeMsg b{};
        b.client_id = 0;
        b.reason = reason;
        send(b, true);
        core.disconnect(slot, gen);
        peers.leave(slot, gen, kPeerLeftRemoved);
        welcomed = false;
    }
    void pump() {  // one host step: drains at most 8 x 32 events, as host.cpp does
        const double wall_now = ClientCore::wall_now() - t0;
        if (pump_prev >= 0 && wall_now - pump_prev > max_pump_gap) {
            max_pump_gap = wall_now - pump_prev;
            max_pump_gap_at = wall_now;
        }
        pump_prev = wall_now;
        core.set_host_time(time());
        HostEvent ev[32];
        for (int round = 0; round < 8; ++round) {
            const size_t n = core.poll(ev, 32);
            if (n == 0) break;
            for (size_t i = 0; i < n; ++i) handle(ev[i]);
        }
        const double now = time();
        if (peers.count() > 0 && tick.due(now)) {
            if (send_jet) {
                const JetFrame jf = frame_pack(host_jet(++seq, now), JetAnimMsg{});
                if (keep_frames) {
                    frames_sent.push_back(jf);
                    frame_wall.push_back(wall_now);
                }
                peers.set_host_frame(jf);
            }
            frame_batches += static_cast<unsigned>(peers.flush_frames(static_cast<uint32_t>(std::floor(now * 1000.0 + 0.5))));
        }
        send_fail += peers.take_send_fail();
    }
    void handle(const HostEvent& e) {
        if (e.kind == HostEvent::Connect) {
            slot = e.slot;
            gen = e.gen;
            gens[e.slot] = e.gen;
        } else if (e.kind == HostEvent::Disconnect) {
            got_disconnect = true;
            peers.leave(e.slot, e.gen, e.reason == 1 ? kPeerLeftTimeout : kPeerLeftLeft);
            if (e.slot == slot) welcomed = false;
        } else {
            if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::JetFrame)) {  // a jet (v9)
                JetFrame f{};
                if (decode(e.data, e.len, f) != Status::Ok || !peers.welcomed(e.slot)) return;
                states.push_back(state_from_frame(f, f.seq, time()));
                peers.queue_frame(e.slot, f);
                return;
            }
            MsgType t{};
            if (peek_type(e.data, e.len, t) != Status::Ok) return;
            if (t == MsgType::Hello) {
                got_hello = true;
                HelloMsg h{};
                if (!answer_hello || decode(e.data, e.len, h) != Status::Ok) return;
                if (theatre_mismatch(theatre, h.theatre_hash)) {
                    ByeMsg b{};
                    b.reason = kByeWrongTheatre;
                    uint8_t buf[16];
                    core.send(e.slot, e.gen, buf, encode(b, buf, sizeof(buf)), kChannelReliable, true);
                    core.disconnect(e.slot, e.gen);
                    return;
                }
                const double now = time();
                const StateMsg jet = host_jet(0, now);
                WelcomeMsg w{};
                w.client_id = static_cast<uint16_t>(e.slot + 1);
                join_position(jet.pos, jet.ang[1], e.slot, w.spawn_pos);
                w.spawn_heading = jet.ang[1];
                std::memcpy(w.spawn_vel, jet.vel, sizeof(w.spawn_vel));
                w.host_game_time = now;
                w.theatre_hash = theatre;
                if (peers.welcome(e.slot, e.gen, w, h.callsign, h.aircraft) && e.slot == slot) welcomed = true;
            } else if (t == MsgType::Bye) {
                ByeMsg b{};
                if (decode(e.data, e.len, b) == Status::Ok) byes.push_back(b);
                peers.leave(e.slot, e.gen, kPeerLeftLeft);
            }
        }
    }
};

// An ENet host on the test thread, for hosts HostCore cannot imitate (another protocol version, malformed packets,
// a host that stops answering).
struct RawHost {
    ENetHost* host = nullptr;
    ENetPeer* peer = nullptr;
    bool got_hello = false;
    AuthChallengeMsg sent_challenge{};
    const AuthKey* proof_key = &test_key();  // a fake host proves with another key
    SecureLink link;  // started once the proof is out: what it sends is sealed, what it reads is opened
    ~RawHost() {
        if (host) enet_host_destroy(host);
    }
    bool open() {
        ENetAddress a{};
        enet_address_set_host_ip(&a, "127.0.0.1");
        a.port = 0;
        host = enet_host_create(&a, 1, kChannelCount, 0, 0);
        return host != nullptr;
    }
    uint16_t port() const { return host ? host->address.port : 0; }
    void service() {
        ENetEvent ev;
        while (enet_host_service(host, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                peer = ev.peer;
                auth_challenge(test_key(), &sent_challenge);
                send(sent_challenge, kChannelReliable);
            }
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                uint8_t ob[2048];
                const uint8_t* pd = nullptr;
                size_t pn = 0;
                if (!open_packet(&link, ev.channelID, ev.packet, ob, sizeof(ob), &pd, &pn)) {
                    enet_packet_destroy(ev.packet);
                    continue;
                }
                AuthAnswerMsg ans;
                if (decode(pd, pn, ans) == Status::Ok) {
                    AuthProofMsg pr;
                    auth_host_proof(*proof_key, sent_challenge.nonce, ans, &pr);
                    send(pr, kChannelReliable);
                    TrafficKeys tk;
                    if (derive_traffic_keys(*proof_key, sent_challenge.nonce, ans.client_nonce, &tk))
                        link.start(tk.h2c, tk.c2h, true);
                    auth_wipe(tk);
                }
                MsgType t{};
                if (peek_type(pd, pn, t) == Status::Ok && t == MsgType::Hello) got_hello = true;
                enet_packet_destroy(ev.packet);
            }
        }
    }
    void send_raw(const uint8_t* d, size_t n, uint8_t channel) {
        if (!peer) return;
        ENetPacket* p = make_packet(&link, channel, d, n, channel == kChannelReliable ? ENET_PACKET_FLAG_RELIABLE : 0);
        if (p && enet_peer_send(peer, channel, p) != 0) enet_packet_destroy(p);
        enet_host_flush(host);
    }
    template <class M>
    void send(const M& m, uint8_t channel) {
        uint8_t b[128];
        send_raw(b, encode(m, b, sizeof(b)), channel);
    }
    void announce(uint16_t id) {  // a PeerInfo: the client passes States from id only after it
        PeerInfoMsg p{};
        p.id = id;
        set_str(p.aircraft, "F-4E");
        send(p, kChannelReliable);
    }
    void welcome(double host_time) {
        WelcomeMsg w{};
        w.client_id = 1;
        w.spawn_pos[2] = 1000.0;
        w.host_game_time = host_time;
        send(w, kChannelReliable);
    }
};

struct CcRx {
    std::vector<ClientEvent> ev;
    void pull(ClientCore& c) {
        ClientEvent b[16];
        size_t n;
        while ((n = c.poll(b, 16)) > 0) ev.insert(ev.end(), b, b + n);
    }
    int find(ClientEvent::Kind k, size_t from = 0) const {
        for (size_t i = from; i < ev.size(); ++i)
            if (ev[i].kind == k) return static_cast<int>(i);
        return -1;
    }
    bool has(ClientEvent::Kind k) const { return find(k) >= 0; }
    size_t count(ClientEvent::Kind k) const {
        size_t n = 0;
        for (const ClientEvent& e : ev) n += e.kind == k ? 1 : 0;
        return n;
    }
};

// Runs the fake host (if any) and the client's game side until done() or the wall-clock deadline.
template <class F>
bool cc_run(FakeHost* h, RawHost* raw, ClientCore& c, CcRx& rx, double seconds, F done) {
    const double until = ClientCore::wall_now() + seconds;
    for (;;) {
        if (h) h->pump();
        if (raw) raw->service();
        rx.pull(c);
        if (done()) return true;
        if (ClientCore::wall_now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

uint8_t cc_bye_reason(const ClientEvent& e) {
    ByeMsg b{};
    return decode(e.data, e.len, b) == Status::Ok ? b.reason : 255;
}

// The Welcome's join position for a slot, worked out here from the geometry rather than with join_position: right is
// (cos h, -sin h), ahead (sin h, cos h); 150 m right per client, 50 m back, the host's altitude.
bool fh_join_ok(const WelcomeMsg& w, int slot) {
    const StateMsg jet = fh_jet(0, w.host_game_time);
    const double h = jet.ang[1], right = 150.0 * (slot + 1);
    const double want[3] = {jet.pos[0] + right * std::cos(h) - 50.0 * std::sin(h),
                            jet.pos[1] - right * std::sin(h) - 50.0 * std::cos(h), jet.pos[2]};
    bool ok = w.spawn_heading == jet.ang[1];
    for (int i = 0; i < 3; ++i) ok = ok && std::fabs(w.spawn_pos[i] - want[i]) < 1e-6 && w.spawn_vel[i] == jet.vel[i];
    return ok;
}

void host_session_logic_tests() {
    tprintf("host session: join position, theatre check, send schedule\n");
    {
        const double p[3] = {1000.0, 2000.0, 3000.0};
        double j[3];
        join_position(p, 0.0, 0, j);  // heading north (+y): right is +x
        expect(j[0] == 1150.0 && j[1] == 1950.0 && j[2] == 3000.0, "heading 0, client 1: 150 m right (+x), 50 m back (-y)");
        join_position(p, std::acos(0.0), 1, j);  // heading east (+x): right is -y
        expect(std::fabs(j[0] - 950.0) < 1e-9 && std::fabs(j[1] - 1700.0) < 1e-9 && j[2] == 3000.0,
               "heading 90 deg, client 2: 300 m right (-y), 50 m back (-x)");
        bool frame = true;
        for (double h = -3.0; h <= 3.0; h += 0.37) {
            for (int s = 0; s < kMaxClients; ++s) {
                join_position(p, h, s, j);
                const double dx = j[0] - p[0], dy = j[1] - p[1];
                const double along = dx * std::sin(h) + dy * std::cos(h), across = dx * std::cos(h) - dy * std::sin(h);
                frame = frame && std::fabs(along + 50.0) < 1e-9 && std::fabs(across - 150.0 * (s + 1)) < 1e-9;
            }
        }
        expect(frame, "at any heading: 50 m behind, 150 m right per client, in the host's heading frame");
    }
    expect(!theatre_mismatch(0, 0) && !theatre_mismatch(fnv1a("Korea"), 0) && !theatre_mismatch(0, fnv1a("Korea")) &&
               !theatre_mismatch(fnv1a("Korea"), fnv1a("Korea")) && theatre_mismatch(fnv1a("Korea"), fnv1a("GermanyCE")),
           "theatre mismatch only when both are known and differ");
    {
        auto count = [](double step, double seconds, double start) {
            SendTicker t;
            int n = 0;
            for (double now = start; now < start + seconds - 1e-9; now += step) n += t.due(now) ? 1 : 0;
            return n;
        };
        const int n60 = count(1.0 / 60, 10.0, 0.0), n30 = count(1.0 / 30, 10.0, 7.0), n144 = count(1.0 / 144, 10.0, 3.0);
        const int n15 = count(1.0 / 15, 10.0, 0.0), n20 = count(0.05, 10.0, 0.0);
        char what[200];
        std::snprintf(what, sizeof(what), "20 Hz at 60/30/144/20 fps: %d/%d/%d/%d sends in 10 s (199..201); at 15 fps every step: %d",
                      n60, n30, n144, n20, n15);
        expect(n60 >= 199 && n60 <= 201 && n30 >= 199 && n30 <= 201 && n144 >= 199 && n144 <= 201 && n20 >= 199 && n20 <= 201 &&
                   n15 == 150,
               what);
        SendTicker t;
        int burst = 0;
        expect(t.due(10.0) && !t.due(10.01), "the first step sends, the next one within 50 ms does not");
        for (double now = 15.0; now < 15.04; now += 0.01) burst += t.due(now) ? 1 : 0;
        expect(burst == 1, "after a 5 s pause: one send, no burst to catch up");
        expect(t.due(2.0) && !t.due(2.02) && t.due(2.05), "a step back in time restarts the schedule");
        t.reset();
        expect(t.due(2.051), "reset: the next step sends");
    }
    {  // Without a network thread nothing drains: unreliable sends stop short of the reserve, reliable ones fill it.
        auto core = std::make_unique<HostCore>();
        const uint8_t msg[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        size_t unrel = 0, rel = 0;
        while (unrel < 1000 && core->send(0, 1, msg, sizeof(msg), kChannelUnreliable, false)) ++unrel;
        while (rel < 1000 && core->send(0, 1, msg, sizeof(msg), kChannelReliable, true)) ++rel;
        char what[160];
        std::snprintf(what, sizeof(what), "out ring: %zu unreliable sends, then %zu reliable ones in the reserve (%zu + %zu)",
                      unrel, rel, HostCore::kOutCap - HostCore::kOutReserve, HostCore::kOutReserve);
        expect(unrel == HostCore::kOutCap - HostCore::kOutReserve && rel == HostCore::kOutReserve &&
                   !core->send(0, 1, msg, sizeof(msg), kChannelUnreliable, false),
               what);
    }
}

// Two clients on one host: each gets the host's jet (id 0) at about 20 Hz and the other's States relayed with the
// other's id, the Welcome v2 for its slot, PeerInfo for the host and the other client, and PeerLeft when the other
// leaves.
void client_core_relay_tests() {
    tprintf("client core: two clients, the host's jet and the relay\n");
    FakeHost h;
    h.theatre = fnv1a("Korea");
    if (!h.start()) return expect(false, "host core running");
    HelloMsg hello[2] = {cc_hello(fnv1a("Korea")), cc_hello(0)};
    set_str(hello[0].callsign, "ONE");
    set_str(hello[1].callsign, "TWO");
    set_str(hello[1].aircraft, "F-104G");
    std::unique_ptr<ClientCore> c[2] = {std::make_unique<ClientCore>(), std::make_unique<ClientCore>()};
    CcRx rx[2];
    auto run = [&](double seconds, auto done, auto each) {
        const double until = ClientCore::wall_now() + seconds;
        for (;;) {
            h.pump();
            for (int i = 0; i < 2; ++i) rx[i].pull(*c[i]);
            each();
            if (done()) return true;
            if (ClientCore::wall_now() >= until) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    auto nothing = [] {};
    // One after the other, so the slots are known: ONE is client 1, TWO client 2.
    for (int i = 0; i < 2; ++i) {
        c[i]->start("127.0.0.1", h.core.port(), hello[i], cc_client_log, test_auth());
        run(5.0, [&] { return rx[i].has(ClientEvent::Welcome); }, nothing);
    }
    expect(c[0]->client_id() == 1 && c[1]->client_id() == 2, "two clients welcomed as 1 and 2");
    if (c[0]->client_id() != 1 || c[1]->client_id() != 2) {
        for (auto& cc : c) cc->stop(false);
        h.core.stop(false);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        WelcomeMsg w{};
        const ClientEvent& we = rx[i].ev[rx[i].find(ClientEvent::Welcome)];
        char what[160];
        std::snprintf(what, sizeof(what), "client %d: the Welcome v2 puts it %d m right and 50 m back of the host, at its "
                      "heading, velocity and altitude, with the theatre hash", i + 1, 150 * (i + 1));
        expect(decode(we.data, we.len, w) == Status::Ok && w.client_id == i + 1 && fh_join_ok(w, i) &&
                   w.theatre_hash == fnv1a("Korea") && std::fabs(w.host_game_time - 1000.0) < 30.0,
               what);
    }

    // Both send their own jet at 20 Hz for 3 s; the host sends its own.
    h.send_jet = true;
    uint32_t sent[2] = {}, refused = 0;
    double next = ClientCore::wall_now();
    const double t_start = ClientCore::wall_now();
    run(3.0, [] { return false; }, [&] {
        const double wall = ClientCore::wall_now();
        if (wall < next) return;
        next += 0.05;
        for (int i = 0; i < 2; ++i) {
            double t = 0;
            if (c[i]->clock_now(wall, &t) && !cc_send(*c[i], cc_jet(0, ++sent[i], t))) ++refused;
        }
    });
    const double t_end = ClientCore::wall_now();
    h.send_jet = false;
    run(0.2, [] { return false; }, nothing);  // what is in flight arrives
    const uint32_t jet_sent = h.seq;
    for (int i = 0; i < 2; ++i) {
        const int other = 2 - i;  // the other client's id
        uint32_t host_n = 0;
        uint32_t from_other = 0, foreign = 0, last_other = 0;
        bool host_ok = true, other_ordered = true;
        for (const ClientEvent& e : rx[i].ev) {
            StateMsg s{};
            if (!cc_state(e, s)) continue;
            if (s.client_id == 0) {
                // To the frame's precision: 1/256 m, and its time to the millisecond (0.2 m at 200 m/s).
                const StateMsg want = fh_jet(s.seq, s.game_time);
                host_ok = host_ok && std::fabs(s.pos[0] - want.pos[0]) < 0.25 && std::fabs(s.pos[1] - want.pos[1]) < 0.25;
                ++host_n;
            } else if (s.client_id == other) {
                ++from_other;
                other_ordered = other_ordered && s.seq > last_other;
                last_other = s.seq;
            } else {
                ++foreign;
            }
        }
        // The 20 Hz schedule itself is the ticker test's (L1); here: the host sent at most 20 Hz of its clock (at
        // least 8 Hz even with a starved test thread), and the client got nearly all of it, as scripted.
        const double sent_rate = static_cast<double>(jet_sent) / (t_end - t_start);
        char what[220];
        std::snprintf(what, sizeof(what), "client %d: the host's jet (id 0): %u of %u received, sent at %.1f Hz (8..21), as scripted",
                      i + 1, host_n, jet_sent, sent_rate);
        expect(host_n >= jet_sent * 8 / 10 && host_n <= h.seq && sent_rate >= 8.0 && sent_rate <= 21.0 && host_ok, what);
        // The host passes the newest frame per send tick (20 Hz, as the clients send), so most of them arrive.
        std::snprintf(what, sizeof(what), "client %d: %u of client %d's %u jets passed in the PeerFrames, in order, with its id; %u others",
                      i + 1, from_other, other, sent[other - 1], foreign);
        expect(from_other >= sent[other - 1] / 2 && from_other >= 10 && from_other <= sent[other - 1] && other_ordered &&
                   foreign == 0,
               what);
        const ClientCounters cn = c[i]->counters();
        expect(cn.dropped_format == 0 && cn.dropped_range == 0 && cn.dropped_queue == 0,
               "the client dropped nothing (its own States never come back)");
        // PeerInfo: the host first, then the other client (sent with its own Welcome, or when it joined).
        std::vector<PeerInfoMsg> infos;
        for (const ClientEvent& e : rx[i].ev) {
            PeerInfoMsg p{};
            if (e.kind == ClientEvent::PeerInfo && decode(e.data, e.len, p) == Status::Ok) infos.push_back(p);
        }
        const bool host_info = !infos.empty() && infos[0].id == 0 && std::strcmp(infos[0].callsign, "HOST") == 0 &&
                               std::strcmp(infos[0].aircraft, "F-4E") == 0;
        const bool other_info = infos.size() == 2 && infos[1].id == other &&
                                std::strcmp(infos[1].callsign, other == 1 ? "ONE" : "TWO") == 0 &&
                                std::strcmp(infos[1].aircraft, other == 1 ? "F-4E" : "F-104G") == 0;
        std::snprintf(what, sizeof(what), "client %d: PeerInfo for the host (HOST, F-4E), then for client %d", i + 1, other);
        expect(host_info && other_info && rx[i].find(ClientEvent::PeerInfo) > rx[i].find(ClientEvent::Welcome), what);
    }
    expect(refused == 0 && h.states.size() >= sent[0] / 2 + sent[1] / 2 && h.send_fail == 0,
           "the host got both clients' States and refused none of its own sends");

    // TWO leaves: ONE hears PeerLeft for client 2 (reason: left), and no more of its States.
    c[1]->bye(0);
    const size_t mark = rx[0].ev.size();
    const bool left = run(4.0, [&] { return rx[0].find(ClientEvent::PeerLeft, mark) >= 0 && rx[1].has(ClientEvent::Disconnected); },
                          nothing);
    const int pl = rx[0].find(ClientEvent::PeerLeft, mark);
    PeerLeftMsg m{};
    expect(left && pl >= 0 && decode(rx[0].ev[pl].data, rx[0].ev[pl].len, m) == Status::Ok && m.id == 2 &&
               m.reason == kPeerLeftLeft,
           "PeerLeft (id 2, reason left) reaches the other client");
    run(0.3, [] { return false; }, nothing);
    // The channels are not ordered against each other: a State relayed just before the PeerLeft may arrive just after.
    bool after = false;
    const double left_at = pl >= 0 ? rx[0].ev[pl].wall_rx : 0.0;
    for (size_t k = pl >= 0 ? static_cast<size_t>(pl) : rx[0].ev.size(); k < rx[0].ev.size(); ++k) {
        StateMsg s{};
        if (cc_state(rx[0].ev[k], s) && s.client_id == 2 && rx[0].ev[k].wall_rx > left_at + 0.1)
            after = true;
    }
    expect(!after && h.peers.count() == 1, "no State of client 2 later than 100 ms after its PeerLeft; one client left on the host");

    // The host ends the session: its Bye is signed 0, the sender (the only id the client accepts).
    h.slot = 0;
    h.gen = h.gens[0];
    h.bye_and_disconnect(3);
    run(4.0, [&] { return rx[0].has(ClientEvent::Disconnected); }, nothing);
    const int b = rx[0].find(ClientEvent::Bye);
    ByeMsg bm{};
    expect(b >= 0 && decode(rx[0].ev[b].data, rx[0].ev[b].len, bm) == Status::Ok && bm.client_id == 0 && bm.reason == 3,
           "the host's Bye carries id 0 and its reason");
    for (auto& cc : c) cc->stop(false);
    h.core.stop(false);
}

// A host hitch with three clients sending fast: their backlog is relayed newest-only, and the control messages of the
// same step (a Welcome with its PeerInfos, a PeerLeft, a Bye) all still go out.
void client_core_hitch_tests() {
    tprintf("client core: a host hitch with three clients flooding States\n");
    FakeHost h;
    if (!h.start()) return expect(false, "host core running");
    std::unique_ptr<ClientCore> c[4];
    CcRx rx[4];
    auto run = [&](double seconds, bool pump, auto done, auto each) {
        const double until = ClientCore::wall_now() + seconds;
        for (;;) {
            if (pump) h.pump();
            for (int i = 0; i < 4; ++i)
                if (c[i]) rx[i].pull(*c[i]);
            each();
            if (done()) return true;
            if (ClientCore::wall_now() >= until) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    auto nothing = [] {};
    for (int i = 0; i < 3; ++i) {
        c[i] = std::make_unique<ClientCore>();
        HelloMsg hello = cc_hello(0);
        char cs[8];
        std::snprintf(cs, sizeof(cs), "C%d", i + 1);
        set_str(hello.callsign, cs);
        c[i]->start("127.0.0.1", h.core.port(), hello, cc_client_log, test_auth());
        run(5.0, true, [&] { return rx[i].has(ClientEvent::Welcome); }, nothing);
    }
    if (c[0]->client_id() != 1 || c[1]->client_id() != 2 || c[2]->client_id() != 3) {
        expect(false, "three clients welcomed as 1, 2 and 3");
        for (auto& cc : c)
            if (cc) cc->stop(false);
        h.core.stop(false);
        return;
    }
    // Let the PeerInfos settle, then stall the host's game thread for 0.6 s while each client sends in bursts
    // (stamped with the host's own clock: the clients' estimate freezes with the stalled host). Meanwhile a fourth
    // client connects and client 3 says Bye.
    run(0.5, true, [] { return false; }, nothing);
    for (auto& r : rx) r.ev.clear();
    uint32_t sent = 0;
    bool fourth = false, bye3 = false;
    const double stall_from = ClientCore::wall_now();
    run(0.6, false, [] { return false; }, [&] {
        const double el = ClientCore::wall_now() - stall_from;
        // Bursts of 10, so a starved test thread still builds a backlog of many States per client.
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 10 && !(bye3 && i == 2) && cc_send(*c[i], cc_jet(0, sent + 1, h.time())); ++k) ++sent;
        if (!fourth && el > 0.1) {
            fourth = true;
            c[3] = std::make_unique<ClientCore>();
            HelloMsg hello = cc_hello(0);
            set_str(hello.callsign, "C4");
            c[3]->start("127.0.0.1", h.core.port(), hello, cc_client_log, test_auth());
        }
        if (!bye3 && el > 0.3) {
            bye3 = true;
            c[2]->bye(0);
        }
    });
    const uint32_t backlog = h.core.counters().received;
    h.pump();  // one host step: up to 256 events of the backlog
    h.slot = 0;
    h.gen = h.gens[0];
    h.bye_and_disconnect(2);  // and the same step ends client 1
    const unsigned fail_step = h.send_fail;
    const unsigned superseded = h.peers.take_frames_superseded();
    run(4.0, true, [&] {
        return rx[3].has(ClientEvent::Welcome) && rx[0].has(ClientEvent::Bye) && rx[1].find(ClientEvent::PeerLeft) >= 0 &&
               rx[1].count(ClientEvent::PeerInfo) >= 1;
    }, nothing);
    char what[220];
    std::snprintf(what, sizeof(what), "%u States sent in the stall (%u packets at the host), %u older ones not relayed, "
                  "%u host sends refused (%u in the step after the hitch)", sent, backlog, superseded, h.send_fail, fail_step);
    expect(sent >= 150 && superseded >= 50 && h.send_fail == 0, what);
    const bool welcomed4 = rx[3].has(ClientEvent::Welcome) && c[3]->client_id() == 4;
    expect(welcomed4, "the client that connected during the hitch is welcomed as 4");
    // Client 2 hears that 3 left and that 4 joined; client 4 hears of the host and of client 2 (client 1 was ended
    // in the same step, after the Welcome: its PeerInfo and PeerLeft may both arrive).
    bool left3 = false, info4 = false;
    for (const ClientEvent& e : rx[1].ev) {
        PeerLeftMsg l{};
        PeerInfoMsg p{};
        if (e.kind == ClientEvent::PeerLeft && decode(e.data, e.len, l) == Status::Ok && l.id == 3) left3 = true;
        if (e.kind == ClientEvent::PeerInfo && decode(e.data, e.len, p) == Status::Ok && p.id == 4) info4 = true;
    }
    expect(left3 && info4, "after the hitch: PeerLeft for client 3 and PeerInfo for client 4 reach client 2");
    bool host4 = false, two4 = false;
    for (const ClientEvent& e : rx[3].ev) {
        PeerInfoMsg p{};
        if (e.kind == ClientEvent::PeerInfo && decode(e.data, e.len, p) == Status::Ok) {
            host4 = host4 || p.id == 0;
            two4 = two4 || p.id == 2;
        }
    }
    expect(host4 && two4, "client 4 gets the host's PeerInfo and client 2's");
    const int b = rx[0].find(ClientEvent::Bye);
    expect(b >= 0 && cc_bye_reason(rx[0].ev[b]) == 2, "the host's Bye of the same step reaches client 1");
    for (auto& cc : c)
        if (cc) cc->stop(false);
    h.core.stop(false);
}

// An old PeerFrames (by batch seq) is dropped whole by the client; frames of itself or of an unannounced peer are dropped.
JetFrame pf_frame(uint8_t peer, uint16_t seq) {
    StateMsg s{};
    s.client_id = peer;
    s.seq = seq;
    s.game_time = 100.0 + seq * 0.05;
    s.pos[0] = 10.0 * seq + peer;
    s.pos[2] = 3000.0;
    s.vel[0] = 200.0f;
    return frame_pack(s, JetAnimMsg{});
}

void peerframes_client_tests() {
    tprintf("peerframes_old_seq_dropped_whole: a client against HostCore\n");
    FakeHost h;
    if (!h.start()) return expect(false, "host core running");
    auto c = std::make_unique<ClientCore>();
    expect(c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth()), "client start");
    CcRx rx;
    const bool welcomed = cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::PeerInfo) && c->client_id() == 1; });
    if (!welcomed) return expect(false, "welcomed, with the host's PeerInfo");
    auto frame = [&](uint8_t peer, uint16_t seq) {
        JetFrame f = pf_frame(peer, seq);
        f.ms = static_cast<uint32_t>(h.time() * 1000.0);
        return f;
    };
    auto send = [&](uint16_t batch, std::initializer_list<JetFrame> fs) {
        JetFrame arr[kPeerFramesMax];
        size_t n = 0;
        for (const JetFrame& f : fs) arr[n++] = f;
        uint8_t b[kPeerFramesMaxWire];
        const size_t len = encode_peer_frames(batch, 0, arr, n, b, sizeof(b));
        h.core.send_world(h.slot, h.gen, b, len, false);
    };
    send(10, {frame(0, 100), frame(1, 50), frame(3, 70)});  // the client's own jet and an unannounced peer: dropped
    cc_run(&h, nullptr, *c, rx, 0.3, [&] { return false; });
    send(9, {frame(0, 99)});    // older batch: dropped whole
    cc_run(&h, nullptr, *c, rx, 0.3, [&] { return false; });
    send(10, {frame(0, 98)});   // the same seq again: dropped
    cc_run(&h, nullptr, *c, rx, 0.3, [&] { return false; });
    send(11, {frame(0, 101)});
    cc_run(&h, nullptr, *c, rx, 0.3, [&] { return false; });
    std::vector<uint16_t> seqs;
    for (const ClientEvent& e : rx.ev) {
        JetFrame f{};
        if (e.kind == ClientEvent::State && peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::JetFrame) &&
            decode(e.data, e.len, f) == Status::Ok)
            seqs.push_back(f.seq);
    }
    expect(seqs.size() == 2 && seqs[0] == 100 && seqs[1] == 101,
           "only the frames of the newer batches, and of known peers other than itself, reach the game");
    c->stop(false);
    h.core.stop(false);
}

void client_core_session_tests() {
    tprintf("client core: a session against HostCore\n");
    FakeHost h;
    h.theatre = fnv1a("Korea");
    if (!h.start()) return expect(false, "host core running");
    auto c = std::make_unique<ClientCore>();
    expect(c->start("127.0.0.1", h.core.port(), cc_hello(fnv1a("Korea")), cc_client_log, test_auth()), "client start");
    expect(!c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth()), "a second start is refused");
    CcRx rx;
    const bool welcomed = cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
    expect(welcomed && c->phase() == ClientCore::Phase::Welcomed && c->client_id() == 1, "connect, Hello, Welcome: client 1");
    if (!welcomed) return;
    const ClientEvent we = rx.ev[rx.find(ClientEvent::Welcome)];
    WelcomeMsg w{};
    expect(decode(we.data, we.len, w) == Status::Ok && w.client_id == 1 && fh_join_ok(w, 0) && w.theatre_hash == fnv1a("Korea"),
           "the Welcome event carries the host's message: the join position on its wing, the theatre hash");

    // Clock: synced within 1 s of the Welcome, and then on the host's time.
    double synced_at = 0, est = 0;
    cc_run(&h, nullptr, *c, rx, 3.0, [&] {
        if (c->clock_now(ClientCore::wall_now(), &est)) synced_at = ClientCore::wall_now();
        return synced_at > 0;
    });
    char what[200];
    std::snprintf(what, sizeof(what), "clock synced %.0f ms after the Welcome (limit 1000)", (synced_at - we.wall_rx) * 1000.0);
    expect(synced_at > 0 && synced_at - we.wall_rx <= 1.0, what);
    expect(rx.find(ClientEvent::PeerInfo) > rx.find(ClientEvent::Welcome), "PeerInfo for the host follows the Welcome");
    if (rx.has(ClientEvent::PeerInfo)) {
        const ClientEvent& pe = rx.ev[rx.find(ClientEvent::PeerInfo)];
        PeerInfoMsg p{};
        expect(decode(pe.data, pe.len, p) == Status::Ok && p.id == 0 && std::strcmp(p.callsign, "HOST") == 0,
               "PeerInfo: id 0, callsign HOST");
    }

    // Two seconds of traffic both ways: the host's jet at 20 Hz, the client's own States at 20 Hz in host time.
    h.send_jet = true;
    double worst_clock = 0, next_send = ClientCore::wall_now();
    uint32_t sent = 0, refused_send = 0;
    int samples = 0;
    cc_run(&h, nullptr, *c, rx, 2.0, [&] {
        const double wall = ClientCore::wall_now();
        double t = 0;
        if (c->clock_now(wall, &t)) {
            worst_clock = std::fmax(worst_clock, std::fabs(t - h.time()));
            ++samples;
            if (wall >= next_send) {
                next_send += 0.05;
                if (!cc_send(*c, cc_jet(9, ++sent, t))) ++refused_send;
            }
        }
        return false;
    });
    tprintf("    clock: worst error %.2f ms over %d reads; rtt %u ms\n", worst_clock * 1000.0, samples, c->rtt_ms());
    expect(samples > 0 && worst_clock < 0.05, "the client's estimate of host time stays within 50 ms on loopback");
    std::vector<StateMsg> got;
    for (const ClientEvent& e : rx.ev) {
        StateMsg s{};
        if (cc_state(e, s)) got.push_back(s);
    }
    bool ordered = true, intact = true;
    for (size_t i = 0; i < got.size(); ++i) {
        // To the frame's precision: 1/256 m, and its time to the millisecond (0.2 m at 200 m/s).
        if (got[i].client_id != 0 || std::fabs(got[i].pos[0] - fh_jet(got[i].seq, got[i].game_time).pos[0]) > 0.25) intact = false;
        if (i && got[i].seq <= got[i - 1].seq) ordered = false;
    }
    std::snprintf(what, sizeof(what), "the host's States (id 0) arrive in order and intact: %zu of %u sent", got.size(), h.seq);
    expect(got.size() >= 10 && got.size() <= h.seq && ordered && intact, what);
    bool host_ordered = true, host_ids = true;
    for (size_t i = 0; i < h.states.size(); ++i) {
        if (h.states[i].client_id != 1) host_ids = false;
        if (i && h.states[i].seq <= h.states[i - 1].seq) host_ordered = false;
    }
    std::snprintf(what, sizeof(what), "the client's States reach the host as client 1, in order: %zu of %u sent (%u refused)",
                  h.states.size(), sent, refused_send);
    expect(h.states.size() >= 10 && host_ids && host_ordered && refused_send == 0, what);

    // Another peer joins, is relayed, and leaves.
    h.send_jet = false;
    PeerInfoMsg p2{};
    p2.id = 2;
    set_str(p2.callsign, "THIRD");
    const size_t mark = rx.ev.size();
    h.send(cc_frame(2, 1, h.time()), false);  // before its PeerInfo: dropped
    cc_run(&h, nullptr, *c, rx, 0.2, [] { return false; });
    h.send(p2, true);
    cc_run(&h, nullptr, *c, rx, 3.0, [&] { return rx.find(ClientEvent::PeerInfo, mark) >= 0; });
    h.send(cc_frame(2, 2, h.time()), false);
    cc_run(&h, nullptr, *c, rx, 3.0, [&] { return rx.find(ClientEvent::State, mark) >= 0; });
    PeerLeftMsg l2{};
    l2.id = 2;
    l2.reason = 1;
    h.send(l2, true);
    cc_run(&h, nullptr, *c, rx, 3.0, [&] { return rx.find(ClientEvent::PeerLeft, mark) >= 0; });
    h.send(cc_frame(2, 3, h.time()), false);  // after its PeerLeft: dropped
    cc_run(&h, nullptr, *c, rx, 0.3, [] { return false; });
    const int pi = rx.find(ClientEvent::PeerInfo, mark), pl = rx.find(ClientEvent::PeerLeft, mark);
    std::vector<uint32_t> seq2;
    for (size_t i = mark; i < rx.ev.size(); ++i) {
        StateMsg s{};
        if (cc_state(rx.ev[i], s) && s.client_id == 2)
            seq2.push_back(s.seq);
    }
    expect(pi >= 0 && pl > pi && seq2.size() == 1 && seq2[0] == 2,
           "PeerInfo, a relayed State (id 2) and PeerLeft for another peer arrive; its States before the PeerInfo and "
           "after the PeerLeft are dropped");
    const ClientCounters cn = c->counters();
    tprintf("    client counters: %u received, %u Pings, %u Pongs, drops %u/%u/%u/%u/%u\n", cn.received, cn.pings, cn.pongs,
                cn.dropped_format, cn.dropped_range, cn.dropped_state, cn.dropped_queue, cn.dropped_control);
    expect(cn.dropped_format == 0 && cn.dropped_range == 0 && cn.dropped_queue == 0 && cn.dropped_control == 0,
           "the client dropped nothing");

    // The client says Bye.
    c->bye(3);
    expect(!cc_send(*c, cc_jet(1, 1, h.time())), "no States after bye()");
    const bool ended = cc_run(&h, nullptr, *c, rx, 4.0, [&] { return rx.has(ClientEvent::Disconnected) && h.got_disconnect; });
    const int de = rx.find(ClientEvent::Disconnected);
    expect(ended && h.byes.size() == 1 && h.byes[0].reason == 3 && h.byes[0].client_id == 1,
           "client Bye (reason 3) reaches the host, then the host sees the disconnect");
    expect(de >= 0 && rx.ev[de].reason == static_cast<uint8_t>(ClientEnd::Left) &&
               de == static_cast<int>(rx.ev.size()) - 1 && rx.count(ClientEvent::Disconnected) == 1 &&
               c->phase() == ClientCore::Phase::Closed,
           "the client gets one Disconnected (we left), last; phase Closed");
    double t = 0;
    expect(!c->clock_now(ClientCore::wall_now(), &t), "no clock after the end");
    c->stop(false);
    expect(c->phase() == ClientCore::Phase::Idle, "stop: phase Idle");
    h.core.stop(false);
}

void client_core_host_bye_tests() {
    tprintf("client core: the host ends the session\n");
    {  // A Bye from the host (sent with the disconnect straight after it, as host.cpp does); the client is given a name.
        FakeHost h;
        if (!h.start()) return expect(false, "host core running");
        auto c = std::make_unique<ClientCore>();
        c->start("localhost", h.core.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        const bool ok = cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
        expect(ok, "a host name is resolved on the network thread: localhost, Welcome");
        if (ok) h.bye_and_disconnect(2);
        cc_run(&h, nullptr, *c, rx, 4.0, [&] { return rx.has(ClientEvent::Disconnected); });
        const int b = rx.find(ClientEvent::Bye), d = rx.find(ClientEvent::Disconnected);
        expect(b >= 0 && cc_bye_reason(rx.ev[b]) == 2 && d > b, "host Bye (reason 2) arrives, then Disconnected");
        expect(d >= 0 && rx.ev[d].reason == static_cast<uint8_t>(ClientEnd::HostClosed) && c->phase() == ClientCore::Phase::Closed,
               "Disconnected: the host closed; phase Closed");
        c->stop(false);
        h.core.stop(false);
    }
    {  // The host goes away (its core stops).
        FakeHost h;
        if (!h.start()) return expect(false, "host core running");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
        h.core.stop(false);
        const double t0 = ClientCore::wall_now();
        const bool ok = cc_run(nullptr, nullptr, *c, rx, 8.0, [&] { return rx.has(ClientEvent::Disconnected); });
        char what[160];
        std::snprintf(what, sizeof(what), "host gone: Disconnected after %.2f s (limit 6)", ClientCore::wall_now() - t0);
        expect(ok && ClientCore::wall_now() - t0 <= 6.0 && c->phase() == ClientCore::Phase::Closed, what);
    }
    {  // The host stops answering without a word: the silence limit.
        RawHost raw;
        if (!raw.open()) return expect(false, "raw host");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", raw.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        cc_run(nullptr, &raw, *c, rx, 5.0, [&] { return raw.got_hello; });
        raw.welcome(50.0);
        cc_run(nullptr, &raw, *c, rx, 3.0, [&] { return rx.has(ClientEvent::Welcome); });
        const double t0 = ClientCore::wall_now();
        const bool ok = cc_run(nullptr, nullptr, *c, rx, 9.0, [&] { return rx.has(ClientEvent::Disconnected); });
        const double dt = ClientCore::wall_now() - t0;
        const int d = rx.find(ClientEvent::Disconnected);
        char what[160];
        std::snprintf(what, sizeof(what), "silent host: Disconnected (reason %d) after %.2f s (4..6)", d >= 0 ? rx.ev[d].reason : -1, dt);
        expect(ok && dt >= 4.0 && dt <= 6.0 &&
                   (rx.ev[d].reason == static_cast<uint8_t>(ClientEnd::Silent) ||
                    rx.ev[d].reason == static_cast<uint8_t>(ClientEnd::HostClosed)),
               what);
    }
}

void client_core_refusal_tests() {
    tprintf("client core: refusals and bad packets\n");
    {  // Wrong theatre: HostCore's fake host refuses with Bye 5.
        FakeHost h;
        h.theatre = fnv1a("Korea");
        if (!h.start()) return expect(false, "host core running");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", h.core.port(), cc_hello(fnv1a("GermanyCE")), cc_client_log, test_auth());
        CcRx rx;
        cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Disconnected); });
        const int b = rx.find(ClientEvent::Bye), d = rx.find(ClientEvent::Disconnected);
        expect(h.got_hello && !rx.has(ClientEvent::Welcome) && b >= 0 && cc_bye_reason(rx.ev[b]) == kByeWrongTheatre && d > b &&
                   c->phase() == ClientCore::Phase::Closed,
               "a wrong theatre arrives as Bye 5, then Disconnected; never Welcomed");
        c->stop(false);
        h.core.stop(false);
    }
    {  // Another protocol version: a v1-framed reply becomes Bye 6, and the client leaves.
        RawHost raw;
        if (!raw.open()) return expect(false, "raw host");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", raw.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        cc_run(nullptr, &raw, *c, rx, 5.0, [&] { return raw.got_hello; });
        ByeMsg v1{};
        uint8_t b1[16];
        const size_t n = encode(v1, b1, sizeof(b1));
        b1[2] = 1;  // version byte
        raw.send_raw(b1, n, kChannelReliable);
        cc_run(nullptr, &raw, *c, rx, 4.0, [&] { return rx.has(ClientEvent::Disconnected); });
        const int b = rx.find(ClientEvent::Bye), d = rx.find(ClientEvent::Disconnected);
        expect(b >= 0 && cc_bye_reason(rx.ev[b]) == kByeWrongVersion && d > b &&
                   rx.ev[d].reason == static_cast<uint8_t>(ClientEnd::Refused) && c->phase() == ClientCore::Phase::Closed,
               "a host of another version arrives as Bye 6, then Disconnected (refused)");
    }
    {  // Malformed, wrong-channel, wrong-type and out-of-range packets are dropped and counted.
        RawHost raw;
        if (!raw.open()) return expect(false, "raw host");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", raw.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        cc_run(nullptr, &raw, *c, rx, 5.0, [&] { return raw.got_hello; });
        raw.send(cc_frame(0, 1, 50.0), kChannelUnreliable);  // before the Welcome: wrong phase
        raw.welcome(50.0);
        cc_run(nullptr, &raw, *c, rx, 3.0, [&] { return rx.has(ClientEvent::Welcome); });
        raw.announce(0);
        cc_run(nullptr, &raw, *c, rx, 3.0, [&] { return rx.has(ClientEvent::PeerInfo); });
        raw.send(cc_frame(3, 1, 50.0), kChannelUnreliable);  // a peer never announced: wrong phase
        raw.send(cc_frame(0, 2, 50.0), kChannelReliable);  // wrong channel
        const uint8_t junk[5] = {1, 2, 3, 4, 5};
        raw.send_raw(junk, sizeof(junk), kChannelUnreliable);  // garbage
        raw.send(cc_hello(0), kChannelReliable);  // a client-only type
        raw.send(cc_frame(1, 3, 50.0), kChannelUnreliable);  // our own id
        JetFrame bad = cc_frame(0, 4, 50.0);
        bad.look_yaw = 5;  // look bytes without kFrameLook
        raw.send(bad, kChannelUnreliable);  // malformed
        raw.send(cc_frame(0, 5, 50.0 + 7200.0), kChannelUnreliable);  // two hours from host time
        raw.send(cc_frame(0, 6, 50.0), kChannelUnreliable);  // good
        cc_run(nullptr, &raw, *c, rx, 3.0, [&] { return rx.has(ClientEvent::State); });
        cc_run(nullptr, &raw, *c, rx, 0.2, [] { return false; });
        const ClientCounters cn = c->counters();
        tprintf("    drops: %u malformed, %u out of range, %u wrong phase\n", cn.dropped_format, cn.dropped_range,
                    cn.dropped_state);
        StateMsg s{};
        const int si = rx.find(ClientEvent::State);
        expect(rx.count(ClientEvent::State) == 1 && si >= 0 && cc_state(rx.ev[si], s) && s.seq == 6,
               "only the good jet reaches the game thread");
        expect(cn.dropped_format == 5 && cn.dropped_range == 1 && cn.dropped_state == 2, "each bad packet is counted once");
    }
}

void client_core_connect_tests() {
    tprintf("client core: connecting\n");
    uint16_t dead_port = 0;
    {  // a port nothing listens on
        RawHost tmp;
        if (tmp.open()) dead_port = tmp.port();
    }
    expect(dead_port != 0, "a free port");
    {
        ClientCore c;
        HelloMsg h = cc_hello(0);
        expect(!c.start(nullptr, 7777, h, cc_client_log, test_auth()) && !c.start("", 7777, h, cc_client_log, test_auth()) &&
                   !c.start("127.0.0.1", 0, h, cc_client_log, test_auth()) && c.phase() == ClientCore::Phase::Idle,
               "start refuses a missing host or port 0");
    }
    {  // no answer to the connect request
        auto c = std::make_unique<ClientCore>();
        ClientLimits lim;
        lim.connect_ms = 600;
        const double t0 = ClientCore::wall_now();
        c->start("127.0.0.1", dead_port, cc_hello(0), cc_client_log, test_auth(), lim);
        CcRx rx;
        const bool ok = cc_run(nullptr, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Disconnected); });
        const double dt = ClientCore::wall_now() - t0;
        char what[160];
        std::snprintf(what, sizeof(what), "no answer: Disconnected (cannot connect) after %.2f s, phase Failed", dt);
        expect(ok && dt >= 0.5 && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::CannotConnect) &&
                   c->phase() == ClientCore::Phase::Failed && rx.ev.size() == 1,
               what);
    }
    {  // a name that does not resolve
        auto c = std::make_unique<ClientCore>();
        c->start("no-such-host.invalid", 7777, cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        const bool ok = cc_run(nullptr, nullptr, *c, rx, 20.0, [&] { return rx.has(ClientEvent::Disconnected); });
        expect(ok && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::CannotConnect) && c->phase() == ClientCore::Phase::Failed,
               "an unknown name: Disconnected (cannot connect), phase Failed");
    }
    {  // connected, but the host never sends the Welcome
        FakeHost h;
        h.answer_hello = false;
        if (!h.start()) return expect(false, "host core running");
        auto c = std::make_unique<ClientCore>();
        ClientLimits lim;
        lim.welcome_ms = 800;
        c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth(), lim);
        CcRx rx;
        bool awaiting = false;
        const bool ok = cc_run(&h, nullptr, *c, rx, 5.0, [&] {
            awaiting = awaiting || c->phase() == ClientCore::Phase::AwaitWelcome;
            return rx.has(ClientEvent::Disconnected);
        });
        expect(ok && awaiting && h.got_hello && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::NoWelcome) &&
                   c->phase() == ClientCore::Phase::Failed,
               "no Welcome: AwaitWelcome, then Disconnected (no Welcome), phase Failed");
        c->stop(false);
        h.core.stop(false);
    }
    for (int loader = 0; loader < 2; ++loader) {  // stop while the connect is still pending
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", dead_port, cc_hello(0), cc_client_log, test_auth());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const ClientCore::Phase before = c->phase();
        const double t0 = ClientCore::wall_now();
        c->stop(loader != 0);
        const double dt = ClientCore::wall_now() - t0;
        char what[160];
        std::snprintf(what, sizeof(what), "stop(%s) during the connect returns in %.0f ms", loader ? "in loader lock" : "join",
                      dt * 1000.0);
        expect(before == ClientCore::Phase::Connecting && dt < 1.5 && c->phase() == ClientCore::Phase::Idle, what);
        if (loader) std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the detached thread has finished its clean-up
    }
}

std::atomic<int> g_slow_started{0}, g_slow_done{0};

// A name lookup that takes 3 s, then answers 127.0.0.1 (stands in for a stalled DNS server).
bool cc_slow_resolve(const char*, uint32_t* ip) {
    ++g_slow_started;
    std::this_thread::sleep_for(std::chrono::seconds(3));
    ENetAddress a{};
    enet_address_set_host_ip(&a, "127.0.0.1");
    *ip = a.host;
    ++g_slow_done;
    return true;
}

// Services the raw host for a while without the client's game side polling (a paused or loading game).
void cc_idle_raw(RawHost& raw, double seconds) {
    const double until = ClientCore::wall_now() + seconds;
    while (ClientCore::wall_now() < until) {
        raw.service();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// A raw host that has welcomed the client, with the Welcome already polled.
bool cc_welcomed_raw(RawHost& raw, ClientCore& c, CcRx& rx) {
    if (!raw.open()) return false;
    c.start("127.0.0.1", raw.port(), cc_hello(0), cc_client_log, test_auth());
    cc_run(nullptr, &raw, c, rx, 5.0, [&] { return raw.got_hello; });
    raw.welcome(50.0);
    return cc_run(nullptr, &raw, c, rx, 3.0, [&] { return rx.has(ClientEvent::Welcome); });
}

void client_core_lookup_tests() {
    tprintf("client core: slow name lookups\n");
    ClientLimits slow;
    slow.resolve = cc_slow_resolve;
    for (int loader = 0; loader < 2; ++loader) {
        auto c = std::make_unique<ClientCore>();
        c->start("slow.example", 7777, cc_hello(0), cc_client_log, test_auth(), slow);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const double t0 = ClientCore::wall_now();
        c->stop(loader != 0);
        const double dt = ClientCore::wall_now() - t0;
        char what[160];
        std::snprintf(what, sizeof(what), "stop(%s) during a stalled lookup returns in %.0f ms", loader ? "in loader lock" : "join",
                      dt * 1000.0);
        expect(dt < 0.5 && c->phase() == ClientCore::Phase::Idle, what);
    }
    {
        auto c = std::make_unique<ClientCore>();
        ClientLimits lim = slow;
        lim.connect_ms = 500;
        const double t0 = ClientCore::wall_now();
        c->start("slow.example", 7777, cc_hello(0), cc_client_log, test_auth(), lim);
        CcRx rx;
        const bool ok = cc_run(nullptr, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Disconnected); });
        const double dt = ClientCore::wall_now() - t0;
        char what[160];
        std::snprintf(what, sizeof(what), "a lookup over the connect limit: Disconnected (cannot connect) after %.2f s", dt);
        expect(ok && dt >= 0.4 && dt < 2.5 && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::CannotConnect) &&
                   c->phase() == ClientCore::Phase::Failed,
               what);
    }
    // The abandoned lookups end by themselves and free their shared block (they never touch the ClientCore).
    const double until = ClientCore::wall_now() + 8.0;
    while (g_slow_done.load() < g_slow_started.load() && ClientCore::wall_now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    expect(g_slow_started.load() == 3 && g_slow_done.load() == 3, "the three abandoned lookups finished, after their ClientCores were gone");
}

void client_core_flood_tests() {
    tprintf("client core: floods while the game does not poll\n");
    {  // States from two sources, then a Bye with the connection kept: quotas hold, the Bye and the end still arrive.
        RawHost raw;
        auto c = std::make_unique<ClientCore>();
        CcRx rx;
        if (!cc_welcomed_raw(raw, *c, rx)) return expect(false, "welcomed by the raw host");
        raw.announce(0);
        raw.announce(2);
        cc_run(nullptr, &raw, *c, rx, 3.0, [&] { return rx.count(ClientEvent::PeerInfo) == 2; });
        const int per = 150;
        uint32_t seq = 0;
        for (int i = 0; i < per; ++i) {
            raw.send(cc_frame(0, ++seq, 50.0), kChannelUnreliable);
            raw.send(cc_frame(2, ++seq, 50.0), kChannelUnreliable);
            if (i % 25 == 24) raw.service();
        }
        ByeMsg b{};
        b.reason = 2;
        raw.send(b, kChannelReliable);
        cc_idle_raw(raw, 3.0);  // the client leaves about 1 s after the Bye, since the host does not disconnect
        rx.ev.clear();
        ClientEvent one[1];
        while (c->poll(one, 1) == 1) rx.ev.push_back(one[0]);  // one at a time: Disconnected must still come last
        size_t n0 = 0, n2 = 0;
        for (const ClientEvent& e : rx.ev) {
            StateMsg s{};
            if (cc_state(e, s)) (s.client_id == 0 ? n0 : n2) += 1;
        }
        const ClientCounters cn = c->counters();
        const int bi = rx.find(ClientEvent::Bye), di = rx.find(ClientEvent::Disconnected);
        char what[220];
        std::snprintf(what, sizeof(what), "per-source quota: %zu and %zu States queued (quota %zu), %u refused", n0, n2,
                      ClientCore::kStateQuota, cn.dropped_queue);
        expect(n0 == ClientCore::kStateQuota && n2 == ClientCore::kStateQuota && cn.dropped_queue >= 100 &&
                   cn.dropped_queue + 2 * ClientCore::kStateQuota <= 2u * per,
               what);
        expect(bi >= 0 && cc_bye_reason(rx.ev[bi]) == 2 && di == static_cast<int>(rx.ev.size()) - 1 && rx.count(ClientEvent::Disconnected) == 1 &&
                   rx.ev[di].reason == static_cast<uint8_t>(ClientEnd::HostClosed) && c->phase() == ClientCore::Phase::Closed,
               "the Bye survives the flood; the client leaves after the host's Bye by itself; Disconnected last, once");
        expect(!c->start("127.0.0.1", raw.port(), cc_hello(0), cc_client_log, test_auth()), "start after an end without stop() is refused");
    }
    {  // Control events beyond the whole ring: the session ends (QueueFull), and everything queued is still delivered.
        RawHost raw;
        auto c = std::make_unique<ClientCore>();
        CcRx rx;
        if (!cc_welcomed_raw(raw, *c, rx)) return expect(false, "welcomed by the raw host");
        PeerInfoMsg pi{};
        pi.id = 2;
        PeerLeftMsg pl{};
        pl.id = 2;
        for (int i = 0; i < 600; ++i) {
            raw.send(pi, kChannelReliable);
            raw.send(pl, kChannelReliable);
            if (i % 20 == 19) raw.service();
        }
        const double until = ClientCore::wall_now() + 10.0;
        while (c->phase() == ClientCore::Phase::Welcomed && ClientCore::wall_now() < until) cc_idle_raw(raw, 0.01);
        rx.ev.clear();
        ClientEvent b7[7];
        size_t n;
        while ((n = c->poll(b7, 7)) > 0) rx.ev.insert(rx.ev.end(), b7, b7 + n);
        const ClientCounters cn = c->counters();
        char what[200];
        std::snprintf(what, sizeof(what), "a control flood ends the session: %zu events delivered (ring %zu + Disconnected), %u lost",
                      rx.ev.size(), ClientCore::kInCap, cn.dropped_control);
        expect(rx.ev.size() == ClientCore::kInCap + 1 && rx.ev.back().kind == ClientEvent::Disconnected &&
                   rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::QueueFull) && cn.dropped_control >= 1 &&
                   c->phase() == ClientCore::Phase::Closed,
               what);
    }
    {  // Pongs over 100 a second are dropped.
        RawHost raw;
        auto c = std::make_unique<ClientCore>();
        CcRx rx;
        if (!cc_welcomed_raw(raw, *c, rx)) return expect(false, "welcomed by the raw host");
        for (int i = 0; i < 300; ++i) {
            PongMsg p{};
            p.client_send_time = ClientCore::wall_now() - 0.001;
            p.host_game_time = 50.0 + 0.001 * i;
            raw.send(p, kChannelUnreliable);
            if (i % 25 == 24) raw.service();
        }
        cc_idle_raw(raw, 0.5);
        const ClientCounters cn = c->counters();
        char what[160];
        std::snprintf(what, sizeof(what), "Pong rate limit: %u of 300 accepted, %u dropped", cn.pongs, cn.dropped_state);
        expect(cn.pongs >= 100 && cn.pongs <= 200 && cn.pongs + cn.dropped_state == 300, what);
    }
}

void client_core_id_tests() {
    tprintf("client core: ids, duplicates and re-Welcome\n");
    RawHost raw;
    auto c = std::make_unique<ClientCore>();
    CcRx rx;
    if (!cc_welcomed_raw(raw, *c, rx)) return expect(false, "welcomed by the raw host");
    rx.ev.clear();
    PeerInfoMsg pi{};
    PeerLeftMsg pl{};
    WelcomeMsg w{};
    w.host_game_time = 51.0;
    ByeMsg b{};
    pi.id = 1;
    raw.send(pi, kChannelReliable);  // our own id: malformed
    pl.id = 0;
    raw.send(pl, kChannelReliable);  // the host "leaving": malformed (it says Bye)
    pl.id = 1;
    raw.send(pl, kChannelReliable);  // our own id: malformed
    pl.id = 3;
    raw.send(pl, kChannelReliable);  // a peer never announced: wrong phase
    pi.id = 3;
    raw.send(pi, kChannelReliable);  // good
    raw.send(pi, kChannelReliable);  // a duplicate: wrong phase
    w.client_id = 2;
    raw.send(w, kChannelReliable);  // a different id: malformed
    w.client_id = 1;
    raw.send(w, kChannelReliable);  // the same id, too soon: wrong phase
    cc_run(nullptr, &raw, *c, rx, 1.2, [] { return false; });
    raw.send(w, kChannelReliable);  // the same id, later: a re-Welcome
    b.client_id = 3;
    raw.send(b, kChannelReliable);  // not signed by the host: malformed
    b.client_id = 1;
    raw.send(b, kChannelReliable);  // signed with our id (the old convention): malformed
    b.client_id = 0;
    b.reason = 1;
    raw.send(b, kChannelReliable);  // signed by the host: good
    cc_run(nullptr, &raw, *c, rx, 4.0, [&] { return rx.has(ClientEvent::Disconnected); });
    const ClientCounters cn = c->counters();
    tprintf("    drops: %u malformed, %u wrong phase\n", cn.dropped_format, cn.dropped_state);
    const bool kinds = rx.ev.size() == 4 && rx.ev[0].kind == ClientEvent::PeerInfo && rx.ev[1].kind == ClientEvent::Welcome &&
                       rx.ev[2].kind == ClientEvent::Bye && rx.ev[3].kind == ClientEvent::Disconnected;
    expect(kinds && cn.dropped_format == 6 && cn.dropped_state == 3,
           "own-id, id-0, unknown and duplicate peer messages, a foreign Welcome, a Bye not signed 0 are dropped; a later re-Welcome and the host's Bye pass");
}

void client_core_bye_stop_tests() {
    tprintf("client core: bye() and stop() at awkward moments, restart\n");
    {  // bye() before the connection exists: the client ends at once.
        uint16_t dead_port = 0;
        {
            RawHost tmp;
            if (tmp.open()) dead_port = tmp.port();
        }
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", dead_port, cc_hello(0), cc_client_log, test_auth());
        c->bye(0);
        CcRx rx;
        const double t0 = ClientCore::wall_now();
        const bool ok = cc_run(nullptr, nullptr, *c, rx, 3.0, [&] { return rx.has(ClientEvent::Disconnected); });
        expect(ok && ClientCore::wall_now() - t0 < 1.0 && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::Left) &&
                   c->phase() == ClientCore::Phase::Closed,
               "bye() while connecting: Disconnected (we left) at once");
    }
    {  // bye() before the Welcome: no Bye (no id yet), just the disconnect.
        FakeHost h;
        h.answer_hello = false;
        if (!h.start()) return expect(false, "host core running");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        cc_run(&h, nullptr, *c, rx, 5.0, [&] { return c->phase() == ClientCore::Phase::AwaitWelcome && h.got_hello; });
        c->bye(0);
        const bool ok = cc_run(&h, nullptr, *c, rx, 4.0, [&] { return rx.has(ClientEvent::Disconnected) && h.got_disconnect; });
        expect(ok && h.byes.empty() && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::Left),
               "bye() before the Welcome: the host sees the disconnect and no Bye");
        c->stop(false);
        h.core.stop(false);
    }
    {  // A Bye asked for just before stop() still reaches the host; then the same core starts a new session.
        FakeHost h;
        if (!h.start()) return expect(false, "host core running");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
        c->bye(4);
        c->stop(false);
        cc_run(&h, nullptr, *c, rx, 3.0, [&] { return !h.byes.empty() && h.got_disconnect; });
        expect(h.byes.size() == 1 && h.byes[0].reason == 4, "a Bye pending at stop() reaches the host");
        rx.ev.clear();
        h.got_disconnect = false;
        expect(c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth()), "restart after stop()");
        const bool ok = cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
        expect(ok && rx.ev[0].kind == ClientEvent::Welcome && c->phase() == ClientCore::Phase::Welcomed && c->client_id() == 1,
               "the second session is welcomed, with nothing left over from the first");
        c->stop(false);
        h.core.stop(false);
    }
}

void client_core_concurrency_tests() {
    tprintf("client core: a game thread of its own\n");
    FakeHost h;
    if (!h.start()) return expect(false, "host core running");
    auto c = std::make_unique<ClientCore>();
    c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth());
    CcRx rx;
    if (!cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); })) return expect(false, "welcomed");
    h.send_jet = true;
    std::atomic<bool> quit{false};
    std::vector<uint32_t> seqs;
    uint32_t sent = 0, refused = 0, clock_reads = 0;
    std::thread game([&] {  // polls in small batches, reads the clock and sends at about 200 Hz, as a busy game would
        double next = ClientCore::wall_now();
        while (!quit.load()) {
            ClientEvent ev[3];
            const size_t n = c->poll(ev, 3);
            for (size_t i = 0; i < n; ++i) {
                StateMsg s{};
                if (cc_state(ev[i], s)) seqs.push_back(s.seq);
            }
            double t = 0;
            const double wall = ClientCore::wall_now();
            if (c->clock_now(wall, &t)) {
                ++clock_reads;
                if (wall >= next) {
                    next = wall + 0.005;
                    if (!cc_send(*c, cc_jet(1, ++sent, t))) ++refused;
                }
            }
            std::this_thread::yield();
        }
    });
    const double until = ClientCore::wall_now() + 2.0;
    while (ClientCore::wall_now() < until) {
        h.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    quit = true;
    game.join();
    bool ordered = true;
    for (size_t i = 1; i < seqs.size(); ++i) ordered = ordered && seqs[i] > seqs[i - 1];
    bool host_ordered = true;
    for (size_t i = 1; i < h.states.size(); ++i) host_ordered = host_ordered && h.states[i].seq > h.states[i - 1].seq;
    char what[220];
    std::snprintf(what, sizeof(what), "game thread: %zu host States in order, %u clock reads; host got %zu of %u sent in order (%u refused)",
                  seqs.size(), clock_reads, h.states.size(), sent, refused);
    expect(ordered && host_ordered && seqs.size() >= 10 && h.states.size() >= 50 && c->counters().dropped_queue == 0, what);
    c->stop(false);
    h.core.stop(false);
}

void client_core_tests() {
    client_core_connect_tests();
    client_core_session_tests();
    peerframes_client_tests();
    client_core_relay_tests();
    client_core_hitch_tests();
    client_core_host_bye_tests();
    client_core_refusal_tests();
    client_core_id_tests();
    client_core_flood_tests();
    client_core_bye_stop_tests();
    client_core_lookup_tests();
    client_core_concurrency_tests();
}

// --- The bot as a second player (Task 9) and as a synthetic host (Task 10) ---

void bot_log(const char* l) { tprintf("    [bot] %s\n", l); }

double fh_dist(const double a[3], const double b[3]) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

void bot_formation_logic_tests() {
    tprintf("bot: formation geometry\n");
    const double off[3] = {150.0, 50.0, 0.0};
    bool same = true;
    for (double h = -3.1; h <= 3.1; h += 0.29) {
        const double p[3] = {1000.0, -2000.0, 3000.0};
        double a[3], b[3];
        bot::formation_point(p, h, off, a);
        join_position(p, h, 0, b);
        for (int i = 0; i < 3; ++i) same = same && std::fabs(a[i] - b[i]) < 1e-9;
    }
    expect(same, "the default offset is the Welcome's join position for client 1, at any heading");
    {  // along a 6 g turn the formation velocity is the derivative of the formation point
        bot::Flight f;
        const double spawn[3] = {0.0, 0.0, 2000.0};
        f.start(bot::Script::Breaks, spawn, 0.4, 0.0);
        f.advance_to(2.0);  // well into the right turn
        const double up[3] = {150.0, 50.0, 30.0};
        auto at = [&](double t, double out[3]) {
            bot::Flight g = f;
            g.advance_to(t);
            const bot::Flight::Sample s = g.sample();
            bot::formation_point(s.pos, s.ang[1], up, out);
        };
        double p0[3], p1[3];
        at(2.0, p0);
        at(2.01, p1);
        const bot::Flight::Sample s = f.sample();
        const double v[3] = {s.vel[0], s.vel[1], s.vel[2]};
        double fv[3];
        bot::formation_velocity(v, s.ang[1], s.rates[1], up, fv);
        double worst = 0;
        for (int i = 0; i < 3; ++i) worst = (std::max)(worst, std::fabs((p1[i] - p0[i]) / 0.01 - fv[i]));
        char what[160];
        std::snprintf(what, sizeof(what), "formation velocity matches the point's motion in a turn (worst %.2f m/s; the "
                      "plain lead velocity is %.1f m/s off)", worst, std::fabs((p1[0] - p0[0]) / 0.01 - v[0]) +
                      std::fabs((p1[1] - p0[1]) / 0.01 - v[1]));
        expect(worst < 0.5, what);
    }
    {  // States carry body rates: the turn must come from the headings (heading_rate), not from rates[1]
        bot::Flight f;
        const double spawn[3] = {0.0, 0.0, 2000.0};
        f.start(bot::Script::Breaks, spawn, 0.4, 0.0);
        f.advance_to(2.0);
        const bot::Flight::Sample a = f.sample();
        f.advance_to(2.05);
        const bot::Flight::Sample b = f.sample();
        const double body_yaw = b.rates[1] * std::cos(b.ang[2]);  // what rates[1] holds in a game State
        const double hr = bot::heading_rate(a.ang[1], 2.0, b.ang[1], 2.05);
        const double slot1[3] = {150.0, 50.0, 0.0};
        const double v[3] = {b.vel[0], b.vel[1], b.vel[2]};
        double good[3], bad[3], ideal[3];
        bot::formation_velocity(v, b.ang[1], hr, slot1, good);
        bot::formation_velocity(v, b.ang[1], body_yaw, slot1, bad);
        bot::formation_velocity(v, b.ang[1], b.rates[1], slot1, ideal);
        const double eg = std::hypot(good[0] - ideal[0], good[1] - ideal[1]), eb = std::hypot(bad[0] - ideal[0], bad[1] - ideal[1]);
        char what[200];
        std::snprintf(what, sizeof(what), "the heading rate from two headings 50 ms apart: %.4f rad/s (true %.4f); velocity "
                      "off %.2f m/s, against %.1f m/s from the body yaw rate", hr, static_cast<double>(b.rates[1]), eg, eb);
        expect(eg < 0.5 && eb > 20.0, what);
        expect(bot::heading_rate(3.1, 0.0, -3.1, 0.05) > 1.6 && bot::heading_rate(3.1, 0.0, -3.1, 0.05) < 1.7 &&
                   bot::heading_rate(0.0, 0.0, 1.0, 0.5) == 0.0 && bot::heading_rate(0.0, 1.0, 1.0, 1.0) == 0.0,
               "heading_rate: the short way across +-pi; 0 for samples too far apart or at the same time");
    }
}

struct FhBotRun {
    bot::BotResult res;
    double secs = 0;
};

// Runs the bot on its own thread against the FakeHost, pumping the host (and each()) on this thread until it exits.
template <class F>
FhBotRun fh_run_bot(FakeHost& h, bot::BotConfig cfg, F each) {
    cfg.host = "127.0.0.1:" + std::to_string(h.core.port());
    if (!cfg.log) cfg.log = bot_log;
    FhBotRun out;
    std::atomic<bool> done{false};
    const double t0 = ClientCore::wall_now();
    std::thread th([&] {
        out.res = bot::run_bot(cfg);
        done = true;
    });
    while (!done) {
        h.pump();
        each();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    th.join();
    out.secs = ClientCore::wall_now() - t0;
    for (int i = 0; i < 100; ++i) {  // the Bye and the disconnect
        h.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return out;
}

void traffic_line_format() {
    tprintf("traffic_line_format\n");
    char b[200];
    const TrafficPeer two[] = {{1, 20, 0}, {2, 31, 150}};
    format_traffic_line(b, sizeof(b), 1234, 567, 89, 0, two, 2);
    expect(std::strcmp(b, "net: traffic: up 1234 B/s, down 567 B/s, datagrams 89/s, sealed drops 0 (peer 1: rtt 20 ms, queued 0 B, peer 2: rtt 31 ms, queued 150 B)") == 0,
           "line with two peers");
    format_traffic_line(b, sizeof(b), 0, 0, 0, 3, nullptr, 0);
    expect(std::strcmp(b, "net: traffic: up 0 B/s, down 0 B/s, datagrams 0/s, sealed drops 3") == 0, "line with no peers");
    char tiny[30];
    format_traffic_line(tiny, sizeof(tiny), 1, 2, 3, 0, two, 2);
    expect(std::strlen(tiny) < sizeof(tiny), "a small buffer is cut, not overrun");

    TrafficMeter m;
    const TrafficPeer p[] = {{1, 20, 0}};
    expect(!m.tick(1000, 0xfffffff0u, 50, 10, 4, p, 1, b, sizeof(b)), "the first tick only starts the interval");
    expect(!m.tick(5000, 0, 0, 0, 5, p, 1, b, sizeof(b)), "nothing before the interval");
    expect(m.tick(11000, 0x00000010u, 20050, 2010, 11, p, 1, b, sizeof(b)), "a line after 10 s");
    // sent wraps: 0x20 bytes in 10 s = 3 B/s (rounded); received 20000 B = 2000 B/s; 2000 datagrams = 200/s; 7 sealed drops
    expect(std::strcmp(b, "net: traffic: up 3 B/s, down 2000 B/s, datagrams 200/s, sealed drops 7 (peer 1: rtt 20 ms, queued 0 B)") == 0,
           "rates, with a wrapped counter, and the sealed drops of the interval");
    expect(!m.tick(15000, 0x00000010u, 20050, 2010, 11, p, 1, b, sizeof(b)), "the interval restarts after a line");
}

// M1 (Task 8 review): the bot against a host that sends its jet, PeerInfo and, at the end, a Bye signed 0.
void bot_host_traffic_tests() {
    tprintf("bot: against a host that sends its jet, PeerInfo and Bye 0\n");
    FakeHost h;
    h.send_jet = true;
    if (!h.start()) return expect(false, "host core running");
    bot::BotConfig cfg;
    cfg.password = kTestPassword;
    cfg.script = bot::Script::Straight;
    cfg.rate = 20.0;
    cfg.duration = 10.0;
    cfg.log_remote = true;
    double first_state = -1;
    bool bye_sent = false;
    uint32_t host_sent = 0;
    const FhBotRun r = fh_run_bot(h, cfg, [&] {
        if (first_state < 0 && !h.states.empty()) first_state = ClientCore::wall_now();
        if (!bye_sent && first_state > 0 && ClientCore::wall_now() - first_state > 2.0) {
            bye_sent = true;
            host_sent = h.seq;
            h.bye_and_disconnect(3);
        }
    });
    char what[200];
    tprintf("    bot: code %d after %.1f s; %u host States of %u sent, %u PeerInfo, %u refused, host Bye %d\n", r.res.code,
                r.secs, r.res.host_states, host_sent, r.res.peer_infos, r.res.dropped_rx, r.res.host_bye);
    expect(bye_sent && r.res.code == 4 && r.res.host_bye == 3 && r.secs < 8.0,
           "the host's Bye 3 (signed 0) is logged and the bot exits 4 (the host closed the connection), at once");
    std::snprintf(what, sizeof(what), "the host's jet arrives: %u of %u States, from its announced id 0", r.res.host_states,
                  host_sent);
    expect(host_sent > 30 && r.res.host_states >= host_sent * 8 / 10 && r.res.peer_infos == 1 && r.res.dropped_rx == 0,
           what);
    expect(r.res.sent > 0 && !h.states.empty() && h.byes.empty(), "the bot's own States arrived, and it sent no Bye after the host's");
    h.core.stop(false);
}

// Two bots on one host: each hears of the other (PeerInfo), gets its States relayed, and hears it leave (PeerLeft).
void bot_relay_tests() {
    tprintf("bot: two bots, relay and PeerLeft\n");
    FakeHost h;
    h.send_jet = true;
    if (!h.start()) return expect(false, "host core running");
    bot::BotConfig a, b;
    a.password = kTestPassword;
    b.password = kTestPassword;
    a.callsign = "ALPHA";
    b.callsign = "BRAVO";
    a.rate = b.rate = 20.0;
    a.duration = 2.0;
    b.duration = 4.0;
    a.script = bot::Script::Orbit;
    b.script = bot::Script::Formation;
    a.host = b.host = "127.0.0.1:" + std::to_string(h.core.port());
    a.log = b.log = bot_log;
    bot::BotResult ra, rb;
    std::atomic<int> done{0};
    std::thread ta([&] {
        ra = bot::run_bot(a);
        ++done;
    });
    std::thread tb([&] {
        rb = bot::run_bot(b);
        ++done;
    });
    while (done < 2) {
        h.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ta.join();
    tb.join();
    tprintf("    ALPHA: code %d, %u relayed, %u PeerInfo, %u PeerLeft; BRAVO: code %d, %u relayed, %u PeerInfo, %u PeerLeft\n",
                ra.code, ra.relayed_states, ra.peer_infos, ra.peer_lefts, rb.code, rb.relayed_states, rb.peer_infos,
                rb.peer_lefts);
    expect(ra.code == 0 && rb.code == 0, "both bots exit 0");
    expect(rb.peer_infos == 2 && rb.peer_lefts == 1, "BRAVO hears of the host and ALPHA, and of ALPHA leaving");
    expect(rb.relayed_states >= 20 && ra.relayed_states > 0 && rb.dropped_rx < 5,
           "each bot gets the other's States relayed (a late one after the PeerLeft may be refused)");
    h.core.stop(false);
}

// Task 3: three bots on one host: each gets at most one PeerFrames per host tick (20 Hz) and still hears every other jet.
void host_batches_one_datagram_per_client_per_tick() {
    tprintf("host_batches_one_datagram_per_client_per_tick: 3 bots\n");
    FakeHost h;
    h.send_jet = true;
    if (!h.start()) return expect(false, "host core running");
    bot::BotConfig cfg[3];
    bot::BotResult res[3];
    const char* names[3] = {"ALPHA", "BRAVO", "CHARLIE"};
    std::atomic<int> done{0};
    std::thread th[3];
    for (int i = 0; i < 3; ++i) {
        cfg[i].password = kTestPassword;
        cfg[i].callsign = names[i];
        cfg[i].rate = 30.0;  // faster than the host's tick: still one batch a tick
        cfg[i].duration = 5.0;
        cfg[i].script = bot::Script::Orbit;
        cfg[i].host = "127.0.0.1:" + std::to_string(h.core.port());
        cfg[i].log = bot_log;
    }
    cfg[2].loss_pct = 10.0;  // the third bot's own jet is lossy and late; the others' batches must not suffer
    cfg[2].jitter_ms = 30.0;
    const double t0 = ClientCore::wall_now();
    for (int i = 0; i < 3; ++i) {
        th[i] = std::thread([&, i] {
            res[i] = bot::run_bot(cfg[i]);
            ++done;
        });
        for (int k = 0; k < 300; ++k) {  // the host takes only so many unanswered connections from one address at once
            h.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    while (done < 3) {
        h.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (std::thread& t : th) t.join();
    const double secs = ClientCore::wall_now() - t0;
    for (int i = 0; i < 3; ++i) {
        const double per_s = res[i].peer_frames / (secs > 0 ? secs : 1.0);
        char what[200];
        std::snprintf(what, sizeof(what), "bot %d: %u PeerFrames in %.1f s (%.1f/s), %u relayed, %u refused", i + 1,
                      res[i].peer_frames, secs, per_s, res[i].relayed_states, res[i].dropped_rx);
        tprintf("    %s\n", what);
        expect(res[i].code == 0 && per_s <= 21.0 && res[i].peer_frames >= 20 && res[i].dropped_rx < 5, what);
        expect(res[i].host_states >= 20 && res[i].relayed_states >= 20, "the host's jet and the other two arrive from the batches");
    }
    h.core.stop(false);
}

// Task 9: the FakeHost flies a script, the bot flies formation on it with --lag 150. Checked from the host side: the
// bot's States against the host's true path plus the offset.
void bot_formation_tests() {
    tprintf("bot: formation on the host's jet, --lag 150\n");
    for (int k = 0; k < 2; ++k) {
        const bot::Script hs = k == 0 ? bot::Script::Breaks : bot::Script::Straight;
        const double bound = k == 0 ? 15.0 : 3.0, duration = k == 0 ? 11.0 : 4.0;
        FakeHost h;
        h.send_jet = true;
        h.keep_frames = true;
        const double spawn[3] = {500.0, -300.0, 1200.0};
        bot::Flight fly;
        fly.start(hs, spawn, kFhHeading, 1000.0);
        h.flight = &fly;
        if (!h.start()) return expect(false, "host core running");
        bot::BotConfig cfg;
        cfg.password = kTestPassword;
        cfg.script = bot::Script::Formation;
        cfg.rate = 20.0;
        cfg.duration = duration;
        cfg.lag_ms = 150.0;
        cfg.log_remote = true;
        const FhBotRun r = fh_run_bot(h, cfg, [] {});
        bot::Flight truth;
        truth.start(hs, spawn, kFhHeading, 1000.0);
        std::vector<double> err, verr, vex, vey;
        const double skip = h.states.empty() ? 0.0 : h.states.front().game_time + 1.0;  // the join
        bool mono = true;
        for (size_t i = 0; i < h.states.size(); ++i) {
            const StateMsg& s = h.states[i];
            if (i > 0 && !(s.game_time > h.states[i - 1].game_time)) mono = false;
            if (s.game_time < skip || s.game_time < truth.time()) continue;
            truth.advance_to(s.game_time);
            const bot::Flight::Sample t = truth.sample();
            double want[3];
            bot::formation_point(t.pos, t.ang[1], cfg.offset, want);
            err.push_back(fh_dist(s.pos, want));
            const double tv[3] = {t.vel[0], t.vel[1], t.vel[2]};
            double wv[3];
            bot::formation_velocity(tv, t.ang[1], t.rates[1], cfg.offset, wv);  // Flight's rates[1] is the heading rate
            verr.push_back(std::hypot(s.vel[0] - wv[0], s.vel[1] - wv[1]));
            vex.push_back(s.vel[0] - wv[0]);
            vey.push_back(s.vel[1] - wv[1]);
        }
        // (a) The wire: the host's jet frames against the scripted truth at each frame's own time. The millisecond stamp
        // and the 1/32 m/s velocity step cost a few hundredths of a m/s.
        bot::Flight wire_truth;
        wire_truth.start(hs, spawn, kFhHeading, 1000.0);
        std::vector<double> wire_err;
        size_t worst_frame = 0, over_bound = 0;
        double worst_wire = -1, max_frame_gap = 0, gap_before_worst = 0;
        for (size_t fi = 0; fi < h.frames_sent.size(); ++fi) {
            const JetFrame& jf = h.frames_sent[fi];
            const double gap = fi ? h.frame_wall[fi] - h.frame_wall[fi - 1] : 0.0;
            max_frame_gap = std::fmax(max_frame_gap, gap);
            const StateMsg fs = state_from_frame(jf, jf.seq, 1000.0);
            if (fs.game_time < wire_truth.time()) continue;
            wire_truth.advance_to(fs.game_time);
            const bot::Flight::Sample t = wire_truth.sample();
            const double we = std::hypot(std::hypot(fs.vel[0] - t.vel[0], fs.vel[1] - t.vel[1]), fs.vel[2] - t.vel[2]);
            if (we > 0.1) ++over_bound;
            if (we > worst_wire) {
                worst_wire = we;
                worst_frame = fi;
                gap_before_worst = gap;
            }
            wire_err.push_back(we);
        }
        note("%s wire: %zu frames sent, %zu compared (need > %.0f), p50 %.3f p95 %.3f max %.3f m/s (bound 0.1), %zu over it; worst at "
             "frame %zu (wall +%.2f s, %.0f ms after the previous frame); longest frame gap %.0f ms; longest host-pump gap %.0f ms "
             "at +%.2f s; bot run %.2f s; host port %u",
             bot::script_name(hs), h.frames_sent.size(), wire_err.size(), duration * 10, pct(wire_err, 0.5), pct(wire_err, 0.95),
             worst_wire, over_bound, worst_frame, worst_frame < h.frame_wall.size() ? h.frame_wall[worst_frame] : 0.0,
             gap_before_worst * 1000.0, max_frame_gap * 1000.0, h.max_pump_gap * 1000.0, h.max_pump_gap_at, r.secs, h.core.port());
        // (b) The bot's velocity averaged over 10 States (0.5 s): the tracker adds a closing speed for the position error
        // that the 1 ms stamps leave (speed x 0.5 ms, about 0.12 m), which is jitter of either sign State to State.
        std::vector<double> mean_err;
        for (size_t i = 0; i + 10 <= vex.size(); ++i) {
            double mx2 = 0, my2 = 0;
            for (size_t j = i; j < i + 10; ++j) {
                mx2 += vex[j] / 10.0;
                my2 += vey[j] / 10.0;
            }
            mean_err.push_back(std::hypot(mx2, my2));
        }
        const double p50 = pct(err, 0.5), p95 = pct(err, 0.95), mx = pct(err, 1.0);
        note("%s formation: %zu bot States checked (need > %.0f), p95 %.2f m (bound %.0f), velocity p95 %.2f m/s", bot::script_name(hs),
             err.size(), duration * 20 * 0.6, p95, bound, pct(verr, 0.95));
        // Breaks: the turn rate is ~170 ms old at a reversal. Straight: the per-State jitter described above (runs: p95
        // about 1.0 m/s, p50 0.4); its 0.5 s mean is the real error.
        const double vbound = k == 0 ? 20.0 : 2.0;
        tprintf("    host %s: %zu bot States checked, error p50 %.2f p95 %.2f max %.2f m; the bot's own estimate p50 "
                    "%.2f p95 %.2f m (%u); best rtt %.1f ms, host age p90 %.0f ms, %u of %u host States\n",
                    bot::script_name(hs), err.size(), p50, p95, mx, r.res.formation_p50, r.res.formation_p95,
                    r.res.formation_n, r.res.best_rtt * 1000.0, r.res.host_age_p90 * 1000.0, r.res.host_states, h.seq);
        char what[200];
        expect(r.res.code == 0 && h.byes.size() == 1 && mono, "the bot flies its time, exits 0 and says Bye");
        std::snprintf(what, sizeof(what), "%s: the bot's States sit at the host's position + offset, p95 %.2f m <= %.0f m",
                      bot::script_name(hs), p95, bound);
        expect(err.size() > duration * 20 * 0.6 && p95 <= bound, what);
        std::snprintf(what, sizeof(what), "%s: the bot's velocity is the formation point's (p50 %.1f, p95 %.1f m/s <= %.1f; "
                      "the host sends body rates)", bot::script_name(hs), pct(verr, 0.5), pct(verr, 0.95), vbound);
        expect(pct(verr, 0.95) <= vbound, what);
        std::snprintf(what, sizeof(what), "%s: the wire carries the host's velocity (p95 %.3f m/s <= 0.1)", bot::script_name(hs),
                      pct(wire_err, 0.95));
        expect(wire_err.size() > duration * 10 && pct(wire_err, 0.95) <= 0.1, what);
        if (k == 1) {
            std::snprintf(what, sizeof(what), "straight: the bot's velocity, averaged over 0.5 s, is the formation point's (p95 %.2f m/s <= 0.5)",
                          pct(mean_err, 0.95));
            expect(!mean_err.empty() && pct(mean_err, 0.95) <= 0.5, what);
        }
        std::snprintf(what, sizeof(what), "the bot's own formation estimate agrees with the host's view (p95 %.2f vs %.2f m)",
                      r.res.formation_p95, p95);
        expect(r.res.formation_n > err.size() / 2 && std::fabs(r.res.formation_p95 - p95) < 0.5 * bound + 1.0, what);
        std::snprintf(what, sizeof(what), "--lag 150 doubles into the Pings' round trip: best %.1f ms (270..330)",
                      r.res.best_rtt * 1000.0);
        expect(r.res.best_rtt > 0.27 && r.res.best_rtt < 0.33, what);
        expect(r.res.host_age_p90 > 0.13 && r.res.host_age_p90 < 0.30 && r.res.host_states >= h.seq * 85 / 100,
               "the host's States arrive about 150 ms old, and nearly all of them");
        h.core.stop(false);
    }
}

// --- bot --serve, with ClientCore as the game client ---

struct ServeRun {
    bot::ServeConfig cfg;
    bot::ServeResult res;
    std::atomic<uint16_t> port{0};
    std::atomic<bool> stop{false}, done{false};
    std::thread th;
    bool start() {
        cfg.port = 0;
        cfg.password = kTestPassword;
        cfg.port_out = &port;
        cfg.cancel = &stop;
        cfg.log = bot_log;
        th = std::thread([this] {
            res = bot::run_serve(cfg);
            done = true;
        });
        for (int i = 0; i < 3000 && port == 0 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return port != 0;
    }
    void finish() {
        stop = true;
        if (th.joinable()) th.join();
    }
    ~ServeRun() { finish(); }
};

// The game client's side: polls, keeps the Welcomes, PeerInfos and the host's States, and sends its own jet at 20 Hz
// of host time (straight and level from pos at heading h) while the clock is synced.
struct ServeClient {
    ClientCore core;
    CcRx rx;
    std::vector<WelcomeMsg> welcomes;
    std::vector<PeerInfoMsg> infos;
    std::vector<StateMsg> host;
    std::vector<double> host_wall;
    bool synced = false, hold = false, resumed = false, got_bye = false, ended = false;
    bool follow_join = true;  // move to a Welcome's join position (the game client's one-shot move)
    uint8_t bye_reason = 255;
    uint32_t seq = 0;
    double next_send = 0, pos[3] = {5000.0, 6000.0, 2500.0}, heading = 1.0, t_first = -1;
    size_t seen = 0;
    void step() {
        rx.pull(core);
        for (; seen < rx.ev.size(); ++seen) {
            const ClientEvent& e = rx.ev[seen];
            if (e.kind == ClientEvent::Welcome) {
                WelcomeMsg w{};
                if (decode(e.data, e.len, w) == Status::Ok) {
                    welcomes.push_back(w);
                    if (follow_join && welcome_has_join(w) && welcomes.size() > 1) {  // the two-step join
                        for (int i = 0; i < 3; ++i) pos[i] = w.spawn_pos[i];
                        heading = w.spawn_heading;
                        t_first = -1;
                    }
                }
            } else if (e.kind == ClientEvent::PeerInfo) {
                PeerInfoMsg p{};
                if (decode(e.data, e.len, p) == Status::Ok) infos.push_back(p);
            } else if (e.kind == ClientEvent::State) {
                StateMsg s{};
                JetFrame jf{};
                double ref = 0;
                if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::JetFrame)) {  // the bot's jet (v9)
                    if (core.clock_now(e.wall_rx, &ref) && decode(e.data, e.len, jf) == Status::Ok)
                        s = state_from_frame(jf, jf.seq, ref);
                    else
                        s.client_id = 0xffff;
                } else {
                    s.client_id = 0xffff;
                }
                if (s.client_id == 0) {
                    host.push_back(s);
                    host_wall.push_back(e.wall_rx);
                }
            } else if (e.kind == ClientEvent::Bye) {
                got_bye = true;
                bye_reason = cc_bye_reason(e);
            } else if (e.kind == ClientEvent::Disconnected) {
                ended = true;
            }
        }
        double t = 0;
        const bool now_synced = core.clock_now(ClientCore::wall_now(), &t);
        if (synced && !now_synced && !welcomes.empty() && !got_bye) hold = true;
        if (hold && now_synced) resumed = true;
        synced = now_synced;
        if (!synced || t < next_send) return;
        next_send = t + 0.05;
        if (t_first < 0) t_first = t;
        StateMsg s{};
        s.seq = ++seq;
        s.game_time = t;
        const double d = 200.0 * (t - t_first);
        s.pos[0] = pos[0] + d * std::sin(heading);
        s.pos[1] = pos[1] + d * std::cos(heading);
        s.pos[2] = pos[2];
        s.vel[0] = static_cast<float>(200.0 * std::sin(heading));
        s.vel[1] = static_cast<float>(200.0 * std::cos(heading));
        s.ang[1] = static_cast<float>(heading);
        cc_send(core, s);
    }
};

template <class F>
void serve_run_for(ServeClient& c, double seconds, F done) {
    for (const double until = ClientCore::wall_now() + seconds; ClientCore::wall_now() < until && !done();) {
        c.step();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void bot_serve_tests() {
    tprintf("bot --serve: the synthetic host, with ClientCore as the client\n");
    {  // a start position, and a 1 s pause 2 s after the jet starts
        ServeRun s;
        s.cfg.script = bot::Script::Orbit;
        s.cfg.has_start = true;
        s.cfg.start[0] = 1000.0;
        s.cfg.start[1] = 2000.0;
        s.cfg.start[2] = 3000.0;
        s.cfg.start_heading = 0.3;
        s.cfg.pause_at = 2.0;
        s.cfg.pause_for = 1.0;
        const std::wstring dir = make_temp_dir();
        s.cfg.record_dir = dir;
        if (!s.start()) return expect(false, "bot serve listening");
        ServeClient c;
        expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
        serve_run_for(c, 6.0, [] { return false; });
        s.finish();
        serve_run_for(c, 2.0, [&] { return c.ended; });
        c.core.stop(false);
        const bot::ServeResult& r = s.res;
        tprintf("    serve: code %d, %u client(s), %u Welcome(s), %u jet States sent, %u client States, %u paused steps; "
                    "client got %zu host States\n",
                    r.code, r.clients, r.welcomes, r.jet_states, r.client_states, r.paused_steps, c.host.size());
        expect(r.code == 0 && r.clients == 1 && r.welcomes == 1, "one client, one Welcome");
        bool join_ok = c.welcomes.size() == 1 && c.welcomes[0].client_id == 1 && welcome_has_join(c.welcomes[0]);
        if (join_ok) {
            const WelcomeMsg& w = c.welcomes[0];
            const double v = std::sqrt(w.spawn_vel[0] * w.spawn_vel[0] + w.spawn_vel[1] * w.spawn_vel[1]);
            join_ok = std::fabs(v - bot::kSpeed) < 1.0 && fh_dist(w.spawn_pos, s.cfg.start) < 3000.0 &&
                      std::fabs(w.spawn_pos[2] - 3000.0) < 1.0;
        }
        expect(join_ok, "the Welcome v2 carries a join position on the jet's wing (its speed, its altitude)");
        bool info_ok = false;
        for (const PeerInfoMsg& p : c.infos) info_ok = info_ok || (p.id == 0 && !std::strcmp(p.callsign, "BOTHOST"));
        expect(info_ok, "the client hears of the host (PeerInfo 0, BOTHOST)");
        // Rate in host time (the pause freezes it), robust to the test thread's scheduling.
        double gap_wall = 0, gap_game = 1e9;
        for (size_t i = 1; i < c.host.size(); ++i) {
            const double gw = c.host_wall[i] - c.host_wall[i - 1];
            if (gw > gap_wall) {
                gap_wall = gw;
                gap_game = c.host[i].game_time - c.host[i - 1].game_time;
            }
        }
        const double span = c.host.size() > 1 ? c.host.back().game_time - c.host.front().game_time : 0.0;
        const double hz = span > 0 ? (static_cast<double>(c.host.size()) - 1.0) / span : 0.0;
        char what[320];
        std::snprintf(what, sizeof(what), "id 0 States at 20 Hz of host time (%.2f Hz), %zu of %u sent", hz, c.host.size(),
                      r.jet_states);
        expect(hz > 18.5 && hz < 21.0 && c.host.size() >= r.jet_states * 9 / 10 && c.host.size() > 40, what);
        std::snprintf(what, sizeof(what), "the pause: no States for %.2f s of wall time while host time moved %.3f s; the "
                      "client's clock held and resumed", gap_wall, gap_game);
        // Across the pause host time moves one send period (0.05 s) plus the steps around its edges; a lost unreliable
        // State and timer wake-ups on a loaded PC (15.6 ms ticks) add a period or two, and runs reached 0.152 s. Had
        // host time not frozen, it would have moved with the wall (over 0.8 s): 0.3 s keeps a wide margin to that.
        expect(gap_wall > 0.8 && gap_game < 0.3 && c.hold && c.resumed && r.paused_steps > 30, what);
        expect(r.client_states > 20, "the synthetic host received the client's States");
        expect(c.got_bye && c.bye_reason == 3 && c.ended, "the end of serving: Bye 3, then the disconnect");
        const std::wstring file = dir + L"\\botserve_001.lzst";
        const std::vector<uint8_t> bytes = read_file(file);
        StreamReader rd(bytes.data(), bytes.size());
        StreamHeader hd{};
        uint32_t kinds[16] = {};
        bool shown_ok = true;
        double max_age = 0, max_dz = 0, min_age = 1e9;
        unsigned bad_len = 0, bad_id = 0;
        StreamRecord rec;
        bool session_first = false;
        if (rd.read_header(hd) == StreamStatus::Ok) {
            while (rd.next(rec) == StreamStatus::Ok) {
                if (kinds[8] == 0 && rec.kind == static_cast<uint8_t>(StreamKind::SessionInfo) &&
                    rec.payload_len == sizeof(SessionInfoPayload) && std::accumulate(kinds, kinds + 16, 0u) == 0) {
                    SessionInfoPayload si{};
                    std::memcpy(&si, rec.payload, sizeof(si));
                    session_first = si.role == static_cast<uint8_t>(SessionRole::BotServe) && si.own_id == 0 &&
                                    std::strcmp(si.callsign, "BOTHOST") == 0;
                }
                if (rec.kind < 16) ++kinds[rec.kind];
                if (rec.kind == static_cast<uint8_t>(StreamKind::RemoteShown)) {
                    RemoteShownPayload sp{};
                    bad_len += rec.payload_len == sizeof(sp) ? 0 : 1;
                    if (rec.payload_len == sizeof(sp)) std::memcpy(&sp, rec.payload, sizeof(sp));
                    bad_id += sp.id == 1 ? 0 : 1;
                    min_age = (std::min)(min_age, static_cast<double>(sp.age));
                    max_age = (std::max)(max_age, static_cast<double>(sp.age));
                    max_dz = (std::max)(max_dz, std::fabs(sp.pos[2] - 2500.0));
                }
            }
        }
        std::snprintf(what, sizeof(what), "--record: botserve_001.lzst with %u HostState, %u StateReceived, %u RemoteShown, "
                      "%u WelcomeSent, %u ClientJoined, %u ClientLeft; RemoteShown age %.3f..%.2f s, %.2f m off the client's "
                      "altitude, %u bad sizes, %u bad ids", kinds[2], kinds[1], kinds[9], kinds[3], kinds[5], kinds[6], min_age,
                      max_age, max_dz, bad_len, bad_id);
        // Ages: on loopback a few ms, but up to about half a second after the pause (the client resumes on a Pong).
        // Ages below 0: the client's clock leads by a millisecond or so on loopback, and it notices the pause only from
        // the Pongs (a few hundred ms), stamping its States ahead of the frozen host time until then.
        shown_ok = bad_len == 0 && bad_id == 0 && min_age > -0.5 && max_age < 1.0 && max_dz < 1.0;
        expect(kinds[2] > 150 && kinds[1] > 20 && kinds[9] > 10 && kinds[3] == 1 && kinds[5] == 1 && kinds[6] == 1 && shown_ok,
               what);
        expect(session_first && kinds[8] == 1, "--record: SessionInfo (bot serve, id 0, BOTHOST) is the first record");
        expect(kinds[7] > 0 && kinds[7] <= r.jet_states && kinds[7] + 2 >= r.jet_states,
               "--record: LocalState holds each State the jet sent");
        {  // the report on the file itself: what the bot showed of the client against the States it received
            LazyWorks::SF2Patch::acmi::Report rep;
            LazyWorks::SF2Patch::acmi::ReportOptions ro;
            const bool ok = LazyWorks::SF2Patch::acmi::make_report(bytes.data(), bytes.size(), bytes.data(), bytes.size(), ro, rep);
            expect(ok && rep.id == 1 && rep.compared > 10 && rep.truth_source.rfind("StateReceived", 0) == 0,
                   "--record: the report compares the shown client with its received States");
        }
        DeleteFileW(file.c_str());
        RemoveDirectoryW(dir.c_str());
    }
    {  // no start position: the jet starts 2 km ahead of the client's first State, and a second Welcome joins it
        ServeRun s;
        s.cfg.script = bot::Script::Straight;
        if (!s.start()) return expect(false, "bot serve listening");
        ServeClient c;
        expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
        const double p0[3] = {c.pos[0], c.pos[1], c.pos[2]}, h = c.heading;
        serve_run_for(c, 5.0, [&] { return c.welcomes.size() >= 2 && c.host.size() >= 20; });
        serve_run_for(c, 2.5, [] { return false; });  // the client is on the wing now: no more Welcomes
        s.finish();
        c.core.stop(false);
        const bot::ServeResult& r = s.res;
        expect(!c.welcomes.empty() && !welcome_has_join(c.welcomes[0]), "the first Welcome has no join position");
        // 2 km ahead of the client's first State the serve accepted: along its track (each State is 10 m on).
        const double dj[3] = {r.jet_start[0] - p0[0], r.jet_start[1] - p0[1], r.jet_start[2] - p0[2]};
        const double along = dj[0] * std::sin(h) + dj[1] * std::cos(h), across = dj[0] * std::cos(h) - dj[1] * std::sin(h);
        char what[220];
        std::snprintf(what, sizeof(what), "the jet starts 2 km ahead of the client's first State: %.1f m ahead, %.2f m "
                      "across, heading %.4f", along, across, r.jet_start_heading);
        // The serve reads the client's JetFrame: its altitude to 1/256 m, its heading to 2 pi / 65536.
        expect(r.jet_started && along >= 1999.0 && along < 2101.0 && std::fabs(across) < 1.0 && std::fabs(dj[2]) < 0.01 &&
                   std::fabs(r.jet_start_heading - h) < 1e-3,
               what);
        bool second = c.welcomes.size() == 2 && welcome_has_join(c.welcomes[1]);
        double off = 1e9;
        if (second) {
            const WelcomeMsg& w = c.welcomes[1];
            const double d = bot::kSpeed * (w.host_game_time - r.jet_start_time);
            const double jet[3] = {r.jet_start[0] + d * std::sin(h), r.jet_start[1] + d * std::cos(h), r.jet_start[2]};
            double j[3];
            join_position(jet, h, 0, j);
            off = fh_dist(w.spawn_pos, j);
        }
        std::snprintf(what, sizeof(what), "a second Welcome puts the client on the jet's wing (%.3f m from the join position)",
                      off);
        expect(second && off < 1.0, what);
        std::snprintf(what, sizeof(what), "the client moved there: the serve saw it on the wing and sent no more (%zu "
                      "Welcomes)", c.welcomes.size());
        expect(r.join_confirmed && !r.join_gave_up && c.welcomes.size() == 2, what);
        int infos0 = 0;
        for (const PeerInfoMsg& p : c.infos) infos0 += p.id == 0 ? 1 : 0;
        expect(infos0 == 2 && c.host.size() >= 20, "PeerInfo 0 again after the second Welcome, and the jet's States arrive");
    }
    {  // a client that does not move (or never got the join Welcome): it is re-sent about once a second
        ServeRun s;
        s.cfg.script = bot::Script::Straight;
        if (!s.start()) return expect(false, "bot serve listening");
        ServeClient c;
        c.follow_join = false;
        expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
        serve_run_for(c, 8.0, [&] { return c.welcomes.size() >= 4; });
        s.finish();
        c.core.stop(false);
        bool joins = c.welcomes.size() >= 4;
        for (size_t i = 1; i < c.welcomes.size(); ++i) joins = joins && welcome_has_join(c.welcomes[i]);
        char what[160];
        std::snprintf(what, sizeof(what), "the join Welcome is re-sent while the client stays away (%zu Welcomes, none "
                      "dropped by the client's 1 s guard)", c.welcomes.size());
        expect(joins && !s.res.join_confirmed && s.res.welcomes == c.welcomes.size(), what);
    }
}

void bot_two_player_tests() {
    bot_formation_logic_tests();
    bot_host_traffic_tests();
    bot_relay_tests();
    host_batches_one_datagram_per_client_per_tick();
    bot_formation_tests();
    bot_serve_tests();
}

void remote_avatar_tests() {
    using namespace LazyWorks::SF2Patch::hooks;
    using avatar_logic::flight_base;
    using avatar_logic::flight_member_no;
    using avatar_logic::same_type;
    tprintf("remote avatar picker\n");
    const auto F = AircraftSide::Friendly, E = AircraftSide::Enemy, U = AircraftSide::Unknown;

    size_t bl = 0;
    int lead = 0;
    expect(flight_base(L"DENVER 11", &bl, &lead) == 6 && lead == 11, "flight: \"DENVER 11\" is flight DENVER, lead 11");
    expect(flight_base(L"GUNSLINGER", &bl, &lead) == 10 && lead == -1, "flight: a bare callsign has no lead number");
    expect(flight_base(L"VF 123456", &bl, &lead) == 9 && lead == -1, "flight: a long number is part of the name");
    expect(flight_base(nullptr, &bl, &lead) == 0 && flight_base(L"12", &bl, &lead) == 0, "flight: null or digits only: none");
    expect(flight_member_no(L"DENVER 12", L"DENVER", 6) == 12 && flight_member_no(L"denver  3", L"DENVER", 6) == 3,
           "member: the callsign plus a number, any case and spacing");
    expect(flight_member_no(L"DENVERX 12", L"DENVER", 6) == -1 && flight_member_no(L"DENVER", L"DENVER", 6) == -1 &&
               flight_member_no(L"DENVER 12A", L"DENVER", 6) == -1 && flight_member_no(L"DEN 12", L"DENVER", 6) == -1 &&
               flight_member_no(nullptr, L"DENVER", 6) == -1,
           "member: another name, no number or a suffix is not a member");
    expect(same_type("F-105D", "f-105d") && !same_type("F-105D", "F-105") && !same_type("", "") &&
               !same_type(nullptr, "F-4E"),
           "type: case-insensitive, exact, never empty");

    // The live R2 case: the player DENVER 11, wingmen 12-14 just after it, plus other aircraft nearer than #2.
    const AvatarCandidate flight[] = {
        {L"DENVER 11", "F-105D", 10, F, true, false, 0},
        {L"DENVER 12", "F-105D", 11, F, false, false, 55},
        {L"DENVER 13", "F-105D", 12, F, false, false, 40},
        {L"DENVER 14", "F-105D", 13, F, false, false, 70},
        {L"COLT 21", "F-105D", 20, F, false, false, 30},
        {L"MIG 31", "MiG-21F", 30, E, false, false, 10},
    };
    constexpr size_t nf = sizeof(flight) / sizeof(flight[0]);
    AvatarRank r;
    size_t i = pick_avatar(flight, nf, "F-105D", &r);
    expect(i == 1 && r.tier == AvatarTier::Wingman && r.flight_no == 12,
           "pick: my #2 (DENVER 12), before a nearer #3, a nearer other flight and a nearer enemy");
    AvatarCandidate f2[nf];
    std::memcpy(f2, flight, sizeof(flight));
    f2[1].taken = true;
    i = pick_avatar(f2, nf, "F-105D", &r);
    expect(i == 2 && r.tier == AvatarTier::Wingman && r.flight_no == 13, "pick: #2 taken -> #3");
    f2[2].taken = f2[3].taken = true;
    i = pick_avatar(f2, nf, "f-105d", &r);
    expect(i == 4 && r.tier == AvatarTier::SameType, "pick: the whole flight taken -> friendly of the same type");
    f2[4].taken = true;
    i = pick_avatar(f2, nf, "F-105D", &r);
    expect(i == nf && r.tier == AvatarTier::None, "pick: no friendly left -> none (never an enemy, even the nearest)");
    f2[5].taken = true;
    expect(pick_avatar(f2, nf, "F-105D", &r) == nf && r.tier == AvatarTier::None, "pick: all taken -> none, never the player");

    // The remote flies another type: the player's own flight still comes first, in slot order.
    i = pick_avatar(flight, nf, "F-4E", &r);
    expect(i == 1 && r.tier == AvatarTier::Wingman && r.flight_no == 12, "pick: other type -> my #2 still (flight first)");
    i = pick_avatar(flight, nf, nullptr, &r);
    expect(i == 1 && r.tier == AvatarTier::Wingman, "pick: unknown wanted type -> my #2");
    // A dead #2 (not in the live list) gives #3.
    {
        const AvatarCandidate no2[] = {flight[0], flight[2], flight[3], flight[4], flight[5]};
        i = pick_avatar(no2, 5, "F-105D", &r);
        expect(i == 1 && r.flight_no == 13, "pick: #2 dead -> #3");
    }

    // Mixed types inside the flight, and a lead number that is not 1.
    const AvatarCandidate mixed[] = {
        {L"Enfield 21", "F-4E", 1, F, true, false, 0},
        {L"ENFIELD 22", "F-4C", 2, F, false, false, 20},
        {L"ENFIELD 23", "F-4E", 3, F, false, false, 90},
        {L"RAVEN 11", "F-4E", 4, F, false, false, 15},
    };
    i = pick_avatar(mixed, 4, "F-4E", &r);
    expect(i == 1 && r.tier == AvatarTier::Wingman && r.flight_no == 22,
           "pick: slot order: #2 of another type before #3 of the wanted type");
    i = pick_avatar(mixed, 4, "F-4C", &r);
    expect(i == 1 && r.tier == AvatarTier::Wingman && r.flight_no == 22, "pick: #2 of the wanted type");

    // No player in the list (it was destroyed) and sides unknown (masks not read): not known to be friendly, so none.
    const AvatarCandidate bare[] = {
        {L"A 1", "", 5, U, false, false, 300},
        {L"B 1", nullptr, 6, U, false, false, 100},
        {L"C 1", "F-4E", 7, U, false, true, 10},
        {L"D 1", "F-4E", 8, U, false, false, std::numeric_limits<double>::quiet_NaN()},
    };
    i = pick_avatar(bare, 4, "F-4E", &r);
    expect(i == 4 && r.tier == AvatarTier::None, "pick: unknown sides -> none (only friendly aircraft are taken)");
    AvatarCandidate bare_f[4];
    std::memcpy(bare_f, bare, sizeof(bare));
    for (AvatarCandidate& b : bare_f) b.side = F;
    i = pick_avatar(bare_f, 4, "F-4E", &r);
    expect(i == 1 && r.tier == AvatarTier::Friendly, "pick: no player, friendly -> the nearest free one, never a taken one");
    const AvatarCandidate tie[] = {
        {L"P", "X", 1, F, true, false, 0},
        {L"Q", "X", 9, F, false, false, 50},
        {L"R", "X", 3, F, false, false, 50},
    };
    expect(pick_avatar(tie, 3, "X", &r) == 2, "pick: equal distance -> the one constructed first");
    expect(pick_avatar(tie, 1, "X", &r) == 1 && pick_avatar(nullptr, 0, "X", &r) == 0,
           "pick: only the player, or empty -> none");

    // The incremental picker gives the same answer whatever the order of the list.
    {
        size_t order[nf];
        for (size_t k = 0; k < nf; ++k) order[k] = k;
        bool same = true;
        int perms = 0;
        do {
            AvatarPicker p(L"DENVER 11", "F-105D");
            for (size_t k = 0; k < nf; ++k) p.offer(order[k], flight[order[k]]);
            same = same && p.found() && p.index() == 1;
            ++perms;
        } while (std::next_permutation(order, order + nf));
        expect(same && perms == 720, "pick: the choice does not depend on the list order (720 orders)");
    }

    // A second flight with the same callsign (DENVER 21-24) is not the player's flight.
    {
        const AvatarCandidate two[] = {
            {L"DENVER 11", "F-105D", 1, F, true, false, 0},
            {L"DENVER 12", "F-105D", 2, F, false, true, 50},
            {L"DENVER 21", "F-105D", 5, F, false, false, 900},
            {L"DENVER 22", "F-105D", 6, F, false, false, 800},
            {L"COLT 11", "F-105D", 9, F, false, false, 400},
        };
        i = pick_avatar(two, 5, "F-105D", &r);
        expect(i == 4 && r.tier == AvatarTier::SameType && r.flight_no == -1,
               "pick: another flight of the same callsign is not a wingman (nearest same type instead)");
        AvatarCandidate t2[5];
        std::memcpy(t2, two, sizeof(two));
        t2[1].taken = false;
        expect(pick_avatar(t2, 5, "F-105D", &r) == 1 && r.tier == AvatarTier::Wingman, "pick: the lead's own tens digit is its flight");
    }
    // A bare player name: x1 is probably the lead's own slot, so x2 comes first, and x1 still before other flights.
    {
        const AvatarCandidate bare_lead[] = {
            {L"GUNSLINGER", "F-100D", 1, F, true, false, 0},
            {L"GUNSLINGER 11", "F-100D", 2, F, false, false, 20},
            {L"GUNSLINGER 12", "F-100D", 3, F, false, false, 60},
            {L"GUNSLINGER 13", "F-100D", 4, F, false, false, 40},
            {L"SABRE 12", "F-100D", 5, F, false, false, 10},
        };
        i = pick_avatar(bare_lead, 5, "F-100D", &r);
        expect(i == 2 && r.tier == AvatarTier::Wingman && r.flight_no == 12, "pick: bare name -> x2 before the x1 slot");
        AvatarCandidate b2[5];
        std::memcpy(b2, bare_lead, sizeof(bare_lead));
        b2[2].taken = b2[3].taken = true;
        i = pick_avatar(b2, 5, "F-100D", &r);
        expect(i == 1 && r.tier == AvatarTier::Wingman && r.flight_no == 11,
               "pick: bare name, x2 and x3 taken -> the x1 member, before a nearer other flight");
    }
    // The LiveAircraft -> candidate mapping (as take_cb uses it), on a synthetic list.
    {
        struct FakeLive {
            void* obj;
            const wchar_t* name;
            unsigned long long seq;
            bool is_player;
            AircraftSide side;
            unsigned long long created_ms;
            const char* type_name;
        };
        int o1 = 0, o2 = 0;
        const FakeLive la{&o1, L"DENVER 12", 7, false, F, 0, "F-105D"};
        const FakeLive lb{&o2, nullptr, 8, false, U, 0, nullptr};
        const double pos[3] = {30, 40, 0}, ref[3] = {0, 0, 0};
        const AvatarHandle held[2] = {{&o1, 99, 1}, {&o2, 8, 1}};  // o1 at another seq (reused address), o2 itself
        const AvatarCandidate ca = avatar_candidate(la, pos, ref, held, 2);
        const AvatarCandidate cb = avatar_candidate(lb, pos, ref, held, 2);
        expect(!ca.taken && cb.taken && std::fabs(ca.dist - 50.0) < 1e-9 && ca.seq == 7 && ca.side == F &&
                   std::wcscmp(ca.name, L"DENVER 12") == 0 && std::strcmp(ca.type_name, "F-105D") == 0,
               "candidate: fields copied, taken by pointer and seq (a reused address is not taken), distance");
        // Within 20 km of the placement first, whatever the tier: a far wingman loses to a near friendly of any type.
        const AvatarCandidate far_wing[] = {
            {L"DENVER 11", "F-105D", 1, F, true, false, 0},
            {L"DENVER 12", "F-105D", 2, F, false, false, 30000},
            {L"COLT 21", "F-4E", 3, F, false, false, 19000},
            {L"MIG 31", "MiG-21F", 4, E, false, false, 25000},
        };
        AvatarRank fr;
        expect(pick_avatar(far_wing, 4, "F-105D", &fr) == 1 && fr.tier == AvatarTier::Wingman,
               "pick: flight slot order: my #2 30 km away beats a nearer friendly of another flight");
        {
            AvatarCandidate fw1[4];
            std::memcpy(fw1, far_wing, sizeof(far_wing));
            fw1[1].taken = true;
            expect(pick_avatar(fw1, 4, "F-105D", &fr) == 2 && fr.nearby && fr.tier == AvatarTier::Friendly,
                   "pick: no free plane in the flight -> fallback: the near friendly (never the enemy)");
        }
        AvatarCandidate fw2[4];
        std::memcpy(fw2, far_wing, sizeof(far_wing));
        fw2[2].dist = 21000;
        expect(pick_avatar(fw2, 4, "F-105D", &fr) == 1 && !fr.nearby && fr.tier == AvatarTier::Wingman,
               "pick: nothing within 20 km -> the best tier among the far ones (my #2), marked not nearby");
        fw2[3].dist = 100;
        expect(pick_avatar(fw2, 4, "F-105D", &fr) == 1 && !fr.nearby && fr.tier == AvatarTier::Wingman,
               "pick: an enemy 100 m away is never taken; the far wingman is");
        fw2[1].taken = true;
        fw2[2].dist = 20000;
        expect(pick_avatar(fw2, 4, "F-105D", &fr) == 2 && fr.nearby && fr.tier == AvatarTier::Friendly,
               "pick: fallback: a friendly at exactly 20 km is near");
        fw2[2].taken = true;
        expect(pick_avatar(fw2, 4, "F-105D", &fr) == 4 && fr.tier == AvatarTier::None,
               "pick: only an enemy left -> no avatar");

        AvatarPicker pk(nullptr, "F-105D");
        expect(!pk.offer(0, cb) && pk.offer(1, ca) && pk.best().tier == AvatarTier::SameType,
               "candidate: null name and type are safe; no player -> no flight, friendly same type");
        char buf[8];
        avatar_logic::to_ascii(buf, sizeof(buf), L"A\u00e9B\x01" L"CDEFGH");
        char nb[4];
        avatar_logic::to_ascii(nb, sizeof(nb), static_cast<const char*>(nullptr));
        expect(std::strcmp(buf, "A?B?CDE") == 0 && nb[0] == 0, "to_ascii: '?' for non-printable, truncated, null safe");
    }

    tprintf("frame order check\n");
    {
        // The player first in every frame: 60 Hz frames of [player, avatar, 3 AI] 0.1 ms apart.
        FrameOrderCheck c;
        int fires = 0;
        for (int fr = 0; fr < 400; ++fr) {
            const double t0 = fr * 16.7;
            if (c.step(t0, true, false)) ++fires;
            if (c.step(t0 + 0.1, false, true)) ++fires;
            for (int k = 0; k < 3; ++k)
                if (c.step(t0 + 0.2 + 0.1 * k, false, false)) ++fires;
        }
        expect(fires == 1 && c.done() && c.frames() == FrameOrderCheck::kFrames &&
                   c.player_first() == FrameOrderCheck::kFrames && !c.avatar_first(),
               "frame order: the player first -> one verdict, no shift");
    }
    {
        // The avatar before the player, with two sub-steps a frame: the avatar is first in every frame.
        FrameOrderCheck c;
        for (int fr = 0; fr < 400 && !c.done(); ++fr) {
            const double t0 = fr * 33.3;
            for (int sub = 0; sub < 2; ++sub) {
                c.step(t0 + sub * 0.5, false, true);
                c.step(t0 + sub * 0.5 + 0.1, true, false);
            }
        }
        expect(c.done() && c.player_first() == 0 && c.avatar_first(), "frame order: the avatar first -> shift");
    }
    {
        // Frames with no avatar step (no client yet) do not count, and nothing is decided early.
        FrameOrderCheck c;
        for (int fr = 0; fr < 1000; ++fr) c.step(fr * 16.7, true, false);
        expect(!c.done() && c.frames() == 0 && !c.avatar_first(), "frame order: no avatar steps -> no frames, no verdict");
        c.reset();
        expect(!c.done() && c.frames() == 0, "frame order: reset");
    }
}

void client_logic_tests() {
    namespace cl = LazyWorks::SF2Patch::net::client_logic;
    namespace rm = LazyWorks::SF2Patch::hooks::replay_math;
    using cl::JoinAction;
    tprintf("client logic\n");

    {
        const double up[3] = {0, 0, 1000}, low[3] = {0, 0, 400};
        const float fast[3] = {0, 200, 0}, slow[3] = {30, 30, 0};
        expect(cl::airborne(up, fast) && !cl::airborne(low, fast) && !cl::airborne(up, slow),
               "airborne: above 500 m and faster than 50 m/s");
        expect(cl::connect_due(true, true, false, 10.0, 10.0) && !cl::connect_due(false, true, false, 10, 0) &&
                   !cl::connect_due(true, false, false, 10, 0) && !cl::connect_due(true, true, true, 10, 0) &&
                   !cl::connect_due(true, true, false, 9.9, 10.0),
               "connect: player known, no core, not blocked, retry time reached; airborne not needed");
        expect(cl::wait_reason(true, true, false) && cl::wait_reason(true, false, true) &&
                   !cl::wait_reason(true, false, false) &&
                   std::string(cl::wait_reason(false, true, true)) == "player not known yet",
               "connect: the waiting reason names what holds it back");
    }
    {
        expect(cl::join_action(false, true, true, false, 5000) == JoinAction::NoJoin,
               "join: a Welcome without a join position never moves");
        expect(cl::join_action(true, false, true, false, 5000) == JoinAction::Off, "join: LAZYSF2_NET_JOIN=none");
        expect(cl::join_action(true, true, true, false, 49) == JoinAction::Close &&
                   cl::join_action(true, true, true, false, 51) == JoinAction::Move,
               "join: moves only when more than 50 m away");
        expect(cl::join_action(true, true, false, false, 2000) == JoinAction::NotAirborne, "join: not when not airborne");
        expect(cl::join_action(true, true, true, true, 2999) == JoinAction::AlreadyJoined &&
                   cl::join_action(true, true, true, true, 3001) == JoinAction::Move,
               "join: after a move, again only when the join position is over 3 km away");
        // The bot's two-step join: a first Welcome without a position, the join 2 km off, then up to 8 re-sent joins
        // while the pilot flies on the wing (within a few hundred metres): exactly one move.
        int moves = 0;
        bool moved = false;
        if (cl::join_action(false, true, true, moved, 0) == JoinAction::Move) ++moves;
        if (cl::join_action(true, true, true, moved, 2000) == JoinAction::Move) {
            ++moves;
            moved = true;
        }
        for (int k = 0; k < 8; ++k)
            if (cl::join_action(true, true, true, moved, 20.0 + 50.0 * k) == JoinAction::Move) ++moves;
        expect(moves == 1, "join: one move for a two-step join with 8 re-Welcomes");
    }
    {
        WelcomeMsg w{};
        w.spawn_pos[0] = 1000;
        w.spawn_pos[1] = 2000;
        w.spawn_pos[2] = 3000;
        w.spawn_vel[1] = 200;
        w.host_game_time = 50;
        double t[3];
        cl::join_target(w, 50.15, t);
        const bool on = std::fabs(t[1] - 2030) < 1e-6 && t[0] == 1000 && t[2] == 3000;
        cl::join_target(w, 49.0, t);
        const bool back = t[1] == 2000;
        cl::join_target(w, 60.0, t);
        expect(on && back && std::fabs(t[1] - 2400) < 1e-6,
               "join target: carried on with the join velocity, never backwards, at most 2 s");
    }
    {
        WelcomeMsg w{};
        w.spawn_pos[1] = 2000;
        w.spawn_vel[1] = 200;
        w.spawn_vel[2] = 20;
        w.spawn_heading = 0.5f;
        w.host_game_time = 50;
        const cl::JoinPose a = cl::join_pose(w, nullptr, 50.5);
        const bool wel = !a.from_state && a.vel[1] == 200 && a.vel[2] == 20 && std::fabs(a.pos[1] - 2100) < 1e-6 &&
                         a.ang[1] == 0.5f && a.ang[2] == 0 && std::fabs(a.ang[0] - std::atan2(20.0, 200.0)) < 1e-6;
        StateMsg st{};
        st.game_time = 51;
        st.pos[0] = 10;
        st.vel[0] = 100;
        st.vel[2] = -5;
        st.ang[0] = 0.1f;
        st.ang[1] = 1.0f;
        st.ang[2] = 0.3f;
        const cl::JoinPose b = cl::join_pose(w, &st, 51.5);
        const bool sta = b.from_state && std::fabs(b.pos[0] - 60) < 1e-6 && b.vel[0] == 100 && b.vel[2] == -5 &&
                         b.ang[0] == 0.1f && b.ang[1] == 1.0f && b.ang[2] == 0.3f;
        st.game_time = 49;  // older than the Welcome: the Welcome wins
        const cl::JoinPose c = cl::join_pose(w, &st, 50.5);
        expect(wel && sta && !c.from_state && c.vel[1] == 200,
               "join pose: the Welcome's velocity and climb, or a newer State's velocity, angles and carried position");
    }
    {
        float v[3] = {0, 100, 7};
        cl::turn_heading(v, rm::kPi / 2);
        const bool east = std::fabs(v[0] - 100) < 1e-3 && std::fabs(v[1]) < 1e-3 && v[2] == 7;
        float u[3] = {3, 4, 0};
        cl::turn_heading(u, 1.234);
        const double h0 = std::atan2(3.0, 4.0), h1 = std::atan2(double(u[0]), double(u[1]));
        expect(east && std::fabs(std::hypot(u[0], u[1]) - 5) < 1e-4 && std::fabs(rm::wrap_pi(h1 - h0 - 1.234)) < 1e-5,
               "turn_heading: heading grows by the angle (north turned 90 deg points east), length and z kept");
        expect(std::fabs(cl::heading_like(4.0f, -1.0) - (2 * rm::kPi - 1.0)) < 1e-5 &&
                   std::fabs(cl::heading_like(1.0f, 4.0) - (4.0 - 2 * rm::kPi)) < 1e-5 &&
                   std::fabs(cl::heading_like(4.0f, 1.0) - 1.0) < 1e-6,
               "heading_like: keeps the convention of the original value ([0, 2pi) or (-pi, pi])");
    }
    {
        char h[64];
        uint16_t port = 0;
        expect(cl::parse_connect_spec("127.0.0.1:7777", h, sizeof(h), &port) && std::strcmp(h, "127.0.0.1") == 0 &&
                   port == 7777,
               "connect spec: numeric address and port");
        expect(cl::parse_connect_spec("pc-2.tail-net.ts.net:1", h, sizeof(h), &port) &&
                   std::strcmp(h, "pc-2.tail-net.ts.net") == 0 && port == 1,
               "connect spec: a name");
        char tiny[4];
        expect(!cl::parse_connect_spec(":7777", h, sizeof(h), &port) && !cl::parse_connect_spec("1.2.3.4", h, sizeof(h), &port) &&
                   !cl::parse_connect_spec("a:0", h, sizeof(h), &port) && !cl::parse_connect_spec("a:65536", h, sizeof(h), &port) &&
                   !cl::parse_connect_spec("a b:7", h, sizeof(h), &port) && !cl::parse_connect_spec("a:7x", h, sizeof(h), &port) &&
                   !cl::parse_connect_spec("a:", h, sizeof(h), &port) &&
                   !cl::parse_connect_spec("abcd:7", tiny, sizeof(tiny), &port) &&
                   !cl::parse_connect_spec(nullptr, h, sizeof(h), &port),
               "connect spec: no host, no port, port 0 or over 65535, bad characters, too long, null");
    }
    {
        // The send schedule: 20 Hz of host time from 60 Hz steps, nothing while held, no burst after the hold.
        expect(cl::may_send(true, true, false) && !cl::may_send(false, true, false) && !cl::may_send(true, false, false) &&
                   !cl::may_send(true, true, true),
               "send: welcomed, a Pong, and no hold");
        SendTicker tick;
        int sent = 0, after = 0;
        double t = 100.0;
        for (int i = 0; i < 600; ++i, t += 1.0 / 60.0)
            if (cl::may_send(true, true, false) && tick.due(t)) ++sent;
        for (int i = 0; i < 120; ++i)  // the host's clock is held: nothing is asked
            if (cl::may_send(true, true, true) && tick.due(t)) ++sent;
        t += 2.0;  // the hold ended with a reset: host time stepped on
        for (int i = 0; i < 6; ++i, t += 1.0 / 60.0)
            if (cl::may_send(true, true, false) && tick.due(t)) ++after;
        expect(sent >= 199 && sent <= 201 && after == 2, "send: 200 States in 10 s at 60 Hz steps; none held; no burst after");
    }
    {
        // ClockWatch on a driven ClockSync: synced at the first Pong, hold on a freeze, reset and synced on resume,
        // a re-Welcome is a re-seed (left to the Welcome's line), the wait for its first Pong is no hold, and an
        // offset jump is a plain reset.
        ClockSync c;
        HostClock hc;
        cl::ClockWatch wch;
        auto upd = [&](double wall) {
            hc.read(wall, c);
            return wch.update(c, hc, wall);
        };
        c.on_welcome(0.0, 100.0, 0.01);
        const unsigned e0 = upd(0.01);
        double w = 0.25;
        c.on_pong(w - 0.01, w + 0.01, 100.0 + w);
        const unsigned e1 = upd(w + 0.02);
        unsigned quiet = 0;
        for (int i = 0; i < 8; ++i) {
            w += 0.25;
            c.on_pong(w - 0.01, w + 0.01, 100.0 + w);
            quiet |= upd(w + 0.02);
        }
        const double frozen_at = 100.0 + w;
        unsigned hold = 0;
        for (int i = 0; i < 4; ++i) {
            w += 0.25;
            c.on_pong(w - 0.01, w + 0.01, frozen_at);
            hold |= upd(w + 0.02);
        }
        const bool held = wch.held();
        w += 0.25;
        c.on_pong(w - 0.01, w + 0.01, frozen_at + 0.25);
        const unsigned resume = upd(w + 0.02);
        w += 1.0;
        c.on_welcome(w, frozen_at + 2.0, 0.01);
        const unsigned rewelcome = upd(w + 0.01);
        w += 0.25;
        c.on_pong(w - 0.01, w + 0.01, frozen_at + 2.25);
        const unsigned after_pong = upd(w + 0.02);
        w += 0.25;
        c.on_pong(w - 0.01, w + 0.01, frozen_at + 2.5 + 1.0);  // the host's clock jumped a second
        const unsigned jump = upd(w + 0.02);
        unsigned stale = 0;
        for (int i = 1; i <= 16; ++i) stale |= upd(w + 0.02 + 0.25 * i);  // 4 s without a Pong
        expect(e0 == 0 && e1 == cl::ClockWatch::kSynced && quiet == 0, "clock watch: synced once at the first Pong");
        expect(hold == cl::ClockWatch::kHold && held, "clock watch: a freeze is one hold");
        expect(resume == (cl::ClockWatch::kReset | cl::ClockWatch::kSynced), "clock watch: the resume resets and syncs");
        expect(rewelcome == (cl::ClockWatch::kReset | cl::ClockWatch::kReseed) && after_pong == 0,
               "clock watch: a re-Welcome is a re-seed; its first Pong is no new sync and the wait is no hold");
        expect(jump == cl::ClockWatch::kReset, "clock watch: an offset jump is a reset, not a re-seed");
        expect(stale == cl::ClockWatch::kHold, "clock watch: no Pong for 3 s is a hold");
    }
    {
        // A host that refuses before the Welcome: the client says each reason once, until cleared.
        cl::RefusalOnce once;
        int said = 0;
        for (int k = 0; k < 20; ++k) said += once.first(2) ? 1 : 0;
        const bool other = once.first(1) && !once.first(1);
        once.clear();
        expect(said == 1 && other && once.first(2), "refusal once: each reason logged once until a Welcome or new player");
        expect(std::strstr(bye_reason_name(2), "no free friendly") && std::strstr(bye_reason_name(1), "busy") &&
                   std::strcmp(bye_reason_name(200), "unknown reason") == 0,
               "bye_reason_name: reasons in words, any number safe");
    }
    {
        // The host's refusal lines: once a minute per key, with the count of those not logged; oldest key evicted.
        RepeatLog rl;
        unsigned more = 99;
        const bool l0 = rl.should_log(7, 0.0, &more) && more == 0;
        int logged = 0;
        for (int k = 1; k <= 11; ++k) logged += rl.should_log(7, 5.0 * k, &more) ? 1 : 0;  // every 5 s up to 55 s
        const bool at60 = rl.should_log(7, 60.0, &more) && more == 11;
        const bool other = rl.should_log(8, 61.0, &more) && more == 0 && !rl.should_log(8, 62.0, &more);
        expect(l0 && logged == 0 && at60 && other, "repeat log: at most once a minute per key, with the count not logged");
        RepeatLog full;
        for (uint32_t k = 0; k < RepeatLog::kSlots; ++k) full.should_log(100 + k, 1.0 + k, &more);
        const bool evicted = full.should_log(999, 20.0, &more) && full.should_log(100, 21.0, &more) && more == 0 &&
                             !full.should_log(101 + 1, 22.0, &more);
        expect(evicted, "repeat log: a new key takes the oldest slot (that key then logs as new)");
    }
}

// An in-memory stream for the Task 12 tests.
struct MemStream {
    std::vector<uint8_t> b = std::vector<uint8_t>(64);
    MemStream() { b.resize(encode_stream_header(100.0, "Korea", b.data(), b.size())); }
    void add(StreamKind k, double t, const void* p, size_t len) {
        uint8_t r[kStreamRecordTotalMax];
        const size_t n = encode_stream_record(k, t, static_cast<const uint8_t*>(p), len, r, sizeof(r));
        b.insert(b.end(), r, r + n);
    }
    template <class M>
    void msg(StreamKind k, double t, const M& m) {
        uint8_t buf[kMaxMessage];
        add(k, t, buf, encode(m, buf, sizeof(buf)));
    }
    void session(SessionRole role, uint16_t id, const char* cs, const char* ac) {
        const SessionInfoPayload si = make_session_info(role, id, cs, ac);
        add(StreamKind::SessionInfo, 100.0, &si, sizeof(si));
    }
    void shown(uint16_t id, double t, const double p[3], const double a[3], uint8_t out) {
        RemoteShownPayload s{};
        s.id = id;
        for (int i = 0; i < 3; ++i) {
            s.pos[i] = p[i];
            s.ang[i] = static_cast<float>(a[i]);
        }
        s.age = 0.1f;
        s.out = out;
        add(StreamKind::RemoteShown, t, &s, sizeof(s));
    }
};

StateMsg state_at(uint16_t id, double t, const double p[3], const double v[3], const double a[3]) {
    StateMsg s{};
    s.client_id = id;
    s.game_time = t;
    for (int i = 0; i < 3; ++i) {
        s.pos[i] = p[i];
        s.vel[i] = static_cast<float>(v[i]);
        s.ang[i] = static_cast<float>(a[i]);
    }
    return s;
}

// Task 12, L2: the new kinds through the writer and back, a truncated tail, and unknown kinds passed over.
void stream_kinds_tests() {
    tprintf("stream: session, local, shown, peer info and avatar records\n");
    const SessionInfoPayload odd = make_session_info(SessionRole::Client, 3, "A\x01" "B", nullptr);
    expect(odd.role == 1 && odd.own_id == 3 && std::strcmp(odd.callsign, "A?B") == 0 && odd.aircraft[0] == 0,
           "make_session_info: non-printable bytes replaced, a null string left empty");
    const SessionInfoPayload longer = make_session_info(SessionRole::Host, 0, "0123456789ABCDEFGHIJ", "x");
    expect(longer.callsign[15] == 0 && std::strncmp(longer.callsign, "0123456789ABCDE", 15) == 0,
           "make_session_info: a long callsign is cut to 15 characters");

    const std::wstring dir = make_temp_dir();
    expect(!dir.empty(), "temp dir");
    if (dir.empty()) return;
    const SessionInfoPayload si = make_session_info(SessionRole::Client, 2, "VIEW", "F-105D");
    {
        auto w = std::make_unique<StreamWriter>();
        expect(w->open(dir.c_str(), 50.0, "Korea", stream_log, kStreamMaxFileBytes, L"client", &si), "open with a session");
        const double p[3] = {1, 2, 3}, v[3] = {200, 0, 0}, a[3] = {0, 1.5, 0};
        uint8_t buf[kMaxMessage];
        const StateMsg ls = state_at(2, 50.5, p, v, a);
        w->record(StreamKind::LocalState, 50.5, buf, encode(ls, buf, sizeof(buf)));
        PeerInfoMsg pi{};
        pi.id = 0;
        set_str(pi.callsign, "BOSS");
        set_str(pi.aircraft, "F-105D");
        w->record(StreamKind::PeerInfoReceived, 50.6, buf, encode(pi, buf, sizeof(buf)));
        RemoteShownPayload rs{};
        rs.id = 0;
        rs.pos[0] = 7.0;
        rs.out = 3;
        w->record(StreamKind::RemoteShown, 50.7, &rs, sizeof(rs));
        const uint8_t junk[5] = {1, 2, 3, 4, 5};
        w->record(static_cast<StreamKind>(77), 50.8, junk, sizeof(junk));  // a kind from a later version
        const AvatarEventPayload ae{0, static_cast<uint8_t>(AvatarEventType::Parked)};
        w->record(StreamKind::AvatarEvent, 50.9, &ae, sizeof(ae));
        w->close(true);
    }
    const std::vector<uint8_t> f = read_file(dir + L"\\client_001.lzst");
    std::vector<uint8_t> kinds;
    bool fields = true;
    auto read_all_kinds = [&](size_t size, StreamStatus* end) {
        kinds.clear();
        StreamReader rd(f.data(), size);
        StreamHeader h{};
        if (rd.read_header(h) != StreamStatus::Ok) return;
        fields = fields && std::strcmp(h.theatre, "Korea") == 0 && h.start_game_time == 50.0;
        StreamRecord rec;
        StreamStatus st;
        while ((st = rd.next(rec)) == StreamStatus::Ok) {
            kinds.push_back(rec.kind);
            if (rec.kind == static_cast<uint8_t>(StreamKind::SessionInfo)) {
                SessionInfoPayload got{};
                fields = fields && rec.payload_len == sizeof(got) && rec.time == 50.0;
                if (rec.payload_len == sizeof(got)) std::memcpy(&got, rec.payload, sizeof(got));
                fields = fields && got.role == 1 && got.own_id == 2 && std::strcmp(got.callsign, "VIEW") == 0 &&
                         std::strcmp(got.aircraft, "F-105D") == 0;
            } else if (rec.kind == static_cast<uint8_t>(StreamKind::PeerInfoReceived)) {
                PeerInfoMsg got{};
                fields = fields && decode(rec.payload, rec.payload_len, got) == Status::Ok && got.id == 0 &&
                         std::strcmp(got.callsign, "BOSS") == 0;
            } else if (rec.kind == static_cast<uint8_t>(StreamKind::LocalState)) {
                StateMsg got{};
                fields = fields && decode(rec.payload, rec.payload_len, got) == Status::Ok && got.client_id == 2;
            } else if (rec.kind == static_cast<uint8_t>(StreamKind::RemoteShown)) {
                RemoteShownPayload got{};
                fields = fields && rec.payload_len == sizeof(got);
                if (rec.payload_len == sizeof(got)) std::memcpy(&got, rec.payload, sizeof(got));
                fields = fields && got.pos[0] == 7.0 && got.out == 3;
            } else if (rec.kind == 77) {
                fields = fields && rec.payload_len == 5;  // passed to the caller with its length: skippable
            }
        }
        *end = st;
    };
    StreamStatus end = StreamStatus::Ok;
    read_all_kinds(f.size(), &end);
    const std::vector<uint8_t> want = {8, 7, 10, 9, 77, 11};
    expect(end == StreamStatus::End && kinds == want && fields,
           "new kinds round trip: SessionInfo first, then LocalState, PeerInfoReceived, RemoteShown, an unknown kind, "
           "AvatarEvent");
    read_all_kinds(f.size() - 2, &end);  // the tail cut inside the last record
    expect(end == StreamStatus::Truncated && kinds.size() == 5 && kinds.back() == 77,
           "a truncated tail: the records before it are kept");
    DeleteFileW((dir + L"\\client_001.lzst").c_str());
    RemoveDirectoryW(dir.c_str());
}

// Task 12, L1: the comparison report on synthetic streams with a known error.
void net_report_tests() {
    tprintf("net report\n");
    namespace ac = LazyWorks::SF2Patch::acmi;
    // The truth: a jet flying east at 200 m/s, 60 Hz, host time 100..130.
    auto straight = [](double t, double p[3], double v[3], double a[3]) {
        p[0] = 1000.0 + 200.0 * (t - 100.0);
        p[1] = 5000.0;
        p[2] = 3000.0;
        v[0] = 200.0;
        v[1] = v[2] = 0.0;
        a[0] = a[2] = 0.0;
        a[1] = 1.5707963267948966;  // east
    };
    MemStream truth;
    truth.session(SessionRole::BotServe, 0, "BOTHOST", "F-105D");
    for (int i = 0; i <= 30 * 60; ++i) {
        const double t = 100.0 + i / 60.0;
        double p[3], v[3], a[3];
        straight(t, p, v, a);
        truth.msg(StreamKind::HostState, t, state_at(0, t, p, v, a));
    }
    // The viewer: the host's jet shown 10 m ahead along its track, 10 Hz; one Snap, one Coast record (not compared).
    MemStream viewer;
    viewer.session(SessionRole::Client, 1, "VIEW", "F-105D");
    for (int i = 0; i < 300; ++i) {
        const double t = 100.05 + i * 0.1;
        double p[3], v[3], a[3];
        straight(t, p, v, a);
        p[0] += 10.0;
        if (i == 200) p[0] = -1e6;  // a coasting record holds the last shown place: never compared
        viewer.shown(0, t, p, a, i == 200 ? 4 : (i == 50 ? 1 : 3));
    }
    ac::Report r;
    ac::ReportOptions ro;
    bool ok = ac::make_report(viewer.b.data(), viewer.b.size(), truth.b.data(), truth.b.size(), ro, r);
    const ac::ReportRow& o = r.overall;
    char what[256];
    std::snprintf(what, sizeof(what),
                  "report: a constant 10 m along-track error is 10 m along (median %.3f, p95 %.3f), 0 across (max %.4f), "
                  "0 vertical (max %.4f); %zu compared",
                  o.along.median, o.along.p95, o.cross.max, o.vert.max, r.compared);
    expect(ok && r.id == 0 && std::fabs(o.along.median - 10.0) < 1e-3 && std::fabs(o.along.p95 - 10.0) < 1e-3 &&
               std::fabs(o.pos.max - 10.0) < 1e-3 && o.cross.max < 1e-3 && o.vert.max < 1e-3 && r.compared == 299,
           what);
    expect(ok && o.snaps == 1 && std::fabs(o.coast_s - 0.1) < 1e-6 && o.ang.max < 0.01 && o.accel_max_g < 0.01 &&
               r.truth_source.rfind("HostState", 0) == 0,
           "report: one snap, 0.1 s coasting, no angle error, a smooth path, truth from HostState");
    expect(r.rows.size() == 3 && r.rows[0].pos.n >= 99 && r.rows[0].pos.n <= 101 && r.rows[0].snaps == 1,
           "report: three 10 s rows");
    const std::string text = ac::format_report(r);
    expect(text.find("overall") != std::string::npos && text.find("VIEW") != std::string::npos &&
               text.find("BOTHOST") != std::string::npos,
           "report: text names both files' sessions and has an overall row");
    expect(!r.viewer_truncated && !r.truth_truncated && text.find("truncated") == std::string::npos,
           "report: complete files give no truncation warning");
    {
        MemStream cut = viewer;
        const uint8_t tail[7] = {30, 0, 0, 0, 9, 1, 2};  // a length field and part of the record
        cut.b.insert(cut.b.end(), tail, tail + sizeof(tail));
        ac::Report rc;
        const bool okc = ac::make_report(cut.b.data(), cut.b.size(), truth.b.data(), truth.b.size(), ro, rc);
        expect(okc && rc.viewer_truncated && !rc.truth_truncated && rc.compared == r.compared &&
                   ac::format_report(rc).find("warning: the viewer file ends in a truncated record") != std::string::npos,
               "report: a truncated viewer file still reports, with a warning");
    }

    // A right turn (0.1 rad/s, radius 2000 m), shown 10 m right of the track: 10 m across, 0 along.
    {
        auto turn = [](double t, double p[3], double v[3], double a[3]) {
            const double h = 0.1 * (t - 100.0), R = 2000.0;
            p[0] = -R * std::cos(h);
            p[1] = R * std::sin(h);
            p[2] = 3000.0;
            v[0] = 200.0 * std::sin(h);
            v[1] = 200.0 * std::cos(h);
            v[2] = 0.0;
            a[0] = 0.0;
            a[1] = std::remainder(h, 2.0 * 3.141592653589793);
            a[2] = 0.0;
        };
        MemStream tt, vv;
        for (int i = 0; i <= 20 * 60; ++i) {
            const double t = 100.0 + i / 60.0;
            double p[3], v[3], a[3];
            turn(t, p, v, a);
            tt.msg(StreamKind::LocalState, t, state_at(2, t, p, v, a));
        }
        for (int i = 0; i < 190; ++i) {
            const double t = 100.5 + i * 0.1;
            double p[3], v[3], a[3];
            turn(t, p, v, a);
            const double h = 0.1 * (t - 100.0);
            p[0] += 10.0 * std::cos(h);
            p[1] -= 10.0 * std::sin(h);
            vv.shown(2, t, p, a, 3);
        }
        ac::Report rt;
        ac::ReportOptions rot;
        rot.id = 2;
        const bool okt = ac::make_report(vv.b.data(), vv.b.size(), tt.b.data(), tt.b.size(), rot, rt);
        std::snprintf(what, sizeof(what), "report: in a turn, 10 m right of the track is 10 m across (median %.3f), 0 along (max %.3f)",
                      rt.overall.cross.median, rt.overall.along.max);
        expect(okt && std::fabs(rt.overall.cross.median - 10.0) < 0.01 && rt.overall.along.max < 0.01 &&
                   rt.truth_source.rfind("LocalState", 0) == 0 && rt.overall.truth_accel_max_g > 1.9 &&
                   rt.overall.truth_accel_max_g < 2.2,
               what);
    }

    // --offset: the truth is the host's jet plus (right, back, up); a formation point 10 m ahead is 10 m along.
    {
        MemStream host;  // one file: the host's own jet, and what it showed of client 1
        host.session(SessionRole::Host, 0, "HOST", "F-105D");
        for (int i = 0; i <= 10 * 60; ++i) {
            const double t = 100.0 + i / 60.0;
            double p[3], v[3], a[3];
            straight(t, p, v, a);
            host.msg(StreamKind::HostState, t, state_at(0, t, p, v, a));
        }
        for (int i = 0; i < 90; ++i) {
            const double t = 100.5 + i * 0.1;
            double p[3], v[3], a[3];
            straight(t, p, v, a);  // east: right is south (-y), back is west (-x)
            const double q[3] = {p[0] - 50.0 + 10.0, p[1] - 150.0, p[2] + 20.0};
            host.shown(1, t, q, a, 3);
        }
        ac::Report rf;
        ac::ReportOptions rof;
        rof.has_offset = true;
        rof.offset[0] = 150.0;
        rof.offset[1] = 50.0;
        rof.offset[2] = 20.0;
        const bool okf = ac::make_report(host.b.data(), host.b.size(), host.b.data(), host.b.size(), rof, rf);
        expect(okf && rf.id == 1 && std::fabs(rf.overall.along.median - 10.0) < 1e-3 && rf.overall.cross.max < 1e-3 &&
                   rf.overall.vert.max < 1e-3,
               "report --offset: the host's jet plus the formation offset is the truth");
        ac::ReportOptions none;  // without the offset the host file has no States of id 1
        ac::Report rn;
        expect(!ac::make_report(host.b.data(), host.b.size(), host.b.data(), host.b.size(), none, rn) &&
                   rn.error.find("no States of id 1") != std::string::npos,
               "report: no truth for the id is an error");
    }

    // Files from different sessions: no overlap in host time.
    {
        MemStream late;
        const double p[3] = {0, 0, 1000}, a[3] = {0, 0, 0};
        for (int i = 0; i < 10; ++i) late.shown(0, 500.0 + i * 0.1, p, a, 3);
        ac::Report rl;
        expect(!ac::make_report(late.b.data(), late.b.size(), truth.b.data(), truth.b.size(), ro, rl) &&
                   rl.error.find("do not overlap") != std::string::npos &&
                   ac::format_report(rl).find("no report") != std::string::npos,
               "report: files that do not overlap in host time say so");
        ac::ReportOptions r7;
        r7.id = 7;
        expect(!ac::make_report(viewer.b.data(), viewer.b.size(), truth.b.data(), truth.b.size(), r7, rl) &&
                   rl.error.find("id 7") != std::string::npos,
               "report: an id the viewer never showed is an error");
    }
}

// Task 12: client and bot files convert, and ghosts are written only with the flag.
void acmi_ghost_tests() {
    tprintf("acmi: client files and ghosts\n");
    namespace ac = LazyWorks::SF2Patch::acmi;
    MemStream c;
    c.session(SessionRole::Client, 1, "VIEW", "F-105D");
    PeerInfoMsg pi{};
    pi.id = 0;
    set_str(pi.callsign, "BOSS");
    set_str(pi.aircraft, "F-105D");
    c.msg(StreamKind::PeerInfoReceived, 100.0, pi);
    for (int i = 0; i < 20; ++i) {
        const double t = 100.1 + i * 0.05;
        const double p[3] = {200.0 * i, 0, 3000}, v[3] = {200, 0, 0}, a[3] = {0, 1.5707963, 0};
        const double q[3] = {200.0 * i, -150, 3000};
        c.msg(StreamKind::StateReceived, t + 0.1, state_at(0, t, p, v, a));
        c.msg(StreamKind::LocalState, t, state_at(1, t, q, v, a));
        if (i % 2 == 0) c.shown(0, t + 0.1, p, a, 3);
    }
    const double zero[3] = {0, 0, 0};
    c.shown(0, 101.5, zero, zero, 4);  // coasting
    ac::Options opt;
    opt.max_rate = 0;
    std::string plain, ghosts;
    ac::Info ip, ig;
    expect(ac::convert_stream(c.b.data(), c.b.size(), opt, plain, ip), "client stream converts");
    opt.ghosts = true;
    expect(ac::convert_stream(c.b.data(), c.b.size(), opt, ghosts, ig), "client stream converts with --ghosts");
    expect(plain.find("Strike Fighters 2 client stream") != std::string::npos &&
               plain.find("\n1,T=") != std::string::npos && plain.find("Name=F-105D,Pilot=BOSS") != std::string::npos &&
               plain.find("\n101,T=") != std::string::npos && plain.find("Name=F-105D,Pilot=VIEW") != std::string::npos,
           "client file: the host (from PeerInfoReceived) and the own jet (from SessionInfo and LocalState)");
    expect(plain.find("as seen by") == std::string::npos && plain.find("\n200,") == std::string::npos &&
               ip.ghost_samples == 0 && ip.skipped_bad == 0,
           "no ghosts without the flag");
    expect(ghosts.find("\n200,T=") != std::string::npos &&
               ghosts.find("Name=BOSS as seen by VIEW,Type=Air+FixedWing,Coalition=Neutrals,Color=Green") !=
                   std::string::npos &&
               ig.ghost_samples == 10 && ig.objects == ip.objects + 1,
           "--ghosts: the shown track is its own green object, coasting records left out");
}

}  // namespace

void pilot_twist_tests() {
    namespace pt = LazyWorks::SF2Patch::hooks::pilot_twist;
    tprintf("pilot twist\n");
    auto close_to = [](double a, double b, double eps) { return std::fabs(a - b) <= eps; };
    const float d = pt::kDeg;

    // Curve: zero up to the start angle, full from the full angle, smooth and signed in between.
    expect(pt::target_weight(0.0f) == 0.0f && pt::target_weight(59.0f * d) == 0.0f, "twist: no effect below 60 degrees");
    expect(pt::target_weight(150.0f * d) == 1.0f && pt::target_weight(170.0f * d) == 1.0f, "twist: full from 150 degrees");
    expect(close_to(pt::target_weight(105.0f * d), 0.5, 1e-5), "twist: half way at the midpoint (smoothstep)");
    expect(pt::target_weight(-120.0f * d) == -pt::target_weight(120.0f * d) && pt::target_weight(-120.0f * d) < 0,
           "twist: signed like the yaw");
    float prev = 0.0f;
    bool monotonic = true;
    for (int deg = 0; deg <= 180; ++deg) {
        const float w = pt::target_weight(deg * d);
        if (w < prev - 1e-6f || w < 0.0f || w > 1.0f) monotonic = false;
        prev = w;
    }
    expect(monotonic, "twist: the curve rises monotonically within [0, 1]");
    // Past +-180 degrees the side holds: the yaw is unwrapped against last frame's.
    float c = pt::continuous_yaw(1e9f, 170.0f * d);
    expect(close_to(c, 170.0f * d, 1e-5), "side: the first frame takes the wrapped yaw");
    c = pt::continuous_yaw(c, -175.0f * d);
    expect(close_to(c, 185.0f * d, 1e-4) && pt::target_weight(c) == 1.0f, "side: crossing 180 keeps the right side");
    c = pt::continuous_yaw(c, 175.0f * d);
    expect(close_to(c, 175.0f * d, 1e-4) && pt::target_weight(c) == 1.0f, "side: and back again");
    expect(close_to(pt::continuous_yaw(400.0f * d, 10.0f * d), 10.0f * d, 1e-5), "side: re-anchored inside the start angle");
    expect(pt::lean_body(pt::target_weight(pt::continuous_yaw(170.0f * d, -170.0f * d)), {0, 0, 0}).x > 0,
           "side: the lean does not flip across 180");
    expect(pt::target_weight(std::numeric_limits<float>::quiet_NaN()) == 0.0f, "twist: NaN yaw has no effect");

    // Filter: a first-order lag of kFilterSeconds, never past the target, snaps after a long gap.
    expect(pt::filter_step(0.0f, 1.0f, 0.0f) == 0.0f, "filter: no time, no change");
    expect(close_to(pt::filter_step(0.0f, 1.0f, pt::kFilterSeconds), 1.0 - std::exp(-1.0), 1e-5),
           "filter: 63% after one time constant");
    expect(pt::filter_step(0.2f, 1.0f, 1.0f) == 1.0f, "filter: a long gap jumps to the target");
    float w = 0.0f;
    bool bounded = true;
    for (int i = 0; i < 60; ++i) {  // one second at 60 fps
        w = pt::filter_step(w, 1.0f, 1.0f / 60.0f);
        if (w > 1.0f) bounded = false;
    }
    expect(bounded && w > 0.99f, "filter: converges in a second without overshoot");
    expect(pt::filter_step(std::numeric_limits<float>::quiet_NaN(), 0.5f, 0.01f) == 0.5f, "filter: recovers from NaN");

    // Twist: adds up to kMaxTwist, within the widened seat limit and +-180 degrees.
    const float lo = -145.0f * d, hi = 145.0f * d;
    auto twisted_yaw = [](float yaw, float wt, float mn, float mx, bool lim) { return yaw + pt::twist_delta(yaw, wt, mn, mx, lim); };
    expect(twisted_yaw(30.0f * d, 0.0f, lo, hi, true) == 30.0f * d, "twist: none at zero weight");
    expect(close_to(twisted_yaw(100.0f * d, 0.5f, lo, hi, true), 100.0f * d + 0.5f * pt::kMaxTwist, 1e-5),
           "twist: weight times the maximum");
    expect(close_to(pt::kMaxTwist, 30.0f * d, 1e-6), "twist: at most 30 degrees extra");
    expect(close_to(twisted_yaw(145.0f * d, 1.0f, lo, hi, true), 175.0f * d, 1e-4), "twist: the seat MaxYaw plus 30 at most");
    expect(close_to(twisted_yaw(-145.0f * d, -1.0f, lo, hi, true), -175.0f * d, 1e-4), "twist: the seat MinYaw minus 30 at most");
    expect(close_to(twisted_yaw(120.0f * d, 1.0f, -130.0f * d, 130.0f * d, true), 150.0f * d, 1e-4),
           "twist: within the seat limit plus the twist");
    expect(close_to(twisted_yaw(110.0f * d, 1.0f, -100.0f * d, 100.0f * d, true), 130.0f * d, 1e-4),
           "twist: stops at the narrow seat limit plus the twist");
    expect(close_to(twisted_yaw(140.0f * d, 1.0f, -100.0f * d, 100.0f * d, true), 140.0f * d, 1e-4),
           "twist: never pulls back a yaw already past the widened limit");
    expect(close_to(twisted_yaw(140.0f * d, 1.0f, 0.0f, 0.0f, false), 170.0f * d, 1e-4), "twist: unlimited view, full twist");
    expect(close_to(twisted_yaw(175.0f * d, 1.0f, 0.0f, 0.0f, false), 180.0f * d, 1e-4), "twist: unlimited view, +-180 only");
    // No compounding: the game smooths its stored yaw (+0xdc) toward the head target every frame; the hook writes the
    // twisted yaw only around the camera build and restores it. The stored yaw must settle on the target and the
    // rendered one on target + twist. Without the restore the stored yaw would run off past the target.
    {
        pt::TwistState st;
        const float target = 120.0f * d;
        float stored = 0.0f, rendered = 0.0f;
        for (int frame = 0; frame < 600; ++frame) {
            stored += (target - stored) * 0.2f;  // the game's smoothing reads the value left from last frame
            const float head = stored;
            const float written = pt::camera_yaw(st, head, 1.0f / 60.0f, lo, hi, true);
            rendered = written;              // the camera is built from it
            stored = pt::restore_yaw(written, written, head);
        }
        expect(close_to(stored, target, 1e-4), "twist: the stored yaw settles on the target (no compounding)");
        expect(close_to(rendered, target + pt::target_weight(target) * pt::kMaxTwist, 1e-4),
               "twist: the rendered yaw is the target plus the twist");
    }
    expect(pt::restore_yaw(0.5f, 0.7f, 0.3f) == 0.5f, "twist: a change the game made during the camera build stands");
    expect(pt::restore_yaw(0.7f, 0.7f, 0.3f) == 0.3f, "twist: otherwise the head yaw is put back");
    {
        pt::TwistState st;
        const float first = pt::camera_yaw(st, 120.0f * d, 0.0f, lo, hi, true);
        expect(close_to(first, 120.0f * d + pt::target_weight(120.0f * d) * pt::kMaxTwist, 1e-4), "twist: a fresh state starts at its target");
    }

    // Lean: toward the look side and up, in body axes; our lean shrinks so that it plus the game's tracker offset
    // stays within the caps.
    expect(close_to(pt::kLeanSide, 0.04, 1e-6) && close_to(pt::kLeanUp, 0.02, 1e-6), "lean: 4 cm sideways, 2 cm up by default");
    {
        const pt::Vec3 six = pt::lean_body(1.0f, {0, 0, 0}, 0.06f);
        expect(close_to(six.x, 0.06, 1e-6) && close_to(six.z, 0.03, 1e-6), "lean: 6 cm sideways gives 3 cm up (half)");
        const pt::Vec3 off = pt::lean_body(1.0f, {0, 0, 0}, 0.0f);
        expect(off.x == 0.0 && off.z == 0.0, "lean: 0 cm is no lean");
        expect(close_to(pt::lean_body(1.0f, {0.03, 0.0, 0.0}, 0.06f).x, 0.03, 1e-6),
               "lean: the 6 cm cap with the tracker offset holds for a configured lean");
        expect(pt::lean_body(1.0f, {0, 0, 0}, 0.5f).x == 0.0, "lean: a side past the cap is refused");
        expect(close_to(pt::twist_delta(100.0f * d, 1.0f, -100.0f * d, 100.0f * d, true, 45.0f * d), 45.0f * d, 1e-5) &&
                   pt::twist_delta(100.0f * d, 1.0f, -100.0f * d, 100.0f * d, true, 0.0f) == 0.0f,
               "twist: a configured angle (45, 0)");
    }
    const pt::Vec3 zero{0, 0, 0};
    const pt::Vec3 full = pt::lean_body(1.0f, zero);
    expect(close_to(full.x, pt::kLeanSide, 1e-6) && full.y == 0.0 && close_to(full.z, pt::kLeanUp, 1e-6), "lean: full right and up");
    const pt::Vec3 left = pt::lean_body(-0.5f, zero);
    expect(close_to(left.x, -0.5 * pt::kLeanSide, 1e-6) && close_to(left.z, 0.5 * pt::kLeanUp, 1e-6), "lean: left is negative x, still up");
    const pt::Vec3 none = pt::lean_body(0.0f, zero);
    expect(none.x == 0.0 && none.z == 0.0, "lean: none at zero weight");
    const pt::Vec3 tracked = pt::lean_body(1.0f, {0.05, 0.0, 0.02});
    expect(close_to(tracked.x + 0.05, pt::kCapSide, 1e-6) && close_to(tracked.z + 0.02, pt::kCapUp, 1e-6),
           "lean: the sum with the tracker offset is capped");
    const pt::Vec3 big = pt::lean_body(1.0f, {0.08, 0.0, 0.04});
    expect(big.x == 0.0 && big.z == 0.0, "lean: no room left when the tracker offset is already past the cap");
    const pt::Vec3 opposite = pt::lean_body(1.0f, {-0.03, 0.0, -0.03});
    expect(close_to(opposite.x, pt::kLeanSide, 1e-6) && close_to(opposite.z, pt::kLeanUp, 1e-6),
           "lean: a tracker offset the other way leaves the lean whole");
    const pt::Vec3 left_tracked = pt::lean_body(-1.0f, {-0.05, 0.0, 0.0});
    expect(close_to(left_tracked.x - 0.05, -pt::kCapSide, 1e-6), "lean: the cap holds to the left too");
    expect(close_to(pt::lean_body(1.0f, {0.03, 0.0, 0.015}).x, pt::kCapSide - 0.03, 1e-6),
           "lean: with the stock 3 cm tracker range at full the lean is trimmed to the 6 cm cap");
    expect(close_to(pt::lean_body(1.0f, {0.02, 0.0, 0.0}).x, pt::kLeanSide, 1e-6),
           "lean: a 2 cm tracker offset still leaves room for the whole 4 cm lean");
    {
        const float mlo[3] = {0.03f, 0.0f, 0.03f}, mhi[3] = {0.03f, 0.0f, 0.03f};  // stock seat limits as the seat returns them
        const pt::Vec3 n = pt::native_camera_offset(-16383, 16383, mlo, mhi);
        expect(close_to(n.x, 0.03, 1e-6) && n.y == 0.0 && close_to(n.z, 0.03, 1e-6), "native: full tracker x and z give the seat limits");
        expect(pt::native_camera_offset(0, 0, mlo, mhi).x == 0.0, "native: a centred tracker adds nothing");
        const float m[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};
        const pt::Vec3 wv = pt::body_to_world(m, {0.01, 0.02, 0.03});
        const pt::Vec3 back = pt::world_to_body(m, wv);
        expect(close_to(back.x, 0.01, 1e-7) && close_to(back.y, 0.02, 1e-7) && close_to(back.z, 0.03, 1e-7),
               "native: world_to_body undoes body_to_world");
    }

    // Body to world: rows are the body axes in world coordinates.
    const float ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const pt::Vec3 wi = pt::body_to_world(ident, {0.06, 0.0, 0.03});
    expect(wi.x == 0.06 && wi.y == 0.0 && close_to(wi.z, 0.03, 1e-9), "lean: identity orientation leaves the offset alone");
    const float heading_east[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};  // nose east (+x), right wing south (-y)
    const pt::Vec3 we = pt::body_to_world(heading_east, {0.06, 0.0, 0.0});
    expect(close_to(we.x, 0.0, 1e-9) && close_to(we.y, -0.06, 1e-9), "lean: right of an east-heading jet is south");
    const float inverted[9] = {-1, 0, 0, 0, 1, 0, 0, 0, -1};  // rolled 180 degrees
    expect(close_to(pt::body_to_world(inverted, {0.0, 0.0, 0.03}).z, -0.03, 1e-9), "lean: up follows the airframe, not the world");
    // Developer head hold: off, 120 left, 160 left, 120 right, 160 right, then off again.
    int step = 0;
    const int want_steps[] = {1, 2, 3, 4, 0, 1};
    bool cycle_ok = true;
    for (int i : want_steps) {
        step = pt::next_hold(step);
        if (step != i) cycle_ok = false;
    }
    expect(cycle_ok, "head hold: cycles off, 120 L, 160 L, 120 R, 160 R, off");
    expect(pt::next_hold(-3) == 0 && pt::next_hold(99) == 0 && !pt::hold_active(-1) && !pt::hold_active(5) &&
               pt::hold_yaw(7) == 0.0f && std::string(pt::hold_name(9)) == "off",
           "head hold: out of range is off");
    expect(!pt::hold_active(0) && pt::hold_yaw(0) == 0.0f && std::string(pt::hold_name(0)) == "off", "head hold: step 0 is off");
    expect(close_to(pt::hold_yaw(1), 120.0f * d, 1e-6) && close_to(pt::hold_yaw(2), 160.0f * d, 1e-6) &&
               close_to(pt::hold_yaw(3), -120.0f * d, 1e-6) && close_to(pt::hold_yaw(4), -160.0f * d, 1e-6),
           "head hold: left is positive yaw (seen live), right negative, 120 and 160 degrees");
    expect(pt::target_weight(pt::hold_yaw(2)) > 0 && pt::target_weight(pt::hold_yaw(4)) < 0,
           "head hold: the twist follows the held side");
    expect(pt::tracker_axis_from_angle(0.0f) == 0 && pt::tracker_axis_from_angle(pt::kPi) == 16383 &&
               pt::tracker_axis_from_angle(-pt::kPi) == -16383 && pt::tracker_axis_from_angle(4.0f) == 16383 &&
               pt::tracker_axis_from_angle(std::numeric_limits<float>::quiet_NaN()) == 0,
           "head hold: tracker axis range +-16383 for +-180 degrees, clamped, NaN 0");
    expect(pt::tracker_axis_from_angle(pt::hold_yaw(1)) == 10922 && pt::tracker_axis_from_angle(pt::hold_yaw(4)) == -14563,
           "head hold: 120 left and 160 right as tracker axis values");
    // A head yaw the hold could give but the seat never would (past the limit widened by the twist) gets no twist:
    // why the hold must go through the game's own clamp (the head target), as real head tracking does.
    expect(pt::twist_delta(160.0f * d, 1.0f, -100.0f * d, 100.0f * d, true) == 0.0f,
           "head hold: a yaw past the widened seat limit gets no extra twist");
    expect(close_to(pt::twist_delta(100.0f * d, 1.0f, -100.0f * d, 100.0f * d, true), pt::kMaxTwist, 1e-6),
           "head hold: at the seat limit the full twist applies");
}

void pilot_twist_settings_tests() {
    using LazyWorks::SF2Patch::config::parse_number_setting;
    tprintf("pilot twist settings\n");
    auto is = [](const LazyWorks::SF2Patch::config::NumberSetting& s, double v, bool def, bool clamp) {
        return std::fabs(s.value - v) < 1e-9 && s.defaulted == def && s.clamped == clamp;
    };
    expect(is(parse_number_setting(nullptr, 30, 0, 45), 30, true, false), "settings: missing gives the default");
    expect(is(parse_number_setting(L"", 30, 0, 45), 30, true, false) && is(parse_number_setting(L"  ", 30, 0, 45), 30, true, false),
           "settings: empty gives the default");
    expect(is(parse_number_setting(L"25", 30, 0, 45), 25, false, false) && is(parse_number_setting(L" 12.5 ", 30, 0, 45), 12.5, false, false),
           "settings: a number, blanks allowed, decimals");
    expect(is(parse_number_setting(L"60", 30, 0, 45), 45, false, true) && is(parse_number_setting(L"-3", 4, 0, 6), 0, false, true),
           "settings: clamped to the range");
    expect(is(parse_number_setting(L"abc", 4, 0, 6), 4, true, false) && is(parse_number_setting(L"5cm", 4, 0, 6), 4, true, false) &&
               is(parse_number_setting(L"nan", 4, 0, 6), 4, true, false) && is(parse_number_setting(L"inf", 4, 0, 6), 4, true, false),
           "settings: not a number gives the default");
    expect(is(parse_number_setting(L"0", 4, 0, 6), 0, false, false) && is(parse_number_setting(L"6", 4, 0, 6), 6, false, false),
           "settings: the limits themselves are kept");
}

// Task 5: the v11 world stream (compact keys, parked objects, quantised fields).
void world_key_table_same_order() {
    tprintf("world key table\n");
    std::vector<WorldKeySlot> slots = {{0, 2, 0x11}, {1, 4, 0x22}, {2, 0, 0}, {3, 4, 0x33}, {4, 1, 0x44}};
    WorldKeyTable a, b;
    a.build(slots);
    b.build(slots);
    bool same = a.size() == b.size() && a.size() == 11;
    for (uint16_t s = 0; s < 5; ++s)
        for (int m = 0; m < 5; ++m) same = same && a.key_of(s, m) == b.key_of(s, m);
    expect(same, "keys: two builds from the same slot list give equal keys (11 members)");
    uint16_t sl = 0;
    uint8_t mb = 0;
    expect(a.key_of(0, 0) == 0 && a.key_of(0, 1) == 1 && a.key_of(1, 0) == 2 && a.key_of(3, 3) == 9 && a.key_of(4, 0) == 10 &&
               a.key_of(2, 0) == -1 && a.key_of(0, 2) == -1 && a.key_of(9, 0) == -1 && a.member_of(9, &sl, &mb) && sl == 3 &&
               mb == 3 && a.member_of(10, &sl, &mb) && sl == 4 && mb == 0 && !a.member_of(11, &sl, &mb),
           "keys: slot order, members in order, absent slots take none; key -> (slot, member) and back");
    // Ours differs in slot 2 (the host's is absent, ours spawned) and slot 3 (absent here): those fail closed only.
    std::vector<WorldKeySlot> ours = {{0, 2, 0x11}, {1, 4, 0x22}, {2, 4, 0x55}, {3, 0, 0}, {4, 1, 0x44}};
    const KeyTableMatch m = match_key_tables(a, ours);
    expect(m.ok.size() == 5 && m.ok[0] && m.ok[1] && !m.ok[2] && !m.ok[3] && m.ok[4] && m.differing.size() == 2 &&
               m.differing[0] == 2 && m.differing[1] == 3 && m.keys_ok == 7 && m.keys_off == 4,
           "keys: a slot whose members or types differ is refused, the others keep their keys");
    std::vector<WorldKeySlot> typed = slots;
    typed[1].hash = 0x99;
    const KeyTableMatch m2 = match_key_tables(a, typed);
    expect(!m2.ok[1] && m2.keys_off == 4 && m2.differing.size() == 1, "keys: the same member count with other types is refused");
    expect(world_type_hash(0, "F-105D") == world_type_hash(0, "f-105d") && world_type_hash(0, "F-105D") != world_type_hash(0, "F-105F") &&
               world_type_hash(world_type_hash(0, "A"), "B") != world_type_hash(world_type_hash(0, "B"), "A"),
           "keys: the type hash ignores case and keeps member order");

    std::vector<WorldKeySlot> many(300);
    for (size_t i = 0; i < many.size(); ++i) many[i] = {static_cast<uint16_t>(i), 3, static_cast<uint32_t>(i)};
    uint8_t buf[kWorldMaxMessage];
    const size_t parts = (many.size() + kKeySlotsPerPart - 1) / kKeySlotsPerPart;
    KeyTableAssembly as;
    bool done = false;
    for (size_t p = 0; p < parts; ++p) {
        const size_t first = p * kKeySlotsPerPart, n = (std::min)(kKeySlotsPerPart, many.size() - first);
        const size_t len = encode_key_table_part(0xabcd1234u, 7, static_cast<uint8_t>(p), static_cast<uint8_t>(parts),
                                                 many.data() + first, n, buf, sizeof(buf));
        WorldKeyTableHead h{};
        const WorldKeySlot* r = nullptr;
        const bool ok = len && len <= kWorldMaxMessage && peek_world_type(buf, len) == 45 &&
                        decode_key_table_part(buf, len, h, &r) == Status::Ok;
        if (!ok) break;
        done = as.add(h, r);
    }
    expect(sizeof(WorldKeySlot) == 7 && sizeof(WorldKeyTableHead) == 12 && parts == 3 && done && as.mission() == 0xabcd1234u &&
               as.table_id() == 7 && as.slots().size() == 300 && as.slots()[299].hash == 299,
           "keys: a 300-slot table goes as 3 reliable parts and is put back together");
    KeyTableAssembly skip;
    WorldKeyTableHead h1{};
    h1.mission_id = 1;
    h1.table = 1;
    h1.part = 1;
    h1.parts = 2;
    h1.count = 1;
    expect(!skip.add(h1, many.data()) && skip.slots().empty(), "keys: a part out of order is not taken");
}

void worldobj2_roundtrip() {
    tprintf("world states v11\n");
    expect(sizeof(WorldObjState2) == 26 && sizeof(WorldStatesHead) == 14 && kWorldStatesMax == 37 && kWorldStatesBytes == 976 &&
               kWorldStatesBytes < 1024,
           "states: 26 bytes per object (2 key, 12 pos, 6 vel, 6 att), 37 per datagram = 976 bytes");
    ObjPose p{{123456.789, -98765.4321, 3048.25}, {250.0f, -31.5f, 4.2f}, {0.2f, 3.1f, -1.4f}, {0.05f, -0.3f, 1.2f}};
    WorldObjState2 q{};
    q.key = 513;
    quantise(p, &q);
    ObjPose r{};
    dequantise(q, &r);
    bool close = q.key == 513;
    for (int i = 0; i < 3; ++i) {
        close = close && std::fabs(r.pos[i] - p.pos[i]) <= 0.5 / 256 + 1e-9 && std::fabs(r.vel[i] - p.vel[i]) <= 0.025f &&
                r.rates[i] == 0.0f;
        double da = std::fmod(std::fabs(r.ang[i] - p.ang[i]), 6.283185307);
        if (da > 3.14159265) da = 6.283185307 - da;
        close = close && da <= 0.0001;
    }
    expect(close, "states: within half a step (2 mm, 2.5 cm/s, 0.0001 rad); rates are not sent");
    ObjPose big{{1e8, -1e8, std::numeric_limits<double>::quiet_NaN()}, {5000, -5000, 0}, {0, 0, 0}, {0, 0, 0}};
    quantise(big, &q);
    expect(q.pos[0] == INT32_MAX && q.pos[1] == INT32_MIN && q.pos[2] == 0 && q.vel[0] == INT16_MAX && q.vel[1] == INT16_MIN,
           "states: out-of-range values clamp (8,388 km), NaN gives 0");
    std::vector<WorldObjState2> recs(kWorldStatesMax + 1);
    for (size_t i = 0; i < recs.size(); ++i) recs[i].key = static_cast<uint16_t>(1000 + i);
    uint8_t b[1100];
    WorldStatesHead sh{};
    const WorldObjState2* sr = nullptr;
    const size_t n = encode_world_states(9, 123456, 4, recs.data(), kWorldStatesMax, b, sizeof(b));
    expect(n == 976 && peek_world_type(b, n) == 23 && decode_world_states(b, n, sh, &sr) == Status::Ok && sh.count == 37 &&
               sh.seq == 9 && sh.host_ms == 123456 && sh.table == 4 && sr[36].key == 1036,
           "states: a full message round-trips with its key table id");
    expect(encode_world_states(1, 0, 0, recs.data(), kWorldStatesMax + 1, b, sizeof(b)) == 0 &&
               encode_world_states(1, 0, 0, recs.data(), 0, b, sizeof(b)) == 0 &&
               decode_world_states(b, n - 1, sh, &sr) == Status::Truncated && decode_world_states(b, n + 1, sh, &sr) == Status::Oversized,
           "states: 0 or more than 37 refused; the length must match the count");
    expect(world_states_bytes(60) == 2 * 14 + 60 * 26, "states: 60 states make 2 messages");
}

void parked_object_sent_every_5s_only() {
    tprintf("world send clock: parked objects\n");
    WorldObjState2 still{};
    still.pos[0] = 256 * 1000;
    still.ang[1] = 1234;
    WorldSendClock clk;
    std::vector<double> sends;
    for (int i = 0; i <= 300; ++i) {  // 30 s at 10 Hz, 1 km from a player
        const double t = 100.0 + i * 0.1;
        WorldObjState2 q = still;
        q.ang[1] = static_cast<int16_t>(1234 + (i % 3) - 1);  // a jitter of a count or two is still "unchanged"
        if (clk.due(7, t, 1000.0, q, 0.1)) sends.push_back(t - 100.0);
    }
    bool after_ok = true;
    size_t early = 0;
    for (size_t i = 0; i < sends.size(); ++i) {
        if (sends[i] < 2.0 - 1e-6) ++early;
        else if (i > 0 && sends[i - 1] >= 2.0 - 1e-6) after_ok = after_ok && std::fabs(sends[i] - sends[i - 1] - 5.0) < 1e-6;
    }
    expect(early == 20 && after_ok && sends.size() >= 25 && sends.size() <= 27,
           "parked: today's rate for 2 s, then one state every 5 s");

    WorldSendClock mv;
    size_t moving = 0;
    for (int i = 0; i <= 300; ++i) {
        const double t = i * 0.1;
        WorldObjState2 q = still;
        q.pos[0] += static_cast<int32_t>(256 * 40.0 * t);  // 40 m/s
        if (mv.due(8, t, 1000.0, q, 40.0)) ++moving;
    }
    expect(moving == 301, "moving: every tick at 10 Hz within 20 km");

    WorldSendClock tx;  // a vehicle reports no speed: its position still moves it
    size_t taxi = 0;
    for (int i = 0; i <= 100; ++i) {
        WorldObjState2 q = still;
        q.pos[1] += 256 * i;  // 10 m/s
        if (tx.due(9, i * 0.1, 1000.0, q, 0.0)) ++taxi;
    }
    expect(taxi == 101, "moving: a position change counts as moving even with no speed reported");

    WorldSendClock wk;
    for (int i = 0; i <= 40; ++i) wk.due(5, i * 0.1, 1000.0, still, 0.0);  // parked from 2 s on
    WorldObjState2 turned = still;
    turned.ang[1] = static_cast<int16_t>(still.ang[1] + 500);
    const bool was_parked = wk.parked(5, 4.0);
    const bool woke = wk.due(5, 4.1, 1000.0, turned, 0.0);
    expect(was_parked && woke && !wk.parked(5, 4.1), "parked: a turn makes it due at once (not parked any more)");

    WorldSendClock rf;
    for (int i = 0; i <= 40; ++i) rf.due(6, i * 0.1, 1000.0, still, 0.0);
    const bool quiet = !rf.want(6, 4.1, 1000.0, still, 0.0);
    const bool due_at = rf.want(6, 6.9, 1000.0, still, 0.0);  // 5 s after the last send (1.9 s); its message refused
    const bool again = rf.want(6, 6.95, 1000.0, still, 0.0);
    rf.sent(6, 6.95);
    expect(quiet && due_at && again && !rf.want(6, 7.0, 1000.0, still, 0.0),
           "clock: a state whose message was refused stays due until one is taken");
    WorldSendClock back;
    expect(back.due(1, 10.0, 1000.0, still, 0.0) && !back.due(1, 10.05, 1000.0, still, 0.0) && back.due(1, 5.0, 1000.0, still, 0.0) &&
               !back.due(1, 5.4, 50000.0, still, 0.0) && back.due(1, 5.5, 50000.0, still, 0.0),
           "clock: the distance rates are kept, and a clock going back resets it");

    // The 2026-11-28 GermanyCE mix (114 streamed aircraft, 378 states/s in v10): about 100 parked, the airborne
    // flights 4 near and 10 far. 60 s of 60 Hz ticks; each tick's due states go in full messages.
    WorldSendClock gc;
    size_t states = 0, bytes = 0;
    for (int i = 0; i < 3600; ++i) {
        const double t = i / 60.0;
        size_t due = 0;
        for (uint16_t k = 0; k < 114; ++k) {
            WorldObjState2 q = still;
            const bool moves = k >= 100;
            if (moves) q.pos[0] += static_cast<int32_t>(256 * 200.0 * t);
            if (gc.due(k, t, k >= 104 ? 100000.0 : 1000.0, q, moves ? 200.0 : 0.0)) ++due;
        }
        states += due;
        bytes += due ? world_states_bytes(due) : 0;
    }
    tprintf("    estimate: GermanyCE mix = %.0f states/s, %.0f bytes/s of states before UDP/ENet headers\n", states / 60.0,
                bytes / 60.0);
    expect(bytes / 60.0 < 3000.0, "parked: the GermanyCE mix stays under 3 KB/s of states (target 5 KB/s with headers)");
}

void world_catch_up_tests() {
    tprintf("world catch-up for joiners\n");
    // 15 clients join at once into a 1,200-object mission. The host core's states ring (64, HostCore::kWorldStatesCap)
    // also carries the normal stream, 4 broadcast messages a tick (one entry per client each); the network thread
    // drains 128 entries a tick. Joiner 3's first two sends are refused (its queue was full then).
    std::vector<WorldObjState2> all(1200);
    for (size_t i = 0; i < all.size(); ++i) all[i].key = static_cast<uint16_t>(i * 2);  // keys with gaps
    const size_t clients = 15, ring_cap = HostCore::kWorldStatesCap;
    WorldCatchUp cu;
    for (int s = 0; s < static_cast<int>(clients); ++s) cu.add(s);
    std::vector<std::vector<uint16_t>> got(clients);
    size_t ring = 0, refused = 0, completed = 0, gave_up = 0, ticks = 0, refuse3 = 2, max_ring = 0;
    for (; ticks < 2000 && !cu.empty(); ++ticks) {
        for (int m = 0; m < 4; ++m) {  // the normal stream first, one entry per client
            if (ring + clients <= ring_cap) ring += clients;
            else ++refused;
        }
        cu.step(all.data(), all.size(), kCatchUpPerTick,
                [&](int slot, const WorldObjState2* r, size_t n) {
                    if (slot == 3 && refuse3 > 0) {
                        --refuse3;
                        return false;
                    }
                    if (ring >= ring_cap) {
                        ++refused;
                        return false;
                    }
                    ++ring;
                    for (size_t k = 0; k < n; ++k) got[static_cast<size_t>(slot)].push_back(r[k].key);
                    return true;
                },
                [&](int, bool complete) { complete ? ++completed : ++gave_up; });
        max_ring = (std::max)(max_ring, ring);
        ring = ring > 128 ? ring - 128 : 0;
    }
    bool every = true;
    for (const auto& g : got) {
        every = every && g.size() == all.size();
        for (size_t i = 0; every && i < g.size(); ++i) every = g[i] == all[i].key;
    }
    tprintf("    catch-up: %zu clients x %zu objects in %zu ticks, the ring at most %zu of %zu\n", clients, all.size(),
                ticks, max_ring, ring_cap);
    expect(every && refused == 0 && completed == clients && gave_up == 0 && max_ring <= ring_cap,
           "catch-up: 15 joiners of a 1,200-object mission each get every state once, in order, none refused or lost");
    const size_t msgs = clients * ((all.size() + kWorldStatesMax - 1) / kWorldStatesMax);
    expect(ticks <= msgs / kCatchUpPerTick + 3, "catch-up: at the budget of 4 messages a tick, no tick wasted");

    WorldCatchUp gone;  // a joiner that left: every send refused
    gone.add(9);
    size_t gone_done = 0;
    bool gone_complete = true;
    for (int i = 0; i < WorldCatchUp::kGiveUp + 5; ++i)
        gone.step(all.data(), all.size(), kCatchUpPerTick, [](int, const WorldObjState2*, size_t) { return false; },
                  [&](int, bool c) {
                      ++gone_done;
                      gone_complete = c;
                  });
    expect(gone.empty() && gone_done == 1 && !gone_complete, "catch-up: a joiner that refuses every send is given up once");
}

// Task 5b: the creation pass keys its spawn draws, so two PCs whose passes draw a different number of times between
// decisions (another seat, other install content) still spawn the same slots.
void spawn_slots_match() {
    using namespace LazyWorks::SF2Patch::hooks;
    tprintf("spawn draws keyed per slot\n");
    // A stand-in for RND: 4096 values in [0,1) from the seed, one shared index.
    struct Rnd {
        float t[kRndTableSize];
        uint32_t index = 0;
        explicit Rnd(uint32_t seed) {
            uint32_t x = seed * 2654435761u + 1u;
            for (float& v : t) {
                x = x * 1664525u + 1013904223u;
                v = static_cast<float>(x >> 8) / 16777216.0f;
            }
        }
        int chance(int pct) {  // SingleMission's Chance: no draw for 100 or 0
            if (pct > 99) return 1;
            if (pct < 1) return 0;
            const int d = static_cast<int>(t[index++ & 0xfff] * 100.0f);
            return d <= pct ? 1 : 0;
        }
    };
    const int kSlots = 120;
    std::vector<int> pct(kSlots);
    for (int i = 0; i < kSlots; ++i) pct[i] = i == 0 ? 100 : 20 + (i * 37) % 70;
    // extra[i]: the draws slot i's creation makes on this PC (only for a slot that spawned).
    auto pass = [&](uint32_t seed, bool keyed, const std::vector<int>& extra, SpawnDrawLog* log) {
        auto r = std::make_unique<Rnd>(seed);
        std::vector<bool> spawned(kSlots);
        r->index += 17;  // draws before the first decision (the help flight's picks)
        for (int i = 0; i < kSlots; ++i) {
            if (keyed) {
                const uint32_t before = r->index, set = spawn_draw_index(seed, SpawnSite::Flight, static_cast<uint32_t>(i));
                r->index = set;
                if (log) log->add(i, SpawnSite::Flight, before, set);
            }
            spawned[i] = r->chance(pct[i]) != 0;
            if (spawned[i]) r->index += static_cast<uint32_t>(extra[i]);
        }
        return spawn_map(spawned);
    };
    std::vector<int> host(kSlots), client(kSlots);
    for (int i = 0; i < kSlots; ++i) {
        host[i] = 30 + i % 7;
        client[i] = host[i] + (i == 0 ? 197 : (i % 11 == 3 ? 4 : 0));  // the client's player flight draws more, and some types
    }
    int differ_unkeyed = 0, differ_keyed = 0;
    std::string map_any;
    for (uint32_t seed = 1; seed <= 50; ++seed) {
        differ_unkeyed += pass(seed * 7919u, false, host, nullptr) != pass(seed * 7919u, false, client, nullptr);
        const std::string a = pass(seed * 7919u, true, host, nullptr), b = pass(seed * 7919u, true, client, nullptr);
        differ_keyed += a != b;
        if (seed == 1) map_any = a;
    }
    tprintf("    50 seeds: unkeyed passes differ in %d, keyed in %d\n", differ_unkeyed, differ_keyed);
    expect(differ_unkeyed > 40 && differ_keyed == 0,
           "spawn_slots_match: with other draw counts per slot, the unkeyed passes spawn other slots and the keyed ones the same");
    const size_t ones = static_cast<size_t>(std::count(map_any.begin(), map_any.end(), '1'));
    expect(map_any.size() == kSlots && map_any[0] == '1' && ones > 30 && ones < 110,
           "spawn_slots_match: the keyed pass still spawns by RandomChance (the 100% slot always, about half of the rest)");

    // The index: in the table, the same for the same inputs, other for another seed, site or slot.
    bool range = true;
    int same_neighbour = 0;
    for (uint32_t k = 0; k < 1000; ++k) {
        const uint32_t v = spawn_draw_index(42, SpawnSite::Ground, k);
        range = range && v < kRndTableSize && v == spawn_draw_index(42, SpawnSite::Ground, k);
        same_neighbour += v == spawn_draw_index(42, SpawnSite::Ground, k + 1);
    }
    expect(range && same_neighbour < 5 && spawn_draw_index(1, SpawnSite::Flight, 3) != spawn_draw_index(2, SpawnSite::Flight, 3) &&
               spawn_draw_index(1, SpawnSite::Flight, 3) != spawn_draw_index(1, SpawnSite::Ground, 3) &&
               spawn_draw_index(1, SpawnSite::Flight, 3) != spawn_draw_index(1, SpawnSite::FillerDensity, 3) &&
               spawn_draw_index(1, SpawnSite::HelpFlight, 0) != spawn_draw_index(1, SpawnSite::Flight, 0) &&
               spawn_draw_index(1, SpawnSite::PlayerCalls, 0) != spawn_draw_index(1, SpawnSite::HelpFlight, 0),
           "spawn draws: the keyed index is in the table, stable, and changes with the seed, the site and the slot");

    // The manifest's per-slot draws: the host and the client name the slot whose creation drew differently.
    SpawnDrawLog lh, lc;
    pass(7919u, true, host, &lh);
    pass(7919u, true, client, &lc);
    const std::string dh = lh.slot_draws(), dc = lc.slot_draws();
    const std::string first_h = dh.substr(0, dh.find(' ')), first_c = dc.substr(0, dc.find(' '));
    expect(lh.decisions() == kSlots && lh.count(SpawnSite::Flight) == kSlots && first_h == "0:30" && first_c == "0:227" &&
               dh != dc && spawn_map_hash(dh) != spawn_map_hash(dc),
           "spawn draws: slot_draws gives each slot's creation draws (slot 0: 30 on the host, 227 on the client)");
    SpawnDrawLog lp;
    lp.add(-1, SpawnSite::Placed, 5, 9);
    lp.add(-1, SpawnSite::Placed, 5, 9);
    lp.add(4, SpawnSite::Ground, 10, 20);
    expect(lp.placed() == 2 && lp.decisions() == 1 && lp.slot_draws().empty() && spawn_map({true, false, true}) == "101" &&
               spawn_map_hash("101") != spawn_map_hash("100"),
           "spawn draws: placed records are only counted; the map is one character per slot, hashed");
}

// Task 5b review minors: a rebuilt table keeps the joiners that were still catching up, and a table sent again is not
// taken as a new one.
void world_table_resend_tests() {
    tprintf("key table resend and catch-up restart\n");
    std::vector<WorldObjState2> all(100);
    for (size_t i = 0; i < all.size(); ++i) all[i].key = static_cast<uint16_t>(i);
    WorldCatchUp cu;
    cu.add(2);
    std::vector<uint16_t> got;
    auto take = [&](int, const WorldObjState2* r, size_t n) {
        for (size_t k = 0; k < n; ++k) got.push_back(r[k].key);
        return true;
    };
    size_t done = 0;
    cu.step(all.data(), all.size(), 1, take, [&](int, bool) { ++done; });
    const size_t before = got.size();
    cu.restart();
    for (int i = 0; i < 10 && !cu.empty(); ++i) cu.step(all.data(), all.size(), 1, take, [&](int, bool) { ++done; });
    expect(before == kWorldStatesMax && cu.empty() && done == 1 && got.size() == before + all.size() && got[before] == 0,
           "catch-up: a rebuilt table restarts a joiner that was catching up from its first key instead of dropping it");

    std::vector<WorldKeySlot> slots(200);
    for (size_t i = 0; i < slots.size(); ++i) slots[i] = {static_cast<uint16_t>(i), 2, static_cast<uint32_t>(i * 3)};
    auto send_all = [&](KeyTableAssembly& as, uint8_t table, const std::vector<WorldKeySlot>& v) {
        uint8_t buf[kWorldMaxMessage];
        const size_t parts = (v.size() + kKeySlotsPerPart - 1) / kKeySlotsPerPart;
        int completed = 0;
        for (size_t p = 0; p < parts; ++p) {
            const size_t first = p * kKeySlotsPerPart, n = (std::min)(kKeySlotsPerPart, v.size() - first);
            const size_t len = encode_key_table_part(0x1234u, table, static_cast<uint8_t>(p), static_cast<uint8_t>(parts),
                                                     v.data() + first, n, buf, sizeof(buf));
            WorldKeyTableHead h{};
            const WorldKeySlot* r = nullptr;
            if (len && decode_key_table_part(buf, len, h, &r) == Status::Ok && as.add(h, r)) ++completed;
        }
        return completed;
    };
    KeyTableAssembly as;
    const int first = send_all(as, 3, slots), again = send_all(as, 3, slots);
    std::vector<WorldKeySlot> changed = slots;
    changed[150].members = 0;
    const int other = send_all(as, 3, changed), next = send_all(as, 4, changed);
    expect(first == 1 && again == 0 && other == 1 && next == 1 && as.table_id() == 4 && as.slots()[150].members == 0,
           "keys: the same table again is not new (no second log line); another content or table id is");
}

void world_stream_tests() {
    tprintf("world stream\n");
    expect(sizeof(WorldObjState) == 35 && sizeof(WorldEventRec) == 8 && kWorldEventsBytes == 525,
           "stream: sizes (a seat's pose 35; events 8 each, 525)");
    ObjPose p{{123456.789, -98765.4321, 3048.25}, {250.0f, -31.5f, 4.2f}, {0.2f, 3.1f, -1.4f}, {0.05f, -0.3f, 1.2f}};
    WorldObjState q{};
    quantise(p, &q);
    ObjPose r{};
    dequantise(q, &r);
    bool close = true;
    for (int i = 0; i < 3; ++i) {
        close = close && std::fabs(r.pos[i] - p.pos[i]) <= 0.005 && std::fabs(r.vel[i] - p.vel[i]) <= 0.025f &&
                std::fabs(r.rates[i] - p.rates[i]) <= 0.0005f;
        double da = std::fmod(std::fabs(r.ang[i] - p.ang[i]), 6.283185307);
        if (da > 3.14159265) da = 6.283185307 - da;
        close = close && da <= 0.0001;
    }
    expect(close, "stream: quantisation within half a step (5 mm, 2.5 cm/s, 0.0001 rad, 0.0005 rad/s)");
    ObjPose big{{1e9, -1e9, std::numeric_limits<double>::quiet_NaN()}, {5000, -5000, 0}, {0, 0, 0}, {100, -100, 0}};
    quantise(big, &q);
    expect(q.pos[0] == INT32_MAX && q.pos[1] == INT32_MIN && q.pos[2] == 0 && q.vel[0] == INT16_MAX &&
               q.vel[1] == INT16_MIN && q.rates[0] == INT16_MAX,
           "stream: out-of-range values clamp, NaN gives 0");
    ObjPose wrap{{0, 0, 0}, {0, 0, 0}, {3.14159265358979f, -3.14159265358979f, 7.0f}, {0, 0, 0}};
    quantise(wrap, &q);
    dequantise(q, &r);
    expect(std::fabs(std::fabs(r.ang[0]) - 3.14159265f) < 0.001f && std::fabs(r.ang[2] - (7.0f - 6.2831853f)) < 0.001f,
           "stream: angles wrap into -pi..pi");

    std::vector<WorldObjState2> recs(kWorldStatesMax + 1);
    for (size_t i = 0; i < recs.size(); ++i) recs[i].key = static_cast<uint16_t>(i);
    uint8_t b[1100];
    size_t msgs = 0, total = 0;
    world_batches(recs.data(), 60, kWorldStatesMax, [&](const WorldObjState2*, size_t k) {
        ++msgs;
        total += k;
    });
    expect(msgs == 2 && total == 60, "stream: 60 states make 2 messages");
    WorldEventRec ev[3] = {{kEventDestroyed, 1, 3, 1, 0}, {kEventAwake, 1, 4, 0, 0}, {kEventPlacedDamage, 3, 12, 7, 60}};
    WorldEventsHead eh{};
    const WorldEventRec* er = nullptr;
    const size_t en = encode_world_events(2, 5000, ev, 3, b, sizeof(b));
    expect(en == 13 + 24 && decode_world_events(b, en, eh, &er) == Status::Ok && eh.count == 3 && er[2].value == 60,
           "stream: events round-trip");

    expect(world_send_interval(5000) == 0.1 && world_send_interval(50000) == 0.5 && world_send_interval(200000) == 1.0 &&
               world_send_interval(std::numeric_limits<double>::quiet_NaN()) == 1.0,
           "stream: 10 Hz near (< 20 km), 2 Hz to 80 km, 1 Hz beyond");

    WorldEventTracker tr;
    std::vector<WorldEventRec> out;
    WorldSeen s0;
    s0.alive = true;
    s0.asleep = true;
    tr.observe(1, 5, 0, s0, &out);
    const bool first_silent = out.empty();
    WorldSeen s1 = s0;
    s1.asleep = false;
    s1.awake = true;
    tr.observe(1, 5, 0, s1, &out);
    WorldSeen s2 = s1;
    s2.level = 3;
    tr.observe(1, 5, 0, s2, &out);
    WorldSeen s3 = s2;
    s3.alive = false;
    s3.level = 5;
    tr.observe(1, 5, 0, s3, &out);
    tr.observe(1, 5, 0, s3, &out);  // nothing more once destroyed
    WorldSeen fl;
    fl.waypoint = 2;
    tr.observe(1, 4, kFlightKey, fl, &out);  // first sighting: remembered
    fl.waypoint = 3;
    tr.observe(1, 4, kFlightKey, fl, &out);
    tr.observe(1, 4, kFlightKey, fl, &out);  // unchanged: nothing
    WorldSeen pl;
    tr.observe(3, 12, 7, pl, &out);
    pl.level = 40;
    tr.observe(3, 12, 7, pl, &out);
    expect(first_silent && out.size() == 4 && out[0].event == kEventAwake && out[1].event == kEventDestroyed &&
               out[2].event == kEventWaypoint && out[2].value == 3 && out[2].b == kFlightKey &&
               out[3].event == kEventPlacedDamage && out[3].value == 40,
           "stream: events on change only: awake, destroyed once, a flight's waypoint, placed damage delta");

    // Bytes per second, the T6 estimate: 8 objects near (10 Hz) + 17 far (1 Hz) a second.
    const size_t per_s = world_states_bytes(8) * 10 + world_states_bytes(17);
    tprintf("    estimate: 25 movers (8 near) = %zu bytes/s of states before UDP/ENet headers\n", per_s);
    expect(per_s < 4000, "stream: a typical mission's states stay under 4 KB/s");

    // Loopback: the host core's world queue reaches a welcomed client core's world ring.
    FakeHost h;
    if (!h.start()) return expect(false, "stream loopback: host core");
    auto c = std::make_unique<ClientCore>();
    c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth());
    CcRx rx;
    const bool welcomed = cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
    const bool sent = h.core.send_world(h.slot, h.gen, b, en, true) &&
                      h.core.send_world(h.slot, h.gen, b, 0, false) == false;
    uint8_t sb[1100];
    const size_t sn = encode_world_states(1, 1000, 0, recs.data(), kWorldStatesMax, sb, sizeof(sb));
    const bool sent2 = h.core.send_world(h.slot, h.gen, sb, sn, false);
    WorldPacket got[8];
    size_t ng = 0;
    bool have_e = false, have_s = false;
    cc_run(&h, nullptr, *c, rx, 3.0, [&] {
        ng = c->poll_world(got, 8);
        for (size_t i = 0; i < ng; ++i) {
            have_e = have_e || peek_world_type(got[i].data, got[i].len) == 24;
            have_s = have_s || (peek_world_type(got[i].data, got[i].len) == 23 && got[i].len == kWorldStatesBytes);
        }
        return have_e && have_s;
    });
    expect(welcomed && sent && sent2 && have_e && have_s && c->counters().world >= 2,
           "stream loopback: events (reliable) and a full states message (unreliable) arrive");
    c->stop(false);
    h.core.stop(false);
}

void world_snapshot_tests() {
    tprintf("world snapshot\n");
    expect(sizeof(WorldSnapshotMsg) == 15, "snapshot: a 15-byte head, then WorldEvents parts");
    WorldEventTracker tr;
    std::vector<WorldEventRec> ev;
    WorldSeen awake;
    awake.awake = true;
    tr.observe(1, 2, 0, awake, &ev);
    WorldSeen dead;
    dead.alive = false;
    tr.observe(1, 3, 1, dead, &ev);
    WorldSeen sleeping;
    sleeping.asleep = true;
    tr.observe(1, 3, 0, sleeping, &ev);
    WorldSeen placed;
    placed.level = 40;
    tr.observe(3, 12, 7, placed, &ev);
    WorldSeen intact;
    tr.observe(3, 12, 8, intact, &ev);
    WorldSeen flight;
    flight.waypoint = 4;
    tr.observe(1, 2, kFlightKey, flight, &ev);
    std::vector<WorldEventRec> snap;
    tr.snapshot(&snap);
    // Everything above was the mission's start: only the flight's waypoint differs from what a fresh copy has.
    expect(ev.empty() && snap.size() == 1 && snap[0].event == kEventWaypoint && snap[0].value == 4,
           "snapshot: the start state is not resent (only the flights' waypoints)");
    // The host flies alone: a kill, a building hit, a flight woken, then a client joins.
    WorldSeen killed;
    killed.alive = false;
    tr.observe(1, 2, 0, killed, &ev);
    WorldSeen hit;
    hit.level = 70;
    tr.observe(3, 12, 8, hit, &ev);
    WorldSeen woke = sleeping;
    woke.asleep = false;
    woke.awake = true;
    tr.observe(1, 3, 0, woke, &ev);
    snap.clear();
    tr.snapshot(&snap);
    bool has_kill = false, has_hit = false, has_wake = false, has_old_dead = false;
    for (const auto& r : snap) {
        has_kill = has_kill || (r.event == kEventDestroyed && r.a == 2 && r.b == 0);
        has_old_dead = has_old_dead || (r.event == kEventDestroyed && r.a == 3 && r.b == 1);
        has_hit = has_hit || (r.event == kEventPlacedDamage && r.b == 8 && r.value == 70);
        has_wake = has_wake || (r.event == kEventAwake && r.a == 3 && r.b == 0);
    }
    expect(has_kill && has_hit && has_wake && !has_old_dead,
           "snapshot: the first joiner gets every death, hit and wake-up since the start (not what was dead at the start)");
    std::vector<WorldEventRec> wps;
    tr.waypoints(&wps);
    expect(wps.size() == 1 && wps[0].value == 4, "snapshot: the periodic waypoint resend lists every flight");
    WorldSnapshotMsg h{};
    h.mission_id = 9;
    h.host_ms = 600000;
    h.records = 5;
    h.parts = 1;
    uint8_t b[32];
    WorldSnapshotMsg r{};
    expect(encode(h, b, sizeof(b)) == 15 && peek_world_type(b, 15) == 26 && decode(b, 15, r) == Status::Ok &&
               r.host_ms == 600000 && r.parts == 1,
           "snapshot: head round trip");
    tprintf("    estimate: 150 records = 3 parts, %zu bytes once per join\n",
                sizeof(WorldSnapshotMsg) + 3 * sizeof(WorldEventsHead) + 150 * sizeof(WorldEventRec));
    // The client core takes the head and its parts into the never-dropped ring, in order.
    FakeHost fh;
    if (!fh.start()) return expect(false, "snapshot loopback: host core");
    auto c = std::make_unique<ClientCore>();
    c->start("127.0.0.1", fh.core.port(), cc_hello(0), cc_client_log, test_auth());
    CcRx rx;
    const bool welcomed = cc_run(&fh, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
    uint8_t e[600];
    const size_t en = encode_world_events(1, 600000, snap.data(), snap.size(), e, sizeof(e));
    const bool sent = fh.core.send_world(fh.slot, fh.gen, b, 15, true) && fh.core.send_world(fh.slot, fh.gen, e, en, true);
    WorldPacket got[4];
    std::vector<uint8_t> order;
    cc_run(&fh, nullptr, *c, rx, 3.0, [&] {
        const size_t n = c->poll_world(got, 4);
        for (size_t i = 0; i < n; ++i) order.push_back(peek_world_type(got[i].data, got[i].len));
        return order.size() >= 2;
    });
    expect(welcomed && sent && order.size() == 2 && order[0] == 26 && order[1] == 24,
           "snapshot loopback: the head, then its events, reach the client in order");
    c->stop(false);
    fh.core.stop(false);
}

void world_avatar_tests() {
    tprintf("world jet state\n");
    expect(sizeof(AvatarStateMsg) == 20, "jet state: 20 bytes (reliable, on change)");
    AvatarStateMsg a{};
    a.peer = 2;
    a.seq = 7;
    a.radar_mode = 3;
    a.target_kind = 1;
    a.target_a = 4;
    a.target_b = 1;
    a.config = 0x0900;
    uint8_t b[32];
    AvatarStateMsg r{};
    expect(encode(a, b, sizeof(b)) == 20 && peek_world_type(b, 20) == 25 && decode(b, 20, r) == Status::Ok &&
               r.peer == 2 && r.radar_mode == 3 && r.target_a == 4 && r.config == 0x0900 &&
               decode(b, 19, r) == Status::Truncated,
           "jet state: round trip");
    expect(radar_mode_of(1, 0, false) == 0 && radar_mode_of(2, 1, false) == 1 && radar_mode_of(3, 2, true) == 2 &&
               radar_mode_of(4, 3, true) == 3 && radar_mode_of(4, 3, false) == 1 && radar_mode_of(5, 0, false) == 0,
           "jet state: radar block to detect-interface mode (off, search, track, lock; ground map off)");
    AvatarStateMsg p = a;
    p.seq = 8;
    expect(!avatar_state_differs(a, p), "jet state: only the visible fields count as a change");
    p.config = 0x0100;
    expect(avatar_state_differs(a, p), "jet state: a configuration change is a change");
    AvatarStateMsg none{};
    expect(avatar_lock_started(none, a) && !avatar_lock_started(a, a), "jet state: the RWR hears a new lock once");
    AvatarStateMsg other = a;
    other.target_b = 2;
    expect(avatar_lock_started(a, other), "jet state: a lock on another target warns that target");
    tprintf("    estimate: a state change is 20 bytes; a few per minute (locks, gear, flaps)\n");
    AvatarStateCache cache;
    AvatarStateMsg host{}, c1{}, c2{};
    host.peer = 0;
    host.config = 0x0800;  // gear down
    c1.peer = 1;
    c1.radar_mode = 3;
    c2.peer = 2;
    cache.set(host);
    cache.set(c1);
    cache.set(c2);
    AvatarStateMsg got[5];
    const size_t n2 = cache.for_joiner(2, got);
    expect(n2 == 2 && got[0].peer == 0 && got[0].config == 0x0800 && got[1].peer == 1 && got[1].radar_mode == 3,
           "jet state: a joiner gets the host's and the other clients' current states, not its own");
    cache.forget(2);
    cache.forget(1);
    const size_t n3 = cache.for_joiner(2, got);
    expect(n3 == 1 && got[0].peer == 0, "jet state: a reconnecting client gets the current lock and gear of who is left");
}

void world_seat_rule_tests() {
    tprintf("world seats and queues\n");
    {
        SeatBook book;
        book.reset(SeatPlan{3, 0});  // two seats to give: #2 and #3
        const int a = book.claim(0xA), b = book.claim(0xB);
        expect(a == 1 && b == 2 && book.claim(0xC) == -1, "seat book: two seats, the third client gets none");
        book.release(0xA);
        expect(!book.active(0xA) && book.claim(0xA) == 1 && book.active(0xA),
               "seat book: a released seat comes back to the same tag");
        book.release(0xA);
        expect(book.claim(0xC) == 1 && book.claim(0xA) == -1,
               "seat book: with no free seat left, a new client takes the released one; its old owner then gets none");
        book.release(0xC);
        book.release(0xB);
        expect(book.claim(0xA) == 1 || book.claim(0xA) == 2, "seat book: a seat is free again after the others leave");
        expect(book.claim(0) == -1, "seat book: tag 0 never gets a seat");
    }
    {
        const SeatPlan host1{4, 0}, host2{4, 1}, pair{2, 0};
        int taken[3] = {};
        const int a1 = assign_seat(host1, taken, 0);
        taken[0] = a1;
        const int a2 = assign_seat(host1, taken, 1);
        expect(a1 == 1 && a2 == 2, "seats: the host flies #1: clients get #2, then #3");
        const int b1 = assign_seat(host2, taken, 0);
        taken[0] = b1;
        const int b2 = assign_seat(host2, taken, 1);
        expect(b1 == 0 && b2 == 2, "seats: the host flies #2: clients get #1, then #3");
        taken[0] = 1;
        expect(assign_seat(pair, taken, 1) == -1 && assign_seat(SeatPlan{}, taken, 0) == -1,
               "seats: none free in a two-ship with one client, or without a plan");
    }
    {
        HostCore core;  // not started: the seat table and the queues work without the thread
        core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{4, 1});
        const int s1 = core.seat_for(0xAAAA), s2 = core.seat_for(0xBBBB);
        expect(s1 == 0 && s2 == 2 && core.seat_for(0xAAAA) == 0 && core.seat_for(0) == -1 && core.mission_id() == 77,
               "seats: two clients by tag, the same tag keeps its seat, tag 0 gets none");
        core.set_mission(std::vector<uint8_t>(10, 2), 78, 10, SeatPlan{4, 0});
        expect(core.seat_for(0xBBBB) == 1 && core.seat_plan().host_member == 0,
               "seats: a new mission gives the seats out again");
        uint8_t m[100] = {};
        size_t states = 0, events = 0;
        while (core.send_world(0, 0, m, sizeof(m), false)) ++states;
        while (core.send_world(0, 0, m, sizeof(m), true)) ++events;
        expect(states == HostCore::kWorldStatesCap && events == HostCore::kWorldEventsCap,
               "queues: a full states queue leaves the events' queue free (then 256 events)");
    }
    {  // the client's events ring: never dropped; full ends the session (QueueFull)
        FakeHost h;
        if (!h.start()) return expect(false, "queues loopback: host core");
        auto c = std::make_unique<ClientCore>();
        c->start("127.0.0.1", h.core.port(), cc_hello(0), cc_client_log, test_auth());
        CcRx rx;
        const bool welcomed = cc_run(&h, nullptr, *c, rx, 5.0, [&] { return rx.has(ClientEvent::Welcome); });
        WorldEventRec ev{kEventAwake, 1, 1, 0, 0};
        uint8_t b[64];
        const size_t n = encode_world_events(1, 0, &ev, 1, b, sizeof(b));
        size_t sent = 0;
        const bool ended = cc_run(&h, nullptr, *c, rx, 8.0, [&] {
            for (int k = 0; k < 32 && sent < 400; ++k)
                if (h.core.send_world(h.slot, h.gen, b, n, true)) ++sent;
            return rx.has(ClientEvent::Disconnected);
        });
        expect(welcomed && ended && rx.ev.back().reason == static_cast<uint8_t>(ClientEnd::QueueFull) &&
                   c->counters().world == ClientCore::kWorldEventsIn,
               "queues: a client that does not drain 256 world events ends with QueueFull, none silently dropped");
        c->stop(false);
        h.core.stop(false);
    }
}

void world_mission_tests() {
    tprintf("world mission transfer\n");
    // Sizes are part of the wire format (v3); a chunk stays under ENet's 1,024-byte packet limit and one datagram.
    expect(sizeof(MissionRequestMsg) == 12 && sizeof(MissionOfferMsg) == 23 && sizeof(MissionChunkHead) == 12 &&
               kMissionChunkMax == 972 && kMissionChunkMax < 1200,
           "mission: message sizes (12, 23, 12 + 960)");
    uint8_t b[kMissionChunkMax + 8];
    MissionRequestMsg rq{};
    rq.have_id = 7;
    MissionRequestMsg rq2{};
    expect(encode(rq, b, sizeof(b)) == 12 && peek_world_type(b, 12) == 20 && decode(b, 12, rq2) == Status::Ok &&
               rq2.have_id == 7 && decode(b, 11, rq2) == Status::Truncated,
           "mission: request round trip");
    MsgType mt{};
    expect(peek_type(b, 12, mt) == Status::BadType, "mission: the v2-style peek_type does not take world types");

    std::vector<uint8_t> msn(70000);
    for (size_t i = 0; i < msn.size(); ++i) msn[i] = static_cast<uint8_t>((i % 2) ? 0 : "[AircraftMission001]\n"[i / 2 % 21]);
    const std::string sidecar = "version=1\nseed=12345\ndensity=3\n";
    std::vector<uint8_t> packed;
    uint32_t id = 0, raw = 0;
    expect(pack_mission(sidecar, msn, &packed, &id, &raw) && id != 0 && raw == 16 + sidecar.size() + msn.size() &&
               packed.size() < msn.size() / 4,
           "mission: pack compresses a UTF-16 ini");
    std::string side2;
    std::vector<uint8_t> msn2;
    const char* why = "";
    expect(unpack_mission(packed, id, raw, &side2, &msn2, &why) && side2 == sidecar && msn2 == msn,
           "mission: unpack gives the same sidecar and file");
    std::vector<uint8_t> bad = packed;
    bad[bad.size() / 2] ^= 0x5a;
    expect(!unpack_mission(bad, id, raw, &side2, &msn2, &why), "mission: a corrupted package is refused (CRC)");
    expect(!unpack_mission(packed, id, raw + 1, &side2, &msn2, &why), "mission: a wrong unpacked size is refused");

    MissionOfferMsg o{};
    o.status = kOfferOk;
    o.mission_id = id;
    o.packed_bytes = static_cast<uint32_t>(packed.size());
    o.raw_bytes = raw;
    o.chunk_bytes = kMissionChunkData;
    o.chunk_count = static_cast<uint16_t>(mission_chunk_count(packed.size()));
    MissionOfferMsg o2{};
    expect(encode(o, b, sizeof(b)) == 23 && decode(b, 23, o2) == Status::Ok && o2.chunk_count == o.chunk_count,
           "mission: offer round trip");
    MissionAssembly as;
    expect(as.begin(o) && as.count() == o.chunk_count, "mission: assembly accepts the offer");
    MissionOfferMsg wrong = o;
    wrong.chunk_count++;
    MissionAssembly as2;
    expect(!as2.begin(wrong), "mission: an offer with an inconsistent chunk count is refused");
    // Last chunk first, then the rest in order, one duplicate.
    bool order_ok = true;
    for (int k = 0; k <= o.chunk_count; ++k) {
        const uint16_t i = static_cast<uint16_t>(k == 0 ? o.chunk_count - 1 : k - 1);
        const size_t n = encode_mission_chunk(id, i, packed.data(), packed.size(), b, sizeof(b));
        MissionChunkHead ch{};
        const uint8_t* pl = nullptr;
        order_ok = order_ok && n > 12 && n <= kMissionChunkMax && decode_mission_chunk(b, n, ch, &pl) == Status::Ok;
        const MissionAssembly::Add r = as.add(ch, pl);
        if (k == o.chunk_count) order_ok = order_ok && r == MissionAssembly::Add::Duplicate;
        else if (k == o.chunk_count - 1) order_ok = order_ok && r == MissionAssembly::Add::Done;
        else order_ok = order_ok && r == MissionAssembly::Add::Ok;
    }
    expect(order_ok && as.complete() && as.bytes() == packed, "mission: chunks reassemble out of order, duplicates ignored");
    expect(encode_mission_chunk(id, o.chunk_count, packed.data(), packed.size(), b, sizeof(b)) == 0,
           "mission: no chunk past the end");
    {
        const size_t n = encode_mission_chunk(id, 0, packed.data(), packed.size(), b, sizeof(b));
        MissionChunkHead ch{};
        const uint8_t* pl = nullptr;
        expect(decode_mission_chunk(b, n - 1, ch, &pl) == Status::Truncated &&
                   decode_mission_chunk(b, n + 1, ch, &pl) == Status::Oversized,
               "mission: chunk length must match its head");
        ch.mission_id = id + 1;
        MissionAssembly as3;
        as3.begin(o);
        decode_mission_chunk(b, n, ch, &pl);
        ch.mission_id = id + 1;
        expect(as3.add(ch, pl) == MissionAssembly::Add::Bad, "mission: a chunk of another mission is refused");
    }

    // Loopback: the host core answers a fetch with "none", then sends the mission once it is set.
    if (enet_initialize() != 0) {
        expect(false, "mission loopback: enet_initialize");
        return;
    }
    {
        HostCore core;
        static std::atomic<int> none_seen{0};
        none_seen = 0;
        core.start("127.0.0.1", 0, [](const char* line) {
            if (std::strstr(line, "none yet")) none_seen.fetch_add(1);
        }, test_key());
        for (int i = 0; i < 2000 && core.state() != HostCore::State::Running; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto wait_take = [](MissionFetch& f, std::vector<uint8_t>* g, MissionOfferMsg* o, int ms) {
            for (int i = 0; i < ms / 10; ++i) {
                if (f.take(g, o)) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };
        auto fetch = std::make_unique<MissionFetch>();
        const bool started = fetch->start("127.0.0.1", core.port(), 0x1234u, test_auth(), nullptr, 200);
        for (int i = 0; i < 300 && none_seen.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        expect(started && none_seen.load() >= 1 && fetch->state() == MissionFetch::State::Running,
               "mission loopback: the host says none yet, the fetch keeps asking");
        core.set_mission(packed, id, raw, SeatPlan{4, 1});  // the host flies #2
        std::vector<uint8_t> got;
        MissionOfferMsg go{};
        expect(wait_take(*fetch, &got, &go, 10000) && got == packed && go.mission_id == id && go.seat == 0 &&
                   go.host_seat == 1 && !fetch->take(&got, &go),
               "mission loopback: the fetch receives the mission once; the host (#2) gives it seat #1");
        std::this_thread::sleep_for(std::chrono::milliseconds(700));  // a few polls: the host answers Same
        expect(core.missions_sent() == 1 && fetch->latest_id() == id && !fetch->take(&got, &go),
               "mission loopback: later polls of the same mission send nothing (Same)");
        // The host changes its mission in the menus: the poll fetches it before the next Accept.
        std::vector<uint8_t> msn_b = msn;
        msn_b[10] ^= 1;
        std::vector<uint8_t> packed_b;
        uint32_t id_b = 0, raw_b = 0;
        pack_mission(sidecar, msn_b, &packed_b, &id_b, &raw_b);
        core.set_mission(packed_b, id_b, raw_b, SeatPlan{4, 1});
        expect(wait_take(*fetch, &got, &go, 10000) && go.mission_id == id_b && got == packed_b &&
                   fetch->latest_id() == id_b && core.missions_sent() == 2,
               "mission loopback: a new host mission is fetched by the next poll");
        // Seats: released when the client's connections close, given back to the same tag while still free.
        const uint8_t seat_a = go.seat;
        fetch->stop();
        fetch.reset();
        for (int i = 0; i < 200 && core.seat_active(0x1234u); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        expect(!core.seat_active(0x1234u), "seats: a closed fetch connection releases its seat");
        auto again = std::make_unique<MissionFetch>();
        again->start("127.0.0.1", core.port(), 0x1234u, test_auth(), nullptr, 200);
        const bool back = wait_take(*again, &got, &go, 10000);
        expect(back && go.seat == seat_a, "seats: a restarted client with the same tag gets its old seat back");
        again->stop();
        core.stop(false);
    }
    enet_deinitialize();
}

void world_seat_tests() {
    using namespace LazyWorks::SF2Patch::hooks;
    tprintf("world seat\n");
    expect(decide_seat(1, 2).apply && decide_seat(1, 2).member == 1, "world seat: 1-2 in a two-ship");
    expect(decide_seat(3, 4).apply && decide_seat(3, 4).member == 3, "world seat: 1-4 in a four-ship");
    expect(!decide_seat(1, 1).apply && !decide_seat(2, 2).apply, "world seat: too few members is stock");
    expect(!decide_seat(0, 4).apply && !decide_seat(-1, 4).apply, "world seat: 0 or none is stock");
    expect(!decide_seat(1, 0).apply && !decide_seat(1, 49).apply, "world seat: implausible member count is stock");
    expect(parse_seat(L"1") == 1 && parse_seat(L"47") == 47 && parse_seat(L"254") == 254, "world seat: parse 1, 47 and 254");
    expect(waypoint_policy() == WaypointPolicy::FollowHost && apply_host_waypoint(WaypointPolicy::FollowHost, true) &&
               apply_host_waypoint(WaypointPolicy::OwnFlightChooses, false) &&
               !apply_host_waypoint(WaypointPolicy::OwnFlightChooses, true),
           "waypoints: follow the host for now; the later policy leaves only our own flight to us");
    expect(parse_seat(L"0") == -1 && parse_seat(L"255") == -1 && parse_seat(L"") == -1 && parse_seat(L"x") == -1 &&
               parse_seat(L"-1") == -1 && parse_seat(L"1 ") == -1 && parse_seat(nullptr) == -1,
           "world seat: parse refuses 0, 255, empty, junk");
}

void world_remote_tests() {
    using namespace LazyWorks::SF2Patch::hooks;
    tprintf("world remote\n");
    expect(should_mark_remote(0x01000003, 0x01000001, true), "world remote: an AI object is marked");
    expect(!should_mark_remote(0x01000001, 0x01000001, true), "world remote: the player is not marked");
    expect(!should_mark_remote(0x01000003, 0x01000001, false) && !should_mark_remote(0xffffffffu, 1, true),
           "world remote: unresolved or -1 ids are not marked");
    expect(block_damage(true, 0x40 | 0x3, 0x40), "world remote: damage to a REMOTEOBJECT object is blocked");
    expect(!block_damage(false, 0x40, 0x40), "world remote: nothing is blocked while the remote world is off");
    expect(!block_damage(true, 0x3, 0x40) && !block_damage(true, 0xffffffffu, 0),
           "world remote: a local object, or an unknown mask, is not blocked");
    expect(log_milestone(1) && log_milestone(10) && log_milestone(1000) && !log_milestone(2) && !log_milestone(11) &&
               !log_milestone(20) && !log_milestone(0),
           "world remote: log at 1, 10, 100, ...");
    RemoteCounts c;
    c.count(RemoteKind::Aircraft);
    c.count(RemoteKind::Aircraft);
    c.count(RemoteKind::Ground);
    c.count(RemoteKind::Placed);
    c.player = 1;
    expect(format_remote_counts(c) == "marked 2 aircraft, 1 ground-group members, 1 placed objects remote; player 1, "
                                      "already 0, unresolved 0, faulted 0",
           "world remote: counts line");
}

void world_files_tests() {
    using namespace LazyWorks::SF2Patch::hooks;
    tprintf("world files\n");
    ManifestEntry a;
    a.kind = ManifestEntry::Aircraft, a.a = 3, a.b = 1, a.type = "F-4E", a.side = 'F';
    a.pos[0] = 1234.5, a.pos[1] = -0.4, a.pos[2] = -1234.5;
    a.heading = -0.00001f, a.has_pose = true, a.has_id = true, a.id = 0x01000005;
    expect(format_manifest_line(a) == "A 003.01 type=F-4E side=F pos=1235,0,-1235 hdg=0.0 id=0x01000005",
           "world manifest: aircraft line, rounding, heading wrap");
    a.heading = 3.14159265f / 2;
    a.type.clear();
    expect(format_manifest_line(a) == "A 003.01 type=? side=F pos=1235,0,-1235 hdg=90.0 id=0x01000005",
           "world manifest: empty type, 90 degrees");
    expect(heading_tenths(6.2831f) == 0 && heading_tenths(-3.14159265f / 2) == 2700 &&
               heading_tenths(std::numeric_limits<float>::quiet_NaN()) == 0,
           "world manifest: heading wraps to 0..359.9");
    ManifestEntry g;
    g.kind = ManifestEntry::Ground, g.a = 40, g.b = -1, g.state = ManifestEntry::Absent;
    expect(format_manifest_line(g) == "G 040.-- absent", "world manifest: absent slot");
    ManifestEntry p;
    p.kind = ManifestEntry::Placed, p.a = 12, p.b = 7, p.state = ManifestEntry::Model;
    p.pos[0] = 10, p.pos[1] = 20, p.has_pose = true;
    expect(format_manifest_line(p) == "P 0012.0007 model pos=10,20,0", "world manifest: placed model, no heading");
    ManifestEntry u;
    u.kind = ManifestEntry::Aircraft, u.a = 0, u.b = 2, u.state = ManifestEntry::Unresolved, u.has_id = true;
    u.id = 0xffffffffu;
    expect(format_manifest_line(u) == "A 000.02 unresolved id=0xffffffff", "world manifest: unresolved member");
    ManifestEntry bad = a;
    bad.pos[1] = std::numeric_limits<double>::infinity();
    expect(format_manifest_line(bad).find("pos=bad") != std::string::npos, "world manifest: non-finite position");
    std::vector<ManifestEntry> v{p, g, a, u};
    ManifestEntry a0 = a;
    a0.b = 0;
    v.push_back(a0);
    const std::string text = format_manifest({"# head", "H seed=1"}, v);
    expect(v[0].kind == 'A' && v[0].a == 0 && v[1].a == 3 && v[1].b == 0 && v[2].b == 1 && v[3].kind == 'G' &&
               v[4].kind == 'P',
           "world manifest: sorted by kind, slot, member");
    expect(text.rfind("# head\nH seed=1\nA 000.02", 0) == 0 &&
               text.find("C aircraft=2 aircraft_absent_slots=0 aircraft_unresolved=1 ground=0 ground_absent_slots=1 "
                         "ground_unresolved=0 placed_objects=0 placed_models=1 placed_none=0 placed_unresolved=0\n") !=
                   std::string::npos,
           "world manifest: header first, counts last");

    WorldSidecar s;
    s.msn = "world_007.msn", s.seed = 4000000000u, s.has_seed = true, s.density = 3, s.mission_start = 0;
    s.theatre = "GermanyCE", s.aircraft = "F-100D", s.mission_type = 1;
    s.year = 1965, s.month = 7, s.day = 4, s.hour = 8, s.minute = 30, s.second = 5, s.weather = 2;
    WorldSidecar r;
    std::string err;
    const bool ok = parse_sidecar(format_sidecar(s), &r, &err);
    expect(ok && r.msn == s.msn && r.seed == s.seed && r.density == 3 && r.mission_start == 0 &&
               r.theatre == "GermanyCE" && r.aircraft == "F-100D" && r.mission_type == 1 && r.year == 1965 &&
               r.month == 7 && r.day == 4 && r.hour == 8 && r.minute == 30 && r.second == 5 && r.weather == 2,
           "world sidecar: round trip");
    expect(parse_sidecar("version=1\r\nseed=5\r\n\r\n# c\r\nfuture=x\r\n", &r, &err) && r.seed == 5 &&
               r.density == -1,
           "world sidecar: CRLF, comments, unknown keys, defaults");
    expect(!parse_sidecar("version=1\n", &r, &err) && err == "no seed", "world sidecar: seed required");
    expect(!parse_sidecar("seed=1\n", &r, &err), "world sidecar: version required");
    expect(!parse_sidecar("version=2\nseed=1\n", &r, &err), "world sidecar: other version refused");
    expect(!parse_sidecar("version=1\nseed=-1\n", &r, &err) && !parse_sidecar("version=1\nseed=x\n", &r, &err) &&
               !parse_sidecar("version=1\nseed=4294967296\n", &r, &err),
           "world sidecar: bad seeds refused");
    expect(!parse_sidecar("version=1\nseed=1\ndensity=4\n", &r, &err) &&
               !parse_sidecar("version=1\nseed=1\ndate=1965-07\n", &r, &err) &&
               !parse_sidecar("version=1\nseed=1\njunk\n", &r, &err),
           "world sidecar: bad values refused");

    {
        ManifestEntry pe;
        expect(parse_manifest_line("A 003.01 type=F-4E side=F pos=1235,0,-1235 hdg=90.0 id=0x01000005", &pe) &&
                   pe.kind == 'A' && pe.a == 3 && pe.b == 1 && pe.type == "F-4E" && pe.side == 'F' && pe.has_pose &&
                   pe.pos[0] == 1235 && pe.pos[2] == -1235 && std::fabs(pe.heading - 1.5707963f) < 1e-4f &&
                   pe.has_id && pe.id == 0x01000005 && pe.state == ManifestEntry::Object,
               "world manifest: parse an object line back");
        expect(parse_manifest_line("G 040.-- absent", &pe) && pe.b == -1 && pe.state == ManifestEntry::Absent &&
                   parse_manifest_line("P 0012.0007 model pos=10,20,0", &pe) && pe.state == ManifestEntry::Model &&
                   !parse_manifest_line("H seed=1", &pe) && !parse_manifest_line("C aircraft=2", &pe) &&
                   !parse_manifest_line("# x", &pe),
               "world manifest: parse absent and model lines; header and counts are not entries");
    }
    expect(world_file_number(L"world_012.msn") == 12 && world_file_number(L"WORLD_3.manifest.txt") == 3 &&
               world_file_number(L"world_.msn") == -1 && world_file_number(L"world_12") == -1 &&
               world_file_number(L"snap_012.msn") == -1,
           "world files: numbering");
    expect(world_companion_path(L"C:\\p\\world_001.MSN", L".sidecar.txt") == L"C:\\p\\world_001.sidecar.txt" &&
               world_companion_path(L"C:\\p\\x", L".sidecar.txt") == L"C:\\p\\x.sidecar.txt",
           "world files: companion path");
}

void probe_snapshot_tests() {
    using namespace LazyWorks::SF2Patch::hooks;
    bool a = true;
    expect(probe_snapshot_number(L"snap012_auto.txt", &a) == 12 && a, "probe snap: auto index file");
    expect(probe_snapshot_number(L"snap012_auto_world.txt", &a) == 12 && a, "probe snap: auto world file");
    expect(probe_snapshot_number(L"snap1000_auto_0a1b2c3d_f0010.bin", &a) == 1000 && a, "probe snap: auto dump");
    expect(probe_snapshot_number(L"snap012_0a1b2c3d.bin", &a) == 12 && !a, "probe snap: manual dump is not auto");
    expect(probe_snapshot_number(L"snap012.txt", &a) == 12 && !a, "probe snap: manual index is not auto");
    expect(probe_snapshot_number(L"snap012_automatic.txt", &a) == 12 && !a, "probe snap: _automatic is not auto");
    const wchar_t* const kNotOurs[] = {L"snap012_auto.bak",       L"snap012_auto_keep.txt",       L"snap012_auto.txt.old",
                                       L"snap012_auto_world.txt.bak", L"snap012_auto_0a1b2c3.bin",  L"snap012_auto_0a1b2c3d.bin.old",
                                       L"snap012_auto_0A1B2C3D.bin",  L"snap012_auto_0a1b2c3d_f001.bin", L"snap012_auto_0a1b2c3d_f00100.bin",
                                       L"snap012_auto_0a1b2c3d_g0010.bin", L"snap012_auto_.bin", L"snap012_auto"};
    for (const wchar_t* nm : kNotOurs) {
        a = true;
        expect(probe_snapshot_number(nm, &a) == 12 && !a, "probe snap: only the exact shapes we write are auto");
    }
    expect(probe_snapshot_number(L"snap012_auto_0a1b2c3d.bin", &a) == 12 && a, "probe snap: auto aircraft dump");
    expect(probe_snapshot_number(L"snap12_auto.txt", &a) == -1 && !a, "probe snap: too few digits");
    expect(probe_snapshot_number(L"rec_001.bin", &a) == -1 && !a, "probe snap: other files are not ours");
    expect(probe_snapshot_number(L"xsnap012_auto.txt", &a) == -1, "probe snap: prefix must start the name");
    const std::vector<long> del = probe_auto_numbers_to_delete({3, 9, 3, 1, 7, 5, 8, 2, 9}, 5);
    expect(del.size() == 2 && del[0] == 2 && del[1] == 1, "probe snap: keeps the newest 5 flights");
    expect(probe_auto_numbers_to_delete({4, 5}, 5).empty(), "probe snap: fewer than 5 deletes nothing");
    expect(probe_auto_numbers_to_delete({}, 5).empty(), "probe snap: empty");
}

namespace LazyWorks::SF2Patch::hooks {
std::string jet_census(const void* object, uintptr_t ao);
}

void jet_census_tests() {
    tprintf("jet census\n");
    namespace jet = LazyWorks::SF2Patch::hooks::jet;
    std::vector<uint8_t> image(jet::kAoSize), obj(0x9a8), eng(0x90), gun(0x6c), comp(0xe0);
    const uintptr_t ao = reinterpret_cast<uintptr_t>(image.data());
    auto put32 = [](std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(b.data() + off, &v, 4); };
    auto put16 = [](std::vector<uint8_t>& b, size_t off, int16_t v) { std::memcpy(b.data() + off, &v, 2); };
    auto putf = [](std::vector<uint8_t>& b, size_t off, float v) { std::memcpy(b.data() + off, &v, 4); };
    auto addr = [](const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); };
    put32(image, 0x93494 + 4 * jet::kEngSetRunningSlot, static_cast<uint32_t>(ao + jet::kRvaEngSetRunning));
    put32(eng, 0, static_cast<uint32_t>(ao + 0x93494));
    put16(eng, jet::kEngRunning, 1);
    putf(eng, jet::kEngThrottle, 0.75f);
    put16(eng, jet::kEngAb, 2);
    put32(gun, 0, static_cast<uint32_t>(ao + 0x94bec));
    put16(gun, jet::kGunRounds, 640);
    float inputs[16] = {};
    inputs[3] = 0.75f;
    uint32_t systems[2] = {addr(eng.data()), addr(gun.data())};
    put32(comp, 0, static_cast<uint32_t>(ao + 0x8c374));
    put32(comp, jet::kCompSystems + jet::kListCount, 2);
    put32(comp, jet::kCompSystems + jet::kListArray, addr(systems));
    uint32_t comps[1] = {addr(comp.data())};
    put32(obj, jet::kInputs, addr(inputs));
    put16(obj, jet::kEngineCount, 1);
    put32(obj, jet::kEngines, systems[0]);
    put32(obj, jet::kComponents + jet::kListCount, 1);
    put32(obj, jet::kComponents + jet::kListArray, addr(comps));
    for (size_t i = 0; i < jet::kLoadoutStations; ++i) put32(obj, jet::kLoadout + jet::kLoadoutEntry * i, 0xffffffffu);
    put32(obj, jet::kLoadout + jet::kLoadoutEntry * 2, 17);
    put16(obj, jet::kLoadout + jet::kLoadoutEntry * 2 + 8, 2);
    put16(obj, jet::kLoadout + jet::kLoadoutEntry * 2 + 10, 1);
    putf(obj, jet::kFuelTotal, 3200.0f);
    put16(obj, jet::kFlareTotal, 30);
    const std::string c = LazyWorks::SF2Patch::hooks::jet_census(obj.data(), ao);
    auto has = [&](const char* t) { return c.find(t) != std::string::npos; };
    expect(has("[3] 0.750") && has("[0] vt +0x93494 setter ok running 1 throttle 0.750 ab 2"),
           "census: the input array and the engine (running, throttle, AB stage, slot 22 checked)");
    expect(has("loadout: [2] id 17 x2 state 1\n") && has("fuel 3200.0 kg") && has("flares 30"),
           "census: loaded stations only, fuel and countermeasure totals");
    expect(has("comp 0") && has("systems 2") && has("(jet engine)") && has("(fixed gun)") && has("rounds 640"),
           "census: components and their systems by class");
    put32(obj, jet::kComponents + jet::kListArray, 0x20);  // a bad pointer: skipped, no fault
    const std::string bad = LazyWorks::SF2Patch::hooks::jet_census(obj.data(), ao);
    expect(bad.find("components 1:") != std::string::npos && bad.find("comp 0") == std::string::npos,
           "census: an unreadable pointer is skipped");
}

void jet_controls_tests() {
    tprintf("jet controls (Phase 5 T2: engine and afterburner)\n");
    expect(kVersion >= 4 && sizeof(AvatarStateMsg) == 20, "protocol v4 and later: the jet state is 20 bytes");
    expect(throttle_to_wire(0.0f) == 0 && throttle_to_wire(1.0f) == 255 && throttle_to_wire(0.7f) == 179 &&
               throttle_to_wire(2.0f) == 255 && throttle_to_wire(-1.0f) == 0 &&
               throttle_to_wire(std::numeric_limits<float>::quiet_NaN()) == 0 && throttle_from_wire(255) == 1.0f &&
               std::fabs(throttle_from_wire(179) - 0.7f) < 0.003f,
           "throttle: 0..1 as 0..255, clamped, NaN as idle, back within half a step");
    expect(!throttle_moved(100, 101) && throttle_moved(100, 102) && throttle_moved(1, 0) && throttle_moved(254, 255) &&
               !throttle_moved(7, 7),
           "throttle: a one-step wobble is no change, except onto idle or full");
    AvatarStateMsg last{}, now{};
    last.throttle = 100;
    last.engines = 1;
    now = last;
    now.throttle = 150;
    expect(!avatar_state_due(last, now, 0.1) && avatar_state_due(last, now, 0.25),
           "send rule: a throttle move waits for 0.2 s after the last send (5 a second at most)");
    now.config = 0x0800;
    expect(avatar_state_due(last, now, 0.05), "send rule: any other change (gear here) goes at once, with the throttle");
    now = last;
    now.engines = 0;
    expect(avatar_state_due(last, now, 0.0), "send rule: an engine switched off goes at once");
    now = last;
    now.throttle = 101;
    expect(!avatar_state_due(last, now, 10.0) && !avatar_state_due(last, last, 10.0), "send rule: nothing without a change");
    float thr = -1;
    uint8_t eng = 0;
    bot::jet_script_at(bot::JetScript::Ab, 1.0, &thr, &eng);
    const bool idle = thr == 0.0f && eng == 0xff;
    bot::jet_script_at(bot::JetScript::Ab, 5.0, &thr, &eng);
    const bool mil = thr == 0.7f && eng == 0xff;
    bot::jet_script_at(bot::JetScript::Ab, 9.0, &thr, &eng);
    const bool ab = thr == 1.0f && eng == 0xff;
    bot::jet_script_at(bot::JetScript::Ab, 13.0, &thr, &eng);
    const bool off = eng == 0;
    bot::jet_script_at(bot::JetScript::Ab, 15.0, &thr, &eng);
    expect(idle && mil && ab && off && thr == 0.0f && eng == 0xff, "bot --jet ab: idle, Mil, full AB, engines off, again");
    tprintf("    estimate: 20 B a state, about 64 B on the wire with UDP, ENet and its ack; a moving throttle sends at\n"
                "    most 5 a second (320 B/s per player), a steady one nothing; engines and other changes once each\n");

    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    s.cfg.jet = bot::JetScript::Ab;
    if (!s.start()) return expect(false, "bot serve listening (--jet ab)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<AvatarStateMsg> got;
    bool sent_own = false;
    WorldPacket wp[8];
    serve_run_for(c, 6.0, [&] {
        const size_t n = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < n; ++i) {
            AvatarStateMsg m{};
            if (decode(wp[i].data, wp[i].len, m) == Status::Ok) got.push_back(m);
        }
        if (!sent_own && !c.welcomes.empty()) {
            AvatarStateMsg own{};
            own.throttle = 200;
            own.engines = 1;
            uint8_t b[sizeof(own)];
            sent_own = c.core.send_world(b, encode(own, b, sizeof(b)));
        }
        return false;
    });
    s.finish();
    c.core.stop(false);
    bool first_idle = !got.empty() && got[0].peer == 0 && got[0].throttle == 0 && got[0].engines == 0xff;
    bool saw_mil = false;
    for (const AvatarStateMsg& m : got) saw_mil = saw_mil || (m.throttle == 179 && m.engines == 0xff);
    char what[200];
    std::snprintf(what, sizeof(what), "loopback: the host's jet controls reach the client (%zu states: idle first, then Mil)",
                  got.size());
    expect(first_idle && saw_mil && got.size() <= 4, what);
    expect(sent_own && s.res.jet_states_rx == 1 && s.res.last_rx_throttle == 200 && s.res.last_rx_engines == 1,
           "loopback: the client's jet controls reach the host");
}

void jet_anim_tests() {
    tprintf("jet animation inputs (JetAnim, v7)\n");
    expect(kVersion >= 7 && sizeof(JetAnimMsg) == 22 && static_cast<uint8_t>(WorldType::JetAnim) == 42 &&
               kWorldTypeLast == 47,
           "JetAnim is world type 42, 22 bytes");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    expect(axis_to_wire(0.0f) == 0 && axis_to_wire(1.0f) == 127 && axis_to_wire(-1.0f) == -127 &&
               axis_to_wire(0.5f) == 64 && axis_to_wire(-0.5f) == -64 && axis_to_wire(3.0f) == 127 &&
               axis_to_wire(-3.0f) == -127 && axis_to_wire(nan) == 0 &&
               axis_to_wire(std::numeric_limits<float>::infinity()) == 0,
           "axis: -1..1 as -127..127, rounded, clamped, NaN and infinity as centred");
    bool back = true;
    for (int i = -100; i <= 100; ++i) {
        const float v = i / 100.0f;
        back = back && std::fabs(axis_from_wire(axis_to_wire(v)) - v) <= 0.5f / 127.0f + 1e-6f;
    }
    expect(back && axis_from_wire(-128) == -1.0f && axis_from_wire(127) == 1.0f,
           "axis: back within half a step; -128 reads as -1");
    expect(seq16_newer(1, 2) && !seq16_newer(2, 2) && !seq16_newer(3, 2) && seq16_newer(0xfffe, 1) &&
               !seq16_newer(1, 0xfffe),
           "seq: newer across the 16-bit wrap, a late or repeated one is not");
    JetAnimMsg m{};
    m.peer = 2;
    m.seq = 0xbeef;
    const float axes[6] = {0.25f, -1.0f, 0.75f, 0.1f, 0.0f, -0.05f};
    for (int i = 0; i < 6; ++i) m.axis[i] = axis_to_wire(axes[i]);
    m.throttle = 255;
    m.engines = 0x03;
    m.engine_count = 2;
    m.flags = kAnimGun1;
    m.config = 0x0900;
    uint8_t b[64];
    const size_t n = encode(m, b, sizeof(b));
    JetAnimMsg r{};
    expect(n == 22 && peek_world_type(b, n) == 42 && decode(b, n, r) == Status::Ok && r.peer == 2 && r.seq == 0xbeef &&
               r.axis[0] == 32 && r.axis[1] == -127 && r.axis[2] == 95 && r.axis[5] == -6 && r.throttle == 255 &&
               r.engines == 3 && r.engine_count == 2 && r.flags == kAnimGun1 && r.config == 0x0900 &&
               b[8] == 32 && b[14] == 255 && b[18] == 0x00 && b[19] == 0x09,
           "JetAnim: round trip; the axes at byte 8, the throttle at 14, the configuration little-endian at 18");
    expect(decode(b, n - 1, r) != Status::Ok, "JetAnim: a short message is refused");
    JetAnimMsg bad = m;
    bad.engine_count = 9;
    expect(decode(b, encode(bad, b, sizeof(b)), r) == Status::BadType, "JetAnim: more than 8 engines is refused");
    bad = m;
    bad.flags = 0x80;
    expect(decode(b, encode(bad, b, sizeof(b)), r) == Status::BadType, "JetAnim: an unknown flag is refused");
    bad = m;
    bad.config = 0x0001;
    expect(decode(b, encode(bad, b, sizeof(b)), r) == Status::BadType,
           "JetAnim: a state bit outside the configuration mask is refused");
    tprintf("    estimate: 20 B at 20 Hz = 400 B/s per player, each way\n");
}

void jet_frame_tests() {
    tprintf("JetFrame (v9)\n");
    constexpr double kPi = 3.14159265358979323846;
    expect(sizeof(JetFrame) == 50 && kJetFrameWire == 54 && static_cast<uint8_t>(WorldType::JetFrame) == 43 &&
               static_cast<uint8_t>(WorldType::PeerFrames) == 44 && kWorldTypeLast == 47,
           "jetframe_size: 50 bytes after the header, world type 43; PeerFrames 44 (WorldKeyTable 45 the last)");
    StateMsg s{};
    s.client_id = 3;
    s.seq = 0x12345;
    s.game_time = 1234.5678;
    s.pos[0] = 123456.7891;
    s.pos[1] = -2000.123;
    s.pos[2] = -8000000.0049;
    s.vel[0] = 250.37f;
    s.vel[1] = -3.3f;
    s.vel[2] = -1000.01f;
    s.ang[0] = 0.5f;
    s.ang[1] = 3.0f;
    s.ang[2] = -2.5f;
    s.rates[0] = 0.123f;
    s.rates[1] = -1.5f;
    s.rates[2] = 31.9f;
    JetAnimMsg a{};
    for (int i = 0; i < 6; ++i) a.axis[i] = static_cast<int8_t>(i * 20 - 50);
    a.throttle = 200;
    a.engines = 0x3;
    a.engine_count = 2;
    a.flags = kAnimGun2 | kAnimLook;
    a.config = 0x0900;
    a.look_yaw = -60;
    a.look_pitch = 20;
    const JetFrame f = frame_pack(s, a);
    uint8_t b[96];
    const size_t n = encode(f, b, sizeof(b));
    JetFrame r{};
    expect(n == 54 && peek_world_type(b, n) == 43 && decode(b, n, r) == Status::Ok && std::memcmp(&f, &r, sizeof(f)) == 0 &&
               r.peer == 3 && r.seq == 0x2345 && r.ms == 1234568,
           "jetframe_roundtrip: encodes to 54 bytes and decodes the same");
    const StateMsg t = state_from_frame(r, 0x12345, 1234.5);
    double perr = 0, verr = 0, aerr = 0, rerr = 0;
    for (int i = 0; i < 3; ++i) {
        perr = std::fmax(perr, std::fabs(t.pos[i] - s.pos[i]));
        verr = std::fmax(verr, std::fabs(t.vel[i] - s.vel[i]));
        double d = std::fmod(std::fabs(t.ang[i] - s.ang[i]), 2 * kPi);
        aerr = std::fmax(aerr, std::fmin(d, 2 * kPi - d));
        rerr = std::fmax(rerr, std::fabs(t.rates[i] - s.rates[i]));
    }
    expect(perr <= 0.004 && verr <= 1.0 / 64.0 && aerr <= kPi / 32768.0 && rerr <= 0.0006 && t.client_id == 3 &&
               t.seq == 0x12345 && std::fabs(t.game_time - 1234.568) < 1e-9,
           "jetframe_roundtrip: position within 4 mm, velocity within 1/64 m/s, angles within 1 LSB");
    const JetAnimMsg u = anim_from_frame(r);
    expect(std::memcmp(u.axis, a.axis, 6) == 0 && u.throttle == 200 && u.engines == 3 && u.engine_count == 2 &&
               u.flags == (kAnimGun2 | kAnimLook) && u.config == 0x0900 && u.look_yaw == -60 && u.look_pitch == 20 &&
               u.peer == 3 && u.seq == 0x2345,
           "jetframe_roundtrip: the animation inputs come back as a JetAnim");
    for (double deg : {359.99, 0.0, 180.0, -179.99, 90.0}) {
        StateMsg h{};
        h.ang[1] = static_cast<float>(deg * kPi / 180.0);
        JetFrame hf = frame_pack(h, JetAnimMsg{});
        const double back = state_from_frame(hf, 1, 0.0).ang[1];
        double d = std::fmod(std::fabs(back - h.ang[1]), 2 * kPi);
        d = std::fmin(d, 2 * kPi - d);
        expect(d <= kPi / 32768.0 + 1e-6, "jetframe_heading_wrap: a heading survives modulo a turn");
    }
    StateMsg w{};
    w.ang[1] = static_cast<float>(359.99 * kPi / 180.0);
    expect(std::fabs(state_from_frame(frame_pack(w, JetAnimMsg{}), 1, 0.0).ang[1] - (-0.01 * kPi / 180.0)) < 2 * kPi / 65536.0,
           "jetframe_heading_wrap: 359.99 degrees reads as -0.01");
    StateMsg big{};
    big.pos[0] = 1e12;
    big.vel[1] = -5000.0f;
    big.rates[2] = 99.0f;
    big.game_time = -4.0;
    const JetFrame bf = frame_pack(big, JetAnimMsg{});
    expect(bf.pos[0] == 2147483647 && bf.vel[1] == -32767 && bf.rates[2] == 32767,
           "jetframe: out-of-range values saturate");
    expect(frame_time(frame_pack(s, a).ms, 1234.0) == 1234.568 && frame_time_ok(f.ms, 1234.0) &&
               !frame_time_ok(f.ms, 1234.568 + 3601.0) && !frame_time_ok(f.ms, std::numeric_limits<double>::quiet_NaN()),
           "jetframe: the time is read against the receiver's own, and refused over an hour away");
    StateMsg late{};
    late.game_time = 5.0e6 + 0.25;  // past 2^32 ms (49.7 days): the count wraps, the time comes back
    expect(std::fabs(frame_time(frame_pack(late, a).ms, 5.0e6 + 10.0) - late.game_time) < 1e-6 &&
               std::fabs(frame_time(frame_pack(late, a).ms, 1.0e9) - 1.0e9) > 1.0,
           "jetframe: the time survives the 32-bit millisecond wrap");
    expect(decode(b, n - 1, r) == Status::BadLength && decode(b, n + 1, r) == Status::BadLength &&
               decode(b, 0, r) == Status::BadLength,
           "jetframe_bad_length: any other length is BadLength");
    uint8_t c[64];
    std::memcpy(c, b, n);
    c[2] = 8;
    expect(decode(c, n, r) == Status::BadVersion, "jetframe: another version is refused");
    JetFrame bad = f;
    bad.flags = static_cast<uint8_t>(kFrameLook | (9 << kFrameCountShift));
    expect(decode(c, encode(bad, c, sizeof(c)), r) == Status::BadType, "jetframe: more than 8 engines is refused");
    bad = f;
    bad.flags = 0x80;
    expect(decode(c, encode(bad, c, sizeof(c)), r) == Status::BadType, "jetframe: an unknown flag is refused");
    bad = f;
    bad.config = 0x0001;
    expect(decode(c, encode(bad, c, sizeof(c)), r) == Status::BadType, "jetframe: a configuration bit outside the mask is refused");
    bad = f;
    bad.flags = kFrameGun1;
    expect(decode(c, encode(bad, c, sizeof(c)), r) == Status::BadType, "jetframe: look bytes without the look flag are refused");
    {
        float ly = 0, lp = 0;
        const bool got = LazyWorks::SF2Patch::hooks::pilot_head::target_from_frame(r, &ly, &lp);
        JetFrame nolook = r;
        nolook.flags = static_cast<uint8_t>(nolook.flags & ~kFrameLook);
        nolook.look_yaw = nolook.look_pitch = 0;
        float y2, p2;
        expect(got && std::fabs(ly - look_from_wire(-60, kLookYawLimit)) < 1e-6f && std::fabs(lp - look_from_wire(20, kLookPitchLimit)) < 1e-6f &&
                   !LazyWorks::SF2Patch::hooks::pilot_head::target_from_frame(nolook, &y2, &p2),
               "jetframe: the pilot head look comes from the frame");
    }
    {
        SeqExtender old;
        for (uint32_t i = 0; i < 40000; ++i) old.extend(static_cast<uint16_t>(i));  // a peer that flew a long time
        old.reset();  // its slot reused by a peer that starts at 5
        expect(old.extend(5) == 5 && old.extend(6) == 6, "seq extender: after reset the new peer's seq is its own");
    }
    {
        StateMsg q{};
        JetFrame na = frame_pack(q, JetAnimMsg{});
        na.flags |= kFrameNoAnim;
        JetFrame back{};
        uint8_t nb[64];
        expect(decode(nb, encode(na, nb, sizeof(nb)), back) == Status::Ok && (back.flags & kFrameNoAnim),
               "jetframe: the no-animation flag survives");
    }
    SeqExtender x;
    expect(x.extend(65534) == 65534 && x.extend(65535) == 65535 && x.extend(0) == 65536 && x.extend(2) == 65538 &&
               x.extend(1) == 65537 && x.extend(3) == 65539,
           "seq extender: grows across the 16-bit wrap, a late one stays behind");
    tprintf("    wire: %zu B a jet (was 78 + 22 in two datagrams)\n", kJetFrameWire);
}


void peerframes_tests() {
    tprintf("PeerFrames (v10)\n");
    // peerframes_roundtrip_15
    JetFrame in[kPeerFramesMax];
    for (size_t i = 0; i < kPeerFramesMax; ++i) in[i] = pf_frame(static_cast<uint8_t>(i), static_cast<uint16_t>(1000 + i));
    uint8_t b[1200];
    const size_t n = encode_peer_frames(65535, 0xfffffff0u, in, kPeerFramesMax, b, sizeof(b));
    PeerFrames out;
    expect(n == kPeerFramesHeadWire + 15 * 50 && n == 761 && n <= 1200 && peek_world_type(b, n) == 44,
           "peerframes_roundtrip_15: 15 frames are 761 B on the wire, under the 1,200 B limit");
    expect(decode(b, n, out) == Status::Ok && out.seq == 65535 && out.host_ms == 0xfffffff0u && out.count == 15 &&
               std::memcmp(out.frames, in, sizeof(in)) == 0,
           "peerframes_roundtrip_15: seq, host time and every frame come back");
    expect(encode_peer_frames(1, 1, in, 0, b, sizeof(b)) == 0 && encode_peer_frames(1, 1, in, 16, b, 2000) == 0 &&
               encode_peer_frames(1, 1, in, 15, b, n - 1) == 0,
           "peerframes: no frames, too many, or a small buffer encode to nothing");
    expect(decode(b, n - 1, out) == Status::BadLength && decode(b, n - 50, out) == Status::BadLength && decode(b, 5, out) == Status::BadLength,
           "peerframes: a length that does not match the count is refused");
    uint8_t c[1200];
    std::memcpy(c, b, n);
    c[kPeerFramesHeadWire - 1] = 0;
    expect(decode(c, n, out) == Status::BadLength, "peerframes: a count of 0 is refused");
    c[kPeerFramesHeadWire - 1] = 16;
    expect(decode(c, n, out) == Status::BadLength, "peerframes: a count over 15 is refused");
    std::memcpy(c, b, n);
    c[kPeerFramesHeadWire + 50 * 3 + offsetof(JetFrame, flags)] = 0x40 | 0x10;  // engine count 14 (and a flag)
    expect(decode(c, n, out) == Status::BadType, "peerframes: one bad frame refuses the batch");
    std::memcpy(c, b, n);
    c[3] = static_cast<uint8_t>(WorldType::JetFrame);
    expect(decode(c, n, out) == Status::BadType, "peerframes: another type byte is refused");

    // rate_policy_bands
    expect(frame_interval_ticks(0.0f) == 1 && frame_interval_ticks(4999.0f) == 1 && frame_interval_ticks(5000.0f) == 2 &&
               frame_interval_ticks(19999.0f) == 2 && frame_interval_ticks(20000.0f) == 5 && frame_interval_ticks(100000.0f) == 5,
           "rate_policy_bands: 1 under 5,000 m, 2 under 20,000 m, else 5");

    // peerframes_distance_rates: a near jet every tick, a mid one every 2nd, far ones every 5th and staggered
    {
        HostCore core;
        HostPeers peers(core);
        peers.set_host("HOST", "F-4E");
        const WelcomeMsg w{};
        for (uint8_t s = 0; s < 4; ++s) peers.welcome(s, s + 1u, w, "C", "F-4E");
        auto at = [](uint8_t peer, uint16_t seq, double x) {
            StateMsg s{};
            s.client_id = peer;
            s.seq = seq;
            s.pos[0] = x;
            s.pos[2] = 3000.0;
            return frame_pack(s, JetAnimMsg{});
        };
        // Client 1 (slot 0) at 0 m; the host 1 km away; client 2 12 km; clients 3 and 4 40 km.
        const double xs[4] = {0.0, 12000.0, 40000.0, 40000.0};
        unsigned got[kMaxClients + 1] = {};  // by peer id, as seen by slot 0
        unsigned per_tick_far[10] = {};
        for (uint16_t t = 1; t <= 10; ++t) {
            peers.set_host_frame(at(0, t, 1000.0));
            for (uint8_t s = 0; s < 4; ++s) peers.queue_frame(s, at(static_cast<uint8_t>(s + 1), t, xs[s]));
            JetFrame bt[kPeerFramesMax];
            const size_t m = peers.batch_for(0, bt);
            for (size_t i = 0; i < m; ++i) {
                ++got[bt[i].peer];
                if (bt[i].peer >= 3 && t > 3) ++per_tick_far[t - 1];  // the first 3 frames of a jet go on every tick
            }
            peers.flush_frames(t * 50u);
            core.discard_peer_frames();
        }
        tprintf("    sent to slot 0 over 10 ticks: host %u c2 %u c3 %u c4 %u\n", got[0], got[2], got[3], got[4]);
        bool even = true;
        for (unsigned pf : per_tick_far) even = even && pf <= 1;
        expect(got[0] == 10 && got[2] == 6 && got[3] == 4 && got[4] == 4 && got[1] == 0,
               "peerframes_distance_rates: near every tick, mid every 2nd, far every 5th after 3 warm-up sends, own jet never");
        expect(even, "peerframes_distance_rates: far jets are staggered, at most one per tick");
    }

    // peerframes_far_frame_not_new_on_its_tick: a far jet whose frame comes late goes on the next tick that has one, not
    // a whole interval later; a refused flush does not count as sent
    {
        HostCore core;
        HostPeers peers(core);
        peers.set_host("HOST", "F-4E");
        const WelcomeMsg w{};
        peers.welcome(0, 1, w, "A", "F-4E");
        auto at = [](uint8_t peer, uint16_t seq, double x) {
            StateMsg s{};
            s.client_id = peer;
            s.seq = seq;
            s.pos[0] = x;
            s.pos[2] = 3000.0;
            return frame_pack(s, JetAnimMsg{});
        };
        peers.queue_frame(0, at(1, 1, 0.0));
        JetFrame bt[kPeerFramesMax];
        unsigned t = 0;
        for (; t < 3; ++t) {  // the warm-up sends
            peers.set_host_frame(at(0, static_cast<uint16_t>(t + 1), 50000.0));
            peers.flush_frames(t * 50u);
            core.discard_peer_frames();
        }
        for (; t < 8; ++t) {  // nothing new for 5 ticks
            peers.flush_frames(t * 50u);
            core.discard_peer_frames();
        }
        peers.set_host_frame(at(0, 100, 50000.0));
        expect(peers.batch_for(0, bt) == 1 && bt[0].seq == 100,
               "peerframes_far_frame_not_new_on_its_tick: the late far frame is due at once");
    }

    // peerframes_old_seq_dropped_whole: the client's rule on a batch seq
    expect(seq_newer(5, 4) && !seq_newer(4, 4) && !seq_newer(3, 4) && seq_newer(0, 65535) && !seq_newer(65535, 0),
           "peerframes_old_seq_dropped_whole: seq order is modular");

    // peerframes_excludes_receiver_own_jet, and the latest frame wins
    {
        HostCore core;
        HostPeers peers(core);
        peers.set_host("HOST", "F-4E");
        const WelcomeMsg w{};
        peers.welcome(0, 1, w, "A", "F-4E");
        peers.welcome(1, 2, w, "B", "F-4E");
        peers.welcome(2, 3, w, "C", "F-4E");
        expect(!peers.queue_frame(3, pf_frame(4, 1)), "peerframes: a frame from a slot that is not welcomed is refused");
        expect(peers.queue_frame(0, pf_frame(1, 1)) && peers.queue_frame(0, pf_frame(1, 2)) && !peers.queue_frame(0, pf_frame(1, 1)) &&
                   peers.queue_frame(1, pf_frame(7, 5)) && peers.queue_frame(2, pf_frame(3, 9)),
               "peerframes: the latest frame of a slot wins; an older one is refused; peer is set from the slot");
        peers.set_host_frame(pf_frame(9, 77));
        expect(peers.take_frames_superseded() == 1, "peerframes: one frame replaced before a flush");
        JetFrame bt[kPeerFramesMax];
        for (int r = 0; r < 3; ++r) {
            const size_t m = peers.batch_for(r, bt);
            bool own = false, host = false;
            for (size_t i = 0; i < m; ++i) {
                own = own || bt[i].peer == r + 1;
                host = host || (bt[i].peer == 0 && bt[i].seq == 77);
            }
            char what[120];
            std::snprintf(what, sizeof(what), "peerframes_excludes_receiver_own_jet: client %d gets the host and the other 2, not itself", r + 1);
            expect(m == 3 && !own && host, what);
        }
        expect(peers.flush_frames(5000) == 3, "peerframes: one datagram for each of the 3 clients");
        expect(peers.batch_for(0, bt) == 0 && peers.flush_frames(5050) == 0, "peerframes: nothing new, no datagram");
        expect(peers.queue_frame(0, pf_frame(1, 10)) && !peers.queue_frame(0, pf_frame(1, 10)) && peers.take_frames_superseded() == 0,
               "peerframes: a repeated seq is refused, not counted as a replaced frame");
        // A WorldStates burst filling its ring does not touch the PeerFrames ring: two flushes of 3 clients all go.
        uint8_t ws[200] = {};
        unsigned queued = 0;
        for (int i = 0; i < 200; ++i) queued += core.send_world(0, 1, ws, sizeof(ws), false) ? 1 : 0;
        expect(queued == HostCore::kWorldStatesCap, "peerframes: the WorldStates ring is full");
        unsigned sent = static_cast<unsigned>(peers.flush_frames(5100));
        peers.queue_frame(0, pf_frame(1, 11));
        sent += static_cast<unsigned>(peers.flush_frames(5150));
        expect(sent == 4 && peers.take_frames_refused() == 0,
               "peerframes: with the WorldStates ring full, no PeerFrames is refused (own ring, two ticks)");
    }
}

void jet_mirror_tests() {
    tprintf("jet controls on a fake aircraft (slot 22 checked and called)\n");
    namespace jet = LazyWorks::SF2Patch::hooks::jet;
    using LazyWorks::SF2Patch::hooks::JetControls;
    using LazyWorks::SF2Patch::hooks::JetWriteResult;
    // A fake AircraftObject image, executable: the engine vtable's slot 22 points at a copy of the game's setter
    // (mov ax,[esp+4]; mov [ecx+0x2c],ax; ret 4).
    uint8_t* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, jet::kAoSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!image) return expect(false, "fake image");
    const uintptr_t ao = reinterpret_cast<uintptr_t>(image);
    const uint8_t setter[] = {0x66, 0x8b, 0x44, 0x24, 0x04, 0x66, 0x89, 0x41, 0x2c, 0xc2, 0x04, 0x00};
    std::memcpy(image + jet::kRvaEngSetRunning, setter, sizeof(setter));
    const uint32_t fn = static_cast<uint32_t>(ao + jet::kRvaEngSetRunning);
    std::memcpy(image + 0x93494 + 4 * jet::kEngSetRunningSlot, &fn, 4);
    FlushInstructionCache(GetCurrentProcess(), image, jet::kAoSize);
    uint32_t other_vt[32] = {};  // a class outside the image: refused
    struct Jet {
        std::vector<uint8_t> obj = std::vector<uint8_t>(0x9a8);
        std::vector<uint8_t> eng[4];
        float in[16] = {};
        void make(uintptr_t vt, int n) {
            const uint32_t ip = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(in));
            std::memcpy(obj.data() + jet::kInputs, &ip, 4);
            const int16_t c = static_cast<int16_t>(n);
            std::memcpy(obj.data() + jet::kEngineCount, &c, 2);
            for (int i = 0; i < n; ++i) {
                eng[i].assign(0x90, 0);
                const uint32_t v = static_cast<uint32_t>(vt);
                std::memcpy(eng[i].data(), &v, 4);
                const uint32_t ep = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(eng[i].data()));
                std::memcpy(obj.data() + jet::kEngines + 4 * i, &ep, 4);
            }
        }
        int16_t running(int i) const {
            int16_t r = 0;
            std::memcpy(&r, eng[i].data() + jet::kEngRunning, 2);
            return r;
        }
        void set_running(int i, int16_t r) { std::memcpy(eng[i].data() + jet::kEngRunning, &r, 2); }
    };
    Jet owner, av;
    owner.make(ao + 0x93494, 2);
    owner.set_running(0, 1);
    owner.in[3] = 0.9f;
    JetControls c;
    expect(LazyWorks::SF2Patch::hooks::jet_read_controls_at(owner.obj.data(), ao, &c) && c.engine_count == 2 &&
               c.engines == 0x01 && c.throttle == 0.9f,
           "read: throttle, two engines, the first running");
    {
        using LazyWorks::SF2Patch::hooks::JetAxes;
        owner.in[0] = 0.4f;
        owner.in[1] = -0.6f;
        owner.in[2] = 0.2f;
        owner.in[9] = 0.05f;
        owner.in[11] = -0.1f;
        JetAxes a;
        Jet copy;
        copy.make(ao + 0x93494, 1);
        copy.in[3] = 0.33f;
        expect(LazyWorks::SF2Patch::hooks::jet_read_axes_at(owner.obj.data(), ao, &a) && a.v[0] == 0.4f &&
                   a.v[1] == -0.6f && a.v[2] == 0.2f && a.v[3] == 0.05f && a.v[4] == 0.0f && a.v[5] == -0.1f &&
                   LazyWorks::SF2Patch::hooks::jet_write_axes_at(copy.obj.data(), ao, a) && copy.in[0] == 0.4f &&
                   copy.in[1] == -0.6f && copy.in[2] == 0.2f && copy.in[9] == 0.05f && copy.in[11] == -0.1f &&
                   copy.in[3] == 0.33f,
               "axes: pitch, roll, yaw (inputs 0..2) and trims (9..11) read and written; the throttle untouched");
        Jet none;
        expect(!LazyWorks::SF2Patch::hooks::jet_read_axes_at(none.obj.data(), ao, &a) &&
                   !LazyWorks::SF2Patch::hooks::jet_write_axes_at(none.obj.data(), ao, a),
               "axes: an aircraft without an input array is refused");
    }
    av.make(ao + 0x93494, 3);
    for (int i = 0; i < 3; ++i) av.set_running(i, 1);
    av.in[12] = av.in[13] = av.in[14] = 1.0f;
    JetControls taken;
    expect(LazyWorks::SF2Patch::hooks::jet_takeover_at(av.obj.data(), ao, &taken) && taken.engines == 0x07 &&
               taken.engine_count == 3 && av.in[12] == 0.0f && av.in[13] == 0.0f && av.in[14] == 0.0f,
           "takeover: the AI's triggers cleared, its three running engines kept for the release");
    JetWriteResult w = LazyWorks::SF2Patch::hooks::jet_write_controls_at(av.obj.data(), ao, c, true);
    expect(w.ok && w.engines_set == 0x02 && av.running(0) == 1 && av.running(1) == 0 && av.running(2) == 1 &&
               av.in[3] == 0.9f && av.in[7] == 0.9f && av.in[12] == 0.0f && av.in[13] == 0.0f,
           "write: throttle into inputs 3..7; the owner's second engine off through slot 22; a third engine left as taken");
    owner.in[12] = 1.0f;
    JetControls g;
    const bool read_guns = LazyWorks::SF2Patch::hooks::jet_read_controls_at(owner.obj.data(), ao, &g) && g.guns == 1;
    LazyWorks::SF2Patch::hooks::jet_write_controls_at(av.obj.data(), ao, g, true);
    const bool fires = av.in[12] == 1.0f && av.in[13] == 0.0f;
    g.guns = 0;
    LazyWorks::SF2Patch::hooks::jet_write_controls_at(av.obj.data(), ao, g, true);
    expect(read_guns && fires && av.in[12] == 0.0f, "guns: the owner's trigger read, on and off on the avatar's input 12");
    int32_t failed = 1;
    std::memcpy(av.eng[1].data() + jet::kEngFire, &failed, 4);
    c.engines = 0x03;
    w = LazyWorks::SF2Patch::hooks::jet_write_controls_at(av.obj.data(), ao, c, true);
    expect(w.ok && w.engines_set == 0 && av.running(1) == 0, "write: an engine on fire or failed is not restarted");
    failed = 0;
    std::memcpy(av.eng[1].data() + jet::kEngFire, &failed, 4);
    c.engines = 0;
    LazyWorks::SF2Patch::hooks::jet_write_controls_at(av.obj.data(), ao, c, true);
    JetControls back;
    back.engines = taken.engines;
    back.engine_count = taken.engine_count;
    w = LazyWorks::SF2Patch::hooks::jet_write_controls_at(av.obj.data(), ao, back, false);
    expect(w.engines_set == 0x03 && av.running(0) == 1 && av.running(1) == 1 && av.running(2) == 1 && av.in[3] == 0.9f,
           "release: the engines as taken again, the throttle untouched");
    Jet odd;
    odd.make(reinterpret_cast<uintptr_t>(other_vt), 1);
    c.engines = 0x01;
    c.engine_count = 1;
    w = LazyWorks::SF2Patch::hooks::jet_write_controls_at(odd.obj.data(), ao, c, true);
    expect(w.ok && w.engines_refused == 0x01 && w.engines_set == 0 && odd.running(0) == 0,
           "write: an engine of a class we did not read is refused, not called");
    JetControls oc;
    expect(LazyWorks::SF2Patch::hooks::jet_read_controls_at(odd.obj.data(), ao, &oc) && oc.engines == 0x01,
           "read: such an engine is reported running, so no avatar switches it off");
    VirtualFree(image, 0, MEM_RELEASE);
}

void hit_claim_tests() {
    tprintf("gun hits across PCs (Phase 5 T3)\n");
    HitMsg h{};
    h.peer = 3;
    h.seq = 9;
    h.target_kind = 1;
    h.target_a = 4;
    h.target_b = 1;
    h.slot = 4;
    h.weapon = 12;
    h.energy = 150000;
    h.p0[1] = -300;
    h.p1[1] = 100;
    uint8_t b[64];
    HitMsg r{};
    const size_t n = encode_hit(h, WorldType::HitClaim, b, sizeof(b));
    expect(sizeof(HitMsg) == 43 && n == 43 && peek_world_type(b, n) == 27 &&
               decode_hit(b, n, WorldType::HitClaim, r) == Status::Ok && r.peer == 3 && r.weapon == 12 &&
               r.energy == 150000 && r.p0[1] == -300 && decode_hit(b, n, WorldType::HitApply, r) == Status::BadType &&
               decode_hit(b, n - 1, WorldType::HitClaim, r) == Status::Truncated,
           "hit: 43 bytes, claim and apply are told apart, size checked");
    h.slot = 7;
    const size_t n7 = encode_hit(h, WorldType::HitApply, b, sizeof(b));
    expect(n7 == 43 && decode_hit(b, n7, WorldType::HitApply, r) == Status::BadType && encode_hit(h, WorldType::AvatarState, b, sizeof(b)) == 0,
           "hit: only damage slots 4..6, only the two hit types");
    h.slot = 4;
    expect(weapon_is_gun(0xffff) && weapon_is_gun(0xffff + 40) && !weapon_is_gun(17) && !weapon_is_gun(0xfffe),
           "hit: gun rounds carry the gun id + 0xffff, stores a small id");
    expect(hit_rel_to_wire(1.234) == 123 && hit_rel_to_wire(-1.236) == -124 && hit_rel_to_wire(500.0) == 32767 &&
               hit_rel_to_wire(std::numeric_limits<double>::quiet_NaN()) == 0 && hit_rel_from_wire(-300) == -3.0,
           "hit: offsets from the target in cm, clamped to about 327 m");
    HitRate rate;
    HitLimits lim;
    expect(check_hit_claim(h, 800.0, true, rate, 10.0, lim) == HitVerdict::Ok, "check: a gun hit from 800 m is applied");
    expect(check_hit_claim(h, 800.0, false, rate, 10.0, lim) == HitVerdict::TargetGone &&
               check_hit_claim(h, 6000.0, true, rate, 10.0, lim) == HitVerdict::TooFar,
           "check: no live target, or the shooter 6 km away, is refused");
    HitMsg big = h;
    big.energy = 5000000;
    HitMsg off = h;
    off.p1[0] = 20000;  // 200 m from the target
    expect(check_hit_claim(big, 800.0, true, rate, 10.0, lim) == HitVerdict::TooMuchEnergy &&
               check_hit_claim(off, 800.0, true, rate, 10.0, lim) == HitVerdict::OffTarget,
           "check: 5 MJ, or a round 200 m from the target, is refused");
    HitRate burst;
    int ok = 0;
    for (int i = 0; i < 80; ++i) ok += check_hit_claim(h, 800.0, true, burst, 20.0, lim) == HitVerdict::Ok;
    const bool later = check_hit_claim(h, 800.0, true, burst, 20.5, lim) == HitVerdict::Ok;
    expect(ok == 60 && later, "check: at most 60 claims at once per shooter, then 60 a second");
    tprintf("    estimate: 43 B a hit, about 90 B on the wire; at most 60 a second per shooter while it hits\n"
                "    (5.4 KB/s at the cap; a 1 s burst of a 20 mm gun on a jet is typically 10..30 hits)\n");
    float thr = 0;
    uint8_t eng = 0, guns = 9;
    bot::jet_script_at(bot::JetScript::Guns, 1.0, &thr, &eng, &guns);
    const bool quiet = guns == 0 && thr == 0.7f;
    bot::jet_script_at(bot::JetScript::Guns, 3.5, &thr, &eng, &guns);
    const bool firing = guns == 1;
    bot::jet_script_at(bot::JetScript::Ab, 3.5, &thr, &eng, &guns);
    expect(quiet && firing && guns == 0, "bot --jet guns: a 1 s burst in every 4 s; ab never fires");

    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    s.cfg.jet = bot::JetScript::Guns;
    s.cfg.hit = true;
    s.cfg.hit_kind = 1;
    s.cfg.hit_a = 3;
    s.cfg.hit_b = 1;
    s.cfg.hit_every = 1.0;
    if (!s.start()) return expect(false, "bot serve listening (--jet guns --hit)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<HitMsg> hits;
    bool saw_guns = false;
    int claims = 0;
    WorldPacket wp[8];
    serve_run_for(c, 4.5, [&] {
        const size_t k = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k; ++i) {
            HitMsg m{};
            AvatarStateMsg a{};
            if (decode_hit(wp[i].data, wp[i].len, WorldType::HitApply, m) == Status::Ok) hits.push_back(m);
            if (decode(wp[i].data, wp[i].len, a) == Status::Ok && a.guns == 1) saw_guns = true;
        }
        if (claims < 3 && !c.welcomes.empty()) {
            HitMsg cl = h;
            uint8_t cb[sizeof(cl)];
            if (c.core.send_world(cb, encode_hit(cl, WorldType::HitClaim, cb, sizeof(cb)))) ++claims;
        }
        return false;
    });
    s.finish();
    c.core.stop(false);
    expect(saw_guns, "loopback: the host's gun trigger reaches the client in its jet state");
    expect(hits.size() >= 3 && hits[0].target_a == 3 && hits[0].target_b == 1 && hits[0].shooter_kind == 1 &&
               hits[0].slot == 4 && hits[0].energy == 20000,
           "loopback: --hit sends HitApply for the client's seat, about once a second");
    expect(claims == 3 && s.res.hit_claims_rx == 3, "loopback: the client's hit claims reach the host");
}

void weapon_launch_tests() {
    tprintf("weapon launches (Phase 5 T4)\n");
    WeaponLaunchMsg w{};
    w.peer = 2;
    w.seq = 5;
    w.shooter_kind = 1;
    w.shooter_a = 3;
    w.shooter_b = 1;
    w.target_kind = 1;
    w.target_a = 7;
    w.flags = kLaunchGuided;
    w.pos[0] = -123456789;
    w.wvel[1] = 6000;
    std::memset(w.weapon, 'X', sizeof(w.weapon));  // no terminator on the wire: the decoder adds one
    w.weapon_id = 321;
    uint8_t b[96];
    WeaponLaunchMsg r{};
    const size_t n = encode(w, b, sizeof(b));
    expect(sizeof(WeaponLaunchMsg) == 80 && n == 80 && peek_world_type(b, n) == 29 && decode(b, n, r) == Status::Ok &&
               r.weapon_id == 321 &&
               r.pos[0] == -123456789 && r.wvel[1] == 6000 && r.flags == kLaunchGuided && r.weapon[23] == '\0' &&
               std::strlen(r.weapon) == 23 && decode(b, n - 1, r) == Status::Truncated,
           "launch: 80 bytes, the weapon's name always terminated, the sender's weapon id kept");
    expect(launch_role(false, true, true, true) == LaunchRole::Visual &&
               launch_role(true, true, false, false) == LaunchRole::LiveNative &&
               launch_role(true, false, true, true) == LaunchRole::LiveSpawn &&
               launch_role(true, false, true, false) == LaunchRole::Visual &&
               launch_role(true, false, false, false) == LaunchRole::Visual,
           "launch: a guided missile is live only on its target's PC (our jet, or the host's own object), else visual");
    expect(!own_launch_stays_live(true, true, true) && own_launch_stays_live(true, true, false) &&
               own_launch_stays_live(false, true, true) && own_launch_stays_live(true, false, true),
           "launch: the host's own missile at a client's jet is visual-only (that client flies the live one)");
    {
        const LaunchPlan nat_us = launch_plan(LaunchRole::LiveNative, true, true);
        const LaunchPlan fail_us = launch_plan(LaunchRole::LiveNative, true, false);
        const LaunchPlan host_own = launch_plan(LaunchRole::LiveSpawn, true, true);
        const LaunchPlan vis_g = launch_plan(LaunchRole::Visual, true, true);
        const LaunchPlan bomb_ok = launch_plan(LaunchRole::Visual, false, true);
        const LaunchPlan bomb_fail = launch_plan(LaunchRole::Visual, false, false);
        expect(!nat_us.spawn && fail_us.spawn && fail_us.live && host_own.spawn && host_own.live && vis_g.spawn &&
                   !vis_g.live && !bomb_ok.spawn && bomb_fail.spawn && !bomb_fail.live,
               "launch plan: the avatar's own fire for bombs and missiles at us; a spawn otherwise, live wherever the "
               "role is (also a missile at us the avatar could not fire)");
    }
    {
        ShotLedger led;
        HitMsg gun{};
        gun.slot = 4;
        gun.weapon = 3;
        HitMsg st{};
        st.slot = 6;
        st.weapon = static_cast<uint16_t>(0x8000 | 42);
        uint16_t seq = 0;
        auto shot = [&](HitMsg m, double t) {
            m.seq = ++seq;
            return check_hit_shot(m, led, t);
        };
        const bool no_trigger = shot(gun, 10.0) == HitVerdict::NoShot;
        led.guns(true, 10.0);
        const bool firing = shot(gun, 10.5) == HitVerdict::Ok;
        led.guns(false, 11.0);
        const bool grace = shot(gun, 13.8) == HitVerdict::Ok && shot(gun, 14.2) == HitVerdict::NoShot;
        expect(no_trigger && firing && grace,
               "shots: a gun claim needs the claimer's trigger on, or off at most 3 s (a round's time of flight)");
        const bool no_launch = shot(st, 20.0) == HitVerdict::NoShot;
        led.launch(41, 20.0);
        const bool other = shot(st, 21.0) == HitVerdict::NoShot;
        led.launch(42, 21.0);
        int taken = 0;
        for (int i = 0; i < 70; ++i) taken += shot(st, 30.0) == HitVerdict::Ok;
        led.launch(42, 40.0);
        const bool late = shot(st, 40.0 + 91.0) == HitVerdict::NoShot;
        expect(no_launch && other && taken == ShotLedger::kStoreBudget && late,
               "shots: a store claim needs a launch of that weapon, at most 64 hits each, within 90 s");
        HitMsg again = gun;
        again.seq = seq;  // the last one again
        led.guns(true, 50.0);
        expect(check_hit_shot(again, led, 50.0) == HitVerdict::Replayed, "shots: an old or repeated seq is refused");
    }
    uint16_t wire = 0;
    expect(hit_weapon_to_wire(0xffff + 7, &wire) && wire == 7 && hit_weapon_from_wire(wire) == 0xffff + 7 &&
               hit_weapon_to_wire(42, &wire) && wire == (0x8000 | 42) && hit_weapon_from_wire(wire) == 42 &&
               !hit_weapon_to_wire(0x9000, &wire),
           "hit: guns and stores told apart on the wire");
    HitMsg bomb{};
    bomb.slot = 6;
    bomb.weapon = static_cast<uint16_t>(0x8000 | 42);
    bomb.energy = 1700000000u;
    bomb.p0[0] = 25000;  // the blast 250 m from the target
    HitRate rate;
    expect(check_hit_claim(bomb, 20000.0, true, rate, 1.0, store_limits()) == HitVerdict::Ok &&
               check_hit_claim(bomb, 20000.0, true, rate, 1.0) == HitVerdict::TooMuchEnergy,
           "check: a 1.7 GJ bomb from a jet 20 km away passes the store limits, not the gun limits");
    tprintf("    estimate: 78 B a launch (about 120 B on the wire), relayed by the host to each other client; a few\n"
                "    a minute in combat. Bomb and rocket hits are claims (43 B each, one per object in the blast)\n");

    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    s.cfg.launch = true;
    s.cfg.launch_weapon = "AIM-9J";
    s.cfg.launch_guided = true;
    s.cfg.launch_kind = 1;
    s.cfg.launch_a = 3;
    s.cfg.launch_b = 1;
    s.cfg.launch_shooter_a = 3;
    s.cfg.launch_every = 1.0;
    if (!s.start()) return expect(false, "bot serve listening (--launch)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<WeaponLaunchMsg> got;
    bool sent = false;
    WorldPacket wp[8];
    serve_run_for(c, 3.5, [&] {
        const size_t k = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k; ++i) {
            WeaponLaunchMsg m{};
            if (decode(wp[i].data, wp[i].len, m) == Status::Ok) got.push_back(m);
        }
        if (!sent && !c.welcomes.empty()) {
            WeaponLaunchMsg own{};
            std::snprintf(own.weapon, sizeof(own.weapon), "Mk82");
            own.weapon_id = 42;
            uint8_t ob[sizeof(own)];
            sent = c.core.send_world(ob, encode(own, ob, sizeof(ob)));
        }
        return false;
    });
    s.finish();
    c.core.stop(false);
    expect(got.size() >= 2 && !std::strcmp(got[0].weapon, "AIM-9J") && (got[0].flags & kLaunchGuided) &&
               got[0].target_a == 3 && got[0].target_b == 1 && got[0].shooter_a == 3 && got[0].seq == 1 &&
               got[0].pos[2] == 300000 - 200,
           "loopback: --launch releases a guided AIM-9J at the client's seat from the bot's jet, about once a second");
    expect(sent && s.res.launches_rx == 1 && s.res.last_rx_weapon == "Mk82",
           "loopback: the client's launch reaches the host with its weapon's name");
}

static void object_type_tests() {
    using namespace LazyWorks::SF2Patch::acmi;
    auto tags = [](uint8_t cls, const char* name) { return std::string(ground_type_tags(cls, name)); };
    const uint8_t V = TacviewRec::kGroundVehicle, S = TacviewRec::kGroundStatic, H = TacviewRec::kShip;
    expect(tags(V, "Foo Truck") == "Ground+Medium+Vehicle" && tags(V, "Fuel Tanker") == "Ground+Medium+Vehicle",
           "types: truck and tanker are medium vehicles, not tanks");
    expect(tags(V, "Zork Jeep") == "Ground+Light+Vehicle" && tags(V, "Staff Car") == "Ground+Light+Vehicle", "types: jeep and car");
    expect(tags(V, "Zork Main Battle Tank") == "Ground+Heavy+Armor+Vehicle+Tank" && tags(V, "Zork MBT") == "Ground+Heavy+Armor+Vehicle+Tank",
           "types: tank");
    expect(tags(V, "Zork APC") == "Ground+Heavy+Armor+Vehicle" && tags(V, "Zork Howitzer") == "Ground+Heavy+Armor+Vehicle",
           "types: APC and artillery are armor");
    expect(tags(V, "Zork AAA Gun") == "Ground+AntiAircraft" && tags(V, "SA-13 Launcher") == "Ground+AntiAircraft" &&
               tags(V, "Mosa-13") == "Ground+Vehicle",
           "types: anti-aircraft, and a lookalike is not");
    expect(tags(V, "Zork Rifle Squad") == "Ground+Light+Human+Infantry" && tags(V, "Zorkmobile") == "Ground+Vehicle",
           "types: infantry; unknown is a plain vehicle");
    expect(tags(H, "Zork Carrier") == "Sea+Watercraft+AircraftCarrier" && tags(H, "Zork Destroyer") == "Sea+Watercraft+Warship" &&
               tags(H, "Zork Submarine") == "Sea+Watercraft+Submarine" && tags(H, "Zork Barge") == "Sea+Watercraft",
           "types: ship classes");
    expect(tags(S, "Zork Hangar") == "Ground+Static+Building" && tags(S, "Zork Fuel Tank") == "Ground+Static+Container" &&
               tags(S, "Zork Radar") == "Ground+AntiAircraft" && tags(S, "Zork Flak Tower") == "Ground+AntiAircraft",
           "types: static objects");
    expect(tags(TacviewRec::kStorage, "Zork") == "Ground+Static+Container" && tags(TacviewRec::kBridge, "Fuel Bridge") == "Ground+Static+Building" &&
               tags(TacviewRec::kStructure, "Zork Storage Tank") == "Ground+Static+Container" &&
               tags(TacviewRec::kStructure, "Zork Bunker") == "Ground+Static+Building",
           "types: structures: the class decides, the name refines");
    expect(tags(V, "Zork Personnel Carrier") == "Ground+Heavy+Armor+Vehicle" && tags(V, "Zork Caravan") == "Ground+Vehicle" &&
               tags(V, "Bush Wagon") == "Ground+Vehicle" && tags(V, "Samson Mk2") == "Ground+Vehicle" &&
               tags(S, "Zork Police Pole") == "Ground+Static+Building" && tags(V, "Zork Trucks") == "Ground+Medium+Vehicle",
           "types: whole words only, armor before car");
    expect(is_storage_category("FUEL_STORAGE") && is_storage_category("Oil") && !is_storage_category("POLE") && !is_storage_category("POLICE") && !is_storage_category("BRIDGE") && !is_storage_category("BUILDING"),
           "types: storage category");
}

void stores_tests() {
    tprintf("stores, fuel and ammunition (Phase 5 T5)\n");
    LoadoutMsg lo{};
    lo.peer = 1;
    lo.seq = 4;
    lo.parts = 2;
    lo.part = 1;
    lo.n = 2;
    lo.e[1].station = 6;
    lo.e[1].weapon = 77;
    lo.e[1].hash = weapon_name_hash("Mk82");
    lo.e[1].count = 3;
    uint8_t b[128];
    LoadoutMsg lr{};
    const size_t ln = encode(lo, b, sizeof(b));
    expect(ln == 95 && peek_world_type(b, ln) == 30 && decode(b, ln, lr) == Status::Ok && lr.e[1].station == 6 &&
               lr.e[1].weapon == 77 && lr.e[1].count == 3 && lr.e[1].hash == weapon_name_hash("Mk82"),
           "loadout: 95 bytes, up to 12 stations a part, round trip");
    lo.part = 2;
    LoadoutMsg bad{};
    expect(decode(b, encode(lo, b, sizeof(b)), bad) == Status::BadType, "loadout: a part past the count is refused");
    ConsumablesMsg co{};
    co.fuel = fuel_to_wire(3999.0f);
    co.fuel_ext = fuel_to_wire(1200.0f);
    co.guns = 2;
    co.rounds[1] = 412;
    co.flares = 30;
    ConsumablesMsg cr{};
    const size_t cn = encode(co, b, sizeof(b));
    expect(cn == 23 && peek_world_type(b, cn) == 31 && decode(b, cn, cr) == Status::Ok && cr.fuel == 1000 &&
               cr.fuel_ext == 300 &&
               cr.rounds[1] == 412 && cr.flares == 30,
           "consumables: 23 bytes, internal and external fuel in 4 kg steps, round trip");
    co.guns = 5;
    expect(decode(b, encode(co, b, sizeof(b)), cr) == Status::BadType, "consumables: at most 4 guns");
    expect(weapon_name_hash("AIM-9J") == weapon_name_hash("AIM-9J") && weapon_name_hash("AIM-9J") != weapon_name_hash("AIM-9L") &&
               weapon_name_hash("") != 0 && fuel_to_wire(-5.0f) == 0 && fuel_to_wire(1e9f) == 65535 &&
               fuel_from_wire(1000) == 4000.0f,
           "loadout: name hashes tell weapons apart; fuel clamps");
    expect(station_step(17, 2, 17, 2, false) == StationStep::Keep && station_step(17, 0, 17, 2, false) == StationStep::Rebuild &&
               station_step(-1, 0, 17, 2, false) == StationStep::Rebuild && station_step(5, 2, 17, 2, false) == StationStep::Rebuild &&
               station_step(-1, 0, -1, 0, false) == StationStep::Keep,
           "loadout: rebuild for another weapon or a rearm, leave equal ones");
    expect(station_step(17, 2, 17, 1, false) == StationStep::Rebuild && station_step(17, 2, 9, 0, false) == StationStep::Empty,
           "loadout: an avatar with more stores than the owner is rebuilt to the owner's count; an emptied one is noted");
    expect(station_step(17, 0, 17, 2, true) == StationStep::GiveUp && station_step(17, 0, 17, 3, false) == StationStep::Rebuild,
           "loadout: a rebuild that did not take is given up until the owner's station changes");
    expect(station_step(-1, 0, 17, 2, false, false) == StationStep::Skip && station_step(-1, 0, -1, 0, false, false) == StationStep::Keep,
           "loadout: a station a fallback airframe does not have is skipped");
    expect(fuel_scale(2000.0f, 1000.0f) == 0.5f && fuel_scale(0.0f, 1000.0f) == 1.0f && fuel_scale(100.0f, 5000.0f) == 10.0f,
           "fuel: the avatar's tanks scale to the owner's total (bounded)");
    tprintf("    estimate: a loadout is 95 B every 10 s (about 14 B/s with headers, per player and receiver), consumables\n"
                "    23 B every 2 s unreliable (about 30 B/s); a rearm or new loadout goes at once\n");

    namespace jet = LazyWorks::SF2Patch::hooks::jet;
    std::vector<uint8_t> image(jet::kAoSize), obj(0x9a8), comp(0xe0), s1(0x90), s2(0x90);
    const uintptr_t ao = reinterpret_cast<uintptr_t>(image.data());
    auto put32 = [](std::vector<uint8_t>& v, size_t off, uint32_t x) { std::memcpy(v.data() + off, &x, 4); };
    auto addr = [](const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); };
    put32(s1, 0, static_cast<uint32_t>(ao + 0x93abc));
    put32(s2, 0, 0x1234);  // a vtable outside the image
    uint32_t systems[3] = {addr(s1.data()), 0, addr(s2.data())};
    put32(comp, jet::kCompSystems + jet::kListCount, 3);
    put32(comp, jet::kCompSystems + jet::kListArray, addr(systems));
    uint32_t comps[2] = {addr(comp.data()), 0};
    put32(obj, jet::kComponents + jet::kListCount, 2);
    put32(obj, jet::kComponents + jet::kListArray, addr(comps));
    LazyWorks::SF2Patch::hooks::SysRef refs[8];
    const int nr = LazyWorks::SF2Patch::hooks::jet_list_systems(obj.data(), ao, refs, 8);
    expect(nr == 2 && refs[0].vt == 0x93abc && refs[1].vt == 0 && refs[1].sys == s2.data(),
           "systems: walked in component order, empty slots skipped, a foreign vtable as 0");

    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    s.cfg.stores = true;
    if (!s.start()) return expect(false, "bot serve listening (--stores)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<LoadoutMsg> los;
    std::vector<ConsumablesMsg> cos;
    int sent = 0;
    WorldPacket wp[8];
    serve_run_for(c, 4.5, [&] {
        const size_t k = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k; ++i) {
            LoadoutMsg l{};
            ConsumablesMsg q{};
            if (decode(wp[i].data, wp[i].len, l) == Status::Ok) los.push_back(l);
            if (decode(wp[i].data, wp[i].len, q) == Status::Ok) cos.push_back(q);
        }
        if (sent < 2 && !c.welcomes.empty()) {
            LoadoutMsg ol{};
            ol.parts = 1;
            ConsumablesMsg oc{};
            oc.fuel = 777;
            uint8_t ob[128];
            if (c.core.send_world(ob, encode(ol, ob, sizeof(ob)), true) &&
                c.core.send_world(ob, encode(oc, ob, sizeof(ob)), false))
                ++sent;
        }
        return false;
    });
    s.finish();
    c.core.stop(false);
    expect(los.size() == 1 && los[0].n == 1 && los[0].e[0].hash == weapon_name_hash("AIM-9J") && los[0].e[0].count == 2,
           "loopback: --stores sends the jet's loadout (reliable) with the weapon's name hash");
    expect(cos.size() >= 2 && cos[0].fuel == fuel_to_wire(4000.0f) && cos.back().fuel < cos[0].fuel && cos[0].rounds[0] == 640 &&
               cos[0].fuel_ext == fuel_to_wire(1200.0f),
           "loopback: --stores sends falling fuel and rounds every 2 s (unreliable)");
    expect(sent == 2 && s.res.loadouts_rx == 2 && s.res.consumables_rx >= 1 && s.res.last_rx_fuel == 777,
           "loopback: the client's loadout (reliable) and consumables (unreliable) reach the host");
}

void damage_tests() {
    tprintf("damage, death, ejection and countermeasures (Phase 5 T6)\n");
    DamageStateMsg d{};
    d.peer = 2;
    d.level = 3;
    d.flags = kDmgFire;
    d.components = 12;
    d.lost = 1ull << 40;
    d.attacker_kind = 1;
    d.attacker_a = 5;
    uint8_t b[96];
    DamageStateMsg r{};
    const size_t n = encode(d, b, sizeof(b));
    d.attacker_weapon = 0xffff + 3;
    d.life = 9;
    const size_t n2 = encode(d, b, sizeof(b));
    expect(n == 47 && n2 == 47 && peek_world_type(b, n2) == 32 && decode(b, n2, r) == Status::Ok && r.lost == (1ull << 40) &&
               r.attacker_a == 5 && r.flags == kDmgFire && r.attacker_weapon == 0xffff + 3 && r.life == 9,
           "damage: 47 bytes, round trip (with the kill weapon and the owner's life)");
    d.level = 6;
    expect(decode(b, encode(d, b, sizeof(b)), r) == Status::BadType, "damage: a level above 5 is refused");
    CountermeasureMsg k{};
    k.flares = 2;
    CountermeasureMsg kr{};
    const size_t kn = encode(k, b, sizeof(b));
    expect(kn == 10 && peek_world_type(b, kn) == 33 && decode(b, kn, kr) == Status::Ok && kr.flares == 2,
           "countermeasures: 10 bytes, round trip");
    expect(released(30, 28) == 2 && released(28, 30) == 0 && released(400, 0) == 255, "countermeasures: releases are falls");

    DamageStateMsg was{}, now{};
    now.level = 2;
    now.shown = 0b0110;
    now.lost = 0b0100;
    now.dead = 0b1000;
    now.flags = kDmgFire;
    DamagePlan p = damage_plan(was, now);
    expect(p.lose == 0b0100 && p.show == 0b0010 && p.kill_systems == 0b1000 && p.set_level && p.level == 2 &&
               p.fire_on && !p.destroy && !p.pilot_gone,
           "plan: new losses, damage shown on parts still on, systems, the level and fire");
    was = now;
    now.flags = kDmgPilotGone;
    p = damage_plan(was, now);
    expect(p.lose == 0 && p.show == 0 && !p.set_level && p.fire_off && p.pilot_gone, "plan: only what changed (fire out, ejected)");
    was = now;
    now.level = 5;
    now.flags |= kDmgDestroyed;
    p = damage_plan(was, now);
    const bool destroy_once = p.destroy && !p.set_level && !damage_plan(now, now).destroy;
    expect(destroy_once, "plan: destroyed once (the game's destroy, not a level write)");
    expect(!damage_differs(now, now) && damage_differs(was, now), "damage: sent only on change");
    expect(!kill_event_allowed(true, true) && kill_event_allowed(true, false) && kill_event_allowed(false, true) &&
               kill_event_allowed(false, false),
           "kills: a joined client logs no kill for a remote copy (no phantom kill entry, mission success unmoved); "
           "the host logs every kill, a client its own jet's");
    {
        int blocked = 0, logged = 0;
        bool bit = false;
        for (int frame = 0; frame < 100; ++frame) {  // a dead copy: the game asks every frame
            const KillHook kh = kill_hook_action(bit, true, true);
            if (kh == KillHook::Block) {
                ++blocked;
                bit = true;
            } else if (kh == KillHook::Log) {
                ++logged;
            }
        }
        expect(blocked == 1 && logged == 0 && kill_hook_action(false, false, true) == KillHook::Log &&
                   kill_hook_action(true, false, false) == KillHook::Repeat,
               "kills: a dead copy asked about every frame is blocked (and counted) once, not 100 times");
    }
    {
        int A = 0, B = 0;
        PeerDamage pd;
        DamageStateMsg hit{}, dead{}, next{};
        hit.life = dead.life = 1;
        hit.level = 2;
        dead.level = 5;
        dead.flags = kDmgDestroyed;
        next.life = 2;
        const bool hit_ok = pd.on_state(hit, &A, false).apply;
        const PeerDamage::Step kill = pd.on_state(dead, &A, false);
        const bool retake_ignored = !pd.on_state(dead, &B, false).apply && !pd.on_state(hit, &B, false).apply;
        const bool dead_now = pd.dead();
        const PeerDamage::Step again = pd.on_state(next, &B, false);
        expect(hit_ok && kill.apply && kill.plan.destroy && retake_ignored && dead_now && again.apply && !pd.dead(),
               "life: after its destruction a peer's resends destroy no retaken aircraft; a new life starts afresh");
        PeerDamage pd2;
        const PeerDamage::Step twice = pd2.on_state(dead, &A, true);
        expect(twice.apply && !twice.plan.destroy && pd2.dead(),
               "life: no second destroy for an avatar its mirrored part losses already destroyed");
        PeerDamage pd3;
        pd3.on_state(hit, nullptr, false);
        pd3.on_state(dead, nullptr, false);
        expect(pd3.dead() && !pd3.on_state(dead, &A, false).apply,
               "life: a death seen while no aircraft shows the peer still blocks a later take");
        PeerDamage pd4;
        pd4.on_state(hit, &A, false);
        const PeerDamage::Step re = pd4.on_state(hit, &B, false);
        expect(re.apply && re.plan.set_level && re.plan.level == 2, "life: a retake within a life gets the whole state again");
    }
    expect(cm_released(30, 28, true, true) == 2 && cm_released(30, 28, false, true) == 0 &&
               cm_released(30, 28, true, false) == 0 && cm_released(30, 0, true, true) == 0 && cm_released(28, 30, true, true) == 0,
           "countermeasures: a release only while alive with working dispensers, at most 8 at once (else a reset)");
    {
        int16_t dd[3] = {10, 20, 5};
        expect(cm_lower(dd, 3, 22) == 22 && dd[0] == 0 && dd[1] == 17 && dd[2] == 5, "cm_lower: lowers across dispensers in order");
        int16_t e[2] = {4, 6};
        expect(cm_lower(e, 2, 50) == 10 && e[0] == 4 && e[1] == 6, "cm_lower: a target above the sum changes nothing");
        expect(cm_lower(e, 2, 0) == 0 && e[0] == 0 && e[1] == 0, "cm_lower: 0 empties them");
    }
    tprintf("    estimate: 47 B a damage change (a few in a fight, plus one every 10 s), 10 B a chaff/flare release\n");

    bot::DamageStep s0 = bot::damage_script_at(1.0), s1 = bot::damage_script_at(7.0), s2 = bot::damage_script_at(12.5);
    expect(s0.level == 0 && s1.level == 2 && s1.lost == 4 && s2.level == 5 && (s2.flags & kDmgDestroyed) &&
               (s2.flags & kDmgPilotGone),
           "bot --damage: hit, part lost, fire, ejection, destroyed");

    ServeRun sv;
    sv.cfg.script = bot::Script::Straight;
    sv.cfg.has_start = true;
    sv.cfg.start[2] = 3000.0;
    sv.cfg.damage = true;
    if (!sv.start()) return expect(false, "bot serve listening (--damage)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", sv.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<DamageStateMsg> got;
    int cms = 0;
    bool sent = false;
    WorldPacket wp[8];
    serve_run_for(c, 6.8, [&] {
        const size_t k2 = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k2; ++i) {
            DamageStateMsg m{};
            CountermeasureMsg q{};
            if (decode(wp[i].data, wp[i].len, m) == Status::Ok) got.push_back(m);
            if (decode(wp[i].data, wp[i].len, q) == Status::Ok) ++cms;
        }
        if (!sent && !c.welcomes.empty()) {
            DamageStateMsg own{};
            own.level = 4;
            CountermeasureMsg oc{};
            oc.chaff = 1;
            uint8_t ob[64];
            sent = c.core.send_world(ob, encode(own, ob, sizeof(ob)), true) && c.core.send_world(ob, encode(oc, ob, sizeof(ob)), true);
        }
        return false;
    });
    sv.finish();
    c.core.stop(false);
    expect(got.size() == 3 && got[0].level == 0 && got[1].level == 1 && got[2].level == 2 && got[2].lost == 4 && cms == 2,
           "loopback: the host's damage reaches the client on each change (reliable), and its flares");
    expect(sent && sv.res.damage_rx == 1 && sv.res.last_rx_level == 4 && sv.res.cm_rx == 1,
           "loopback: the client's damage and chaff reach the host");
}

void clock_ground_tests() {
    tprintf("mission clock and parked copies (handover tasks 1 and 2)\n");
    MissionClockMsg m{};
    m.owner_ms = 100000;
    m.clock_ms = clock_to_wire(321.5f);
    m.clock2_ms = clock_to_wire(321.5f);
    uint8_t b[32];
    MissionClockMsg r{};
    const size_t n = encode(m, b, sizeof(b));
    expect(n == 20 && peek_world_type(b, n) == 34 && decode(b, n, r) == Status::Ok && r.clock_ms == 321500 &&
               clock_to_wire(-1.0f) == 0,
           "clock: 20 bytes, ms, round trip");
    const ClockFix late = clock_fix(300.0, m, 0.05);
    const ClockFix close = clock_fix(321.6, m, 0.05);
    const ClockFix slow = clock_fix(300.0, m, 5.0);
    expect(late.set && std::fabs(late.target - 321.55) < 1e-6 && !close.set && slow.set && std::fabs(slow.target - 322.5) < 1e-6,
           "clock: owner time plus half the round trip (at most 1 s); within 0.25 s left alone");
    {  // a 10 s pause on the client: its clock stops while the owner's runs; one correction, then quiet
        double local = 100.0;
        MissionClockMsg o{};
        o.clock_ms = 100000;
        int sets = 0;
        for (int i = 0; i < 12; ++i) {
            o.clock_ms += 2000;  // the owner's clock, 2 s per message
            if (i >= 5 && i <= 9) continue;  // paused: no game step, the messages are not applied
            local += 2.0;
            const ClockFix f = clock_fix(local, o, 0.02);
            if (f.set) {
                ++sets;
                local = f.target;
            }
        }
        expect(sets == 1 && std::fabs(local - (o.clock_ms / 1000.0 + 0.02)) < 1e-6,
               "clock: a 10 s pause on the client gives one correction when it runs again, then none");
    }
    tprintf("    estimate: 20 B every 2 s from the owner to each other PC (about 25 B/s with headers)\n");
    namespace hk = LazyWorks::SF2Patch::hooks;
    expect(hk::copy_on_ground(0.5f, 0.8f, 3.0f) && hk::copy_on_ground(1.7f, 0.8f, 60.0f) && !hk::copy_on_ground(5.0f, 0.8f, 3.0f) &&
               !hk::copy_on_ground(0.5f, 0.8f, 150.0f),
           "ground: a slow copy at its gear height is on the ground; a high or fast one is airborne");

    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    s.cfg.clock = true;
    s.cfg.clock_start = 600.0;
    if (!s.start()) return expect(false, "bot serve listening (--clock)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<MissionClockMsg> got;
    WorldPacket wp[8];
    serve_run_for(c, 4.5, [&] {
        const size_t k = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k; ++i) {
            MissionClockMsg q{};
            if (decode(wp[i].data, wp[i].len, q) == Status::Ok) got.push_back(q);
        }
        return false;
    });
    s.finish();
    c.core.stop(false);
    expect(got.size() >= 2 && got[0].clock_ms >= 600000 && got[0].clock_ms < 600100 &&
               got[1].clock_ms - got[0].clock_ms > 1900 && got[1].clock_ms - got[0].clock_ms < 2100,
           "loopback: --clock sends the owner's mission clock every 2 s (unreliable), running with host time");
}

void seat_takeover_tests() {
    tprintf("seat takeover in place (handover task 3)\n");
    SeatStateMsg m{};
    m.seat = 2;
    m.flags = kSeatAlive | kSeatAirborne;
    m.host_ms = 123456;
    m.pose.pos[0] = 5000000;
    m.fuel = fuel_to_wire(2000.0f);
    m.n = 1;
    m.e[0].station = 4;
    m.e[0].count = 2;
    uint8_t b[160];
    SeatStateMsg r{};
    const size_t n = encode(m, b, sizeof(b));
    m.state = 0x00800800u;
    const size_t n2 = encode(m, b, sizeof(b));
    expect(n == 139 && n2 == 139 && peek_world_type(b, n2) == 35 && decode(b, n2, r) == Status::Ok &&
               r.pose.pos[0] == 5000000 && r.e[0].station == 4 && r.fuel == 500 && r.state == 0x00800800u,
           "seat: 139 bytes (with the airborne and configuration bits), round trip");
    m.n = 13;
    expect(decode(b, encode(m, b, sizeof(b)), r) == Status::BadType, "seat: at most 12 stations");
    m.n = 1;
    SeatStateMsg parked = m;
    parked.flags = kSeatAlive;
    SeatStateMsg dead = m;
    dead.flags = kSeatAirborne;
    expect(seat_takeover_due(m, 8000.0) && !seat_takeover_due(m, 20.0) && !seat_takeover_due(parked, 8000.0) &&
               !seat_takeover_due(dead, 8000.0) && !seat_takeover_due(m, 8000.0, true) &&
               seat_takeover_due(m, 8000.0, true, true) && seat_takeover_due(parked, 91.0, true, true) &&
               !seat_takeover_due(parked, 20.0, true, true) && !seat_takeover_due(dead, 8000.0, true, true),
           "seat: a late joiner takes over a live, flying seat it is far from; not a parked or destroyed one, not when "
           "already there (a reconnect), not after it ran the world and the host took it; after the host refused it, a parked "
           "seat too");
    expect(handover_host_world_stands(kHandoverRefusedOwner) && handover_host_world_stands(kHandoverRefusedBad) &&
               handover_host_world_stands(kHandoverNotOffered) && !handover_host_world_stands(kHandoverTaken) &&
               !handover_host_world_stands(kHandoverRefusedBusy) && !handover_host_world_stands(kHandoverRefusedDone),
           "seat: the host's seat state is taken after an owner or bad-offer refusal or no offer; not after a take, or "
           "a refusal while another client's world is (being) taken");
    tprintf("    estimate: 139 B once per Welcome\n");

    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    s.cfg.seat_state = true;
    if (!s.start()) return expect(false, "bot serve listening (--seat-state)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", s.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::vector<SeatStateMsg> got;
    WorldPacket wp[8];
    serve_run_for(c, 2.5, [&] {
        const size_t k = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k; ++i) {
            SeatStateMsg q{};
            if (decode(wp[i].data, wp[i].len, q) == Status::Ok) got.push_back(q);
        }
        return !got.empty();
    });
    s.finish();
    c.core.stop(false);
    expect(got.size() == 1 && (got[0].flags & kSeatAirborne) && got[0].n == 1 && got[0].fuel == fuel_to_wire(2000.0f) &&
               got[0].e[0].hash == weapon_name_hash("AIM-9J"),
           "loopback: --seat-state sends the seat's state once, reliably, after the client's first State");
}

void handover_tests() {
    tprintf("authority handover (handover task 4)\n");
    HandoverSnapshot s;
    s.head.epoch = 0x00010002;
    s.head.t_ms = 500000;
    s.head.clock_ms = 812000;
    for (int i = 0; i < 80; ++i) {
        HandoverAircraft a{};
        a.pose.kind = 1;
        a.pose.a = static_cast<uint16_t>(i / 4);
        a.pose.b = static_cast<uint16_t>(i % 4);
        a.pose.pos[0] = 100000 * i;
        a.state = 0x00800800u;
        a.fuel = 700;
        a.stations = 2;
        a.station[0] = 1;
        a.count[0] = 2;
        a.guns = 2;
        a.rounds[0] = 640;
        a.rounds[1] = static_cast<uint16_t>(100 + i);
        a.chaff = 30;
        a.flares = static_cast<uint16_t>(i);
        s.aircraft.push_back(a);
    }
    for (int i = 0; i < 200; ++i) {
        HandoverVehicle v{};
        v.pose.kind = 2;
        v.pose.a = static_cast<uint16_t>(40 + i / 8);
        v.pose.b = static_cast<uint16_t>(i % 8);
        v.speed = 200;
        s.vehicles.push_back(v);
    }
    for (int i = 0; i < 30; ++i) s.flights.push_back(HandoverFlight{static_cast<uint16_t>(i), 3});
    for (int i = 0; i < 12; ++i)
        s.routes.push_back(HandoverRoute{static_cast<uint16_t>(40 + i), static_cast<uint8_t>(i), static_cast<uint8_t>(i & 1)});
    for (int i = 0; i < 20; ++i)
        s.dead.push_back(HandoverDead{1, static_cast<uint16_t>(30 + i), 0, 1, 2, 1, 0xffffu + 4u});
    for (int i = 0; i < 300; ++i)
        s.placed.push_back(HandoverPlaced{static_cast<uint16_t>(i / 50), static_cast<uint16_t>(i), static_cast<uint8_t>(1 + i % 100)});
    const std::vector<uint8_t> raw = serialize(s);
    HandoverSnapshot back;
    expect(raw.size() == 28 + 80 * 73 + 200 * 40 + 30 * 3 + 12 * 4 + 20 * 14 + 300 * 5 &&
               back.placed.empty() && deserialize(raw.data(), raw.size(), &back) && back.placed.size() == 300 &&
               back.placed[299].area == 5 && back.placed[299].index == 299 && back.placed[299].damage == 100 &&
               back.placed[0].damage == 1 && !deserialize(raw.data(), raw.size() + 1, &back) && deserialize(raw.data(), raw.size(), &back) &&
               back.dead.size() == 20 && back.dead[19].a == 49 && back.dead[19].killer_kind == 1 &&
               back.dead[19].killer_a == 2 && back.dead[19].killer_b == 1 && back.dead[19].weapon == 0xffffu + 4u &&
               back.aircraft.size() == 80 && back.aircraft[79].pose.pos[0] == 7900000 && back.aircraft[79].guns == 2 &&
               back.aircraft[79].rounds[0] == 640 && back.aircraft[79].rounds[1] == 179 && back.aircraft[79].chaff == 30 &&
               back.aircraft[79].flares == 79 && back.vehicles[5].speed == 200 &&
               back.flights[29].waypoint == 3 && back.routes.size() == 12 && back.routes[11].slot == 51 &&
               back.routes[11].index == 11 && back.routes[11].flags == 1 && back.head.clock_ms == 812000 && !deserialize(raw.data(), raw.size() - 1, &back),
           "handover: a busy mission's snapshot (80 aircraft, 200 vehicles, 30 flights, 20 kills with killer and weapon) "
           "round trips; a short one is refused");
    {
        HandoverSnapshot big = s;
        big.placed.assign(kHandoverMaxPlaced + 1, HandoverPlaced{0, 1, 100});
        const std::vector<uint8_t> rb = serialize(big);
        HandoverSnapshot ok = s, tmp;
        ok.placed.assign(kHandoverMaxPlaced, HandoverPlaced{0, 1, 100});
        const std::vector<uint8_t> ro = serialize(ok);
        std::vector<uint8_t> cut = raw;
        cut.resize(cut.size() - 3);  // a structure list cut mid-record
        expect(!deserialize(rb.data(), rb.size(), &tmp) && deserialize(ro.data(), ro.size(), &tmp) && !deserialize(cut.data(), cut.size(), &tmp),
               "handover: an oversized or truncated structure list is refused");
        HandoverSnapshot manyr = s, okr = s;
        manyr.routes.assign(kHandoverMaxRoutes + 1, HandoverRoute{40, 1, 0});
        okr.routes.assign(kHandoverMaxRoutes, HandoverRoute{40, 1, 0});
        const std::vector<uint8_t> rr = serialize(manyr), rok = serialize(okr);
        std::vector<uint8_t> cutr = rok;
        cutr.resize(cutr.size() - 1);
        expect(!deserialize(rr.data(), rr.size(), &tmp) && deserialize(rok.data(), rok.size(), &tmp) &&
                   tmp.routes.size() == kHandoverMaxRoutes && !deserialize(cutr.data(), cutr.size(), &tmp),
               "handover: an oversized or truncated route list is refused");
    }
    std::vector<uint8_t> packed, out;
    uint32_t crc = 0;
    expect(pack_handover(raw, &packed, &crc) && unpack_handover(packed, crc, static_cast<uint32_t>(raw.size()), &out) &&
               out == raw && !unpack_handover(packed, crc ^ 1, static_cast<uint32_t>(raw.size()), &out),
           "handover: packed, CRC-checked, unpacked");
    tprintf("    estimate: %zu bytes raw, %zu packed, %zu chunks of 80 B (91 B messages); once per handover\n", raw.size(),
                packed.size(), (packed.size() + kHandoverChunkData - 1) / kHandoverChunkData);
    HandoverBeginMsg b{};
    b.epoch = s.head.epoch;
    b.packed = static_cast<uint32_t>(packed.size());
    b.raw = static_cast<uint32_t>(raw.size());
    b.chunks = static_cast<uint16_t>((packed.size() + kHandoverChunkData - 1) / kHandoverChunkData);
    b.crc = crc;
    b.clock_ms = s.head.clock_ms;  // ahead of the bot's (no --clock: 0)
    HandoverAssembly as;
    bool done = false;
    expect(as.begin(b), "handover: an offer starts an assembly");
    for (int pass = 0; pass < 2; ++pass)  // every chunk twice, backwards: duplicates and order do not matter
        for (int i = b.chunks - 1; i >= 0; --i) {
            HandoverChunkMsg c{};
            c.epoch = b.epoch;
            c.index = static_cast<uint16_t>(i);
            const size_t off = static_cast<size_t>(i) * kHandoverChunkData;
            c.len = static_cast<uint8_t>(packed.size() - off < kHandoverChunkData ? packed.size() - off : kHandoverChunkData);
            std::memcpy(c.data, packed.data() + off, c.len);
            done = as.add(c);
        }
    expect(done && as.bytes() == packed, "handover: chunks in any order, twice, give the packed bytes");
    HandoverBeginMsg bad = b;
    bad.chunks = static_cast<uint16_t>(b.chunks + 1);
    expect(!as.begin(bad), "handover: an offer whose chunk count does not fit its size is refused");
    uint8_t mb[128];
    HandoverChunkMsg cr{};
    HandoverChunkMsg c0{};
    c0.len = 0;
    expect(encode(b, mb, sizeof(mb)) == 26 && sizeof(HandoverChunkMsg) == 91 &&
               decode(mb, encode(c0, mb, sizeof(mb)), cr) == Status::BadType,
           "handover: messages fit the 96-byte queues; an empty chunk is refused");
    expect(take_handover(60000, 10000) && !take_handover(10000, 60000) && !take_handover(10500, 10000),
           "handover: the side whose mission clock is ahead loaded first and keeps the world");
    {
        OfferArbiter ar;
        using V = OfferArbiter::Verdict;
        const bool first = ar.on_begin(0, 90000, 10000, 1.0) == V::Take;
        const bool second = ar.on_begin(1, 95000, 10000, 1.5) == V::RefuseBusy;  // two first-loaders: one at a time
        ar.on_complete(0, true);
        const bool later = ar.on_begin(1, 95000, 10000, 3.0) == V::RefuseDone;  // a world was taken this flight
        expect(first && second && later, "races: two clients that loaded first: the first offer is taken, the other refused");
        OfferArbiter ar2;
        ar2.on_begin(2, 90000, 10000, 1.0);
        ar2.on_disconnect(2);  // the client left mid-offer
        const bool freed = ar2.active() == -1 && ar2.on_begin(3, 90000, 10000, 2.0) == V::Take;
        expect(freed, "races: a disconnect mid-offer frees the host for another client's offer");
        OfferArbiter ar3;
        ar3.on_begin(1, 90000, 10000, 1.0);
        const bool not_yet = ar3.on_tick(10.0) == -1;
        const bool timed_out = ar3.on_tick(17.0) == 1 && ar3.active() == -1;
        expect(not_yet && timed_out, "races: an offer that does not complete in 15 s is dropped (dropped chunks, a stall)");
        OfferArbiter ar4;
        // The host loads while the offer is under way: the decision made at the offer stands; a host that loaded
        // first refuses outright.
        const bool host_first = ar4.on_begin(0, 10000, 90000, 1.0) == V::RefuseOwner;
        const bool host_later = ar4.on_begin(0, 90000, 2000, 2.0) == V::Take && ar4.active() == 0;
        expect(host_first && host_later, "races: the host loading during an offer does not change the decision made at the offer");
    }

    ServeRun sv;
    sv.cfg.script = bot::Script::Straight;
    sv.cfg.has_start = true;
    sv.cfg.start[2] = 3000.0;
    if (!sv.start()) return expect(false, "bot serve listening (handover)");
    ServeClient c;
    expect(c.core.start("127.0.0.1", sv.port, cc_hello(0), cc_client_log, test_auth()), "client start");
    std::deque<std::vector<uint8_t>> q;
    {
        std::vector<uint8_t> m(sizeof(b));
        encode(b, m.data(), m.size());
        q.push_back(m);
        for (uint16_t i = 0; i < b.chunks; ++i) {
            HandoverChunkMsg ch{};
            ch.epoch = b.epoch;
            ch.index = i;
            const size_t off = static_cast<size_t>(i) * kHandoverChunkData;
            ch.len = static_cast<uint8_t>(packed.size() - off < kHandoverChunkData ? packed.size() - off : kHandoverChunkData);
            std::memcpy(ch.data, packed.data() + off, ch.len);
            std::vector<uint8_t> cm(sizeof(ch));
            encode(ch, cm.data(), cm.size());
            q.push_back(cm);
        }
    }
    bool answered = false, taken = false;
    WorldPacket wp[8];
    serve_run_for(c, 6.0, [&] {
        if (!c.welcomes.empty())
            for (int i = 0; i < 16 && !q.empty(); ++i) {
                if (!c.core.send_world(q.front().data(), q.front().size(), true)) break;
                q.pop_front();
            }
        const size_t k = c.core.poll_world(wp, 8);
        for (size_t i = 0; i < k; ++i) {
            HandoverDoneMsg d{};
            if (decode(wp[i].data, wp[i].len, d) == Status::Ok) {
                answered = true;
                taken = d.taken != 0 && d.epoch == b.epoch;
            }
        }
        return answered;
    });
    sv.finish();
    c.core.stop(false);
    expect(answered && taken && sv.res.handovers == 1 && sv.res.handover_aircraft == 80 && sv.res.handover_vehicles == 200,
           "loopback: a client's world offer (paced, 16 chunks a step) reaches the host, unpacks, and is answered");
}

void bot_world_join_tests() {
    tprintf("bot --world-join (a shared-world client for host-side runs)\n");
    ServeRun s;
    s.cfg.script = bot::Script::Straight;
    s.cfg.has_start = true;
    s.cfg.start[2] = 3000.0;
    std::vector<uint8_t> msn(4000, 7);
    expect(pack_mission("seed=1\n", msn, &s.cfg.mission, &s.cfg.mission_id, &s.cfg.mission_raw), "pack a mission");
    bot::ServeConfig::WorldObj o;
    o.a = 2;
    o.pos[2] = 2000.0;
    s.cfg.world.push_back(o);
    if (!s.start()) return expect(false, "bot serve listening (mission and world)");
    bot::BotConfig bc;
    bc.password = kTestPassword;
    bc.host = "127.0.0.1:" + std::to_string(s.port.load());
    bc.duration = 2.5;
    bc.world_join = true;
    bc.log = bot_log;
    const bot::BotResult r = bot::run_bot(bc);
    s.finish();
    expect(r.code == 0 && r.world_tag != 0 && r.mission_offered && r.mission_chunks >= 1 && r.world_states >= 10 &&
               r.world_key_tables == 1 && r.world_states_keyed >= 9,
           "loopback: the bot asks for the mission with a seat tag, Hellos with it, and receives the keyed world stream");
}


// Eviction is rate-limited per /24 (an unseen network can always make room); the /24 pending cap spares LANs.
void flood_limit_tests() {
    tprintf("session password: /24 limits\n");
    auto be = [](unsigned a, unsigned b, unsigned c, unsigned d) { return a | (b << 8) | (c << 16) | (d << 24); };
    expect(private_v4(be(127, 0, 0, 1)) && private_v4(be(10, 1, 2, 3)) && private_v4(be(172, 16, 0, 1)) &&
               private_v4(be(172, 31, 9, 9)) && private_v4(be(192, 168, 1, 5)) && private_v4(be(169, 254, 0, 1)) &&
               !private_v4(be(172, 32, 0, 1)) && !private_v4(be(8, 8, 8, 8)) && !private_v4(be(192, 169, 0, 1)),
           "private and loopback ranges are told from public ones");
    expect(net24(be(203, 0, 113, 5)) == net24(be(203, 0, 113, 200)) && net24(be(203, 0, 113, 5)) != net24(be(203, 0, 114, 5)),
           "the /24 key");
    if (enet_initialize() != 0) {
        expect(false, "enet_initialize");
        return;
    }
    HostCore core;
    AuthLimits lim;
    lim.cooldown_ms = 0;
    lim.block_after = 1000;
    lim.deadline_ms = 5000;   // nothing is refused at its deadline during the checks
    lim.evict_after_ms = 100;
    lim.evict_gap_ms = 60000;
    core.set_auth_limits(lim);
    core.start("127.0.0.1", 0, [](const char*) {}, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ENetAddress addr{};
    enet_address_set_host_ip(&addr, "127.0.0.1");
    addr.port = core.port();
    TestClient c1, c2, c3, f1, e1, e2, e3;
    TestClient pad[HostCore::kConnSlots - 4];  // proven fillers, so that the host has every slot taken
    auto service_all = [&] {
        for (TestClient* c : {&c1, &c2, &c3, &f1, &e1, &e2, &e3})
            if (c->host) c->service(0);
        for (TestClient& c : pad)
            if (c.host) c.service(0);
        HostEvent ev[16];
        core.poll(ev, 16);
        std::this_thread::yield();
    };
    auto wait_for = [&](auto pred, int ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!pred() && std::chrono::steady_clock::now() < until) service_all();
    };
    auto open_from = [&](TestClient& c, const char* ip) {
        c.auto_auth = false;
        ENetAddress local{};
        enet_address_set_host_ip(&local, ip);
        c.host = enet_host_create(&local, 1, kChannelCount, 0, 0);
        c.peer = c.host ? enet_host_connect(c.host, &addr, kChannelCount, 0) : nullptr;
        wait_for([&] { return c.challenges > 0 || c.disconnected; }, 1000);
    };
    open_from(c1, "127.0.0.2");
    open_from(c2, "127.0.0.3");
    open_from(c3, "127.0.0.4");
    expect(c1.challenges == 1 && c2.challenges == 1 && c3.challenges == 1,
           "three unanswered connections from one loopback /24 are all challenged (LANs are not capped)");
    open_from(f1, "127.0.1.1");
    f1.answer(f1.challenge);
    wait_for([&] { return f1.proofs > 0; }, 1000);
    for (TestClient& c : pad) {
        open_from(c, "127.0.2.1");
        c.answer(c.challenge);
        wait_for([&] { return c.proofs > 0; }, 1000);
    }
    const auto t0 = std::chrono::steady_clock::now();
    wait_for([&] { return std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(150); }, 300);
    open_from(e1, "127.0.3.1");
    wait_for([&] { return c1.disconnected; }, 300);
    open_from(e2, "127.0.3.2");  // the same /24 as e1, within evict_gap_ms
    wait_for([&] { return e2.disconnected; }, 300);
    open_from(e3, "127.0.5.1");  // a network not seen: may make room
    wait_for([&] { return c2.disconnected; }, 300);
    expect(f1.proofs == 1 && e1.challenges == 1 && c1.disconnected, "all slots taken: a newcomer makes room");
    expect(e2.challenges == 0 && e2.disconnected, "a second newcomer from that /24 within the gap is refused");
    expect(e3.challenges == 1 && c2.disconnected && !c3.disconnected && !f1.disconnected,
           "a newcomer from another /24 still makes room (one at a time)");
    for (TestClient* c : {&c3, &f1, &e1, &e3})
        if (c->peer) enet_peer_disconnect(c->peer, 0);
    wait_for([] { return false; }, 100);
    core.stop(false);
    enet_deinitialize();
}

void fake_host_proof_tests() {
    tprintf("session password: a host that cannot prove it\n");
    AuthKey fake;
    const uint8_t salt[kAuthSalt] = {};
    derive_auth_key("not-the-password", salt, kTestIterations, &fake);
    if (enet_initialize() != 0) {
        expect(false, "enet_initialize");
        return;
    }
    for (int honest = 0; honest < 2; ++honest) {
        RawHost raw;
        if (!raw.open()) {
            expect(false, "raw host opens");
            return;
        }
        if (!honest) raw.proof_key = &fake;  // accepts any answer and sends a proof made without the password
        ClientCore c;
        HelloMsg hh{};
        set_str(hh.callsign, "PROOF");
        c.start("127.0.0.1", raw.port(), hh, nullptr, test_auth());
        bool welcomed_sent = false, bye9 = false;
        for (int i = 0; i < 1500 && c.phase() != ClientCore::Phase::Welcomed && !bye9; ++i) {
            raw.service();
            if (raw.got_hello && !welcomed_sent) {
                raw.welcome(1000.0);  // a fake host's Welcome must not count
                welcomed_sent = true;
            }
            ClientEvent e[8];
            const size_t n = c.poll(e, 8);
            for (size_t k = 0; k < n; ++k) {
                ByeMsg b;
                if (e[k].kind == ClientEvent::Bye && decode(e[k].data, e[k].len, b) == Status::Ok && b.reason == kByeWrongPassword)
                    bye9 = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (honest) {
            expect(c.phase() == ClientCore::Phase::Welcomed && !bye9, "a host with the password: its proof checks out, Welcome counts");
        } else {
            expect(!raw.got_hello && !welcomed_sent && c.phase() != ClientCore::Phase::Welcomed && bye9,
                   "a host without the password: its proof fails, it never gets the Hello, the client leaves (Bye 9)");
        }
        c.stop(false);
    }
    enet_deinitialize();
}


void encryption_tests() {
    tprintf("encryption (AES-GCM keyed from the password handshake)\n");
    uint8_t key[32], key2[32];
    for (int i = 0; i < 32; ++i) {
        key[i] = static_cast<uint8_t>(i * 7 + 1);
        key2[i] = static_cast<uint8_t>(i * 7 + 2);
    }
    uint8_t msg[200];
    for (size_t i = 0; i < sizeof(msg); ++i) msg[i] = static_cast<uint8_t>(i ^ 0x5a);
    {  // aead_roundtrip
        Aead a, b;
        expect(a.init(key, 0x01000000u) && b.init(key, 0x01000000u), "aead: a key is accepted");
        uint8_t sealed[512], back[512];
        size_t got = 0, n = a.seal(77, msg, sizeof(msg), sealed, sizeof(sealed));
        expect(n == sizeof(msg) + kSealOverhead && kSealOverhead == 24, "aead: 8 byte counter plus 16 byte tag around the message");
        uint64_t ctr = 0;
        expect(b.open(sealed, n, back, sizeof(back), &got, 0, &ctr) && got == sizeof(msg) && ctr == 77 &&
                   !std::memcmp(back, msg, sizeof(msg)),
               "aead_roundtrip: the message comes back, with its counter");
        expect(sealed[0] == 0 && sealed[7] == 77 && std::memcmp(sealed + 8, msg, 16) != 0,
               "aead: the counter is in clear, the message is not");
        uint8_t tiny[8];
        expect(a.seal(1, msg, sizeof(msg), tiny, sizeof(tiny)) == 0 && !b.open(sealed, n, tiny, sizeof(tiny), &got),
               "aead: a buffer that is too small fails");
    }
    {  // aead_tamper_rejected: every byte of the sealed message
        Aead a, b;
        a.init(key);
        b.init(key);
        uint8_t sealed[512], back[512];
        const size_t n = a.seal(5, msg, 40, sealed, sizeof(sealed));
        size_t accepted = 0;
        for (size_t i = 0; i < n; ++i) {
            uint8_t t[512];
            std::memcpy(t, sealed, n);
            t[i] ^= 0x01;
            size_t got = 0;
            if (b.open(t, n, back, sizeof(back), &got)) ++accepted;
        }
        size_t got = 0;
        expect(n == 64 && accepted == 0,
               "aead_tamper_rejected: a flipped bit in any byte (counter, ciphertext, tag) is refused");
        expect(!b.open(sealed, n - 1, back, sizeof(back), &got) && !b.open(sealed, kSealOverhead, back, sizeof(back), &got),
               "aead: a short message is refused");
        expect(b.open(sealed, n, back, sizeof(back), &got) && got == 40, "aead: the untouched message still opens");
    }
    {  // aead_wrong_key_rejected, and another lane
        Aead a, b, c;
        a.init(key, 0x01000000u);
        b.init(key2, 0x01000000u);
        c.init(key, 0x02000000u);
        uint8_t sealed[512], back[512];
        size_t got = 0;
        const size_t n = a.seal(9, msg, 50, sealed, sizeof(sealed));
        expect(!b.open(sealed, n, back, sizeof(back), &got), "aead_wrong_key_rejected: another key does not open it");
        expect(!c.open(sealed, n, back, sizeof(back), &got), "aead: the other direction's lane does not open it");
        expect(!a.open(sealed, n, back, sizeof(back), &got, 1), "aead: another channel's lane does not open it");
    }
    {  // replay window
        ReplayWindow w;
        expect(!w.accept(0), "replay: counter 0 is never valid");
        expect(w.accept(1) && w.accept(2) && !w.accept(2) && !w.accept(1),
               "replay_window_rejects_duplicate_and_old: a repeat is refused");
        expect(w.accept(100) && !w.accept(36) && !w.accept(1), "replay: more than 63 behind the newest is refused");
        expect(w.accept(37) && !w.accept(37) && w.accept(99) && w.accept(64) && !w.accept(100),
               "replay_window_accepts_reordered_within_64: late ones inside the window are accepted once");
        expect(w.check(101) && w.accept(1000) && !w.accept(100) && !w.accept(936) && w.accept(937),
               "replay: a jump forward moves the window");
        expect(w.accept(~0ull - 1) && !w.accept(~0ull - 1), "replay: huge counters work");
    }
    {  // SecureLink: channels have their own counters and windows, directions their own keys
        SecureLink host, client;
        expect(host.start(key, key2, true) && client.start(key2, key, false), "link: starts");
        uint8_t s1[512], s2[512], s3[512], back[512];
        size_t got = 0;
        const size_t n1 = client.seal(kChannelReliable, msg, 30, s1, sizeof(s1));
        const size_t n2 = client.seal(kChannelUnreliable, msg, 30, s2, sizeof(s2));
        expect(n1 && n2 && host.open(kChannelUnreliable, s2, n2, back, sizeof(back), &got) &&
                   host.open(kChannelReliable, s1, n1, back, sizeof(back), &got),
               "link: a reliable message that arrives after later unreliable ones still opens");
        expect(!host.open(kChannelReliable, s1, n1, back, sizeof(back), &got) &&
                   !host.open(kChannelUnreliable, s2, n2, back, sizeof(back), &got),
               "link: a replayed datagram is refused");
        const size_t n3 = client.seal(kChannelReliable, msg, 30, s3, sizeof(s3));
        expect(!host.open(kChannelUnreliable, s3, n3, back, sizeof(back), &got) &&
                   host.open(kChannelReliable, s3, n3, back, sizeof(back), &got),
               "link: a datagram moved to the other channel is refused");
        const size_t n4 = host.seal(kChannelReliable, msg, 30, s3, sizeof(s3));
        expect(!host.open(kChannelReliable, s3, n4, back, sizeof(back), &got) &&
                   client.open(kChannelReliable, s3, n4, back, sizeof(back), &got),
               "link: a datagram reflected back at its sender is refused");
        host.stop();
        expect(!host.active() && host.seal(kChannelReliable, msg, 30, s1, sizeof(s1)) == 0,
               "link: a stopped link seals nothing");
    }
    {  // traffic keys
        AuthKey ak, other;
        const uint8_t salt[kAuthSalt] = {1, 2, 3};
        derive_auth_key(kTestPassword, salt, kTestIterations, &ak);
        derive_auth_key("another-password", salt, kTestIterations, &other);
        uint8_t hn[kAuthNonce], cn[kAuthNonce], cn2[kAuthNonce];
        for (size_t i = 0; i < kAuthNonce; ++i) {
            hn[i] = static_cast<uint8_t>(i);
            cn[i] = static_cast<uint8_t>(100 + i);
            cn2[i] = static_cast<uint8_t>(200 + i);
        }
        TrafficKeys a, b, c, d, e;
        expect(derive_traffic_keys(ak, hn, cn, &a) && derive_traffic_keys(ak, hn, cn, &b) && !std::memcmp(&a, &b, sizeof(a)),
               "traffic keys: both sides derive the same keys");
        expect(std::memcmp(a.c2h, a.h2c, 32) != 0, "traffic keys: one key per direction");
        derive_traffic_keys(ak, hn, cn2, &c);
        derive_traffic_keys(other, hn, cn, &d);
        derive_traffic_keys(ak, cn, hn, &e);
        expect(std::memcmp(&a, &c, sizeof(a)) != 0 && std::memcmp(&a, &d, sizeof(a)) != 0 &&
                   std::memcmp(&a, &e, sizeof(a)) != 0,
               "traffic keys: another nonce, another password or swapped nonces gives other keys");
        AuthKey unset;
        expect(!derive_traffic_keys(unset, hn, cn, &a), "traffic keys: none without a key");
    }

    // Loopback against a real HostCore.
    HostCore core;
    core.start("127.0.0.1", 0, [](const char* l) { tprintf("    [core] %s\n", l); }, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    expect(core.state() == HostCore::State::Running, "loopback: the host runs");
    if (core.state() != HostCore::State::Running) return;
    ENetAddress addr{};
    enet_address_set_host_ip(&addr, "127.0.0.1");
    addr.port = core.port();
    // All three client sets below run against this one host, and each starts with the same password handshake.
    auto settle = [&](TestClient& c, const char* who) {
        const auto t0 = std::chrono::steady_clock::now();
        c.ready();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        note("%s: handshake took %.0f ms, host port %u, challenges %d, proofs %d", who, ms, core.port(), c.challenges, c.proofs);
        note_port(who, c.host);
        if (c.proofs == 0)
            root_cause("%s: the password handshake did not finish (%.0f ms; challenges %d, connected %d, disconnected %d, host "
                       "state %d, counters: sealed drops %u, format drops %u); the checks after it depend on it",
                       who, ms, c.challenges, c.connected ? 1 : 0, c.disconnected ? 1 : 0, static_cast<int>(core.state()),
                       core.counters().dropped_sealed, core.counters().dropped_format);
    };
    {  // session_traffic_is_sealed: a client that does not seal is not heard, and what the host sends is not readable
        TestClient c;
        c.seal_enabled = false;
        c.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        c.peer = enet_host_connect(c.host, &addr, kChannelCount, 0);
        settle(c, "unsealed client");
        expect(c.proofs == 1 && !c.disconnected, "sealed: the unsealed client still passes the password handshake");
        uint8_t buf[128];
        HelloMsg h{};
        set_str(h.callsign, "CLEAR");
        c.send(buf, enc(h, buf), kChannelReliable);
        c.idle(150);
        HostEvent e[4];
        expect(core.poll(e, 4) == 0 && core.counters().dropped_sealed == 1,
               "sealed: a Hello in clear after the handshake is dropped and counted");
        uint32_t gen = 0;
        {  // a sealed Hello (sealed by hand: this client's own link stays off, to read what the host sends raw)
            SecureLink tx;
            TrafficKeys tk;
            const bool keyed = derive_traffic_keys(c.last_key, c.challenge.nonce, c.last_answer.client_nonce, &tk) &&
                               tx.start(tk.c2h, tk.h2c, false);
            auth_wipe(tk);
            uint8_t sealed_hello[256];
            const size_t hn = tx.seal(kChannelReliable, buf, enc(h, buf), sealed_hello, sizeof(sealed_hello));
            ENetPacket* hp = enet_packet_create(sealed_hello, hn, ENET_PACKET_FLAG_RELIABLE);
            if (keyed && hp && enet_peer_send(c.peer, kChannelReliable, hp) != 0) enet_packet_destroy(hp);
            enet_host_flush(c.host);
            auto ev = collect(core, c, 2, 2000);
            expect(keyed && ev.size() == 2 && ev[0].kind == HostEvent::Connect && ev[1].kind == HostEvent::Message,
                   "sealed: its sealed Hello reaches the game, behind the Connect");
            gen = ev.empty() ? 0 : ev[0].gen;
        }
        WelcomeMsg w{};
        w.client_id = 1;
        core.set_welcomed(0, gen, true);
        core.send(0, gen, buf, enc(w, buf), kChannelReliable, true);
        PongMsg pong{};
        core.set_host_time(10.0);
        core.send(0, gen, buf, enc(pong, buf), kChannelUnreliable, false);
        c.idle(200);
        bool readable = c.got.empty();
        for (auto& g : c.got) {
            MsgType t{};
            if (g.bytes.size() >= 2 && g.bytes[0] == 'L' && g.bytes[1] == 'Z') readable = true;
            if (peek_type(g.bytes.data(), g.bytes.size(), t) == Status::Ok) readable = true;
        }
        expect(!c.got.empty() && !readable && c.got[0].bytes.size() == sizeof(WelcomeMsg) + kSealOverhead,
               "session_traffic_is_sealed: no message after the handshake is readable (no magic or type at offset 0)");
    }
    {  // a sealed client works; a forged, replayed and tampered datagram is dropped and counted
        TestClient c;
        c.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        c.peer = enet_host_connect(c.host, &addr, kChannelCount, 0);
        settle(c, "sealed client");
        uint8_t buf[128];
        HelloMsg h{};
        set_str(h.callsign, "SEALED");
        c.send(buf, enc(h, buf), kChannelReliable);
        auto ev = collect(core, c, 2, 2000);
        expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect, "sealed client: connects");
        expect(ev.size() == 2 && ev[1].kind == HostEvent::Message, "sealed client: its Hello arrives");
        const uint32_t before = core.counters().dropped_sealed;
        uint8_t sealed[256];
        PingMsg ping{};
        ping.client_send_time = 1.0;
        const size_t pn = enc(ping, buf);
        const size_t sn = c.link.seal(kChannelUnreliable, buf, pn, sealed, sizeof(sealed));
        auto raw = [&](const uint8_t* d, size_t n) {
            ENetPacket* p = enet_packet_create(d, n, 0);
            if (p && enet_peer_send(c.peer, kChannelUnreliable, p) != 0) enet_packet_destroy(p);
            enet_host_flush(c.host);
        };
        uint8_t bad[256];
        std::memcpy(bad, sealed, sn);
        bad[sn - 1] ^= 1;
        raw(bad, sn);     // tampered tag
        raw(sealed, sn);  // genuine once
        raw(sealed, sn);  // replayed
        std::vector<uint8_t> junk(sn, 0x42);
        raw(junk.data(), junk.size());  // forged
        c.idle(200);
        note("sealed set: dropped_sealed +%u (want 3), dropped_format %u (want 0), client link active %d, client bad_sealed %d",
             core.counters().dropped_sealed - before, core.counters().dropped_format, c.link.active() ? 1 : 0, c.bad_sealed);
        expect(core.counters().dropped_sealed - before == 3,
               "sealed: a tampered, a replayed and a forged datagram are each counted");
        expect(core.counters().dropped_format == 0, "sealed: ... and none reaches the message checks");
    }
    {  // junk does not keep a silent peer alive: only a datagram that opens refreshes the timeout
        TestClient c;
        c.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        c.peer = enet_host_connect(c.host, &addr, kChannelCount, 0);
        settle(c, "junk client");
        uint8_t hbuf[128];
        HelloMsg hj{};
        set_str(hj.callsign, "JUNK");
        c.send(hbuf, enc(hj, hbuf), kChannelReliable);
        auto ev = collect(core, c, 2, 2000);
        expect(ev.size() == 2 && ev[0].kind == HostEvent::Connect, "junk keeps nothing alive: connects");
        if (ev.size() == 2) core.set_welcomed(ev[0].slot, ev[0].gen, true);
        std::vector<uint8_t> junk(60, 0x42);
        bool cut = false;
        const auto t0 = std::chrono::steady_clock::now();
        int rounds = 0;
        double max_round = 0;
        auto prev_round = t0;
        while (!cut && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(9)) {
            const auto rnow = std::chrono::steady_clock::now();
            max_round = std::fmax(max_round, std::chrono::duration<double>(rnow - prev_round).count());
            prev_round = rnow;
            ++rounds;
            ENetPacket* p = enet_packet_create(junk.data(), junk.size(), 0);
            if (p && enet_peer_send(c.peer, kChannelUnreliable, p) != 0) enet_packet_destroy(p);
            enet_host_flush(c.host);
            c.idle(100);
            HostEvent e[8];
            const size_t n = core.poll(e, 8);
            for (size_t i = 0; i < n; ++i) cut = cut || (e[i].kind == HostEvent::Disconnect && e[i].reason == 1);
        }
        note("junk loop: %d rounds in %.2f s (bound 9 s), longest round %.0f ms, timed out %d, host dropped_sealed %u",
             rounds, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), max_round * 1000.0, cut ? 1 : 0,
             core.counters().dropped_sealed);
        expect(cut, "forged datagrams do not keep a silent peer alive: it times out");
    }
    // A fresh host for the next two checks: the earlier clients above leave their own closes to arrive late.
    core.stop(false);
    core.start("127.0.0.1", 0, [](const char* l) { tprintf("    [core] %s\n", l); }, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    addr.port = core.port();
    {  // lobby polls never reach the game: a connection that passed the password and left without a Hello leaves nothing
        const HostCounters pre = core.counters();
        for (int round = 0; round < 50; ++round) {
            TestClient f;
            f.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
            f.peer = enet_host_connect(f.host, &addr, kChannelCount, 0);
            f.ready();
            enet_peer_disconnect(f.peer, 0);
            for (int i = 0; i < 1000 && !f.disconnected; ++i) f.idle(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        HostEvent e[4];
        const size_t left = core.poll(e, 4);
        tprintf("  lobby polls: %zu events left, dropped_control %u (before %u)\n", left, core.counters().dropped_control,
                    pre.dropped_control);
        expect(left == 0 && core.counters().dropped_control == 0,
               "lobby polls never reach the game: 50 authenticated rounds without a Hello leave the queue empty");
    }
    {  // a Hello brings exactly one Connect, then the Hello: in a session slot, and moved from a fetch slot
        auto one_connect_then_hello = [&](TestClient& t, const char* name, const char* what) {
            HelloMsg hh{};
            set_str(hh.callsign, name);
            uint8_t hb[128];
            t.send(hb, enc(hh, hb), kChannelReliable);
            auto ev = collect(core, t, 3, 400);
            HostEvent rest[4];
            const bool one = ev.size() == 2 && ev[0].kind == HostEvent::Connect && ev[1].kind == HostEvent::Message &&
                             ev[0].slot == ev[1].slot && ev[0].gen == ev[1].gen && core.poll(rest, 4) == 0;
            expect(one, what);
            return ev.empty() ? HostEvent{} : ev[0];
        };
        TestClient s;
        s.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        s.peer = enet_host_connect(s.host, &addr, kChannelCount, 0);
        s.ready();
        const HostEvent first = one_connect_then_hello(s, "ONE", "a Hello brings exactly one Connect, then the Hello (session slot)");
        enet_peer_disconnect(s.peer, 0);
        for (int i = 0; i < 1000 && !s.disconnected; ++i) s.idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        HostEvent gone[4];
        const size_t gn = core.poll(gone, 4);
        expect(gn == 1 && gone[0].kind == HostEvent::Disconnect && gone[0].slot == first.slot && gone[0].gen == first.gen,
               "... and its close gives the one Disconnect");

        // Every session slot held by an authenticated connection without a Hello, so the next one lands in a fetch slot.
        TestClient fill[kMaxClients];
        for (TestClient& f : fill) {
            ENetAddress local{};
            enet_address_set_host_ip(&local, "127.0.0.3");
            local.port = 0;
            f.host = enet_host_create(&local, 1, kChannelCount, 0, 0);
            f.peer = f.host ? enet_host_connect(f.host, &addr, kChannelCount, 0) : nullptr;
            f.ready();
        }
        TestClient m;
        m.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        m.peer = enet_host_connect(m.host, &addr, kChannelCount, 0);
        m.ready();
        for (TestClient& f : fill) f.idle(1);
        const HostEvent moved = one_connect_then_hello(m, "MOVED", "a Hello brings exactly one Connect, then the Hello (moved from a fetch slot)");
        expect(moved.slot < kMaxClients && moved.gen != 0, "... in a session slot");
        for (TestClient& f : fill) enet_peer_disconnect(f.peer, 0);
        enet_peer_disconnect(m.peer, 0);
        for (int i = 0; i < 300; ++i) {
            for (TestClient& f : fill) f.service(0);
            m.service(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        HostEvent tail[8];
        const size_t tn = core.poll(tail, 8);
        expect(tn == 1 && tail[0].kind == HostEvent::Disconnect && tail[0].slot == moved.slot && tail[0].gen == moved.gen,
               "... and only the moved connection's close reaches the game");
    }
    core.stop(false);
}

void lobby_book_tests() {
    tprintf("lobby book (L4: pilots choose their seats)\n");
    LobbyBook b;
    expect(b.set_host("ALPHA", -1) == kLobbyOk && b.host_seat() == -1, "no mission: the host has no seat yet");
    expect(b.update(0xA, "BRAVO", false, -1, false, 1000) == kLobbyOk && b.seat_of(0xA) == -1 && b.clients() == 1,
           "a client joins before the mission: listed, no seat");
    b.set_members(4);
    expect(b.host_seat() == 0 && b.seat_of(0xA) == 1, "the mission arrives: the host, then the client, get the first free seats");
    b.update(0xB, "CHARLIE", false, -1, false, 1000);
    expect(b.seat_of(0xB) == 2, "a later client gets the next free seat");
    const uint8_t ra = b.update(0xA, "BRAVO", false, 3, false, 1100);
    const uint8_t rb = b.update(0xB, "CHARLIE", false, 3, false, 1100);
    expect(ra == kLobbyOk && b.seat_of(0xA) == 3 && rb == kLobbySeatTaken && b.seat_of(0xB) == 2,
           "two pilots ask for the same seat: the first wins, the second keeps its own");
    expect(b.set_host("ALPHA", 1) == kLobbyOk && b.host_seat() == 1 && b.set_host("ALPHA", 2) == kLobbySeatTaken &&
               b.host_seat() == 1,
           "the host changes its seat to a free one; a taken one is refused");
    b.update(0xA, "BRAVO", true, -1, false, 1200);
    expect(b.ready(0xA), "Ready is taken from the status");
    b.update(0xA, "BRAVO", true, 0, false, 1300);
    expect(b.seat_of(0xA) == 0 && !b.ready(0xA), "a seat change after Ready clears Ready");
    LobbyRow rows[kLobbyRows];
    const size_t n = b.rows(rows, 0xA);
    expect(n == 4 && rows[0].seat == 0 && (rows[0].flags & kLobbyRowYou) && std::strcmp(rows[1].callsign, "ALPHA") == 0 &&
               (rows[1].flags & kLobbyRowHost) && rows[2].seat == 2 && rows[3].callsign[0] == 0 && rows[3].seat == 3,
           "roster: in seat order, the host and the reader marked, free seats as AI rows");
    expect(b.update(0xB, "CHARLIE", false, -1, true, 1400) == kLobbyOk && b.seat_of(0xB) == -1 && b.clients() == 1,
           "a pilot that leaves drops its row and frees its seat");
    b.update(0xC, "DELTA", false, -1, false, 1500);
    expect(b.seat_of(0xC) == 2 && b.expire(1500 + LobbyBook::kExpireMs + 1) == 2 && b.clients() == 0 && b.host_seat() == 1,
           "clients not heard of expire; the host stays");
    b.update(0xD, "ECHO", false, 3, false, 9000);
    b.set_members(2);
    expect(b.host_seat() == 1 && b.seat_of(0xD) == 0, "a smaller flight: seats past it are dropped and given again");
    LobbyBook c;
    c.set_members(4);
    const uint64_t a1 = (1ull << 16) | 5000, a2 = (2ull << 16) | 5000;
    expect(c.update(0x1, "BRAVO", false, -1, false, 0, a1) == kLobbyOk && c.seat_of(0x1) == 0,
           "a row is bound to the address that made it");
    expect(c.update(0x1, "MALLORY", false, 2, false, 0, a2) == LobbyBook::kRefused &&
               c.update(0x1, "MALLORY", false, -1, true, 0, a2) == LobbyBook::kRefused && c.seat_of(0x1) == 0 &&
               c.clients() == 1,
           "another address presenting the tag is refused: no seat change, no leave");
    expect(c.update(0x2, "BRAVO2", false, -1, false, 0, a1) == LobbyBook::kRefused && c.clients() == 1,
           "one address has one row");
    expect(c.update(0x2, "CHARLIE", false, -1, false, 0, a2) == kLobbyOk && c.clients() == 2, "another address gets its own row");
    LobbyBook d;
    d.set_host("ALPHA", -1);
    d.update(0x5, "", false, -1, false, 0);
    d.update(0x6, "\xe9\x01\xe8", false, -1, false, 0);
    d.update(0x7, "  BR AVO  ", false, -1, false, 0);
    d.set_members(4, 2);
    LobbyRow dr[kLobbyRows];
    const size_t dn = d.rows(dr, LobbyBook::kHostTag);
    expect(dn == 4 && std::strcmp(dr[0].callsign, "PILOT 2") == 0 && std::strcmp(dr[1].callsign, "PILOT 3") == 0 &&
               std::strcmp(dr[2].callsign, "ALPHA") == 0 && std::strcmp(dr[3].callsign, "BR AVO") == 0,
           "callsigns: printable ASCII, trimmed; none left reads PILOT n (never a free row)");
    expect(d.host_seat() == 2 && d.seat_of(0x5) == 0 && d.seat_of(0x6) == 1 && d.seat_of(0x7) == 3,
           "a host without a seat gets its mission's member; the others the free ones");
    d.set_members(4, 0);
    expect(d.host_seat() == 2, "a host with a seat keeps it when the mission says another member");
    LobbyBook e;
    e.set_members(4);
    e.set_host("ALPHA", 3);
    e.update(0x8, "BRAVO", false, 0, false, 0);
    expect(e.host_seat() == 3 && e.seat_of(0x8) == 0, "host at #4, a client at #1");
    expect(e.host_seat_for(2) == 1 && e.seat_of(0x8) == 0 && e.members() == 4,
           "a 2-ship: the host's seat is gone, so the book gives it the free #2, never the client's #1");
    expect(e.host_seat_for(2) == 1, "asked again for the same flight: the same seat");
    LobbyBook g;
    g.set_members(4);
    g.set_host("ALPHA", 3);
    g.update(0x8, "BRAVO", false, 0, false, 0);
    g.update(0x9, "CHARLIE", false, 1, false, 0);
    expect(g.host_seat_for(2) == 1 && g.seat_of(0x8) == 0 && g.seat_of(0x9) == 2,
           "a 2-ship full of clients: the host keeps a seat, the last client to join gives up its own");
    expect(g.host_seat_for(2) == 1 && g.seat_of(0x8) == 0, "asked again: the host keeps that seat");
    LobbyBook k;
    k.set_members(2);
    k.update(0x8, "BRAVO", false, -1, false, 0);
    k.update(0x9, "CHARLIE", false, -1, false, 0);
    k.set_host("ALPHA", -1);
    k.update(0x9, "CHARLIE", false, -1, true, 0);  // leaves: seat 1 free, the host has none
    expect(k.host_seat() == -1 && k.update(0x8, "BRAVO", false, 1, false, 0) == kLobbySeatTaken && k.seat_of(0x8) == 0,
           "a client cannot take the host's last seat");
    k.update(0xA, "DELTA", false, -1, false, 0);
    expect(k.seat_of(0xA) == -1, "a new client does not get the host's last seat either");
}

// The host's view: whether the pilot with this callsign is Ready.
bool row_ready(HostCore& core, const char* callsign) {
    const HostCore::LobbyView v = core.lobby_view();
    for (size_t i = 0; i < v.count; ++i)
        if (std::strcmp(v.rows[i].callsign, callsign) == 0) return (v.rows[i].flags & kLobbyRowReady) != 0;
    return false;
}

void lobby_loopback_tests() {
    tprintf("lobby loopback (roster, seats, content hash)\n");
    HostCore core;
    core.enable_lobby(0x1234u);
    core.start("127.0.0.1", 0, [](const char*) {}, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    core.lobby_host("ALPHA", -1);
    core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{4, 0});
    MissionFetch f1, f2, bad;
    f1.enable_lobby("BRAVO", 0x1234u);
    f2.enable_lobby("CHARLIE", 0x1234u);
    bad.enable_lobby("ZULU", 0x9999u);
    f1.start("127.0.0.1", core.port(), 0x11u, test_auth(), nullptr, 400);
    f2.start("127.0.0.1", core.port(), 0x22u, test_auth(), nullptr, 400);
    bad.start("127.0.0.1", core.port(), 0x33u, test_auth(), nullptr, 400);
    LobbyRosterMsg r1{}, r2{}, rb{};
    uint32_t rtt = 0;
    auto wait = [&](auto pred) {
        for (int i = 0; i < 1000 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return pred();
    };
    const bool both = wait([&] {
        return f1.roster(&r1, &rtt) && f2.roster(&r2, &rtt) && bad.roster(&rb, &rtt) && r2.count >= 3;
    });
    const int s2 = r2.your_seat;
    expect(both && r1.your_seat + r2.your_seat == 3 && r1.your_seat != r2.your_seat && r1.members == 4 && r1.mission_id == 77,
           "two clients get the roster with their default seats");
    expect(rb.result == kLobbyContent && rb.your_seat == kNoSeat, "a client with other game content is kept out");
    std::vector<uint8_t> bad_packed;
    MissionOfferMsg bad_offer{};
    expect(rb.content_hash == 0x1234u && bad.latest_id() == 0 && !bad.take(&bad_packed, &bad_offer),
           "it is told the host's content hash and gets no mission");
    uint64_t age = 99999;
    expect(f1.roster(&r1, &rtt, &age) && r1.session != 0 && r1.session == r2.session && age < 3000 && rtt < 1000,
           "the roster carries the host session's id, its age and the round's own answer time");
    const HostCore::LobbyView v = core.lobby_view();
    expect(v.clients == 2 && v.host_seat == 0, "the host sees both clients");
    {
        // Inventories: f1 sends 40 types (three chunks); the host holds them all; f2 has sent none yet.
        std::vector<InventoryEntry> inv(40);
        for (size_t i = 0; i < inv.size(); ++i) {
            inv[i].kind = i % 2 ? 'G' : 'A';
            inv[i].hash = static_cast<uint32_t>(i + 1);
            std::snprintf(inv[i].name, sizeof(inv[i].name), "TYPE%02zu", i);
        }
        f1.set_inventory(inv);
        std::vector<std::vector<InventoryEntry>> complete;
        std::vector<std::string> waiting;
        const bool got = wait([&] {
            complete.clear();
            waiting.clear();
            core.lobby_inventories(&complete, &waiting);
            return complete.size() == 1;
        });
        expect(got && complete[0].size() == 40 && complete[0][39].hash == 40 && std::strcmp(complete[0][39].name, "TYPE39") == 0 &&
                   waiting.size() == 1 && waiting[0] == "CHARLIE",
               "the host holds a pilot's whole inventory (chunked) and names who has not sent one");
        uint8_t b[sizeof(LobbyInventoryMsg)];
        LobbyInventoryMsg badinv{};
        badinv.tag = 1;
        badinv.total = 5;
        badinv.first = 4;
        badinv.count = 2;
        badinv.e[0].kind = 'A';
        badinv.e[1].kind = 'A';
        LobbyInventoryMsg back{};
        expect(decode(b, encode(badinv, b, sizeof(b)), back) != Status::Ok, "an inventory chunk past its total is refused");
        badinv.first = 0;
        badinv.e[1].kind = 'X';
        expect(decode(b, encode(badinv, b, sizeof(b)), back) != Status::Ok, "an inventory chunk with an unknown kind is refused");
    }
    {
        // Another connection (another address) presenting BRAVO's tag gets no roster and changes nothing.
        TestClient spoof;
        spoof.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        ENetAddress ha{};
        enet_address_set_host_ip(&ha, "127.0.0.1");
        ha.port = core.port();
        spoof.peer = enet_host_connect(spoof.host, &ha, kChannelCount, 0);
        for (int i = 0; i < 2000 && spoof.proofs == 0 && !spoof.disconnected; ++i) spoof.idle(1);
        LobbyStatusMsg ls{};
        ls.tag = 0x11u;
        set_str(ls.callsign, "MALLORY");
        ls.want_seat = 3;
        ls.leaving = 0;
        ls.content_hash = 0x1234u;
        uint8_t lb[sizeof(LobbyStatusMsg)];
        spoof.send(lb, encode(ls, lb, sizeof(lb)), kChannelReliable);
        spoof.idle(300);
        bool rostered = false;
        for (const auto& g : spoof.got)
            rostered = rostered || peek_world_type(g.bytes.data(), g.bytes.size()) == static_cast<uint8_t>(WorldType::LobbyRoster);
        const HostCore::LobbyView sv = core.lobby_view();
        bool bravo = false;
        for (size_t i = 0; i < sv.count; ++i) bravo = bravo || std::strcmp(sv.rows[i].callsign, "BRAVO") == 0;
        expect(spoof.proofs == 1 && !rostered && sv.clients == 2 && bravo,
               "a second connection presenting another pilot's tag is refused (no roster, the row unchanged)");
        enet_peer_disconnect(spoof.peer, 0);
        spoof.idle(50);
    }
    f1.want_seat(3);
    const bool moved = wait([&] { return f1.roster(&r1, &rtt) && r1.your_seat == 3; });
    expect(moved, "a client's seat wish is granted through the fetch");
    f2.want_seat(3);
    int wseat = -1;
    uint8_t wres = 0;
    bool answered = false;  // wish_answer is read once: wait() asks its predicate again at the end
    wait([&] { return answered = answered || f2.wish_answer(&wseat, &wres); });
    const bool refused = answered && wseat == 3 && wres == kLobbySeatTaken;
    f2.roster(&r2, &rtt);
    expect(refused && r2.your_seat == s2, "the same seat for the second client is refused; it keeps its own");
    // The seat a client is offered follows the book: the one it was given, and a change with the same mission.
    expect(wait([&] { return f2.latest_seat() == s2; }), "a client is offered the seat the book gave it");
    expect(wait([&] { return f1.latest_seat() == 3; }), "a changed seat is offered again with the same mission");
    f1.set_ready(true, 76);
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    expect(!row_ready(core, "BRAVO"), "Ready for another mission does not count");
    f1.set_ready(true, 77);
    const bool ready = wait([&] { return row_ready(core, "BRAVO"); });
    expect(ready, "Ready reaches the host");
    f1.set_briefing(true);
    auto row_flags = [&](const char* name, uint8_t want) {
        const HostCore::LobbyView v = core.lobby_view();
        for (size_t i = 0; i < v.count; ++i)
            if (std::strcmp(v.rows[i].callsign, name) == 0) return (v.rows[i].flags & want) == want;
        return false;
    };
    expect(wait([&] { return row_flags("BRAVO", kLobbyRowReady | kLobbyRowBriefing); }),
           "host_briefing_keeps_ready: a Ready client that opens a briefing keeps Ready on the host's row");
    f1.set_briefing(false);
    expect(wait([&] { return row_flags("BRAVO", kLobbyRowReady) && !row_flags("BRAVO", kLobbyRowBriefing); }),
           "closing the briefing keeps Ready and clears the flag on the host's row");
    // A late joiner, after the mission was set: its first round offers it a seat.
    MissionFetch f3;
    f3.enable_lobby("DELTA", 0x1234u);
    f3.start("127.0.0.1", core.port(), 0x44u, test_auth(), nullptr, 400);
    LobbyRosterMsg r3{};
    const bool late = wait([&] { return f3.latest_id() == 77 && f3.roster(&r3, &rtt); });
    expect(late && f3.latest_seat() != kNoSeat && f3.latest_seat() == r3.your_seat && r3.your_seat != 0 &&
               r3.your_seat != 3 && r3.your_seat != s2,
           "a late joiner is offered a free seat in its first round");
    f1.leave(1000);
    expect(core.lobby_view().clients == 2, "Leave drops the row at once");
    // The host's own seat stays across a new mission (its SeatPlan says member 0).
    expect(core.lobby_host("ALPHA", 3) == kLobbyOk && core.lobby_view().host_seat == 3, "the host moves to the freed seat");
    core.set_mission(std::vector<uint8_t>(10, 2), 78, 10, SeatPlan{4, 0});
    expect(core.lobby_view().host_seat == 3 && core.lobby_view().mission_id == 78, "the host keeps its seat across a new mission");
    expect(wait([&] { return f2.latest_id() == 78 && f2.latest_seat() == s2; }), "a client keeps its seat across a new mission");
    // After Launch the seats are fixed.
    core.set_lobby_launch(1u | kLaunchFlying);
    f2.want_seat(0);
    int lseat = -1;
    uint8_t lres = 0;
    bool lanswered = false;
    wait([&] { return lanswered = lanswered || f2.wish_answer(&lseat, &lres); });
    f2.roster(&r2, &rtt);
    expect(lanswered && lseat == 0 && lres == kLobbySeatTaken && r2.your_seat == s2, "a seat request after Launch is refused");
    {
        // The pilot follows the Launch: its flight connection (another port) asks with the lobby tag and says Hello.
        TestClient fl;
        fl.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        ENetAddress ha{};
        enet_address_set_host_ip(&ha, "127.0.0.1");
        ha.port = core.port();
        fl.peer = enet_host_connect(fl.host, &ha, kChannelCount, 0);
        for (int i = 0; i < 2000 && fl.proofs == 0 && !fl.disconnected; ++i) fl.idle(1);
        uint8_t b[256];
        MissionRequestMsg rq{};
        rq.tag = 0x22u;
        fl.send(b, encode(rq, b, sizeof(b)), kChannelReliable);
        HelloMsg hm{};
        set_str(hm.callsign, "CHARLIE");
        set_str(hm.aircraft, "F-4E");
        hm.world_tag = 0x22u;
        fl.send(b, encode(hm, b, sizeof(b)), kChannelReliable);
        fl.idle(300);
        uint8_t offered = kNoSeat;
        for (const auto& g : fl.got) {
            MissionOfferMsg mo;
            if (decode(g.bytes.data(), g.bytes.size(), mo) == Status::Ok) offered = mo.seat;
        }
        bool hello = false;
        HostEvent ev[16];
        for (size_t n = core.poll(ev, 16); n; n = core.poll(ev, 16))
            for (size_t i = 0; i < n; ++i)
                hello = hello || (ev[i].kind == HostEvent::Message && ev[i].len > 3 && ev[i].data[3] == static_cast<uint8_t>(MsgType::Hello));
        tprintf("    flight connection: offered %u, hello %d, seat_for %d (s2 %d)\n", offered, (int)hello, core.seat_for(0x22u), s2);
        expect(fl.proofs == 1 && offered == s2 && hello && core.seat_for(0x22u) == s2,
               "after Launch the pilot's flight connection gets the lobby seat for its tag");
        core.set_mission(std::vector<uint8_t>(10, 2), 78, 10, SeatPlan{4, 0});  // the host republishes at the start
        const int hs = core.lobby_host_seat_for(4);
        expect(hs >= 0 && hs != s2 && core.seat_for(0x22u) == s2, "the flight's start keeps the pilot's seat");
        enet_peer_disconnect(fl.peer, 0);
        fl.idle(50);
    }
    f2.stop();
    f3.stop();
    bad.stop();
    core.stop(false);
    f1.stop();
}


// The live loop: a 2-ship, the host at #1 and a lobby pilot at #2; Launch; the host loads for seconds (nothing polls the
// core) while the pilot's fetch keeps asking; the pilot's flight connection says Hello with the lobby tag.
void lobby_launch_tests() {
    tprintf("lobby launch (a pilot follows the host's Launch)\n");
    HostCore core;
    core.enable_lobby(0x1234u);
    core.start("127.0.0.1", 0, [](const char*) {}, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    core.lobby_host("PHANTOM", -1);
    core.set_mission(std::vector<uint8_t>(10, 1), 91, 10, SeatPlan{2, 0});
    MissionFetch f;
    f.enable_lobby("BOT1", 0x1234u);
    f.start("127.0.0.1", core.port(), 0x55u, test_auth(), nullptr, 1000);
    auto wait = [&](auto pred, int ms) {
        for (int i = 0; i < ms / 10 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return pred();
    };
    LobbyRosterMsg r{};
    uint32_t rtt = 0;
    wait([&] { return f.roster(&r, &rtt) && r.your_seat == 1; }, 10000);
    f.set_ready(true, 91);
    wait([&] { return row_ready(core, "BOT1"); }, 10000);
    core.set_lobby_launch(1u | kLaunchFlying);
    TestClient fl;
    fl.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    ENetAddress ha{};
    enet_address_set_host_ip(&ha, "127.0.0.1");
    ha.port = core.port();
    fl.peer = enet_host_connect(fl.host, &ha, kChannelCount, 0);
    for (int i = 0; i < 3000 && fl.proofs == 0 && !fl.disconnected; ++i) fl.idle(1);
    uint8_t b[256];
    MissionRequestMsg rq{};
    rq.tag = 0x55u;
    fl.send(b, encode(rq, b, sizeof(b)), kChannelReliable);
    HelloMsg hm{};
    set_str(hm.callsign, "BOT1");
    set_str(hm.aircraft, "F-4E");
    hm.world_tag = 0x55u;
    fl.send(b, encode(hm, b, sizeof(b)), kChannelReliable);
    fl.idle(9500);  // the host's game thread is loading the flight
    core.set_mission(std::vector<uint8_t>(10, 1), 91, 10, SeatPlan{2, 0});  // republished at the start
    const int hs = core.lobby_host_seat_for(2);                              // slot 32
    int seat = -2;
    HostEvent ev[16];
    uint8_t hello_slot = 0xff;
    uint32_t hello_gen = 0;
    for (size_t n = core.poll(ev, 16); n; n = core.poll(ev, 16))
        for (size_t i = 0; i < n; ++i)
            if (ev[i].kind == HostEvent::Message && ev[i].len > 3 && ev[i].data[3] == static_cast<uint8_t>(MsgType::Hello)) {
                seat = core.seat_for(0x55u);
                hello_slot = ev[i].slot;
                hello_gen = ev[i].gen;
            }
    // The game thread welcomes it now; its last packet (the Hello) is 9.5 s old.
    core.set_welcomed(hello_slot, hello_gen, true);
    bool cut = false;
    for (int k = 0; k < 60; ++k) {
        fl.idle(10);
        for (size_t n = core.poll(ev, 16); n; n = core.poll(ev, 16))
            for (size_t i = 0; i < n; ++i) cut = cut || (ev[i].kind == HostEvent::Disconnect && ev[i].slot == hello_slot);
    }
    expect(!cut && !fl.disconnected, "the quiet timer starts again at the Welcome (not from a Hello seconds old)");
    tprintf("    host seat %d, pilot seat at its Hello %d\n", hs, seat);
    expect(!fl.disconnected, "a flight connection waiting for its Welcome is not cut while the host loads (9.5 s)");
    expect(hs == 0 && seat == 1, "after the host's load the pilot's Hello with the lobby tag gets its lobby seat (#2)");
    enet_peer_disconnect(fl.peer, 0);
    fl.idle(50);
    f.stop();
    core.stop(false);
}

// The real lazysf2-bot --lobby against a loopback lobby host, as the live loop runs it: Launch, then 9.5 s in which
// nothing polls the core (the host loads), then the bot's flight Hello. Run from build\Release with the "botloop"
// argument (it starts tools\lazysf2-bot.exe); not in the full run.
void bot_lobby_loop_test() {
    tprintf("bot --lobby against a loopback lobby host\n");
    HostCore core;
    core.enable_lobby(0x1234u);
    core.start("127.0.0.1", 0, [](const char* l) { tprintf("    [core] %s\n", l); }, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    core.lobby_host("PHANTOM", -1);
    core.set_mission(std::vector<uint8_t>(10, 1), 91, 10, SeatPlan{2, 0});
    char cmd[512];
    std::snprintf(cmd, sizeof(cmd), "start \"\" /b tools\\lazysf2-bot.exe --lobby 127.0.0.1:%u --content 1234 --password %s --seat 2 --duration 5",
                  static_cast<unsigned>(core.port()), kTestPassword);
    std::system(cmd);
    for (int i = 0; i < 1500; ++i) {
        HostCore::LobbyView v = core.lobby_view();
        if (v.clients && v.count >= 2 && (v.rows[1].flags & kLobbyRowReady)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    core.set_lobby_launch(1u | kLaunchFlying);
    std::this_thread::sleep_for(std::chrono::milliseconds(9500));  // the host loads; nobody polls the core
    core.set_mission(std::vector<uint8_t>(10, 1), 91, 10, SeatPlan{2, 0});
    tprintf("    host seat for 2: %d\n", core.lobby_host_seat_for(2));
    HostEvent ev[16];
    int seat = -2;
    for (size_t n = core.poll(ev, 16); n; n = core.poll(ev, 16))
        for (size_t i = 0; i < n; ++i)
            if (ev[i].kind == HostEvent::Message && ev[i].data[3] == static_cast<uint8_t>(MsgType::Hello)) {
                HelloMsg h;
                if (decode(ev[i].data, ev[i].len, h) == Status::Ok) {
                    seat = core.seat_for(h.world_tag);
                    core.set_welcomed(ev[i].slot, ev[i].gen, true);  // as the game thread does, after its load
                    char row[120];
                    core.lobby_describe(h.world_tag, row, sizeof(row));
                    tprintf("    Hello tag 0x%08x -> seat %d (%s)\n", h.world_tag, seat, row);
                }
            }
    expect(seat == 1, "the real bot's flight Hello gets its lobby seat");
    bool cut = false;
    for (int k = 0; k < 150; ++k) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        for (size_t n = core.poll(ev, 16); n; n = core.poll(ev, 16))
            for (size_t i = 0; i < n; ++i) cut = cut || (ev[i].kind == HostEvent::Disconnect && ev[i].reason == 1);
    }
    expect(!cut, "welcomed after the host's load: not cut by the 5 s quiet timer");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    core.stop(false);
}

// Aircraft loadouts (v18): the codec, the host's table, and the edits' way through a real host and two pilots' fetches.
LoadoutStation lstation(int station, int qty, const char* weapon, const char* rack = "") {
    LoadoutStation s;
    s.station = static_cast<uint8_t>(station);
    s.quantity = static_cast<uint8_t>(qty);
    s.weapon = weapon;
    s.rack = rack;
    return s;
}
AircraftLoadout laircraft(uint32_t mission, int flight, int member, std::vector<LoadoutStation> st) {
    AircraftLoadout a;
    a.mission_id = mission;
    a.flight = static_cast<uint8_t>(flight);
    a.member = static_cast<uint8_t>(member);
    a.stations = std::move(st);
    return a;
}

void briefing_seat_tests() {
    tprintf("briefing seat\n");
    using namespace LazyWorks::SF2Patch::hooks;
    {
        const uint8_t flags[4] = {0, 0, 1, 1};
        const float times[4] = {100.f, 200.f, 300.f, 400.f};
        expect(objective_time(flags, times, 4) == 300.f, "the objective time is the first flagged waypoint's");
        const uint8_t none[3] = {0, 0, 0};
        const float t3[3] = {5.f, 6.f, 7.f};
        expect(objective_time(none, t3, 3) == 7.f && objective_time(none, t3, 0) == 0.f,
               "with no flagged waypoint it is the last one's, 0 for none");
        const uint8_t odd[2] = {0x02, 0x03};
        expect(objective_time(odd, times, 2) == 200.f, "only bit 0 of the flag byte marks an objective");
    }
    {
        const std::vector<float> obj = {1000.f, 1400.f, 900.f};
        const std::vector<float> a = time_offsets(obj, 0), b = time_offsets(obj, 2);
        expect(a.size() == 3 && a[0] == 0.f && a[1] == 400.f && a[2] == -100.f, "offsets are relative to the player flight");
        expect(b[0] == 100.f && b[1] == 500.f && b[2] == 0.f, "another player flight gives other offsets, its own 0");
        expect(time_offsets(obj, 7) == std::vector<float>(3, 0.f) && time_offsets({}, 0).empty(), "no such player flight: all 0");
    }
    {
        SeatState st;
        SeatCanon live;
        live.flight = 1;
        live.member = 0;
        live.offsets = {0.f, 5.f};
        int m1 = 0, m2 = 0;
        expect(st.take_canon(&m1, live) && st.canon.flight == 1, "the canon is taken when nothing is applied");
        live.flight = 0;  // the briefing moved the player flight
        st.applied = true;
        expect(!st.take_canon(&m1, live) && st.canon.flight == 1, "an applied seat's fields are never read as the canon");
        expect(st.take_canon(&m2, live) && st.canon.flight == 0, "another mission object recaptures");
        st.forget();
        expect(!st.applied && st.msn == nullptr && st.canon.offsets.empty(), "forget drops everything");
    }
    LobbyBook b;
    b.set_members(4);
    b.set_host("ALPHA", -1);
    b.update(0xA, "BRAVO", true, -1, false, 1000);
    expect(b.ready(0xA) && !b.briefing(0xA), "a pilot is Ready, not in the briefing");
    b.set_briefing(0xA, true);
    LobbyRow rows[kLobbyRows];
    const size_t n = b.rows(rows, 0xA);
    bool found = false;
    for (size_t i = 0; i < n; ++i)
        if (std::strcmp(rows[i].callsign, "BRAVO") == 0)
            found = (rows[i].flags & kLobbyRowBriefing) && (rows[i].flags & kLobbyRowReady);
    expect(found && b.ready(0xA), "book_briefing_keeps_ready: opening the briefing keeps Ready, the row carries both flags");
    b.set_briefing(0xA, false);
    expect(!b.briefing(0xA) && b.ready(0xA), "closing it clears the flag and keeps Ready");
    b.set_briefing(LobbyBook::kHostTag, true);
    expect(b.briefing(LobbyBook::kHostTag), "the host's own row can be in the briefing");
}

// Route model: the mission's flights parsed, legs and TOT timed, packages found.
void route_plan_tests() {
    tprintf("route plan\n");
    namespace R = LazyWorks::SF2Patch::route;
    auto flight = [](int n, const char* name, const char* align, const char* task, int start, bool objective) {
        char b[1400];
        std::snprintf(b, sizeof(b),
                      "[AircraftMission%03d]\r\nName=%s\r\nAlignment=%s\r\nMissionType=%s\r\nTargetArea=Test Depot\r\n"
                      "BaseArea=Test Field\r\nSize=2\r\nStartTime=%d\r\n"
                      "Waypoint[01].Command=TAKEOFF\r\nWaypoint[01].Position=0,0,0\r\nWaypoint[01].Speed=100\r\n"
                      "Waypoint[02].Command=WAYPOINT\r\nWaypoint[02].Position=30000,40000,3000\r\nWaypoint[02].Speed=250\r\n"
                      "Waypoint[02].LoiterTime=120\r\nWaypoint[02].Size=500\r\nWaypoint[02].Formation=Trail\r\n"
                      "Waypoint[03].Command=%s\r\nWaypoint[03].Position=30000,90000,100\r\nWaypoint[03].Speed=200\r\n%s\r\n",
                      n, name, align, task, start, objective ? "OBJECTIVE_POINT" : "WAYPOINT",
                      objective ? "Waypoint[03].Objective=TRUE" : "");
        return std::string(b);
    };
    std::string narrow = flight(0, "Anvil", "Friendly", "STRIKE", 1000, true) + flight(1, "Gopher", "Friendly", "ESCORT", 1005, true) +
                         flight(2, "Wasp", "Friendly", "SEAD", 940, true) + flight(3, "Eagle", "Friendly", "CAP", 900, false) +
                         flight(4, "Bandit", "Enemy", "CAP", 900, true);
    const R::Plan plan = R::parse_plan(std::wstring(narrow.begin(), narrow.end()));
    expect(plan.flights.size() == 5 && plan.flights[0].name == "Anvil" && plan.flights[0].start == 1000 &&
               plan.flights[0].target_area == "Test Depot" && plan.flights[0].wps.size() == 3 && plan.flights[0].size == 2 &&
               plan.flights[0].wps[1].loiter == 120 && plan.flights[0].wps[0].cmd == R::Cmd::Takeoff &&
               plan.flights[0].wps[2].cmd == R::Cmd::Objective && plan.flights[3].wps[2].cmd == R::Cmd::Waypoint,
           "route: five flights, their start, target area, waypoints and a loiter");
    const R::Waypoint& w = plan.flights[0].wps[1];
    expect(w.size == 500 && w.extra.size() == 1 && w.extra[0].first == "Formation" && w.extra[0].second == "Trail" &&
               !w.set_speed && !w.set_alt && !w.inserted && plan.flights[0].wps[0].size == 0,
           "route: the size, and an unknown waypoint key kept in order");
    R::Flight leg;
    leg.wps.resize(2);
    leg.wps[1].x = 30000;
    leg.wps[1].z = 40000;
    leg.wps[1].alt = 9000;
    leg.wps[1].speed_tas = 250;
    expect(std::fabs(R::leg_time(leg, 1) - 200.0f) < 0.01f, "route: a 3-4-5 leg of 50000 m at 250 m/s takes 200 s, altitude ignored");
    // Leg 1: 50000 m at 250 = 200 s; loiter 120; leg 2: 50000 m at 200 = 250 s.
    const std::optional<float> t = R::tot(plan.flights[0]);
    expect(t && std::fabs(*t - (1000.0f + 200.0f + 120.0f + 250.0f)) < 0.01f, "route: TOT is start, legs and loiter");
    expect(!R::tot(plan.flights[3]).has_value(), "route: a flight with no objective has no TOT");
    expect(std::fabs(R::tas_from_ias(220.78f, 500) - 226.17f) < 0.05f &&
               std::fabs(R::ias_from_tas(R::tas_from_ias(220.78f, 500), 500) - 220.78f) < 0.01f,
           "route: IAS to TAS at 500 m, and back");
    R::Plan p2 = plan;
    p2.flights[0].alignment = "friendly";
    R::Flight sweep = plan.flights[0];
    sweep.mission_type = "SWEEP";
    sweep.start = 1460;
    p2.flights.push_back(sweep);
    const auto pk = R::packages(p2);
    expect(pk.size() == 1 && pk[0] == std::vector<int>({0, 1, 2}),
           "route: the package is the strike, escort and SEAD; no CAP, enemy or sweep 460 s later");
}

// Route line-up: package take-offs spaced by TOT offsets, marshal holds so every TOT stays.
void route_check_tests() {
    tprintf("route check\n");
    namespace R = LazyWorks::SF2Patch::route;
    namespace B = LazyWorks::SF2Patch::brief;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // A flight of three waypoints on a line: take-off, a leg, the objective; 50 km a leg.
    auto mk = [](float start, float speed, float alt) {
        R::Flight f;
        f.alignment = "friendly";
        f.mission_type = "STRIKE";
        f.target_area = "Tiran";
        f.start = start;
        for (int i = 0; i < 3; ++i) {
            R::Waypoint w;
            w.cmd = i == 0 ? R::Cmd::Takeoff : R::Cmd::Waypoint;
            w.z = 50000.0f * static_cast<float>(i);
            w.alt = alt;
            w.speed_tas = i == 0 ? 100.0f : speed;
            w.objective = i == 2;
            f.wps.push_back(w);
        }
        return f;
    };
    // Made-up aircraft: stall 60 m/s IAS, max 250 m/s IAS, Mach 0.9.
    R::CheckInput in;
    in.limits = [](int) { return std::optional<R::Limits>(R::Limits{60.0f, 250.0f, 0.9f}); };
    auto run = [&](const R::Flight& f, const R::CheckInput& ci) {
        R::Plan p;
        p.flights.push_back(f);
        return R::check_plan(p, {0}, ci);
    };
    auto has = [](const std::vector<R::Issue>& v, R::Problem what, int wp) {
        for (const R::Issue& i : v)
            if (i.what == what && i.wp == wp) return true;
        return false;
    };

    R::Flight base = mk(1000.0f, 200.0f, 0.0f);  // 250 s a leg; objective at 1500 s
    base.tot_target = R::tot(base).value();
    expect(run(base, in).empty(), "check: an on-time flight within its limits has no issues");

    R::Flight late = base;
    late.tot_target = *R::tot(base) - 52.0f;
    {
        const auto v = run(late, in);
        expect(v.size() == 1 && v[0].what == R::Problem::Late && v[0].wp == 2 && std::fabs(v[0].value - 52.0f) < 0.01f,
               "check: a TOT target 52 s before the arrival is Late on the TOT waypoint");
        R::Plan p;
        p.flights.push_back(late);
        const int origin = 14 * 3600 + 150 - static_cast<int>(std::lround(late.tot_target));
        expect(!v.empty() && R::issue_text(p, v[0], 0, origin) == L"Reaches Tiran 0:52 late for TOT 14:02:30",
               "check: the late sentence names the area, the lateness and the TOT clock");
    }

    R::Flight early = base;
    early.tot_target = *R::tot(base) + 4.0f;
    expect(run(early, in).empty(), "check: 4 s early is within the tolerance");
    early.tot_target = *R::tot(base) + 6.0f;
    {
        const auto v = run(early, in);
        expect(v.size() == 1 && v[0].what == R::Problem::Early && std::fabs(v[0].value - 6.0f) < 0.01f, "check: 6 s early is Early");
        R::Plan p;
        p.flights.push_back(early);
        expect(R::issue_text(p, v[0], 0, 0).find(L" early for TOT ") != std::wstring::npos, "check: the early sentence says early");
    }

    R::Flight none = mk(1000.0f, 200.0f, 0.0f);
    none.tot_target = nan;
    none.start = 5000.0f;
    expect(run(none, in).empty(), "check: no TOT target, no Late or Early");

    expect(has(run(mk(1000.0f, 50.0f, 0.0f), in), R::Problem::BelowStall, 1), "check: IAS 50 is below the stall speed");
    {
        R::Plan p;
        p.flights.push_back(mk(1000.0f, 50.0f, 0.0f));
        const auto v = R::check_plan(p, {0}, in);
        expect(!v.empty() && R::issue_text(p, v[0], 0, -1) == L"Below the stall speed (97 kt)", "check: the stall sentence shows the speed in the display unit");
    }
    expect(has(run(mk(1000.0f, 260.0f, 0.0f), in), R::Problem::OverMax, 2), "check: IAS 260 is over the maximum");
    {
        const float tas = 0.95f * R::detail::speed_of_sound(11000.0f);
        R::Plan p;
        p.flights.push_back(mk(1000.0f, tas, 11000.0f));
        const auto v = R::check_plan(p, {0}, in);
        expect(has(v, R::Problem::OverMach, 1) && std::fabs(v[0].value - 0.95f) < 0.001f, "check: Mach 0.95 is over the limit");
        expect(R::issue_text(p, v[0], 1, -1) == L"Over the Mach limit (Mach 0.95)", "check: the Mach sentence");
    }
    {
        R::CheckInput none_lim = in;
        none_lim.limits = [](int) { return std::optional<R::Limits>(); };
        expect(run(mk(1000.0f, 260.0f, 0.0f), none_lim).empty(), "check: no limits, no speed checks");
    }

    {
        R::CheckInput pw = in;
        pw.power = [](int, float, float) { return 1.2f; };
        const auto v = run(base, pw);
        expect(has(v, R::Problem::OverPower, 1) && std::fabs(v[0].value - 1.2f) < 1e-5f, "check: a power share over 1 is OverPower");
        R::Plan p;
        p.flights.push_back(base);
        expect(R::issue_text(p, v[0], 0, -1) == L"Needs 120% mil power with this loadout", "check: the power sentence");
        pw.power = [](int, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
        expect(run(base, pw).empty(), "check: an unknown power is not an issue");
    }

    {
        R::Flight h = base;
        h.wps[1].loiter = -10.0f;
        h.tot_target = nan;
        const auto v = run(h, in);
        expect(v.size() == 1 && v[0].what == R::Problem::NegativeHold && v[0].wp == 1, "check: a negative hold is flagged");
        R::Plan p;
        p.flights.push_back(h);
        expect(R::issue_text(p, v[0], 0, -1) == L"Hold below 0:00", "check: the hold sentence");
    }

    {
        R::Plan p;
        p.flights.push_back(base);
        R::Flight wing = base;
        wing.target_area = "Tiran";
        wing.tot_target = *R::tot(base) + 90.0f;
        wing.start = 1090.0f;  // the derived TOT follows the target
        p.flights.push_back(wing);
        R::CheckInput pk = in;
        pk.packages = {{0, 1}};
        auto only_pkg = [&](const R::Plan& pl) {
            std::vector<R::Issue> r;
            for (const R::Issue& i : R::check_plan(pl, {0, 1}, pk))
                if (i.what == R::Problem::OutsidePackage) r.push_back(i);
            return r;
        };
        const auto v = only_pkg(p);
        expect(v.size() == 1 && v[0].flight == 1 && v[0].wp == -1 && std::fabs(v[0].value - 90.0f) < 0.01f, "check: 90 s from the strike is outside the package");
        expect(R::issue_text(p, v[0], 0, -1) == L"TOT " + B::clock_text(wing.tot_target) + L" outside the package (+1:30)",
               "check: the package sentence gives the TOT and the signed span");
        p.flights[1].tot_target = *R::tot(base) + 60.0f;
        p.flights[1].start = 1060.0f;
        expect(only_pkg(p).empty(), "check: 60 s from the strike is inside the package");
    }
}

void route_lineup_tests() {
    tprintf("route lineup\n");
    namespace R = LazyWorks::SF2Patch::route;
    // Take-off, DEPART (10 km), then the objective `len` metres out; every leg 250 m/s.
    auto flight = [](int n, const char* name, const char* task, int start, int len, bool objective) {
        char b[1400];
        std::snprintf(b, sizeof(b),
                      "[AircraftMission%03d]\nName=%s\nAlignment=Friendly\nMissionType=%s\nTargetArea=Test Depot\n"
                      "StartTime=%d\n"
                      "Waypoint[01].Command=TAKEOFF\nWaypoint[01].Position=0,0,0\nWaypoint[01].Speed=100\n"
                      "Waypoint[02].Command=DEPART\nWaypoint[02].Position=0,10000,300\nWaypoint[02].Speed=250\n"
                      "Waypoint[03].Command=WAYPOINT\nWaypoint[03].Position=0,%d,500\nWaypoint[03].Speed=250\n"
                      "Waypoint[04].Command=%s\nWaypoint[04].Position=0,%d,500\nWaypoint[04].Speed=250\n%s\n",
                      n, name, task, start, len / 2, objective ? "OBJECTIVE_POINT" : "WAYPOINT", len,
                      objective ? "Waypoint[04].Objective=TRUE" : "");
        return std::string(b);
    };
    auto parse = [](const std::string& s) { return R::parse_plan(std::wstring(s.begin(), s.end())); };
    auto hold_of = [](const R::Flight& f) {
        for (const R::Waypoint& w : f.wps)
            if (w.cmd == R::Cmd::Marshal) return w.loiter;
        return -1.0f;
    };
    // Routes 640, 440 and 240 s: TOTs 1640, 1645 (+5) and 1580 (-60).
    const R::Plan before = parse(flight(0, "Anvil", "STRIKE", 1000, 160000, true) + flight(1, "Gopher", "ESCORT", 1205, 110000, true) +
                                 flight(2, "Wasp", "SEAD", 1340, 60000, true) + flight(3, "Eagle", "CAP", 900, 60000, false));
    const R::Plan after = R::line_up(before, {0});
    bool tots = true;
    for (size_t i = 0; i < 3; ++i) tots = tots && std::fabs(*R::tot(after.flights[i]) - *R::tot(before.flights[i])) < 0.5f;
    expect(tots, "lineup: each TOT is unchanged");
    expect(std::fabs((after.flights[1].start - after.flights[0].start) - 5.0f) < 0.5f &&
               std::fabs((after.flights[2].start - after.flights[0].start) + 60.0f) < 0.5f,
           "lineup: start differences equal the TOT differences");
    expect(std::fabs(hold_of(after.flights[0])) < 0.5f && std::fabs(hold_of(after.flights[1]) - 200.0f) < 0.5f &&
               std::fabs(hold_of(after.flights[2]) - 400.0f) < 0.5f,
           "lineup: the longest route holds 0, the others the route difference");
    const R::Waypoint& m = after.flights[1].wps[2];
    expect(after.flights[1].wps.size() == 4 && m.cmd == R::Cmd::Marshal && m.command == "MARSHAL_POINT" && !m.inserted && m.size == 0 &&
               !m.objective && m.z == 55000 && m.alt == 500 && m.speed_tas == 250,
           "lineup: the first plain nav point after DEPART becomes the marshal, in place (never an inserted point)");
    expect(after.flights[3].start == before.flights[3].start && after.flights[3].wps.size() == before.flights[3].wps.size(),
           "lineup: a CAP is untouched");

    const R::Plan none = R::line_up(before, {3});
    expect(none.flights[0].start == before.flights[0].start && none.flights[1].wps.size() == 4, "lineup: no package with a pilot, nothing changes");

    R::Plan full = before;
    {
        R::Waypoint extra = full.flights[1].wps[1];
        extra.z = 20000;
        extra.cmd = R::Cmd::Waypoint;
        extra.command = "WAYPOINT";
        full.flights[1].wps.insert(full.flights[1].wps.begin() + 2, 40, extra);
    }
    expect(full.flights[1].wps.size() == 44, "lineup: test setup has 44 waypoints");
    const R::Plan conv = R::line_up(full, {0});
    expect(conv.flights[1].wps.size() == 44 && conv.flights[1].wps[2].cmd == R::Cmd::Marshal && !conv.flights[1].wps[2].inserted &&
               std::fabs(*R::tot(conv.flights[1]) - *R::tot(full.flights[1])) < 0.5f,
           "lineup: with 44 waypoints the first after DEPART becomes the marshal, and still 44");

    {
        R::Plan bare = before;  // no plain nav point between DEPART and the target: no marshal is made, nothing is inserted
        bare.flights[1].wps.erase(bare.flights[1].wps.begin() + 2);
        const R::Plan r = R::line_up(bare, {0});
        expect(r.flights[1].wps.size() == 3 && r.flights[1].start == bare.flights[1].start &&
                   R::tot(r.flights[1]) == R::tot(bare.flights[1]),
               "lineup: with no nav point after DEPART the flight is left as it is, with no inserted marshal");
    }
    {
        R::Plan ip = full;  // the point after DEPART is the IP: the marshal goes on the next plain nav point
        ip.flights[1].wps[2].cmd = R::Cmd::Initial;
        const R::Plan r = R::line_up(ip, {0});
        expect(r.flights[1].wps.size() == 44 && r.flights[1].wps[2].cmd == R::Cmd::Initial && r.flights[1].wps[3].cmd == R::Cmd::Marshal &&
                   std::fabs(*R::tot(r.flights[1]) - *R::tot(ip.flights[1])) < 0.5f,
               "lineup: the IP after DEPART is not converted, the next plain point is");
        for (size_t i = 2; i < 43; ++i) ip.flights[1].wps[i].cmd = R::Cmd::Initial;
        const R::Plan n = R::line_up(ip, {0});
        expect(n.flights[1].start == ip.flights[1].start && n.flights[1].wps[3].cmd == R::Cmd::Initial &&
                   R::tot(n.flights[1]) == R::tot(ip.flights[1]),
               "lineup: with no plain nav point to convert the flight is left as it is");
    }

    // Strike TOT 660 (start 20); the SEAD is 60 s ahead of it, so its start would be -40: everything shifts +40.
    const R::Plan neg = parse(flight(0, "Anvil", "STRIKE", 20, 160000, true) + flight(1, "Gopher", "ESCORT", 225, 110000, true) +
                              flight(2, "Wasp", "SEAD", 360, 60000, true) + flight(3, "Eagle", "CAP", 900, 60000, false));
    const R::Plan ln = R::line_up(neg, {0});
    expect(std::fabs(ln.flights[2].start) < 0.5f && std::fabs(ln.flights[0].start - 60.0f) < 0.5f &&
               std::fabs(ln.flights[1].start - 65.0f) < 0.5f && std::fabs(ln.flights[3].start - 940.0f) < 0.5f,
           "lineup: a start below 0 shifts the whole plan so the earliest is 0");

    // A flight the game itself starts before the mission clock (start -81) and that is outside the package window (TOT
    // 111 s ahead of the strike): the line-up leaves the strike's take-off and TOT alone and writes nothing to the sweep.
    const R::Plan native = parse(flight(0, "Anvil", "STRIKE", 30, 160000, true) + flight(1, "Wasp", "SEAD", -81, 160000, true));
    const R::Plan keep = R::line_up(native, {0});
    expect(R::packages(native).size() == 1 && R::packages(native)[0] == std::vector<int>({0}), "lineup: the early SEAD is outside the package");
    expect(std::fabs(keep.flights[0].start - 30.0f) < 0.5f && std::fabs(*R::tot(keep.flights[0]) - 670.0f) < 0.5f &&
               keep.flights[1].start == native.flights[1].start,
           "lineup: a start the game already had below 0 does not move the plan");
}

// Route text: edited flights written back into the mission text.
void brief_map_tests() {
    tprintf("brief map\n");
    namespace M = LazyWorks::SF2Patch::briefmap;
    namespace R = LazyWorks::SF2Patch::route;
    const M::Theatre th{1000000.0f, 1000000.0f, {512, 1024, 2048}};
    const M::View v{2, 500000.0f, 500000.0f, 100, 50, 512, 512};
    const float px_m = 1000000.0f / 2048.0f;
    {
        const M::Px p = M::to_screen(th, v, 423456.0f, 554321.0f);
        const auto w = M::to_world(th, v, p);
        expect(std::fabs(w.first - 423456.0f) <= px_m && std::fabs(w.second - 554321.0f) <= px_m,
               "brief map: to_screen then to_world round-trips within a pixel");
    }
    {
        const M::View whole = M::pan(th, M::View{0, 500000.0f, 500000.0f, 100, 50, 512, 512}, 0, 0);
        const M::Px sw = M::to_screen(th, whole, 0.0f, 0.0f), ne = M::to_screen(th, whole, 1000000.0f, 1000000.0f);
        expect(sw.x == 100 && sw.y == 50 + 512 && ne.x == 100 + 512 && ne.y == 50, "brief map: the south-west corner is the image's bottom-left");
    }
    auto wp = [](R::Cmd c, float x, float z, bool obj = false) {
        R::Waypoint w;
        w.cmd = c;
        w.x = x;
        w.z = z;
        w.objective = obj;
        return w;
    };
    R::Plan plan;
    plan.flights.resize(2);
    plan.flights[0].wps = {wp(R::Cmd::Waypoint, 400000, 500000), wp(R::Cmd::Waypoint, 600000, 500000), wp(R::Cmd::Waypoint, 900000, 500000),
                           wp(R::Cmd::Waypoint, 900000, 900000)};
    plan.flights[1].wps = {wp(R::Cmd::Takeoff, 450000, 450000), wp(R::Cmd::Depart, 450000, 550000)};
    {
        const auto segs = M::route_segments(plan, {0, 1}, th, v, 0);
        expect(segs.size() == 3, "brief map: the leg wholly outside the rect is dropped, one segment per other leg");
        if (segs.size() == 3) {
            expect(segs[0].width == 2 && segs[1].width == 2 && segs[2].width == 1, "brief map: the selected flight is width 2, the others 1");
            expect(segs[1].x2 == 100 + 512 && segs[1].y1 == segs[1].y2, "brief map: a crossing segment is clipped to the rect edge");
            expect(segs[0].colour == M::flight_colour(0) && segs[2].colour == M::flight_colour(1), "brief map: segments take their flight's colour");
        }
    }
    expect(M::flight_colour(0) == 0x003FD0D0 && M::flight_colour(1) == 0x00DC80D8 && M::flight_colour(2) == 0x007BC86C &&
               M::flight_colour(3) == 0x00FFB347 && M::flight_colour(4) == 0x00909090 && M::flight_colour(40) == 0x00909090,
           "brief map: the flight palette");
    {
        R::Plan hp;
        hp.flights.resize(1);
        hp.flights[0].wps = {wp(R::Cmd::Marshal, 500000, 500000), wp(R::Cmd::Waypoint, 450000, 500000, true)};
        const M::Px at = M::to_screen(th, v, 500000, 500000), tgt = M::to_screen(th, v, 450000, 500000);
        const auto hit = M::hit_test(hp, {0}, th, v, M::Px{at.x + 5, at.y});
        expect(hit && hit->flight == 0 && hit->wp == 0, "brief map: a marshal 5 px away is hit");
        expect(!M::hit_test(hp, {0}, th, v, tgt), "brief map: an Objective waypoint is not hit even at 0 px");
        expect(!M::hit_test(hp, {0}, th, v, M::Px{at.x + 12, at.y}), "brief map: nothing is hit beyond the radius");
        expect(!M::movable(wp(R::Cmd::Takeoff, 0, 0)) && !M::movable(wp(R::Cmd::Approach, 0, 0)) && !M::movable(wp(R::Cmd::Other, 0, 0)) &&
                   M::movable(wp(R::Cmd::Initial, 0, 0)) && M::movable(wp(R::Cmd::Marshal, 0, 0)),
               "brief map: which commands move");
    }
    {   // picking, moving, dimming, and the flat shapes
        R::Plan pp;
        pp.flights.resize(2);
        pp.flights[0].wps = {wp(R::Cmd::Takeoff, 450000, 500000), wp(R::Cmd::Marshal, 500000, 500000), wp(R::Cmd::Waypoint, 550000, 500000, true)};
        pp.flights[1].wps = {wp(R::Cmd::Waypoint, 500000, 450000), wp(R::Cmd::Waypoint, 500000, 550000)};
        const M::Px mid = M::to_screen(th, v, 500000, 500000);
        const auto any = M::pick_waypoint(pp, {0, 1}, th, v, M::Px{mid.x + 3, mid.y});
        expect(any && any->flight == 0 && any->wp == 1, "brief map: pick_waypoint takes a waypoint of any kind within the radius");
        const M::Px obj = M::to_screen(th, v, 550000, 500000);
        expect(M::pick_waypoint(pp, {0}, th, v, obj) && !M::hit_test(pp, {0}, th, v, obj), "brief map: an objective can be picked but not dragged");
        expect(!M::pick_waypoint(pp, {1}, th, v, mid), "brief map: only the listed flights are picked");
        const M::Px on_leg = M::to_screen(th, v, 525000, 500000);
        expect(M::pick_route(pp, {0, 1}, th, v, M::Px{on_leg.x, on_leg.y + 3}) == 0 && M::pick_route(pp, {0, 1}, th, v, M::Px{on_leg.x, on_leg.y + 20}) == -1,
               "brief map: a click near a leg picks its flight; far from every leg picks none");
        expect(M::pick_route(pp, {1}, th, v, M::Px{on_leg.x, on_leg.y}) == 1 || M::pick_route(pp, {1}, th, v, M::Px{on_leg.x, on_leg.y}) == -1,
               "brief map: pick_route only looks at the listed flights");
        expect(std::fabs(M::segment_distance({5, 5}, {0, 0}, {10, 0}) - 5.0) < 1e-9 && std::fabs(M::segment_distance({-3, 4}, {0, 0}, {10, 0}) - 5.0) < 1e-9 &&
                   M::segment_distance({1, 1}, {2, 2}, {2, 2}) > 1.4,
               "brief map: distance to a segment, to its ends, and to a point-segment");
        const R::Plan mv = M::moved(pp, 0, 1, 510000, 520000);
        expect(mv.flights[0].wps[1].x == 510000 && mv.flights[0].wps[1].z == 520000 && pp.flights[0].wps[1].x == 500000 && mv.flights[1].wps[0].x == 500000 &&
                   M::moved(pp, 5, 0, 1, 1).flights.size() == 2 && M::moved(pp, 0, 9, 1, 1).flights[0].wps[1].x == 500000,
               "brief map: moved changes one waypoint of a copy and ignores bad indexes");
        const auto dim = M::route_segments(pp, {0, 1}, th, v, 0, true);
        const auto lit = M::route_segments(pp, {0, 1}, th, v, 0, false);
        expect(!dim.empty() && !lit.empty() && dim[0].colour == lit[0].colour && dim.back().colour != lit.back().colour && M::dimmed(0x00ffffff) != 0x00ffffff,
               "brief map: with a selected flight the others are drawn dimmed");
        namespace D = LazyWorks::SF2Patch::deco;
        std::vector<M::Segment> rows;
        D::fill_rows(rows, 10, 20, 30, 5, 0x123456);
        expect(rows.size() == 3 && rows[0].width == 2 && rows[2].width == 1 && rows[0].y1 == 21 && rows[2].y1 == 24 && rows[0].x1 == 10 && rows[0].x2 == 40,
               "deco: a box is rows of two pixels, the last one pixel for an odd height");
        std::vector<M::Segment> none;
        D::fill_rows(none, 0, 0, 0, 5, 1);
        D::fill_rows(none, 0, 0, 5, 0, 1);
        expect(none.empty(), "deco: an empty box has no rows");
        const auto sg = D::segments({D::framed(0, 0, 10, 4, 1, 2), D::outlined(0, 0, 4, 4, 3)});
        expect(sg.size() == 2 + 4 + 4 && sg[2].colour == 2 && sg.back().colour == 3, "deco: boxes in order, the outline over the fill");
    }
    {   // map v2: palette, dashes, leg colours, icons
        auto blueish = [](uint32_t c) { const uint32_t r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff; return b > r && b > g; };
        bool blue = false;
        for (size_t i = 0; i < 12; ++i) blue = blue || blueish(M::flight_colour(i));
        expect(!blue && M::flight_colour(0) != M::flight_colour(1), "map_v2_palette_no_blue: no route colour leans blue");
        const M::Segment s100{10, 20, 110, 20, 1, 0x123456};
        const auto d = M::dashed(s100);
        bool starts = !d.empty() && d[0].x1 == 10 && d[0].x2 == 18, within = true, spaced = true;
        double total = 0;
        for (size_t i = 0; i < d.size(); ++i) {
            within = within && d[i].x1 >= 10 && d[i].x2 <= 110 && d[i].y1 == 20 && d[i].width == 1 && d[i].colour == 0x123456;
            if (i > 0) spaced = spaced && d[i].x1 - d[i - 1].x1 == 14;
            total += d[i].x2 - d[i].x1;
        }
        expect(starts && within && spaced && std::fabs(total - 100.0 * 8 / 14) <= 8, "map_v2_dashed_covers_segment: every 14 px, from the start, none past the end");
        expect(M::dashed(M::Segment{5, 5, 5, 5, 1, 1}).empty(), "map_v2_dashed_covers_segment: a point has no dashes");
        R::Plan vp;
        vp.flights.resize(2);
        for (auto& f : vp.flights)
            for (int i = 0; i < 7; ++i) f.wps.push_back(wp(R::Cmd::Waypoint, 300000.0f + 50000.0f * static_cast<float>(i), 500000.0f));
        vp.flights[1].wps = {wp(R::Cmd::Waypoint, 400000, 400000), wp(R::Cmd::Waypoint, 600000, 400000)};
        const M::View wv{2, 500000.0f, 500000.0f, 100, 50, 512, 512};
        const std::vector<R::Issue> none;
        const auto plain = M::route_segments_v2(vp, {0, 1}, th, wv, 0, -1, none);
        bool sel_solid = true, other_dashed = true, any_other = false;
        for (const M::Segment& s : plain) {
            if (s.y1 == M::to_screen(th, wv, 0, 500000).y && s.y2 == s.y1) sel_solid = sel_solid && s.width == 2 && s.colour == M::flight_colour(0);
            else { any_other = true; other_dashed = other_dashed && s.width == 1 && std::abs(s.x2 - s.x1) <= 8; }
        }
        size_t sel_legs = 0;
        for (const M::Segment& s : plain) sel_legs += s.width == 2 ? 1 : 0;
        expect(sel_solid && other_dashed && any_other && sel_legs <= 6 && sel_legs >= 1, "map_v2_selected_solid_others_dashed: width 2 undashed; others only dash pieces");
        const auto g = M::route_segments_v2(vp, {0, 1}, th, wv, 0, 3, none);
        const M::Px into3 = M::to_screen(th, wv, 500000, 500000);
        size_t green = 0;
        for (const M::Segment& s : g)
            if (s.colour == 0x005EE07A) { ++green; expect(s.x2 == into3.x && s.width == 2, "map_v2_selected_leg_green: the leg leaving the selected waypoint"); }
        expect(green == 1, "map_v2_selected_leg_green: exactly one green leg");
        const std::vector<R::Issue> iss{R::Issue{0, 5, R::Problem::Late, 20.0f}, R::Issue{0, -1, R::Problem::Late, 1.0f}};
        const auto r = M::route_segments_v2(vp, {0, 1}, th, wv, 0, 5, iss);
        const M::Px into5 = M::to_screen(th, wv, 550000, 500000);
        size_t red = 0, green5 = 0, red_other = 0;
        for (const M::Segment& s : r) {
            if (s.colour == 0x00E05A4F) { ++red; red_other += s.x2 == into5.x ? 0 : 1; }
            if (s.colour == 0x005EE07A) ++green5;
        }
        expect(red == 1 && red_other == 0 && green5 == 1, "map_v2_red_leg: an issue on waypoint 5 reddens the leg into 5 (green is the leg leaving it); red wins over green; a flight-row issue draws nothing");
        auto cmd = [&](R::Cmd c, bool obj = false) { return wp(c, 0, 0, obj); };
        expect(M::icon_for(cmd(R::Cmd::Initial), false) == M::Icon::Ip && M::icon_for(cmd(R::Cmd::Objective), false) == M::Icon::Target &&
                   M::icon_for(cmd(R::Cmd::Waypoint, true), false) == M::Icon::Target && M::icon_for(cmd(R::Cmd::Waypoint), true) == M::Icon::Highlight &&
                   M::icon_for(cmd(R::Cmd::Initial), true) == M::Icon::Highlight && M::icon_for(cmd(R::Cmd::Waypoint), false) == M::Icon::Plain &&
                   M::icon_for(cmd(R::Cmd::Takeoff), false) == M::Icon::Plain && M::icon_for(cmd(R::Cmd::Depart), false) == M::Icon::Plain &&
                   M::icon_for(cmd(R::Cmd::Marshal), false) == M::Icon::Plain && M::icon_for(cmd(R::Cmd::LandTouchdown), false) == M::Icon::Plain,
               "map_v2_icon_for: IP, target, highlight, everything else plain");
    }
    {
        R::Plan fp;
        fp.flights.resize(1);
        fp.flights[0].wps = {wp(R::Cmd::Waypoint, 200000, 300000), wp(R::Cmd::Waypoint, 400000, 380000)};
        const M::View f = M::fit(th, fp, {0}, 100, 50, 300, 300);
        bool inside = true;
        for (const auto& w : fp.flights[0].wps) {
            const M::Px p = M::to_screen(th, f, w.x, w.z);
            inside = inside && p.x >= 116 && p.x <= 384 && p.y >= 66 && p.y <= 334;
        }
        expect(f.level == 1 && inside, "brief map: fit picks the most zoomed-in level at which every waypoint is inside the rect (a mid level here)");
        fp.flights[0].wps = {wp(R::Cmd::Waypoint, 400000, 400000), wp(R::Cmd::Waypoint, 450000, 450000)};
        expect(M::fit(th, fp, {0}, 100, 50, 300, 300).level == 2, "brief map: small routes fit the largest level");
        fp.flights[0].wps[1].x = 950000;
        expect(M::fit(th, fp, {0}, 100, 50, 300, 300).level == 0, "brief map: fit falls back to the smallest level when nothing fits");
    }
    {
        const M::View z0{1, 500000.0f, 500000.0f, 100, 50, 512, 512};
        const M::Px about{300, 200};
        const auto before = M::to_world(th, z0, about);
        const M::View z1 = M::zoom(th, z0, 1, about);
        const M::Px after = M::to_screen(th, z1, before.first, before.second);
        expect(z1.level == 2 && std::abs(after.x - about.x) <= 1 && std::abs(after.y - about.y) <= 1, "brief map: zoom keeps the point under the cursor");
        expect(M::zoom(th, z1, 1, about).level == 2 && M::zoom(th, M::View{0, 5e5f, 5e5f, 100, 50, 512, 512}, -1, about).level == 0,
               "brief map: zoom stops at the first and last level");
        M::Theatre th4 = th;
        th4.level_px = {512, 1024, 2048, 4096};
        const M::View y2{2, 500000.0f, 500000.0f, 100, 50, 512, 512};
        const M::View y3 = M::zoom(th4, y2, 1, about);
        expect(y3.level == 3 && M::zoom(th4, y3, 1, about).level == 3, "map_levels_four: a four-level theatre zooms in from level 2 to 3 and no further");
        const M::View p = M::pan(th, z1, 100, 0);
        expect(M::to_screen(th, p, before.first, before.second).x == after.x - 100, "brief map: pan moves the window by whole pixels");
        const M::View edge = M::pan(th, z1, -100000, 100000);
        expect(M::to_screen(th, edge, 0, 0).x == 100 && M::to_screen(th, edge, 0, 0).y == 50 + 512, "brief map: pan stops at the image edge");
    }
}

void route_text_tests() {
    tprintf("route text\n");
    namespace R = LazyWorks::SF2Patch::route;
    auto section = [](int n, const char* eol, int start) {
        char b[1400];
        std::snprintf(b, sizeof(b),
                      "[AircraftMission%03d]\nName=Anvil\nAlignment=Friendly\nSTARTTIME=%d\nAircraftType=Test Jet\n"
                      "Waypoint[01].Command=TAKEOFF\nWaypoint[01].Position=0,0,0\nWaypoint[01].Speed=100\n"
                      "Waypoint[02].Command=DEPART\nWaypoint[02].Position=0,10000,300\nWaypoint[02].Speed=250.5\n"
                      "Waypoint[02].LoiterTime=0\nWaypoint[02].Size=500\nWaypoint[02].Formation=Trail\n"
                      "Waypoint[03].Command=OBJECTIVE_POINT\nWaypoint[03].Position=0,60000.25,500\nWaypoint[03].Speed=250\n"
                      "Waypoint[03].Objective=TRUE\nWaypoint[03].LoiterTime=30\nSize=2\n\n",
                      n, start);
        std::string r;
        for (const char* c = b; *c; ++c) {
            if (*c == '\n') r += eol;
            else r += *c;
        }
        return r;
    };
    auto wide = [](const std::string& s) { return std::wstring(s.begin(), s.end()); };
    auto same = [](const R::Plan& a, const R::Plan& b) {
        if (a.flights.size() != b.flights.size()) return false;
        for (size_t i = 0; i < a.flights.size(); ++i) {
            const R::Flight &x = a.flights[i], &y = b.flights[i];
            if (x.section != y.section || x.name != y.name || x.size != y.size || x.start != y.start || x.wps.size() != y.wps.size()) return false;
            for (size_t j = 0; j < x.wps.size(); ++j) {
                const R::Waypoint &p = x.wps[j], &q = y.wps[j];
                if (p.command != q.command || p.cmd != q.cmd || p.x != q.x || p.z != q.z || p.alt != q.alt || p.speed_tas != q.speed_tas ||
                    p.loiter != q.loiter || p.size != q.size || p.objective != q.objective || p.extra != q.extra)
                    return false;
            }
        }
        return true;
    };
    const std::wstring crlf = wide(section(0, "\r\n", 100) + section(1, "\r\n", 200));
    const R::Plan plan = R::parse_plan(crlf);
    expect(plan.flights[0].wps[1].extra.size() == 1 && plan.flights[0].wps[1].extra[0].first == "Formation",
           "route text: an extra key keeps the file's spelling");
    expect(same(R::parse_plan(R::apply_flights(crlf, plan.flights)), plan), "route text: parse, write and parse again gives the same plan");

    R::Plan edit = plan;
    edit.flights[0].start = 150.5f;
    const std::wstring whole = R::apply_flights(crlf, {edit.flights[0]});
    const size_t second = crlf.find(L"[AircraftMission001]");
    const std::wstring out = whole.substr(0, whole.find(L"[AircraftMission001]"));
    expect(whole.substr(out.size()) == crlf.substr(second) && out.find(L"STARTTIME") == std::wstring::npos &&
               out.find(L"StartTime=150.500000\r\n") != std::wstring::npos,
           "route text: an unchanged section is byte-identical, StartTime is rewritten in place");
    expect(out.find(L"Waypoint[02].LoiterTime=0") == std::wstring::npos && out.find(L"Waypoint[03].LoiterTime=30.000000\r\n") != std::wstring::npos &&
               out.find(L"Waypoint[02].Formation=Trail") != std::wstring::npos &&
               out.find(L"Name=Anvil\r\nAlignment=Friendly\r\nStartTime=150.500000\r\nAircraftType=Test Jet\r\nWaypoint[01].Command=TAKEOFF") !=
                   std::wstring::npos,
           "route text: LoiterTime 0 is not written, other keys and their order stay, CRLF stays");

    R::Plan ins = plan;
    R::Waypoint m;
    m.cmd = R::Cmd::Marshal;
    m.command = "MARSHAL_POINT";
    m.z = 30000;
    m.alt = 500;
    m.speed_tas = 250;
    m.loiter = 200;
    m.inserted = true;
    ins.flights[0].wps.insert(ins.flights[0].wps.begin() + 2, m);
    const std::wstring wm = R::apply_flights(crlf, {ins.flights[0]});
    const R::Plan back = R::parse_plan(wm);
    expect(back.flights[0].wps.size() == 4 && back.flights[0].wps[2].cmd == R::Cmd::Marshal && back.flights[0].wps[2].loiter == 200 &&
               back.flights[0].wps[2].size == 1500 && back.flights[0].wps[3].cmd == R::Cmd::Objective && back.flights[0].wps[3].objective &&
               wm.find(L"Waypoint[04].Command=OBJECTIVE_POINT") != std::wstring::npos &&
               wm.find(L"Waypoint[03].Position=0.000000,30000.000000,500.000000") != std::wstring::npos && back.flights[1].wps.size() == 3 &&
               back.flights[1].start == 200,
           "route text: an inserted marshal renumbers the later waypoints and gets size 1500");

    R::Flight full = plan.flights[0];
    R::Waypoint extra = full.wps[1];
    extra.z = 20000;
    extra.command = "WAYPOINT";
    extra.cmd = R::Cmd::Waypoint;
    full.wps.insert(full.wps.begin() + 2, 41, extra);
    expect(full.wps.size() == 44, "route text: test setup has 44 waypoints");
    const R::Plan b44 = R::parse_plan(R::apply_flights(crlf, {full}));
    expect(b44.flights[0].wps.size() == 44 && b44.flights[0].wps[43].objective, "route text: a 44-waypoint flight writes 44");

    const std::wstring lf = wide(section(0, "\n", 100));
    const std::wstring lf_out = R::apply_flights(lf, {plan.flights[0]});
    expect(lf_out.find(L'\r') == std::wstring::npos && same(R::parse_plan(lf_out), R::parse_plan(lf)), "route text: a file with LF stays LF");

    R::Flight ghost = plan.flights[0];
    ghost.section = 77;
    expect(R::apply_flights(crlf, {ghost}) == crlf, "route text: a flight whose section is not in the text is ignored");

    std::string nostart = section(0, "\r\n", 100);
    nostart.erase(nostart.find("STARTTIME"), nostart.find("AircraftType") - nostart.find("STARTTIME"));
    R::Flight ns = R::parse_plan(wide(nostart)).flights[0];
    ns.start = 42;
    const std::wstring wn = R::apply_flights(wide(nostart), {ns});
    expect(wn.find(L"Size=2\r\nStartTime=42.000000\r\n\r\n") != std::wstring::npos, "route text: a missing StartTime is added at the section's end");
}

// Route edit: add, delete and value edits of steerpoints.
void route_edit_tests() {
    tprintf("route edit\n");
    namespace R = LazyWorks::SF2Patch::route;
    // Seven points: take-off, depart, marshal, waypoint, waypoint, objective, touch-down; each with its own speed and altitude.
    auto mk = []() {
        R::Flight f;
        f.section = 5;
        f.name = "Anvil";
        f.start = 100;
        const struct { R::Cmd c; const char* t; bool obj; } k[] = {
            {R::Cmd::Takeoff, "TAKEOFF", false},       {R::Cmd::Depart, "DEPART", false},   {R::Cmd::Marshal, "MARSHAL_POINT", false},
            {R::Cmd::Waypoint, "WAYPOINT", false},     {R::Cmd::Waypoint, "WAYPOINT", false}, {R::Cmd::Objective, "OBJECTIVE_POINT", true},
            {R::Cmd::LandTouchdown, "LAND_TOUCHDOWN", false}};
        for (int i = 0; i < 7; ++i) {
            R::Waypoint w;
            w.cmd = k[i].c;
            w.command = k[i].t;
            w.objective = k[i].obj;
            w.x = 0;
            w.z = 10000.0f * static_cast<float>(i);
            w.alt = 100.0f * static_cast<float>(i + 1);
            w.speed_tas = 100.0f + 10.0f * static_cast<float>(i);
            f.wps.push_back(w);
        }
        f.wps[2].loiter = 90;
        return f;
    };

    R::Flight f = mk();
    const auto at = R::add_after(f, 3, 1234.0f, -56.0f);
    expect(at && *at == 4 && f.wps.size() == 8 && f.wps[4].cmd == R::Cmd::Waypoint && f.wps[4].command == "WAYPOINT" && f.wps[4].inserted &&
               f.wps[4].x == 1234.0f && f.wps[4].z == -56.0f && f.wps[4].alt == 500.0f && f.wps[4].speed_tas == 140.0f && f.wps[4].loiter == 0 &&
               f.wps[5].cmd == R::Cmd::Waypoint && f.wps[5].alt == 500.0f,
           "edit: adding after a point splits the leg, the new point takes the split leg's speed and altitude");

    R::Flight full = mk();
    while (full.wps.size() < R::kMaxWaypoints) full.wps.insert(full.wps.begin() + 3, full.wps[3]);
    const R::Flight full_before = full;
    expect(!R::add_after(full, 3, 0, 0) && full.wps.size() == full_before.wps.size() && full.wps[3].z == full_before.wps[3].z,
           "edit: adding at the cap is refused and changes nothing");

    R::Flight g = mk();
    expect(!R::add_after(g, 6, 0, 0) && !R::add_after(g, 99, 0, 0) && g.wps.size() == 7 && R::add_after(g, 5, 0, 0).has_value(),
           "edit: nothing is added after the last point; the last-but-one point can take one");

    const R::Flight d = mk();
    expect(!R::deletable(d, 0) && !R::deletable(d, 1) && !R::deletable(d, 5) && !R::deletable(d, 6) && R::deletable(d, 2) && R::deletable(d, 3) &&
               !R::deletable(d, 7),
           "edit: only waypoints and the marshal can be deleted");
    R::Flight ini = mk();
    ini.wps[3].cmd = R::Cmd::Initial;
    ini.wps[4].cmd = R::Cmd::Approach;
    expect(!R::deletable(ini, 3) && !R::deletable(ini, 4), "edit: initial and approach points cannot be deleted");

    R::Flight e = mk();
    expect(R::remove_at(e, 4) && e.wps.size() == 6 && e.wps[4].cmd == R::Cmd::Objective && e.wps[4].speed_tas == 140.0f &&
               e.wps[4].alt == 600.0f && e.wps[4].set_speed && !e.wps[4].set_alt && !R::remove_at(e, 5),
           "edit: deleting the point before the objective gives it the speed but keeps its own altitude");
    R::Flight e2 = mk();
    e2.wps.insert(e2.wps.begin() + 4, e2.wps[3]);
    e2.wps[4].speed_tas = 150.0f;
    e2.wps[4].alt = 450.0f;
    expect(R::remove_at(e2, 3) && e2.wps[3].speed_tas == 130.0f && e2.wps[3].alt == 400.0f && e2.wps[3].set_speed && e2.wps[3].set_alt,
           "edit: deleting a point joins with the earlier leg, a next waypoint takes its speed and altitude");

    R::Flight m = mk();
    expect(R::remove_at(m, 2) && m.wps.size() == 6 && m.wps[2].cmd == R::Cmd::Marshal && m.wps[2].command == "MARSHAL_POINT" &&
               m.wps[2].loiter == 90 && m.wps[3].cmd == R::Cmd::Waypoint && m.wps[3].loiter == 0,
           "edit: deleting the marshal makes the next waypoint the marshal, with the old hold");

    R::Flight one = mk();
    R::remove_at(one, 3);
    R::remove_at(one, 3);  // the two plain waypoints are gone
    expect(R::remove_at(one, 2) && one.wps.size() == 4, "edit: the marshal is deleted");
    bool any = false;
    for (const R::Waypoint& w : one.wps) any = any || w.cmd == R::Cmd::Marshal || w.loiter > 0;
    expect(!any, "edit: deleting the last nav point before the target leaves no marshal and no hold");

    // The writer carries an inserted and a removed point.
    const std::wstring text =
        L"[AircraftMission005]\r\nName=Anvil\r\nStartTime=100\r\n"
        L"Waypoint[01].Command=TAKEOFF\r\nWaypoint[01].Position=0,0,100\r\nWaypoint[01].Speed=100\r\n"
        L"Waypoint[02].Command=DEPART\r\nWaypoint[02].Position=0,10000,200\r\nWaypoint[02].Speed=110\r\n"
        L"Waypoint[03].Command=WAYPOINT\r\nWaypoint[03].Position=0,20000,300\r\nWaypoint[03].Speed=120\r\n"
        L"Waypoint[04].Command=WAYPOINT\r\nWaypoint[04].Position=0,30000,400\r\nWaypoint[04].Speed=130\r\n"
        L"Waypoint[05].Command=OBJECTIVE_POINT\r\nWaypoint[05].Position=0,40000,500\r\nWaypoint[05].Speed=140\r\n"
        L"Waypoint[05].Objective=TRUE\r\n\r\n";
    R::Flight w = R::parse_plan(text).flights[0];
    expect(R::add_after(w, 1, 77.0f, 15000.0f).has_value() && R::remove_at(w, 4), "edit: round trip setup");
    const R::Flight back = R::parse_plan(R::apply_flights(text, {w})).flights[0];
    bool same = back.wps.size() == w.wps.size() && w.wps.size() == 5;
    for (size_t i = 0; same && i < w.wps.size(); ++i)
        same = back.wps[i].cmd == w.wps[i].cmd && back.wps[i].x == w.wps[i].x && back.wps[i].z == w.wps[i].z && back.wps[i].alt == w.wps[i].alt &&
               back.wps[i].speed_tas == w.wps[i].speed_tas && back.wps[i].objective == w.wps[i].objective;
    expect(same && back.wps[2].x == 77.0f && back.wps[3].speed_tas == 120.0f, "edit: an added and a deleted point go through the writer and parse back the same");

    R::Flight v = mk();
    v.tot_target = 500;
    v.set_tot = true;
    R::set_takeoff(v, 321.0f);
    expect(v.start == 321.0f && v.tot_target == 500.0f && v.wps[3].loiter == 0, "edit: set_takeoff changes only the start");
    R::set_hold(v, 3, 45.0f);
    R::set_hold(v, 99, 45.0f);
    expect(v.wps[3].loiter == 45.0f && !v.wps[3].set_speed && !v.wps[3].inserted, "edit: set_hold sets the hold and no flag");
    R::set_tot_target(v, 700.0f);
    expect(v.tot_target == 700.0f && v.set_tot, "edit: set_tot_target sets the target");
    R::set_tot_target(v, std::numeric_limits<float>::quiet_NaN());
    expect(std::isnan(v.tot_target) && !v.set_tot, "edit: set_tot_target(NaN) clears it");

    // Altitude cascade: take-off, depart, marshal, two waypoints, IP, target, two waypoints, approach, landing.
    {
        R::Flight c;
        c.section = 5;
        const struct { R::Cmd cmd; const char* t; float alt; bool obj; } k[] = {
            {R::Cmd::Takeoff, "TAKEOFF", 0, false},       {R::Cmd::Depart, "DEPART", 1000, false},      {R::Cmd::Marshal, "MARSHAL_POINT", 3048, false},
            {R::Cmd::Waypoint, "WAYPOINT", 3048, false},  {R::Cmd::Waypoint, "WAYPOINT", 3048, false},  {R::Cmd::Initial, "INITIAL_POINT", 500, false},
            {R::Cmd::Objective, "OBJECTIVE_POINT", 500, true}, {R::Cmd::Waypoint, "WAYPOINT", 3048, false}, {R::Cmd::Waypoint, "WAYPOINT", 3048, false},
            {R::Cmd::Approach, "APPROACH", 1524, false},  {R::Cmd::LandTouchdown, "LAND_TOUCHDOWN", 762, false}};
        for (size_t i = 0; i < 11; ++i) {
            R::Waypoint pt;
            pt.cmd = k[i].cmd;
            pt.command = k[i].t;
            pt.objective = k[i].obj;
            pt.z = 10000.0f * static_cast<float>(i);
            pt.alt = k[i].alt;
            pt.speed_tas = 200;
            c.wps.push_back(pt);
        }
        R::Flight a = c;
        const size_t n = R::set_alt_cascade(a, 2, 6000);
        expect(n == 3 && a.wps[2].alt == 6000 && a.wps[3].alt == 6000 && a.wps[4].alt == 6000 && a.wps[2].set_alt && a.wps[3].set_alt &&
                   a.wps[4].set_alt && a.wps[5].alt == 500 && a.wps[6].alt == 500 && !a.wps[5].set_alt && a.wps[3].speed_tas == 200,
               "edit: the altitude cascade stops at the IP");
        R::Flight b = c;
        expect(R::set_alt_cascade(b, 7, 2000) == 2 && b.wps[7].alt == 2000 && b.wps[8].alt == 2000 && b.wps[9].alt == 1524 && b.wps[10].alt == 762,
               "edit: the egress cascade stops at the approach");
        R::Flight mid = c;
        expect(R::set_alt_cascade(mid, 3, 4000) == 2 && mid.wps[2].alt == 3048 && !mid.wps[2].set_alt && mid.wps[3].alt == 4000 && mid.wps[4].alt == 4000,
               "edit: a cascade from the middle leaves the earlier points");
        R::Flight x = c;
        expect(R::set_alt_cascade(x, 5, 800) == 1 && x.wps[5].alt == 800 && x.wps[5].set_alt && x.wps[6].alt == 500 && x.wps[4].alt == 3048,
               "edit: a cascade on a fixed point sets only that point");
        expect(R::is_nav(c.wps[2]) && R::is_nav(c.wps[3]) && !R::is_nav(c.wps[5]) && !R::is_nav(c.wps[1]) && R::set_alt_cascade(x, 99, 1) == 0,
               "edit: is_nav and an out-of-range point");
        const std::wstring written = R::apply_flights(L"[AircraftMission005]\r\nName=Anvil\r\n\r\n", {a});
        const R::Flight reparsed = R::parse_plan(written).flights[0];
        expect(reparsed.wps.size() == 11 && reparsed.wps[2].alt == 6000 && reparsed.wps[4].alt == 6000 && reparsed.wps[5].alt == 500 && reparsed.wps[10].alt == 762,
               "edit: cascaded altitudes go through the writer and parse back");
    }
}

// Route absorb: the ways a timing change is taken up, and speed text.
void route_absorb_tests() {
    tprintf("route absorb\n");
    namespace R = LazyWorks::SF2Patch::route;
    // Four waypoints on a line: take-off, marshal (50 km), a leg, the objective; every leg 250 m/s, 50 km.
    auto flight = [](int n, const char* name, const char* align, const char* task, int start, bool objective) {
        char b[1400];
        std::snprintf(b, sizeof(b),
                      "[AircraftMission%03d]\r\nName=%s\r\nAlignment=%s\r\nMissionType=%s\r\nTargetArea=Test Depot\r\n"
                      "AircraftType=Test Jet\r\nStartTime=%d\r\n"
                      "Waypoint[01].Command=TAKEOFF\r\nWaypoint[01].Position=0,0,0\r\nWaypoint[01].Speed=100\r\n"
                      "Waypoint[02].Command=MARSHAL_POINT\r\nWaypoint[02].Position=0,50000,500\r\nWaypoint[02].Speed=250\r\n"
                      "Waypoint[03].Command=WAYPOINT\r\nWaypoint[03].Position=0,100000,500\r\nWaypoint[03].Speed=250\r\n"
                      "Waypoint[04].Command=%s\r\nWaypoint[04].Position=0,150000,500\r\nWaypoint[04].Speed=250\r\n%s\r\n",
                      n, name, align, task, start, objective ? "OBJECTIVE_POINT" : "WAYPOINT",
                      objective ? "Waypoint[04].Objective=TRUE" : "");
        return std::string(b);
    };
    const std::string text = flight(0, "Anvil", "Friendly", "STRIKE", 1000, true) + flight(1, "Gopher", "Friendly", "ESCORT", 1005, true) +
                             flight(2, "Wasp", "Friendly", "SEAD", 940, true) + flight(3, "Eagle", "Friendly", "CAP", 900, false);
    const R::Plan before = R::parse_plan(std::wstring(text.begin(), text.end()));
    auto lim = [](float stall, float max_sl, float mach) {
        return [=](const std::string&) { return R::Limits{stall, max_sl, mach}; };
    };
    auto longer = [&](int f, float secs) {  // the flight's marshal moved sideways so its route takes secs longer
        R::Plan p = before;
        const float half = 2.0f * 50000.0f / 250.0f + secs;  // two 250 m/s legs through the marshal
        const float side = std::sqrt(std::pow(half * 250.0f / 2.0f, 2.0f) - 50000.0f * 50000.0f);
        p.flights[static_cast<size_t>(f)].wps[1].x = side;
        return p;
    };
    auto find = [](const std::vector<R::Option>& o, R::Absorb a) -> const R::Option& {
        for (const R::Option& x : o)
            if (x.what == a) return x;
        return o.front();
    };

    R::Plan edited = longer(0, 52.0f);
    for (size_t i = 2; i < 4; ++i) edited.flights[0].wps[i].set_speed = false;
    edited.flights[0].wps[3].set_speed = true;  // the last leg is pinned
    R::Plan before_pinned = before;
    before_pinned.flights[0].wps[3].set_speed = true;
    auto opts = R::options(before_pinned, edited, 0, lim(60, 400, 1.2f));
    const R::Option& hold = find(opts, R::Absorb::Hold);
    const R::Option& cruise = find(opts, R::Absorb::Cruise);
    const R::Option& takeoff = find(opts, R::Absorb::Takeoff);
    const R::Option& totopt = find(opts, R::Absorb::Tot);
    expect(opts.size() == 4 && std::fabs(hold.delta_s - 52.0f) < 0.05f, "absorb: a 52 s longer route gives four options of delta 52");
    expect(!hold.allowed && hold.reason == "Hold can't go below 0:00", "absorb: hold is refused with no loiter to give back");
    expect(cruise.allowed && takeoff.allowed && totopt.allowed && takeoff.new_mission_start_shift == 0,
           "absorb: cruise, take-off and TOT are allowed, and the mission start does not move");
    const R::Plan cr = R::apply(before_pinned, edited, 0, R::Absorb::Cruise);
    const std::optional<float> t_old = R::tot(before_pinned.flights[0]);
    const std::optional<float> t_cr = R::tot(cr.flights[0]);
    expect(t_old && t_cr && std::fabs(*t_cr - *t_old) < 0.5f, "absorb: cruise brings the TOT back to its old value");
    expect(cr.flights[0].wps[3].speed_tas == 250 && cr.flights[0].wps[1].speed_tas == 250 && cr.flights[0].wps[2].speed_tas > 250 &&
               cr.flights[0].start == 1000,
           "absorb: cruise changes only the free legs after the edited waypoint");
    const R::Plan to = R::apply(before_pinned, edited, 0, R::Absorb::Takeoff);
    expect(std::fabs(to.flights[0].start - 948.0f) < 0.05f && to.flights[1].start == 1005, "absorb: take-off moves the start by -52");
    expect(totopt.moved_flights == std::vector<int>({1, 2}), "absorb: TOT lists the escort and SEAD");
    const R::Plan tp = R::apply(before_pinned, edited, 0, R::Absorb::Tot);
    expect(std::fabs(tp.flights[1].start - 1057.0f) < 0.05f && std::fabs(tp.flights[2].start - 992.0f) < 0.05f && tp.flights[3].start == 900 &&
               tp.flights[0].start == 1000 && tp.flights[0].wps[1].x == edited.flights[0].wps[1].x,
           "absorb: TOT moves the escort and SEAD by +52, not the CAP, and the strike keeps its edit");

    auto tight = R::options(before_pinned, edited, 0, lim(60, 250, 1.2f));
    expect(!find(tight, R::Absorb::Cruise).allowed && find(tight, R::Absorb::Cruise).reason.find("maximum") != std::string::npos,
           "absorb: cruise is refused past the maximum IAS");
    expect(find(R::options(before_pinned, edited, 0, lim(60, 250, 1.2f), 1), R::Absorb::Cruise).reason.find("km/h") != std::string::npos,
           "absorb: a refusal reason uses the display unit");
    auto stalls = R::options(before_pinned, longer(0, -52.0f), 0, lim(300, 400, 1.2f));
    expect(!find(stalls, R::Absorb::Cruise).allowed && find(stalls, R::Absorb::Cruise).reason.find("stall") != std::string::npos,
           "absorb: cruise is refused below the stall speed");
    auto mach = R::options(before_pinned, edited, 0, lim(60, 400, 0.8f));
    expect(!find(mach, R::Absorb::Cruise).allowed && find(mach, R::Absorb::Cruise).reason.find("Mach") != std::string::npos,
           "absorb: cruise is refused past the Mach limit");
    R::Plan pinned_all = before;
    for (auto& w : pinned_all.flights[0].wps) w.set_speed = true;
    R::Plan pinned_edit = longer(0, 52.0f);
    pinned_edit.flights[0].wps = pinned_all.flights[0].wps;
    pinned_edit.flights[0].wps[1].x = edited.flights[0].wps[1].x;
    expect(!find(R::options(pinned_all, pinned_edit, 0, lim(60, 400, 1.2f)), R::Absorb::Cruise).allowed,
           "absorb: cruise is refused when every leg is pinned");

    // A marshal loiter can give time back.
    R::Plan held = before;
    held.flights[0].wps[1].loiter = 120;
    const auto hopts = R::options(held, longer(0, 52.0f), 0, lim(60, 400, 1.2f));
    R::Plan hedit = longer(0, 52.0f);
    hedit.flights[0].wps[1].loiter = 120;
    const R::Plan hp = R::apply(held, hedit, 0, R::Absorb::Hold);
    expect(find(hopts, R::Absorb::Hold).allowed && std::fabs(hp.flights[0].wps[1].loiter - 68.0f) < 0.05f &&
               std::fabs(*R::tot(hp.flights[0]) - *R::tot(held.flights[0])) < 0.05f,
           "absorb: hold takes the delta out of the marshal loiter and restores the TOT");
    R::Plan nomarshal = before;
    nomarshal.flights[0].wps[1].cmd = R::Cmd::Waypoint;
    R::Plan nm_edit = nomarshal;
    nm_edit.flights[0].wps[1].x = 20000;
    expect(find(R::options(nomarshal, nm_edit, 0, lim(60, 400, 1.2f)), R::Absorb::Hold).reason == "No marshal point",
           "absorb: hold needs a marshal point");

    // Take-off earlier than the earliest start moves the mission start; the CAP (start 900) is the earliest.
    const R::Plan big = longer(0, 150.0f);
    const auto fopts = R::options(before, big, 0, lim(60, 400, 1.2f));
    expect(std::fabs(find(fopts, R::Absorb::Takeoff).new_mission_start_shift + 50.0f) < 0.1f, "absorb: take-off 50 s before the mission start");
    const R::Plan fp = R::apply(before, big, 0, R::Absorb::Takeoff);
    expect(std::fabs(fp.flights[3].start - 950.0f) < 0.1f && std::fabs(fp.flights[1].start - 1055.0f) < 0.1f &&
               std::fabs(fp.flights[0].start - 900.0f) < 0.1f && std::fabs(R::mission_start(fp, {}) - 900.0f) < 0.1f,
           "absorb: the other flights shift to keep their times to the new mission start");
    expect(R::mission_start(before, {}) == 900.0f && R::mission_start(before, {0, 1}) == 1000.0f, "absorb: mission start is the earliest start of the flights with pilots");

    // The CAP has no TOT.
    const auto copts = R::options(before, longer(3, 40.0f), 3, lim(60, 400, 1.2f));
    expect(!find(copts, R::Absorb::Tot).allowed && find(copts, R::Absorb::Tot).reason == "No target point" &&
               std::fabs(find(copts, R::Absorb::Hold).delta_s - 40.0f) < 0.05f,
           "absorb: the CAP measures its change at the last waypoint and has no TOT option");

    expect(R::fmt_speed(220.78f, 0) == "429 kt" && R::fmt_speed(220.78f, 1) == "795 km/h", "absorb: speed text in knots and km/h");
    expect(R::fmt_alt(3700.0f, 1) == "3700 m" && R::fmt_alt(3660.0f, 0) == "12000 ft", "absorb: altitude text, rounded to 100");
    const auto a = R::parse_speed("850", 1), b = R::parse_speed(" 459 kt ", 0), c = R::parse_speed("850km/h", 1);
    expect(a && b && c && std::fabs(*a - *b) < 0.2f && std::fabs(*a - *c) < 0.001f, "absorb: typed speeds parse to the same IAS");
    expect(!R::parse_speed("fast", 0) && !R::parse_speed("0", 0) && !R::parse_speed("", 1) && !R::parse_speed("-5", 1) && !R::parse_speed("450 km/h", 0),
           "absorb: junk, zero, negative and a foreign unit are refused");

    // route_plan fixes: a CAP with an objective stays out, and empty target areas never match.
    R::Plan pk = before;
    pk.flights[3].wps[3].objective = true;
    expect(R::packages(pk).size() == 1 && R::packages(pk)[0] == std::vector<int>({0, 1, 2}), "route: a CAP with an objective stays out of the package");
    R::Plan empty = before;
    for (auto& f : empty.flights) f.target_area.clear();
    expect(R::packages(empty).size() == 1 && R::packages(empty)[0] == std::vector<int>({0}), "route: empty target areas do not match");
}

void loadout_codec_tests() {
    tprintf("aircraft loadouts: codec\n");
    uint8_t b[kAircraftLoadoutMax];
    AircraftLoadout a = laircraft(0xabcdef01u, 3, 7, {lstation(0, 1, "AIM-9B", "LAU-7"), lstation(4, 2, "Mk82_500lb"), lstation(31, 32, "M61")});
    a.seq = 9;
    a.origin = 0x1234u;
    const size_t n = encode(a, b, sizeof(b));
    AircraftLoadout back;
    expect(sizeof(AircraftLoadoutHead) == 24 && static_cast<uint8_t>(WorldType::AircraftLoadout) == 46 && peek_world_type(b, n) == 46 &&
               n == 24 + 3 * 4 + 6 + 5 + 10 + 3 && decode(b, n, back) == Status::Ok && back.mission_id == a.mission_id && back.seq == 9 &&
               back.origin == 0x1234u && back.flight == 3 && back.member == 7 && back.stations == a.stations && back.same_stores(a),
           "a loadout round-trips with its names, quantities, numbers and origin");
    AircraftLoadout empty = laircraft(5, 0, 0, {});
    expect(encode(empty, b, sizeof(b)) == sizeof(AircraftLoadoutHead) && decode(b, sizeof(AircraftLoadoutHead), back) == Status::Ok &&
               back.stations.empty(),
           "an aircraft with no stores round-trips (an edit that emptied it)");
    expect(encode(a, b, n - 1) == 0, "encode refuses a buffer that is too small");
    AircraftLoadout bad = a;
    bad.flight = 255;
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses flight 255");
    bad = a;
    bad.member = 32;
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses member 32");
    bad = a;
    bad.stations[1].station = 40;
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses station 40");
    bad = a;
    bad.stations[1].station = 0;
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses stations that do not ascend");
    bad = a;
    bad.stations[0].quantity = 33;
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses a quantity over 32");
    bad = a;
    bad.stations[0].weapon.clear();
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses a station without a weapon");
    bad = a;
    bad.stations[0].weapon = std::string(32, 'x');
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses a name of 32 characters");
    bad.stations[0].weapon = std::string(31, 'x');
    expect(encode(bad, b, sizeof(b)) > 0, "a name of 31 characters is the longest");
    bad = a;
    bad.stations[0].rack = "LAU\n7";
    expect(encode(bad, b, sizeof(b)) == 0, "encode refuses a name with a control character");
    AircraftLoadout big = laircraft(1, 0, 0, {});
    for (int i = 0; i < 32; ++i) big.stations.push_back(lstation(i, 1, std::string(31, 'w').c_str(), std::string(31, 'r').c_str()));
    expect(encode(big, b, sizeof(b)) == 0, "stores that do not fit 1,000 bytes are refused, not cut");
    big.stations.resize(14);
    expect(encode(big, b, sizeof(b)) == 24 + 14 * 66 && decode(b, 24 + 14 * 66, back) == Status::Ok, "14 stations of the longest names fit");
    // Decode checks, on the first message (offsets: head 24, then station 0 at 24: station, quantity, weapon length, rack length).
    const size_t m = encode(a, b, sizeof(b));
    uint8_t c[kAircraftLoadoutMax + 8];
    auto mutated = [&](size_t at, uint8_t v) {
        std::memcpy(c, b, m);
        c[at] = v;
        return decode(c, m, back);
    };
    expect(decode(b, m - 1, back) == Status::Truncated && back.stations.empty(), "decode: a short message is Truncated");
    std::memcpy(c, b, m);
    c[m] = 0;
    expect(decode(c, m + 1, back) == Status::Oversized, "decode: a trailing byte is Oversized");
    expect(mutated(20, 254) == Status::Ok && mutated(20, 255) == Status::BadType, "decode: flight 255 is refused");
    expect(mutated(21, 32) == Status::BadType, "decode: member 32 is refused");
    expect(mutated(22, 33) == Status::BadType, "decode: more than 32 stations is refused");
    expect(mutated(23, 9) == Status::Ok && back.epoch == 9, "decode: the table generation is carried");
    expect(mutated(24, 32) == Status::BadType, "decode: station 32 is refused");
    expect(mutated(25, 33) == Status::BadType, "decode: a quantity over 32 is refused");
    expect(mutated(26, 0) == Status::BadType && mutated(26, 32) == Status::BadType, "decode: a weapon name of 0 or 32 is refused");
    expect(mutated(27, 32) == Status::BadType, "decode: a rack name of 32 is refused");
    expect(mutated(28, 7) == Status::BadType, "decode: a control character in a name is refused");
    expect(mutated(28, 0xe9) == Status::BadType, "decode: a non-ASCII byte in a name is refused");
    // The second station starts at 24 + 4 + 6 + 5 = 39.
    expect(mutated(39, 0) == Status::BadType, "decode: stations that do not ascend are refused");
    std::memcpy(c, b, m);
    c[2] = 17;
    expect(decode(c, m, back) == Status::BadVersion, "decode: the version is checked");
}

void loadout_table_tests() {
    tprintf("aircraft loadouts: the host's table\n");
    LoadoutTable t;
    const AircraftLoadout a = laircraft(77, 0, 1, {lstation(0, 1, "AIM-9B")});
    expect(t.submit(a, kLoadoutSenderHost) == LoadoutResult::NoMission, "no mission: nothing is taken");
    t.reset(77);
    expect(t.submit(a, kLoadoutSenderHost) == LoadoutResult::Stored && t.seq() == 1 && t.size() == 1, "the host's edit is stored and numbered");
    expect(t.submit(a, kLoadoutSenderHost) == LoadoutResult::Unchanged && t.seq() == 1, "the same stores again change nothing and take no number");
    AircraftLoadout a2 = a;
    a2.stations[0].quantity = 2;
    expect(t.submit(a2, kLoadoutSenderHost) == LoadoutResult::Stored && t.seq() == 2 && t.size() == 1 && t.since(0)[0].seq == 2,
           "a changed edit replaces the aircraft's entry with a new number (the last change wins)");
    expect(t.submit(laircraft(78, 0, 1, {}), kLoadoutSenderHost) == LoadoutResult::WrongMission, "an edit for another mission is refused");
    // A pilot: seat byte = flight * 4 + member.
    expect(t.submit(laircraft(77, 0, 3, {lstation(0, 1, "M61")}), seat_of(0, 2)) == LoadoutResult::Stored,
           "a pilot seated in the flight may edit any aircraft of it, not only its own");
    expect(t.submit(laircraft(77, 1, 0, {lstation(0, 1, "M61")}), seat_of(0, 2)) == LoadoutResult::NotSeated,
           "a pilot may not edit another flight");
    expect(t.submit(laircraft(77, 1, 0, {lstation(0, 1, "M61")}), -1) == LoadoutResult::NotSeated, "a pilot without a seat may not edit");
    expect(t.submit(laircraft(77, 5, 0, {lstation(0, 1, "M61")}), kLoadoutSenderHost) == LoadoutResult::Stored,
           "the host may edit any flight");
    const std::vector<AircraftLoadout> after2 = t.since(2);
    expect(t.seq() == 4 && after2.size() == 2 && after2[0].seq == 3 && after2[1].seq == 4 && t.since(0, 2).size() == 2,
           "since() lists the newer entries oldest first, up to a maximum");
    t.reset(77);
    expect(t.size() == 3, "the same mission keeps its table");
    t.reset(80);
    expect(t.size() == 0 && t.mission() == 80 && t.seq() == 4, "another mission clears the table, and the numbers go on");
    expect(t.submit(laircraft(80, 0, 0, {}), kLoadoutSenderHost) == LoadoutResult::Stored && t.seq() == 5, "the new mission's first edit is next in line");
    LoadoutTable full;
    full.reset(1);
    LoadoutResult last = LoadoutResult::Stored;
    for (size_t i = 0; i <= LoadoutTable::kMaxEntries; ++i)
        last = full.submit(laircraft(1, static_cast<int>(i / 32), static_cast<int>(i % 32), {lstation(0, 1, "W")}), kLoadoutSenderHost);
    expect(last == LoadoutResult::Full && full.size() == LoadoutTable::kMaxEntries, "the table holds at most 512 aircraft");
    // A pilot's copy.
    LoadoutTable c;
    AircraftLoadout e = laircraft(77, 0, 1, {lstation(0, 1, "AIM-9B")});
    e.seq = 5;
    expect(!c.store_remote(laircraft(77, 0, 1, {})) && c.store_remote(e) && c.mission() == 77 && c.seq() == 5,
           "a pilot keeps the host's entry (an unnumbered one is not the host's)");
    AircraftLoadout old = e;
    old.seq = 4;
    expect(!c.store_remote(old) && !c.store_remote(e) && c.since(0).size() == 1, "an older or repeated entry is ignored");
    AircraftLoadout next = laircraft(78, 2, 2, {lstation(0, 1, "M61")});
    next.seq = 9;
    expect(c.store_remote(next) && c.mission() == 78 && c.since(0).size() == 1 && c.since(0)[0].flight == 2 && c.seq() == 9,
           "an entry of another mission starts the pilot's copy over");
    c.clear_all();
    expect(c.seq() == 0 && c.mission() == 0 && c.size() == 0, "a new host session clears the copy and the count");
    LoadoutTable h;
    h.reset(1);
    const uint8_t e1 = h.epoch();
    h.reset(2);
    h.reset(1);
    expect(h.epoch() == static_cast<uint8_t>(e1 + 2) && h.mission() == 1, "the host's table generation changes with every clearing, also back to an earlier mission");
    LoadoutTable p;
    AircraftLoadout x = laircraft(1, 0, 0, {lstation(0, 1, "W")});
    x.seq = 3;
    x.epoch = e1;
    p.store_remote(x);
    p.adopt_epoch(h.epoch());
    expect(p.size() == 0 && p.epoch() == h.epoch(), "a pilot drops its copy when the host's generation is another one");
}

void loadout_loopback_tests() {
    tprintf("aircraft loadouts: through a host and two pilots\n");
    HostCore core;
    core.enable_lobby(0x1234u);
    core.start("127.0.0.1", 0, [](const char*) {}, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    core.lobby_host("ALPHA", -1);
    core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{4, 0});
    MissionFetch f1, f2;
    f1.enable_lobby("BRAVO", 0x1234u);
    f2.enable_lobby("CHARLIE", 0x1234u);
    f1.start("127.0.0.1", core.port(), 0x11u, test_auth(), nullptr, 400);
    f2.start("127.0.0.1", core.port(), 0x22u, test_auth(), nullptr, 400);
    auto wait = [&](auto pred) {
        for (int i = 0; i < 1000 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return pred();
    };
    LobbyRosterMsg r1{}, r2{};
    uint32_t rtt = 0;
    wait([&] { return f1.roster(&r1, &rtt) && f2.roster(&r2, &rtt) && r1.your_seat != kNoSeat && r2.your_seat != kNoSeat; });
    uint32_t mission = 0, seq = 0;
    // A pilot's edit reaches the host, and from it the other pilot.
    f1.send_loadout(laircraft(77, 0, 3, {lstation(0, 2, "AIM-9B", "LAU-7"), lstation(5, 1, "Mk82_500lb")}));
    std::vector<AircraftLoadout> got2;
    const bool relayed = wait([&] {
        got2 = f2.loadouts_after(0, &mission, &seq);
        return !got2.empty();
    });
    std::vector<AircraftLoadout> held = core.loadouts_after(0, &mission, &seq);
    expect(relayed && held.size() == 1 && held[0].origin == 0x11u && held[0].seq == 1 && mission == 77 && got2[0].origin == 0x11u &&
               got2[0].stations.size() == 2 && got2[0].stations[0].rack == "LAU-7" && got2[0].mission_id == 77,
           "a pilot's edit is kept by the host and handed to the other pilot with its origin");
    // The host's own edit reaches both pilots.
    expect(core.loadout_local(laircraft(77, 0, 0, {lstation(0, 1, "M61")})) == LoadoutResult::Stored, "the host's own edit is taken");
    std::vector<AircraftLoadout> got1;
    const bool both = wait([&] {
        got1 = f1.loadouts_after(0, &mission, &seq);
        got2 = f2.loadouts_after(0, &mission, &seq);
        return got1.size() == 2 && got2.size() == 2;
    });
    expect(both && got1[1].origin == 0 && got1[1].flight == 0 && got1[1].member == 0,
           "the host's edit reaches both pilots, the first of them too (the pilot skips its own origin when it applies)");
    // Refused: another flight than the pilot's, another mission.
    f1.send_loadout(laircraft(77, 1, 0, {lstation(0, 1, "M61")}));
    f1.send_loadout(laircraft(99, 0, 2, {lstation(0, 1, "M61")}));
    f1.send_loadout(laircraft(77, 0, 2, {lstation(1, 1, "M61")}));  // valid: the same round, so the others were handled
    const bool third = wait([&] { return core.loadouts_after(0, &mission, &seq).size() == 3; });
    held = core.loadouts_after(0, &mission, &seq);
    bool leaked = false;
    for (const AircraftLoadout& h : held) leaked = leaked || h.flight == 1 || h.mission_id == 99;
    expect(third && !leaked, "an edit for a flight the pilot is not in, or for another mission, is refused");
    // A new mission clears the table; the pilots drop the old edits when the new ones come.
    core.set_mission(std::vector<uint8_t>(10, 2), 78, 10, SeatPlan{4, 0});
    expect(core.loadouts_after(0, &mission, &seq).empty() && mission == 78, "a new mission clears the host's table");
    expect(core.loadout_local(laircraft(78, 0, 1, {lstation(0, 1, "Mk84")})) == LoadoutResult::Stored &&
               core.loadout_local(laircraft(77, 0, 1, {lstation(0, 1, "Mk84")})) == LoadoutResult::WrongMission,
           "the host's edits are for the current mission");
    const bool fresh = wait([&] {
        got2 = f2.loadouts_after(0, &mission, &seq);
        return mission == 78 && got2.size() == 1 && got2[0].member == 1;
    });
    expect(fresh && core.loadouts_after(0, &mission, &seq).size() == 1,
           "a pilot's copy follows the new mission");
    f1.stop();
    f2.stop();
    core.stop(false);
}

// Route edits (v22): the codec, the host's table, and the edits' way through a real host and pilots' fetches.
RouteWaypoint rwp(float x, uint8_t src, uint8_t flags = 0) {
    RouteWaypoint w;
    w.cmd = 2;
    w.src = src;
    w.x = x;
    w.z = x * 2;
    w.alt = 3000;
    w.speed = 200;
    w.loiter = 0;
    w.flags = flags;
    return w;
}
RouteFlight rflight(int section, int key, std::vector<RouteWaypoint> wps) {
    RouteFlight f;
    f.section = static_cast<uint16_t>(section);
    f.flight_key = static_cast<uint32_t>(key);
    f.start = 120.5f;
    f.wps = std::move(wps);
    return f;
}
RouteEdit redit(uint32_t mission, uint32_t base, std::vector<RouteFlight> after, RouteKind kind = RouteKind::Edit) {
    RouteEdit e;
    e.mission_id = mission;
    e.base_seq = base;
    e.kind = kind;
    e.before = after;
    e.after = std::move(after);
    return e;
}

void route_wire_tests() {
    tprintf("route wire\n");
    namespace R = LazyWorks::SF2Patch::route;
    namespace N = LazyWorks::SF2Patch::net;
    auto section = [](int n, int start) {
        char b[1400];
        std::snprintf(b, sizeof(b),
                      "[AircraftMission%03d]\nName=Anvil\nAlignment=Friendly\nStartTime=%d\nAircraftType=Test Jet\nMissionType=Strike\n"
                      "Waypoint[01].Command=TAKEOFF\nWaypoint[01].Position=0,0,0\nWaypoint[01].Speed=100\n"
                      "Waypoint[02].Command=DEPART\nWaypoint[02].Position=0,10000,300\nWaypoint[02].Speed=250.5\n"
                      "Waypoint[02].Size=500\nWaypoint[02].Formation=Trail\n"
                      "Waypoint[03].Command=WAYPOINT\nWaypoint[03].Position=0,30000,400\nWaypoint[03].Speed=250\n"
                      "Waypoint[04].Command=OBJECTIVE_POINT\nWaypoint[04].Position=0,60000.25,500\nWaypoint[04].Speed=250\n"
                      "Waypoint[04].Objective=TRUE\nWaypoint[04].LoiterTime=30\nSize=2\n\n",
                      n, start);
        return std::string(b);
    };
    auto wide = [](const std::string& s) { return std::wstring(s.begin(), s.end()); };
    const std::wstring text = wide(section(0, 100) + section(1, 200));
    const R::Plan pristine = R::parse_plan(text);
    expect(pristine.flights.size() == 2 && pristine.flights[0].wps[3].src == 4 && pristine.flights[1].wps[0].src == 1,
           "route wire: a parsed waypoint knows its 1-based place in the file");

    // The file's text: UTF-16 with a mark and 8-bit both go through.
    {
        const std::vector<uint8_t> u16 = R::encode_text(L"[A]\r\nk=é\r\n", true), u8 = R::encode_text(L"[A]\nk=é\n", false);
        std::wstring a, b;
        bool w16 = false, w8 = true;
        expect(R::decode_text(u16, &a, &w16) && w16 && a == L"[A]\r\nk=é\r\n" && R::decode_text(u8, &b, &w8) && !w8 &&
                   b == L"[A]\nk=é\n" && R::encode_text(b, false) == u8,
               "route wire: UTF-16 and 8-bit text round-trip");
        const std::vector<uint8_t> be = {0xFE, 0xFF, 0, 'a'};
        expect(!R::decode_text(be, &a, &w16), "route wire: a big-endian file is refused");
    }

    // A flight to the wire and back on the pristine flight is the same flight.
    N::RouteFlight w = R::to_wire(pristine.flights[0], 0);
    R::Flight back;
    expect(w.wps.size() == 4 && w.wps[3].src == 4 && (w.wps[3].flags & N::kRouteWpObjective) && R::from_wire(w, pristine.flights[0], &back) &&
               R::same_route(back, pristine.flights[0]) && back.wps[1].size == 500 && back.wps[1].extra.size() == 1,
           "route wire: the wire state rebuilds the pristine flight, size and extra keys from its source waypoint");

    // An inserted marshal, a converted waypoint and an edited position.
    R::Flight edited = pristine.flights[0];
    R::Waypoint m;
    m.cmd = R::Cmd::Marshal;
    m.command = "MARSHAL_POINT";
    m.x = 1;
    m.z = 5000;
    m.alt = 350;
    m.speed_tas = 250;
    m.loiter = 42;
    m.inserted = true;
    edited.wps.insert(edited.wps.begin() + 2, m);
    edited.wps[3].cmd = R::Cmd::Marshal;  // the old Waypoint 03 is a marshal point now
    edited.wps[1].x = 77;
    edited.start = 12.5f;
    w = R::to_wire(edited, 0);
    expect(w.wps.size() == 5 && w.wps[2].src == 0 && (w.wps[2].flags & N::kRouteWpInserted) && w.wps[3].src == 3 && w.wps[4].src == 4,
           "route wire: an inserted waypoint has source 0 and the rest keep theirs");
    expect(R::from_wire(w, pristine.flights[0], &back) && back.wps.size() == 5 && back.wps[2].command == "MARSHAL_POINT" &&
               back.wps[2].inserted && back.wps[3].command == "MARSHAL_POINT" && back.wps[1].command == "DEPART" && back.wps[1].x == 77 &&
               back.wps[1].extra.size() == 1 && back.wps[4].objective && back.start == 12.5f,
           "route wire: command texts come from the source waypoint, or from the command when it changed");
    const std::wstring written = R::apply_flights(text, {back});
    const R::Plan reparsed = R::parse_plan(written);
    expect(reparsed.flights[0].wps.size() == 5 && reparsed.flights[0].wps[2].size == 1500 && reparsed.flights[0].wps[2].loiter == 42 &&
               reparsed.flights[1].wps.size() == 4 && reparsed.flights[0].start == 12.5f,
           "route wire: the written file holds the inserted marshal with Size 1500, the other flight is untouched");
    N::RouteFlight bad = w;
    bad.wps[4].src = 9;
    expect(!R::from_wire(bad, pristine.flights[0], &back), "route wire: a source waypoint the file lacks is refused");

    {
        // route_wire_tot_target_round_trip
        R::Flight t = pristine.flights[0];
        R::Flight u;
        R::set_tot_target(t, 50400.5f);
        N::RouteEdit te = redit(1, 0, {R::to_wire(t, 0)});
        uint8_t raw[N::kRouteEditMax];
        N::RouteEdit got;
        size_t tn = N::encode(te, raw, sizeof(raw));
        expect(tn > 0 && N::decode(raw, tn, got) == N::Status::Ok && R::from_wire(got.after[0], pristine.flights[0], &u) &&
                   u.tot_target == 50400.5f && u.set_tot,
               "route wire: a TOT target survives encode, decode and from_wire");
        R::set_tot_target(t, std::numeric_limits<float>::quiet_NaN());
        te = redit(1, 0, {R::to_wire(t, 0)});
        tn = N::encode(te, raw, sizeof(raw));
        expect(tn > 0 && N::decode(raw, tn, got) == N::Status::Ok && R::from_wire(got.after[0], pristine.flights[0], &u) &&
                   std::isnan(u.tot_target) && !u.set_tot,
               "route wire: no TOT target survives as NaN with set_tot off");
        // same_route_sees_tot_target
        R::Flight x = pristine.flights[0], y = pristine.flights[0];
        expect(R::same_route(x, y), "same_route: equal flights, both without a TOT target");
        R::set_tot_target(y, 100.f);
        expect(!R::same_route(x, y), "same_route: a TOT target makes a difference");
        R::set_tot_target(x, 100.f);
        expect(R::same_route(x, y), "same_route: the same TOT target is the same route");
        R::Plan base = pristine, edit_to = pristine, now = pristine;
        edit_to.flights[0].start += 10.f;
        expect(!R::base_moved(base, edit_to, now), "base_moved: an edit on the plan this PC holds is current");
        now.flights[0].start += 5.f;
        expect(R::base_moved(base, edit_to, now), "base_moved: a newer plan of the edited flight makes the edit stale");
        now = pristine;
        now.flights[1].start += 5.f;
        expect(!R::base_moved(base, edit_to, now), "base_moved: a newer plan of a flight the edit leaves alone does not");
        R::Plan shorter = pristine;
        shorter.flights.clear();
        expect(R::base_moved(shorter, edit_to, now), "base_moved: a before plan without the flight is stale");
    }

    // The table's entries on the pristine plan, in order.
    auto entry = [&](uint32_t seq, const N::RouteFlight& f) {
        N::RouteEdit e;
        e.seq = seq;
        e.mission_id = 1;
        e.after.push_back(f);
        return e;
    };
    const N::RouteFlight first = R::to_wire(edited, 0);
    R::Flight later = edited;
    later.start = 99;
    const N::RouteFlight second = R::to_wire(later, 0), restored = R::to_wire(pristine.flights[0], 0);
    std::vector<bool> touched;
    size_t skipped = 0;
    std::vector<N::RouteEdit> table = {entry(1, first), entry(2, second)};
    R::Plan p = R::apply_entries(pristine, table, &touched, &skipped);
    expect(skipped == 0 && touched[0] && !touched[1] && p.flights[0].start == 99 && p.flights[0].wps.size() == 5 &&
               R::same_route(p.flights[1], pristine.flights[1]),
           "route wire: the newest entry of a flight wins, the other flight stays");
    const R::Plan again = R::apply_entries(pristine, table, &touched, &skipped);
    expect(R::apply_flights(text, R::changed_flights(pristine, p)) == R::apply_flights(text, R::changed_flights(pristine, again)),
           "route wire: applying the same table twice writes the same text");
    // An undo of the first edit puts the file's flight back: nothing is written for it.
    table = {entry(1, first), entry(2, restored)};
    p = R::apply_entries(pristine, table, &touched, &skipped);
    expect(R::changed_flights(pristine, p).empty() && R::apply_flights(text, R::changed_flights(pristine, p)) == text,
           "route wire: a flight put back to the file's state is not rewritten");
    {   // Reset goes back to the agreed route: the line-up entries only, not a pilot's edit and not an undone line-up.
        N::RouteEdit lineup = entry(1, first);
        lineup.kind = N::RouteKind::LineUp;
        N::RouteEdit pilot = entry(2, second);
        const R::Plan agreed = R::agreed_plan(pristine, {lineup, pilot});
        expect(agreed.flights[0].start == 12.5f && agreed.flights[0].wps.size() == 5 && R::same_route(agreed.flights[1], pristine.flights[1]),
               "route wire: the agreed plan holds the line-up and drops the pilot's later edit");
        N::RouteEdit undo = entry(3, restored);
        undo.kind = N::RouteKind::Undo;
        undo.undoes = 1;
        const R::Plan undone = R::agreed_plan(pristine, {lineup, pilot, undo});
        expect(R::same_route(undone.flights[0], pristine.flights[0]) && R::same_route(R::agreed_plan(pristine, {}).flights[0], pristine.flights[0]),
               "route wire: an undone line-up is not agreed; no entries is the file");
    }
    // Which packages a line-up may take: a seated human, and no table entry on any of the package's flights.
    {
        const std::vector<std::vector<int>> pkgs = {{0, 1}, {2, 3}, {4}};
        std::vector<bool> none(5, false), part_edited = none;
        part_edited[3] = true;
        R::LineupScope all = R::lineup_scope(pkgs, {1, 2, 4}, none);
        R::LineupScope some = R::lineup_scope(pkgs, {1, 2, 4}, part_edited);
        R::LineupScope unseated = R::lineup_scope(pkgs, {0}, part_edited);
        expect(all.packages == 3 && all.pilots == std::vector<int>({1, 2, 4}) && all.flights.size() == 5,
               "route line-up scope: every package with a seated flight qualifies when nothing was edited");
        expect(some.packages == 2 && some.flights == std::vector<int>({0, 1, 4}) && some.pilots == std::vector<int>({1, 4}),
               "route line-up scope: a package with an entry on any flight is left alone");
        expect(unseated.packages == 1 && unseated.flights == std::vector<int>({0, 1}),
               "route line-up scope: a package no human sits in is not taken");
    }
    N::RouteFlight other_section = first, wrong_key = first, no_src = first;
    other_section.section = 7;
    wrong_key.flight_key = 1;
    no_src.wps[4].src = 200;
    table = {entry(1, other_section), entry(2, wrong_key), entry(3, no_src)};
    p = R::apply_entries(pristine, table, &touched, &skipped);
    expect(skipped == 3 && R::changed_flights(pristine, p).empty(),
           "route wire: an entry for a section, key or source waypoint this mission lacks is skipped");
}

void route_edit_codec_tests() {
    tprintf("route edits: codec\n");
    uint8_t b[kRouteEditMax + 64];
    RouteEdit e = redit(0xabcdef01u, 4, {rflight(11, 0, {rwp(1, 1), rwp(2, 0, 8 | 2), rwp(3, 2, 1 | 4)}), rflight(12, 1, {rwp(9, 1)})});
    e.seq = 7;
    e.origin = 0x55u;
    e.epoch = 3;
    e.kind = RouteKind::Undo;
    e.undoes = 5;
    e.author = "BRAVO";
    e.summary = "Hold 30 s at the IP";
    e.before = {rflight(11, 0, {rwp(1, 1)})};
    const size_t n = encode(e, b, sizeof(b));
    RouteEdit back;
    expect(static_cast<uint8_t>(WorldType::RouteEdit) == 47 && kWorldTypeLast == 47 && n > 0 && peek_world_type(b, n) == 47 &&
               decode(b, n, back) == Status::Ok && back.mission_id == e.mission_id && back.seq == 7 && back.base_seq == 4 &&
               back.origin == 0x55u && back.epoch == 3 && back.kind == RouteKind::Undo && back.undoes == 5 &&
               back.author == "BRAVO" && back.summary == e.summary && back.before.size() == 1 && back.after.size() == 2 &&
               back.after[0].section == 11 && back.after[0].flight_key == 0 && back.after[0].start == 120.5f &&
               back.after[0].wps.size() == 3 && back.after[0].wps[1].src == 0 && back.after[0].wps[1].flags == 10 &&
               back.after[0].wps[2].src == 2 && back.after[0].wps[2].x == 3 && back.after[0].wps[2].z == 6 &&
               back.after[1].flight_key == 1 && back.after[1].wps[0].alt == 3000 && back.after[1].wps[0].speed == 200,
           "a route edit round-trips with its flights, waypoints, source indexes, text and numbers");
    expect(decode(b, n - 1, back) == Status::Truncated && back.after.empty(), "a cut message is refused");
    std::vector<uint8_t> longer(b, b + n);
    longer.push_back(0);
    expect(decode(longer.data(), longer.size(), back) == Status::Oversized, "trailing bytes are refused");
    // An edit over the cap is refused, not cut.
    std::vector<RouteFlight> many;
    for (int i = 0; i < 6; ++i) many.push_back(rflight(20 + i, i, std::vector<RouteWaypoint>(44, rwp(1, 1))));
    RouteEdit big = redit(1, 0, many);
    expect(route_edit_size(big) > kRouteEditMax && encode(big, b, sizeof(b)) == 0, "an edit over 6000 bytes does not encode");
    // Wire bounds.
    auto bad = [&](auto mutate, const char* what) {
        RouteEdit m = e;
        mutate(m);
        RouteEdit out;
        const size_t k = encode(m, b, sizeof(b));
        expect(k == 0 || decode(b, k, out) != Status::Ok, what);
    };
    bad([](RouteEdit& m) { m.after.clear(); }, "an edit with no flight is refused");
    bad([](RouteEdit& m) { m.after[0].wps.assign(45, rwp(1, 1)); }, "45 waypoints in a flight are refused");
    bad([](RouteEdit& m) { m.after[0].wps[0].x = std::numeric_limits<float>::quiet_NaN(); }, "a NaN position is refused");
    bad([](RouteEdit& m) { m.after[0].wps[0].flags = 16; }, "an unknown waypoint flag is refused");
    bad([](RouteEdit& m) { m.after[0].wps[0].src = 0; }, "a source-less waypoint without the inserted flag is refused");
    bad([](RouteEdit& m) { m.summary = std::string(81, 'x'); }, "a summary over 80 characters is refused");
    bad([](RouteEdit& m) { m.after[0].tot_target = std::numeric_limits<float>::infinity(); }, "an infinite TOT target is refused");
    {
        // The decoder refuses +inf in the bytes too (the encoder never writes it), and takes NaN as "none".
        RouteEdit one = e;
        one.before.clear();
        one.author.clear();
        one.summary.clear();
        one.after.resize(1);
        one.after[0].tot_target = 50400.5f;
        uint8_t raw[kRouteEditMax];
        const size_t rn = encode(one, raw, sizeof(raw));
        RouteEdit got;
        expect(rn > 0 && decode(raw, rn, got) == Status::Ok && got.after[0].tot_target == 50400.5f, "a TOT target decodes");
        const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(raw + sizeof(RouteEditHead) + 10, &inf, 4);
        expect(decode(raw, rn, got) != Status::Ok, "route_decode_rejects_inf_tot_target: +inf in the bytes is not Ok");
        std::memcpy(raw + sizeof(RouteEditHead) + 10, &nan, 4);
        expect(decode(raw, rn, got) == Status::Ok && std::isnan(got.after[0].tot_target), "a NaN TOT target means none and decodes");
    }
    bad([](RouteEdit& m) { m.author = "a\x01"; }, "an unprintable author is refused");
    bad([](RouteEdit& m) { const RouteFlight f0 = m.after[0]; m.after.assign(17, f0); }, "17 flights in a list are refused");
    // A forged head: counts that promise more than the bytes hold.
    std::vector<uint8_t> forged(b, b + n);
    forged[sizeof(Header) + 20 + 3] = 16;  // after count
    expect(decode(forged.data(), forged.size(), back) != Status::Ok && back.after.empty(), "a count the bytes do not hold is refused");
}

/// <summary>The host's flights for these tests: 11 and 12 are in package 0 (flights 0 and 5), the others are alone.</summary>
RouteModel rmodel(uint32_t mission) {
    RouteModel m;
    m.mission_id = mission;
    m.flights = {{11, 0, 0}, {12, 5, 0}, {13, 6, -1}, {40, 1, -1}, {31, 9, -1}};
    for (int i = 0; i < 6; ++i) m.flights.push_back({static_cast<uint16_t>(20 + i), static_cast<uint32_t>(20 + i), -1});
    for (RouteModelFlight& f : m.flights) f.base = {rwp(1, 1)};
    return m;
}

// Note: never nest t.submit(redit(...), seat, leads) inside expect(...): MSVC x86 Release miscompiles a call whose argument
// list holds a call with a by-value class argument (the callee reads shifted arguments). Take the result in a local first.
void route_table_tests() {
    tprintf("route edits: the host's table\n");
    RouteTable t;
    SeatLeads leads;
    leads.add(seat_of(0, 1));  // flight 0: the lowest human seat is member 1
    leads.add(seat_of(0, 3));
    leads.add(seat_of(1, 0));
    const RouteEdit a = redit(77, 0, {rflight(11, 0, {rwp(1, 1), rwp(2, 2)}), rflight(12, 5, {rwp(3, 1)})});
    auto sub = [&](const RouteEdit& e, int seat) { return t.submit(e, seat, leads); };
    RouteResult res = sub(a, kLoadoutSenderHost);
    expect(res == RouteResult::NoMission, "no mission: nothing is taken");
    t.reset(77);
    res = sub(a, seat_of(0, 1));
    expect(res == RouteResult::NoModel, "no model of the mission: a pilot's edit is refused");
    res = sub(a, kLoadoutSenderHost);
    expect(res == RouteResult::NoModel, "no model of the mission: the host's edit is refused too");
    t.set_model(rmodel(76));
    res = sub(a, seat_of(0, 1));
    expect(res == RouteResult::NoModel, "a model of another mission does not count");
    t.set_model(rmodel(77));
    res = sub(a, seat_of(0, 1));
    expect(res == RouteResult::NotPackage, "a pilot's edit of his own flight plus another flight of his package is refused");
    res = sub(a, kLoadoutSenderHost);
    expect(res == RouteResult::Stored && t.seq() == 1 && t.size() == 1, "the host's edit of two flights is stored and numbered");
    res = sub(redit(78, 1, {rflight(11, 0, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::WrongMission, "an edit for another mission is refused");
    RouteEdit ep = redit(77, 1, {rflight(11, 0, {rwp(1, 1)})});
    ep.epoch = static_cast<uint8_t>(t.epoch() + 1);
    res = sub(ep, seat_of(0, 1));
    expect(res == RouteResult::WrongEpoch, "an edit of another table generation is refused");
    res = sub(redit(77, 1, {rflight(11, 0, {rwp(1, 1)})}), seat_of(0, 3));
    expect(res == RouteResult::NotLead, "a wingman is not the lead");
    res = sub(redit(77, 1, {rflight(11, 0, {rwp(1, 1)})}), -1);
    expect(res == RouteResult::NotLead, "a pilot without a seat is not the lead");
    res = sub(redit(77, 1, {rflight(40, 1, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::NotLead, "the lead of flight 0 may not edit flight 1");
    res = sub(redit(77, 1, {rflight(13, 0, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::Invalid, "a section under another flight's key is refused (the lead cannot rewrite another flight)");
    res = sub(redit(77, 1, {rflight(11, 3, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::Invalid, "a flight_key the model does not hold for the section is refused");
    res = sub(redit(77, 1, {rflight(99, 0, {rwp(1, 1)})}), kLoadoutSenderHost);
    expect(res == RouteResult::Invalid, "a section the model does not hold is refused, the host's too");
    RouteEdit bogus = redit(77, 1, {rflight(11, 0, {rwp(1, 1)})});
    bogus.before = {rflight(99, 0, {rwp(1, 1)})};
    res = sub(bogus, seat_of(0, 1));
    expect(res == RouteResult::Invalid, "a before flight the model does not hold is refused");
    res = sub(redit(77, 1, {rflight(11, 0, {rwp(1, 1)}), rflight(13, 6, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::NotPackage, "another flight that is not in the lead's package is refused");
    res = sub(redit(77, 1, {rflight(11, 0, {rwp(1, 1)}), rflight(11, 0, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::Invalid, "a section twice in one edit is refused");
    res = sub(redit(77, 0, {rflight(11, 0, {rwp(1, 1)})}), seat_of(0, 1));
    expect(res == RouteResult::Stale, "a base older than the newest edit of a touched flight is stale");
    res = sub(redit(77, 99, {rflight(40, 1, {rwp(1, 1)})}), seat_of(1, 0));
    expect(res == RouteResult::Stale, "a base newer than the table's own number is refused");
    res = sub(redit(77, 0, {rflight(40, 1, {rwp(1, 1)})}), seat_of(1, 0));
    expect(res == RouteResult::Stored && t.seq() == 2, "an old base is fine when no touched flight changed since (flight 1's lead, its own flight)");
    res = sub(redit(77, 0, {rflight(12, 5, {rwp(1, 1)})}), kLoadoutSenderHost);
    expect(res == RouteResult::Stale, "the host faces the stale check too");
    RouteEdit su = redit(77, 0, {rflight(12, 5, {rwp(1, 1)})}, RouteKind::Undo);
    su.undoes = 1;
    res = sub(su, kLoadoutSenderHost);
    expect(res == RouteResult::Stale, "a host Undo with a stale base is refused");
    res = sub(redit(77, 0, {rflight(12, 5, {rwp(1, 1)})}, RouteKind::LineUp), kLoadoutSenderHost);
    expect(res == RouteResult::Stale, "a host line-up with a stale base is refused");
    RouteEdit pu = redit(77, 2, {rflight(11, 0, {rwp(1, 1)})}, RouteKind::Undo);
    pu.undoes = 1;
    res = sub(pu, seat_of(0, 1));
    expect(res == RouteResult::HostOnly, "a pilot's Undo is refused");
    res = sub(pu, kLoadoutSenderHost);
    expect(res == RouteResult::Stored && t.seq() == 3, "the host's Undo is stored");
    RouteEdit nu = redit(77, 3, {rflight(11, 0, {rwp(1, 1)})}, RouteKind::Undo);
    nu.undoes = 99;
    res = sub(nu, kLoadoutSenderHost);
    expect(res == RouteResult::NoUndoTarget, "an Undo of an entry that is not there is refused");
    res = sub(redit(77, 3, {rflight(31, 9, {rwp(1, 1)})}, RouteKind::LineUp), kLoadoutSenderHost);
    expect(res == RouteResult::Stored && t.seq() == 4, "the host's line-up skips the lead and package checks");
    RouteEdit tiny = redit(77, 4, {rflight(11, 0, {rwp(1, 1)})});
    tiny.summary = std::string(200, 'x');
    res = sub(tiny, kLoadoutSenderHost);
    expect(res == RouteResult::Invalid, "a malformed edit is refused");
    {
        RouteTable u;
        u.reset(77);
        u.set_model(rmodel(77));
        SeatLeads l6;
        l6.add(seat_of(6, 0));
        RouteWaypoint dep = rwp(1, 2), nav = rwp(2, 3);
        dep.cmd = 1;
        const RouteEdit base = redit(77, 0, {rflight(13, 6, {dep, nav})});
        RouteResult r = u.submit(base, kLoadoutSenderHost, l6);
        expect(r == RouteResult::Stored, "fixed points: the host's first state is stored");
        RouteEdit moved_dep = redit(77, 1, {rflight(13, 6, {dep, nav})});
        moved_dep.after[0].wps[0].x += 50;
        r = u.submit(moved_dep, seat_of(6, 0), l6);
        expect(r == RouteResult::FixedPoint, "a pilot's edit that moves a Depart point is refused");
        RouteEdit moved_wp = redit(77, 1, {rflight(13, 6, {dep, nav})});
        moved_wp.after[0].wps[1].x += 50;
        r = u.submit(moved_wp, seat_of(6, 0), l6);
        expect(r == RouteResult::Stored, "a pilot's edit that moves a Waypoint is taken");
        RouteEdit moved_leg = redit(77, 2, {rflight(13, 6, {dep, nav})});
        moved_leg.after[0].wps[1].speed += 10;
        r = u.submit(moved_leg, seat_of(6, 0), l6);
        expect(r == RouteResult::FixedPoint, "a pilot's edit of the speed stored after Depart is refused");
        RouteEdit host_leg = redit(77, 2, {rflight(13, 6, {dep, nav})});
        host_leg.after[0].wps[1].speed += 10;
        r = u.submit(host_leg, kLoadoutSenderHost, l6);
        expect(r == RouteResult::Stored, "the host may change the speed after Depart");
        RouteEdit host_dep = redit(77, 3, {rflight(13, 6, {dep, nav})});
        host_dep.after[0].wps[0].x += 50;
        r = u.submit(host_dep, kLoadoutSenderHost, l6);
        expect(r == RouteResult::Stored, "the host may move a Depart point");
    }
    {
        // Fixed points keep their neighbours: nothing new between Takeoff and Depart or inside the landing sequence.
        RouteWaypoint to = rwp(1, 2), dep = rwp(2, 2), nav = rwp(3, 3), ap = rwp(4, 2), lu = rwp(5, 2);
        to.cmd = 0;
        dep.cmd = 1;
        ap.cmd = 6;
        lu.cmd = 7;
        const std::vector<RouteWaypoint> start = {to, dep, nav, ap, lu};
        auto try_insert = [&](size_t at) {
            RouteTable u;
            u.reset(77);
            u.set_model(rmodel(77));
            SeatLeads l6;
            l6.add(seat_of(6, 0));
            if (u.submit(redit(77, 0, {rflight(13, 6, start)}), kLoadoutSenderHost, l6) != RouteResult::Stored) return RouteResult::Invalid;
            RouteEdit e = redit(77, 1, {rflight(13, 6, start)});
            e.after[0].wps.insert(e.after[0].wps.begin() + static_cast<std::ptrdiff_t>(at), rwp(9, 4));
            return u.submit(e, seat_of(6, 0), l6);
        };
        expect(try_insert(1) == RouteResult::FixedPoint, "a pilot's Waypoint between Takeoff and Depart is refused");
        expect(try_insert(4) == RouteResult::FixedPoint, "a pilot's Waypoint between Approach and Line-up is refused");
        expect(try_insert(2) == RouteResult::Stored, "a pilot's Waypoint between Depart and the next normal point is taken");
    }
    {
        // No table entry: the baseline is the host's own copy of the file's flight; the pilot's `before` counts for nothing.
        RouteTable w;
        w.reset(77);
        RouteModel mdl = rmodel(77);
        RouteWaypoint dep = rwp(1, 2), nav = rwp(2, 3);
        dep.cmd = 1;
        for (RouteModelFlight& f : mdl.flights)
            if (f.section == 13) f.base = {dep, nav};
        w.set_model(mdl);
        SeatLeads l6;
        l6.add(seat_of(6, 0));
        RouteEdit forged = redit(77, 0, {rflight(13, 6, {dep, nav})});
        forged.after[0].wps[0].x += 50;
        forged.before = forged.after;
        RouteResult r = w.submit(forged, seat_of(6, 0), l6);
        expect(r == RouteResult::FixedPoint, "a pilot's before that equals a moved Depart does not make the move legal");
        RouteEdit fine = redit(77, 0, {rflight(13, 6, {dep, nav})});
        fine.after[0].wps[1].x += 50;
        r = w.submit(fine, seat_of(6, 0), l6);
        expect(r == RouteResult::Stored, "with no table entry a Waypoint move is checked against the host's copy and taken");
        RouteTable nb;
        nb.reset(77);
        RouteModel bare = rmodel(77);
        for (RouteModelFlight& f : bare.flights) f.base.clear();
        nb.set_model(bare);
        r = nb.submit(redit(77, 0, {rflight(13, 6, {rwp(1, 1)})}), seat_of(6, 0), l6);
        expect(r == RouteResult::FixedPoint, "no host copy and no table entry: a pilot's edit is refused");
    }
    {
        RouteTable u;
        u.reset(77);
        u.set_model(rmodel(77));
        SeatLeads l6;
        l6.add(seat_of(6, 0));
        const RouteResult alone = u.submit(redit(77, 0, {rflight(13, 6, {rwp(1, 1)})}), seat_of(6, 0), l6);
        const RouteResult mixed = u.submit(redit(77, 1, {rflight(13, 6, {rwp(1, 1)}), rflight(11, 0, {rwp(1, 1)})}), seat_of(6, 0), l6);
        expect(alone == RouteResult::Stored && mixed == RouteResult::NotPackage, "a flight in no package is edited alone");
    }
    std::vector<RouteFlight> many;
    for (int i = 0; i < 6; ++i) many.push_back(rflight(20 + i, 20 + i, std::vector<RouteWaypoint>(44, rwp(1, 1))));
    res = sub(redit(77, 4, many), kLoadoutSenderHost);
    expect(res == RouteResult::TooBig, "an edit over the size cap is refused");
    const std::vector<RouteEdit> all = t.since(0);
    expect(all.size() == 4 && all[0].seq == 1 && all[1].seq == 2 && all[2].kind == RouteKind::Undo && all[2].undoes == 1 && all[3].kind == RouteKind::LineUp,
           "since keeps the host's order and the Undo names what it undoes");
    expect(all[0].before.empty() && all[2].before.size() == 1 && all[2].before[0].section == 11 && all[2].before[0].wps.size() == 2,
           "the host fills before with the table's newest state of each touched flight, none for a flight still as in the file");
    expect(t.since(2).size() == 2 && t.since(0, 3).size() == 3 && t.since(4).empty(), "since gives what is numbered after, at most max");
    // A pilot cannot fill the table: a share each, and a reserve for the host.
    {
        RouteTable q;
        q.reset(1);
        q.set_model(rmodel(1));
        size_t stored[4] = {};
        for (uint32_t o = 0; o < 4; ++o)
            for (int i = 0; i < 80; ++i) {
                RouteEdit e = redit(1, q.seq(), {rflight(11, 0, {rwp(1, 1)})});
                e.origin = 0x100 + o;
                if (q.submit(e, seat_of(0, 1), leads) == RouteResult::Stored) ++stored[o];
            }
        RouteEdit more = redit(1, q.seq(), {rflight(11, 0, {rwp(1, 1)})});
        more.origin = 0x200;
        const RouteResult pilot = q.submit(more, seat_of(0, 1), leads);
        expect(stored[0] == RouteTable::kMaxPerOrigin && stored[1] == RouteTable::kMaxPerOrigin && stored[2] == RouteTable::kMaxPerOrigin &&
                   stored[3] == RouteTable::kMaxEntries - RouteTable::kHostReserve - 3 * RouteTable::kMaxPerOrigin &&
                   pilot == RouteResult::Full,
               "one pilot holds at most 64 entries and the pilots together leave the host's reserve");
        RouteResult last = RouteResult::Stored;
        size_t host_stored = 0;
        for (size_t i = 0; i <= RouteTable::kHostReserve; ++i) {
            RouteResult h = q.submit(redit(1, q.seq(), {rflight(11, 0, {rwp(1, 1)})}), kLoadoutSenderHost, leads);
            if (h == RouteResult::Stored) ++host_stored;
            last = h;
        }
        expect(host_stored == RouteTable::kHostReserve && last == RouteResult::Full && q.size() == RouteTable::kMaxEntries,
               "the host can still add its entries (Undo, line-up) into the reserve, up to kMaxEntries");
    }
    // A new mission empties it, and the model; the numbers keep counting, the generation changes.
    const uint8_t gen = t.epoch();
    t.reset(80);
    expect(t.size() == 0 && t.seq() == 4 && t.epoch() != gen, "a new mission empties the table and changes its generation");
    res = sub(redit(80, 4, {rflight(11, 0, {rwp(1, 1)})}), kLoadoutSenderHost);
    expect(res == RouteResult::NoModel, "the new mission has no model until the host publishes it");
    t.set_model(rmodel(80));
    res = sub(redit(80, 4, {rflight(11, 0, {rwp(1, 1)})}), kLoadoutSenderHost);
    expect(res == RouteResult::Stored && t.seq() == 5, "the new mission's first edit is next in line");
    // A pilot's copy.
    RouteTable c;
    RouteEdit r = redit(77, 0, {rflight(11, 0, {rwp(1, 1)})});
    r.seq = 3;
    r.epoch = 2;
    expect(c.store_remote(r) && c.seq() == 3 && c.mission() == 77 && c.epoch() == 2, "a pilot keeps what the host sent");
    expect(!c.store_remote(r), "an entry no newer than the held number is ignored");
    RouteEdit r2 = r;
    r2.seq = 4;
    expect(c.store_remote(r2) && c.size() == 2 && c.since(3).size() == 1, "a newer entry is kept after it, in order");
    RouteEdit r3 = r;
    r3.mission_id = 78;
    r3.seq = 5;
    expect(c.store_remote(r3) && c.size() == 1 && c.mission() == 78, "an entry of another mission starts the copy over");
    c.adopt_epoch(9);
    expect(c.size() == 0 && c.mission() == 0 && c.epoch() == 9, "another generation drops the held entries");
    c.clear_all();
    expect(c.seq() == 0 && c.epoch() == 0, "clear_all forgets the count");
}

void route_loopback_tests() {
    tprintf("route edits: through a host and pilots\n");
    HostCore core;
    core.enable_lobby(0x1234u);
    core.start("127.0.0.1", 0, [](const char*) {}, test_key());
    for (int i = 0; i < 2000 && core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    core.lobby_host("ALPHA", -1);
    core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{4, 3});
    core.set_route_model(rmodel(77));
    MissionFetch f1, f2;
    f1.enable_lobby("BRAVO", 0x1234u);
    f2.enable_lobby("CHARLIE", 0x1234u);
    f1.start("127.0.0.1", core.port(), 0x11u, test_auth(), nullptr, 400);
    f2.start("127.0.0.1", core.port(), 0x22u, test_auth(), nullptr, 400);
    auto wait = [&](auto pred) {
        for (int i = 0; i < 1000 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return pred();
    };
    LobbyRosterMsg r1{}, r2{};
    uint32_t rtt = 0;
    wait([&] { return f1.roster(&r1, &rtt) && f2.roster(&r2, &rtt) && r1.your_seat != kNoSeat && r2.your_seat != kNoSeat; });
    expect((r1.your_seat == 0 && r2.your_seat == 1) || (r1.your_seat == 1 && r2.your_seat == 0),
           "the pilots sit in members 0 and 1 of flight 0 (the one in member 0 is the lead)");
    MissionFetch& lead = r1.your_seat == 0 ? f1 : f2;
    MissionFetch& wing = r1.your_seat == 0 ? f2 : f1;
    const uint32_t lead_tag = r1.your_seat == 0 ? 0x11u : 0x22u;
    const char* lead_name = r1.your_seat == 0 ? "BRAVO" : "CHARLIE";
    uint32_t mission = 0, seq = 0;
    // The lead's edit reaches the host and, from it, the other pilot.
    RouteEdit e1 = redit(77, 0, {rflight(11, 0, {rwp(1, 1), rwp(3, 2)})});
    e1.author = "FAKE";
    e1.summary = "Hold 20 s";
    lead.send_route(e1);
    std::vector<RouteEdit> got2;
    const bool relayed = wait([&] {
        got2 = wing.routes_after(0, &mission, &seq);
        return !got2.empty();
    });
    std::vector<RouteEdit> held = core.routes_after(0, &mission, &seq);
    expect(relayed && held.size() == 1 && held[0].origin == lead_tag && held[0].seq == 1 && mission == 77 && got2[0].origin == lead_tag &&
               got2[0].after.size() == 1 && got2[0].after[0].wps[1].x == 3 && got2[0].epoch == held[0].epoch,
           "the lead's edit is kept by the host and handed to the other pilot with its origin");
    expect(held[0].author == lead_name && got2[0].author == lead_name, "the author is the lobby's callsign of the sender, not the sent text");
    // A wingman's, another mission's and a stale edit are refused; the valid one behind them lands.
    wing.send_route(redit(77, 1, {rflight(11, 0, {rwp(1, 1)})}));
    lead.send_route(redit(99, 1, {rflight(11, 0, {rwp(1, 1)})}));
    lead.send_route(redit(77, 0, {rflight(11, 0, {rwp(1, 1)})}));
    lead.send_route(redit(77, 1, {rflight(11, 0, {rwp(4, 1)})}));
    const bool second = wait([&] { return core.routes_after(0, &mission, &seq).size() == 2; });
    held = core.routes_after(0, &mission, &seq);
    expect(second && held[1].after[0].wps[0].x == 4 && held[1].base_seq == 1, "a wingman's, another mission's and a stale edit are refused");
    // The refused pilots hear why, once.
    RouteResult why = RouteResult::Stored, wing_why = RouteResult::Stored;
    uint32_t why_base = 99, wing_base = 99;
    // route_refusal reads once, so poll it by hand (wait() would read again); each edit may ride its own round.
    bool told = false, wing_told = false;
    for (int i = 0; i < 1000 && !(told && wing_told); ++i) {
        RouteResult w = RouteResult::Stored;
        uint32_t b = 0;
        if (!(told && why == RouteResult::Stale) && lead.route_refusal(&w, &b)) {
            why = w;
            why_base = b;
            told = why == RouteResult::Stale;
        }
        if (!wing_told && wing.route_refusal(&wing_why, &wing_base)) wing_told = true;
        if (!(told && wing_told)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(told && why == RouteResult::Stale && why_base == 0, "the pilot of a stale edit is told so, with the base it had");
    expect(wing_told && wing_why == RouteResult::NotLead && wing_base == 1, "the wingman is told it does not lead");
    RouteResult again = RouteResult::Stored;
    uint32_t again_base = 0;
    expect(!lead.route_refusal(&again, &again_base), "a refusal is told once");
    // Host edits: 12 more, so a pilot joining now needs two rounds (8 an answer).
    for (uint32_t i = 0; i < 12; ++i) {
        RouteEdit h = redit(77, 2 + i, {rflight(11, 0, {rwp(static_cast<float>(10 + i), 1)})});
        h.summary = "host edit";
        if (core.route_local(h) != RouteResult::Stored) break;
    }
    MissionFetch f3;
    f3.enable_lobby("DELTA", 0x1234u);
    f3.start("127.0.0.1", core.port(), 0x33u, test_auth(), nullptr, 400);
    std::vector<RouteEdit> got3;
    const bool late = wait([&] {
        got3 = f3.routes_after(0, &mission, &seq);
        return got3.size() == 14;
    });
    bool ordered = late;
    for (size_t i = 0; i < got3.size(); ++i) ordered = ordered && got3[i].seq == i + 1;
    expect(late && ordered && got3[13].origin == 0 && got3[13].author == "ALPHA" && got3[13].after[0].wps[0].x == 21,
           "a pilot that joins later receives the whole table, in the host's order, 8 an answer");
    // A new mission empties the table. A pilot's edit stamps the generation it holds (from the roster): sent before the new
    // roster arrives it is refused WrongEpoch and the pilot is told; once the roster has come, its next edit is taken.
    // The window is a round wide, so try a few missions until the first edit loses the race against the roster.
    LobbyRosterMsg held_roster{};
    lead.roster(&held_roster, &rtt);
    bool stale_epoch = false;
    uint32_t cur = 77;
    uint32_t next = 0;
    for (uint32_t k = 0; k < 6 && !stale_epoch; ++k) {
        cur = 78 + k;
        core.set_mission(std::vector<uint8_t>(10, static_cast<uint8_t>(2 + k)), cur, 10, SeatPlan{4, 3});
        core.set_route_model(rmodel(cur));
        core.routes_after(0, &mission, &seq);
        next = seq;
        lead.send_route(redit(cur, next, {rflight(11, 0, {rwp(5, 1)})}));
        for (int i = 0; i < 300 && !stale_epoch; ++i) {
            RouteResult w = RouteResult::Stored;
            uint32_t b = 0;
            if (lead.route_refusal(&w, &b)) stale_epoch = w == RouteResult::WrongEpoch;
            if (!stale_epoch && core.routes_after(0, &mission, &seq).size() == 1) break;  // lost the race: stored
            if (!stale_epoch) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        wait([&] {  // the roster with the new generation has come
            LobbyRosterMsg rr{};
            return lead.roster(&rr, &rtt) && rr.mission_id == cur;
        });
    }
    expect(stale_epoch && core.routes_after(0, &mission, &seq).empty() && mission == cur,
           "a pilot's edit made before the new roster arrived carries the old generation: refused WrongEpoch, and the pilot is told");
    const uint32_t old_epoch = held_roster.route_epoch;
    const bool learned = wait([&] {
        LobbyRosterMsg rr{};
        return lead.roster(&rr, &rtt) && rr.route_epoch != old_epoch;
    });
    core.routes_after(0, &mission, &seq);
    lead.send_route(redit(cur, seq, {rflight(11, 0, {rwp(7, 1)})}));
    const bool first = wait([&] { return core.routes_after(0, &mission, &seq).size() == 1; });
    held = core.routes_after(0, &mission, &seq);
    expect(learned && first && held[0].origin == lead_tag && held[0].after[0].wps[0].x == 7,
           "once the roster has brought the generation, the pilot's next edit is taken");
    RouteResult hr = core.route_local(redit(77, 0, {rflight(11, 0, {rwp(1, 1)})}));
    expect(hr == RouteResult::WrongMission, "the host's edits are for the current mission");
    hr = core.route_local(redit(cur, seq, {rflight(12, 5, {rwp(1, 1)})}));
    expect(hr == RouteResult::Stored, "the host's edit of the current mission is taken");
    const bool fresh = wait([&] {
        got2 = wing.routes_after(0, &mission, &seq);
        return mission == cur && got2.size() == 2;
    });
    expect(fresh, "a pilot's copy follows the new mission");
    // While the lobby flies no route edit is taken, the host's or a pilot's; back in the menus they are again.
    core.routes_after(0, &mission, &seq);
    const uint32_t frozen_seq = seq;
    core.set_lobby_launch(1u | kLaunchFlying);
    hr = core.route_local(redit(cur, frozen_seq, {rflight(12, 5, {rwp(2, 1)})}));
    expect(hr == RouteResult::Launched, "the host's route edit is refused while the lobby is flying");
    lead.send_route(redit(cur, frozen_seq, {rflight(11, 0, {rwp(8, 1)})}));
    bool launch_told = false;
    wait([&] {
        RouteResult w{};
        uint32_t b = 0;
        if (lead.route_refusal(&w, &b)) launch_told = w == RouteResult::Launched;
        return launch_told;
    });
    core.routes_after(0, &mission, &seq);
    expect(launch_told && seq == frozen_seq, "a pilot's route edit is refused while flying, the pilot is told, and the table did not move");
    core.set_lobby_launch(1u);
    hr = core.route_local(redit(cur, frozen_seq, {rflight(12, 5, {rwp(2, 1)})}));
    expect(hr == RouteResult::Stored, "route edits are taken again when the lobby is back in the menus");
    // Entries over one datagram cross the link: a pilot's own flight at the waypoint limit (with its before), and the host's
    // line-up of nine flights near the size cap, which the pilot must receive whole.
    core.routes_after(0, &mission, &seq);
    std::vector<RouteWaypoint> big;
    for (int i = 0; i < 44; ++i) big.push_back(rwp(static_cast<float>(100 + i), 1));
    RouteEdit pe = redit(cur, seq, {rflight(11, 0, big)});
    pe.summary = std::string(79, 'p');
    const size_t pe_bytes = route_edit_size(pe);
    lead.send_route(pe);
    const uint32_t pe_base = seq;
    std::vector<RouteEdit> pgot;
    const bool pilot_big = wait([&] {
        pgot = wing.routes_after(pe_base, &mission, &seq);
        return !pgot.empty();
    });
    expect(pe_bytes > 1400 && pilot_big && pgot[0].after.size() == 1 && pgot[0].after[0].wps.size() == 44 && pgot[0].after[0].wps[43].x == 143,
           "a pilot's edit of over one datagram is taken by the host and reaches the other pilot whole");
    core.routes_after(0, &mission, &seq);
    const int secs[9] = {13, 40, 31, 20, 21, 22, 23, 24, 25};
    const int keys[9] = {6, 1, 9, 20, 21, 22, 23, 24, 25};
    size_t per = 44;
    RouteEdit le;
    for (; per > 1; --per) {
        std::vector<RouteFlight> fl;
        for (int i = 0; i < 9; ++i) fl.push_back(rflight(secs[i], keys[i], std::vector<RouteWaypoint>(per, rwp(1, 1))));
        le = redit(cur, seq, fl, RouteKind::LineUp);
        le.before.clear();
        le.summary = "Line-up";
        if (route_edit_size(le) <= 5900) break;
    }
    const size_t le_bytes = route_edit_size(le);
    const uint32_t le_base = seq;
    hr = core.route_local(le);
    std::vector<RouteEdit> lgot;
    const bool lined = wait([&] {
        lgot = wing.routes_after(le_base, &mission, &seq);
        return !lgot.empty();
    });
    expect(le_bytes > 5000 && le_bytes <= kRouteEditMax && hr == RouteResult::Stored && lined && lgot[0].after.size() == 9 &&
               lgot[0].after[8].wps.size() == per,
           "a host line-up entry near the size cap is stored and reaches a pilot whole");
    f1.stop();
    f2.stop();
    f3.stop();
    core.stop(false);
}

void mission_content_tests() {
    tprintf("mission content list (what a shared mission uses)\n");
    namespace hk = LazyWorks::SF2Patch::hooks;
    auto ini = [](const std::string& s) {
        return LazyWorks::SF2Patch::acmi::parse_ini(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    };
    const auto msn = ini("[MissionHeader]\r\nAircraftType=F-105D\r\nMissionMap=GERMANYCE\r\n\r\n"
                         "[AircraftMission001]\r\nAircraftType=F-105D\r\nLoadout=Strike_66\r\n\r\n"
                         "[AircraftMission002]\r\nAircraftType=MiG-17F\r\nLoadout=AirToAir\r\n\r\n"
                         "[AircraftMission003]\r\nAircraftType=MiG-17F\r\nLoadout=AirToAir\r\n\r\n"
                         "[AircraftMission004]\r\nAircraftType=..\\evil\r\nLoadout=X\r\n");
    const hk::MissionUses u = hk::mission_uses(msn);
    expect(u.theatre == "GERMANYCE" && u.aircraft.size() == 3 && u.aircraft[0].first == "F-105D" && u.aircraft[0].second.empty() &&
               u.aircraft[1].second == "Strike_66" && u.aircraft[2].first == "MiG-17F",
           "content: the theatre and each aircraft type with its loadout, once; a bad name is left out");
    {  // The aircraft inis are hashed in a canonical form: cosmetic differences do not count, flight data does.
        using K = hk::AircraftIniKind;
        const std::string main = "[AircraftData]\r\nAircraftDataFile=A_data.ini\r\nCockpitDataFile=A_cockpit.ini\r\n"
                                 "[LOD001]\r\nFilename=A.lod\r\nDistance=100\r\n[Shadow]\r\nCastShadow=TRUE\r\n"
                                 "[TextureSet001]\r\nDirectory=Silver\r\nName=Silver\r\n";
        const auto cm = [&](const std::string& t) { return hk::canonical_aircraft_ini(ini(t), K::Main); };
        expect(cm(main) == cm(main + "[TextureSet018]\r\nDirectory=Mine\r\nName=Livery\r\n") &&
                   cm(main) == cm("[AircraftData]\r\nAircraftDataFile=A_data.ini\r\n[LOD001]\r\nFilename=B.lod\r\n"),
               "content hash: a livery, model or cockpit reference in the main ini does not change it");
        expect(cm(main) != cm(main + "[AircraftData]\r\nAvionicsDataFilename=other.ini\r\n") &&
                   cm("[AircraftData]\r\nAircraftDataFile=A_data.ini\r\n") != cm("[AircraftData]\r\nAircraftDataFile=B_data.ini\r\n"),
               "content hash: the files the main ini names for gameplay still count");
        const std::string data = "[Sound]\r\nEngineSoundName=JetEngine\r\n[AircraftData]\r\nDestroyedModel=D.LOD\r\nDestroyedEffect=Fire\r\n"
                                 "EmptyMass=12181.4\r\n[Fuselage]\r\nModelNodeName=fuselage_P\r\nCLa=0.1495\r\nAfterburnerEffectSize=2\r\n";
        const auto cd = [&](const std::string& t) { return hk::canonical_aircraft_ini(ini(t), K::Data); };
        expect(cd(data) == cd("[AircraftData]\r\nEmptyMass=12181.4\r\n[Fuselage]\r\nModelNodeName=fuselage_P\r\nCLa=0.1495\r\n"),
               "content hash: sounds, effects and the destroyed model in the data ini do not change it");
        expect(cd(data) != cd(data + "[Fuselage]\r\nCLa=0.15\r\n") && cd(data) != cd("[AircraftData]\r\nEmptyMass=12000\r\n[Fuselage]\r\nModelNodeName=fuselage_P\r\nCLa=0.1495\r\n") &&
                   cd(data) != cd("[AircraftData]\r\nEmptyMass=12181.4\r\n[Fuselage]\r\nModelNodeName=other\r\nCLa=0.1495\r\n"),
               "content hash: a flight-model value or a model node name still changes it");
        expect(cd("[B]\r\nX=1\r\nY=2\r\n[A]\r\nz=3\r\n") == cd("; note\r\n[a]\r\n\r\nZ = 3 \r\n[b]\r\ny=2\r\nx=1\r\n"),
               "content hash: section and key order, case, spaces and comments do not matter");
        expect(cd("[Gun]\r\nFireSound=1\r\nMuzzleEffect=2.5\r\n") != cd("[Gun]\r\n") &&
                   cd("[Gun]\r\nFireSound=gun\r\nMuzzleEffect=\r\nAfterburnerEffectSize=3\r\n") == cd("[Gun]\r\n"),
               "content hash: a numeric sound or effect key still counts; a named one and any effectsize do not");
        expect(hk::canonical_aircraft_ini(ini("[Sound]\r\nEngineSoundName=x\r\n"), K::Data) != std::string(),
               "content hash: a present ini that is all left out differs from a missing file (empty)");
        const std::string ansi = "[AircraftData]\r\nEmptyMass=12181.4\r\n";
        std::string u16 = "\xff\xfe";
        for (char c : ansi) {
            u16 += c;
            u16 += '\0';
        }
        const auto w16 = LazyWorks::SF2Patch::acmi::parse_ini(reinterpret_cast<const uint8_t*>(u16.data()), u16.size());
        expect(hk::canonical_aircraft_ini(w16, K::Data) == cd(ansi), "content hash: a UTF-16 file and the same text in ANSI hash alike");
        expect(hk::canonical_aircraft_ini(ini("[Sound]\r\nEngineSoundName=x\r\n"), K::Other) == "#ini\n[sound]\nenginesoundname=x\n",
               "content hash: a loadout or avionics ini leaves nothing out");
    }
    const auto lo = ini("[Strike_66]\r\nLoadout[01].WeaponType=M117\r\nLoadout[01].RackType=MER_F105\r\n"
                        "Loadout[02].WeaponType=M117\r\nLoadout[03].Quantity=2\r\n[AirToAir]\r\nLoadout[06].WeaponType=AIM-9B\r\n");
    const auto w = hk::loadout_weapons(lo, "Strike_66");
    expect(w.size() == 2 && w[0] == "M117" && w[1] == "MER_F105", "content: the weapons and racks of the mission's loadout section, each once");
    const auto all = hk::loadout_weapons(lo, "Nope");
    const auto def = hk::loadout_weapons(ini("[Default]\r\nLoadout[01].WeaponType=Mk82\r\n[Other]\r\nLoadout[01].WeaponType=Mk84\r\n"), "");
    bool none = false;
    hk::loadout_weapons(lo, "Nope", nullptr, &none);
    expect(all.empty() && none && def.size() == 1 && def[0] == "Mk82",
           "content: no loadout section named: the [Default] one, else none (not every section)");
    const auto ty = ini("[TargetType001]\r\nName=barrack1\r\nUseGroundObject=FALSE\r\n[TargetType002]\r\nName=SA-2\r\n"
                        "UseGroundObject=TRUE\r\n[TargetType003]\r\nName=sa-2\r\nUseGroundObject=TRUE\r\n");
    const auto g = hk::theatre_ground_objects(ty);
    expect(g.size() == 1 && g[0] == "SA-2", "content: the theatre's ground object types, each once");
    const std::vector<hk::ContentEntry> host = {{'T', "GERMANYCE", 0x11}, {'A', "F-105D", 0x22}, {'A', "F-4E_67", 0x33},
                                                {'W', "AGM-12B", 0x44}, {'G', "SA-2", 0}};
    const std::string lines = hk::format_content(host);
    const auto back = hk::parse_content("# sidecar\nversion=1\n" + lines + "content=X:bad:1\ncontent=A:no-hash:\n");
    expect(back.size() == 5 && back[2].name == "F-4E_67" && back[2].hash == 0x33 && back[4].hash == 0,
           "content: sidecar lines round trip; malformed ones are skipped");
    std::vector<hk::ContentEntry> mine = {{'T', "germanyce", 0x11}, {'A', "F-105D", 0x22}, {'A', "F-4E_67", 0},
                                          {'W', "AGM-12B", 0x45}, {'G', "SA-2", 0}};
    expect(hk::content_diff(host, mine) == "missing: F-4E_67; differs: AGM-12B",
           "content: missing and different entries named; names compare without case; absent on both sides matches");
    mine[2].hash = 0x33;
    mine[3].hash = 0x44;
    expect(hk::content_diff(host, mine).empty(), "content: all the same: nothing to report");
    mine[4].hash = 0x55;
    expect(hk::content_diff(host, mine).empty(), "content: what the host lacks matches whatever this PC has");
    const std::vector<hk::ContentEntry> hp = {{'P', "GroundObjects", 0x77}}, h0 = {{'P', "GroundObjects", 0}};
    expect(hk::content_diff(hp, {{'P', "GroundObjects", 0x77}}).empty() &&
               hk::content_diff(hp, {{'P', "GroundObjects", 0x78}}) == "differs: ground objects" &&
               hk::content_diff(h0, {{'P', "GroundObjects", 0}}) == "differs: ground objects (could not be compared)" &&
               hk::parse_content("content=P:GroundObjects:77\n").size() == 1,
           "content: the ground object pool must match; unreadable on either side never matches");
    expect(hk::content_name_ok("F-4E (USAF)") && !hk::content_name_ok(" lead") && !hk::content_name_ok("a\\b") &&
               !hk::content_name_ok(std::string(65, 'x')),
           "content: names with spaces inside are kept; path characters, edge spaces and long names are not");
    std::vector<hk::ContentEntry> many;
    for (int i = 0; i < 7; ++i) many.push_back({'W', "W" + std::to_string(i), 1});
    expect(hk::content_diff(many, {}, 4) == "missing: W0, W1, W2, W3; and 3 more", "content: at most four named");
    // The host's check of a joined pilot, from the pilot's inventory.
    const std::vector<hk::ContentEntry> mis = {{'T', "GERMANYCE", 0x11}, {'A', "MiG-17F", 0x21}, {'A', "F-105D", 0x22},
                                               {'W', "AGM-12B", 0x44}, {'P', "GroundObjects", 0x77}};
    const std::vector<std::string> pool = {"SA-2", "ZSU-23"};
    std::vector<hk::ContentEntry> inv = {{'A', "mig-17f", 0x21}, {'A', "F-105D", 0x22}, {'A', "Other", 9}, {'G', "SA-2", 5}, {'G', "zsu-23", 6}};
    expect(hk::host_check_pilot(mis, pool, inv).empty(),
           "host check: same aircraft hashes and ground types (names without case); theatre and weapons are not checked");
    inv[0].hash = 0x20;
    expect(hk::host_check_pilot(mis, pool, inv) == "differs: MiG-17F", "host check: a different aircraft hash");
    inv.erase(inv.begin());
    expect(hk::host_check_pilot(mis, pool, inv) == "missing: MiG-17F", "host check: an aircraft the pilot lacks");
    inv.insert(inv.begin(), {'A', "MiG-17F", 0x21});
    inv.push_back({'G', "Extra", 7});
    expect(hk::host_check_pilot(mis, pool, inv) == "differs: ground objects", "host check: a ground type the host lacks changes the pool");
    inv.pop_back();
    inv.pop_back();
    expect(hk::host_check_pilot(mis, pool, inv) == "differs: ground objects", "host check: a ground type the pilot lacks changes the pool");
    expect(hk::host_check_pilot(mis, {}, inv).empty(), "host check: no pool to compare with leaves it out");
    std::vector<hk::ContentEntry> wide = {{'A', "MiG-17F", 0x21}, {'A', "F-105D", 0x22}, {'G', "SA-2", 5}, {'G', "zsu-23", 6}, {'G', "Extra", 7}};
    expect(hk::host_check_pilot(mis, pool, wide, true).empty() && hk::host_check_pilot(mis, pool, wide, false) == "differs: ground objects",
           "host check: a filtered pool is the shared set, so the pilot's extra ground types do not count");
    wide.erase(wide.begin() + 3);
    expect(hk::host_check_pilot(mis, pool, wide, true) == "differs: ground objects", "host check: a shared type the pilot lacks still counts");
    hk::HostCheckCache cache;
    expect(cache.store(1, 5, 1, "missing: X") && cache.store(2, 5, 1, "") && !cache.fresh(3, 5, 1) &&
               cache.fresh(1, 5, 1) && cache.fresh(2, 5, 1) && *cache.diff(1) == "missing: X" && cache.diff(2)->empty(),
           "host check: two pilots with one callsign are separate results, by tag");
    expect(!cache.fresh(1, 5, 2) && !cache.store(1, 5, 2, "missing: X") && cache.fresh(1, 5, 2) && cache.store(1, 5, 3, "") &&
               cache.store(1, 6, 3, ""),
           "host check: a recompute with the same result is not logged again; a new result or mission is");
    cache.prune({2});
    expect(!cache.fresh(1, 6, 3) && cache.diff(1) == nullptr && cache.fresh(2, 5, 1) && cache.store(1, 6, 3, ""),
           "host check: a pilot that left is forgotten, and logs again when it returns");
    expect(hk::host_warning_text({}, {"Viper"}) == "Viper: not checked yet." && hk::host_warning_text({}).empty(),
           "host warning: pilots not checked yet are named");
    inv[0].hash = 0;
    inv.pop_back();
    expect(hk::host_check_pilot(mis, pool, inv) == "missing: MiG-17F; differs: ground objects",
           "host check: aircraft and pool together");
    expect(hk::host_warning_text({}).empty() &&
               hk::host_warning_text({{"Phantom", "differs: MiG-17F; ground objects"}}) ==
                   "Phantom cannot fly this mission: differs: MiG-17F; ground objects." &&
               hk::host_warning_text({{"A", "x"}, {"B", "y"}}).find("2 pilots cannot fly this mission: A, B") == 0 &&
               hk::host_warning_text({{"A", "x"}, {"B", "y"}, {"C", "z"}, {"D", "w"}}).find("A, B, C, +1 more") != std::string::npos,
           "host warning: none, one pilot with the details, several named");
}

void gen_filter_tests() {
    tprintf("generator filter (shared types)\n");
    namespace hk = LazyWorks::SF2Patch::hooks;
    // The type managers we call: the analysed slots, as SingleMission calls them (+0x3bc40 aircraft get at +0x14,
    // +0x23d10 ground get at +0x10, count at slot 0), and objects that are factory + 4 (factory slot +0x10).
    expect(hk::kAircraftTypes.get_slot * 4 == 0x14 && hk::kGroundTypes.get_slot * 4 == 0x10 && hk::kAircraftTypes.count_slot == 0 &&
               hk::kGroundTypes.count_slot == 0 && hk::kAircraftTypes.object == 0xa7710 + 4 && hk::kGroundTypes.object == 0x4b290 + 4,
           "filter: the type managers' slots and objects as analysed");
    const std::vector<hk::ContentEntry> host = {{'A', "F-4E", 1}, {'A', "F-105D", 2}, {'G', "SA-2", 3}, {'G', "ZSU-23", 4},
                                                {'W', "AIM-9B", 5}, {'A', "Mirage", 0}};
    const std::vector<hk::ContentEntry> c1 = {{'A', "f-4e", 1}, {'A', "F-105D", 9}, {'G', "SA-2", 3}, {'G', "ZSU-23", 4}, {'A', "MiG-21", 7}};
    const std::vector<hk::ContentEntry> c2 = {{'A', "F-4E", 1}, {'G', "SA-2", 3}};
    const hk::SharedTypes s = hk::intersect_inventories({host, c1, c2});
    expect(s.aircraft == std::vector<std::string>{"f-4e"} && s.ground == std::vector<std::string>{"sa-2"} && s.ordered.size() == 2,
           "filter: only types every inventory has with the same hash (case-insensitive; hash 0 is not had)");
    const hk::SharedTypes alone = hk::intersect_inventories({host});
    expect(alone.aircraft.size() == 2 && alone.ground.size() == 2 && alone.ordered[1].name == "f-105d",
           "filter: the host alone keeps what it has, in its record order");
    const std::string lines = hk::format_shared(alone);
    const hk::SharedTypes back = hk::parse_shared("# x\n" + lines + "shared=X:bad:1\nshared=A:..\\evil:2\nshared=A:nohash:\ncontent=A:F-4E:1\n");
    expect(lines == "shared=A:f-4e:00000001\nshared=A:f-105d:00000002\nshared=G:sa-2:00000003\nshared=G:zsu-23:00000004\n" &&
               back.ordered.size() == 4 && back.ordered[1].hash == 2 && back.ground == alone.ground,
           "filter: shared lines keep the order and the hashes; malformed and unsafe ones are skipped");
    expect(hk::shared_has(s.aircraft, "F-4E") && !hk::shared_has(s.aircraft, "F-105D") && hk::parse_shared("").empty(),
           "filter: lookups ignore case; no lines, no filter");
    // Every PC's records must give the host's shared sequence.
    const std::vector<hk::ContentEntry> same = {{'A', "MiG-21", 7}, {'A', "F-4E", 1}, {'A', "F-105D", 2}, {'G', "SA-2", 3}, {'G', "ZSU-23", 4}};
    const std::vector<hk::ContentEntry> swapped = {{'A', "F-105D", 2}, {'A', "F-4E", 1}, {'G', "SA-2", 3}, {'G', "ZSU-23", 4}};
    const std::vector<hk::ContentEntry> other = {{'A', "F-4E", 1}, {'A', "F-105D", 8}, {'G', "SA-2", 3}, {'G', "ZSU-23", 4}};
    const std::vector<hk::ContentEntry> lacks = {{'A', "F-4E", 1}, {'A', "F-105D", 2}, {'G', "SA-2", 3}};
    expect(hk::verify_shared_order(alone, same).empty(), "order: other types of this PC's in between do not matter");
    expect(hk::verify_shared_order(alone, swapped) == "the type order differs at f-4e", "order: the same types in another order are refused");
    expect(hk::verify_shared_order(alone, other) == "f-105d differs" && hk::verify_shared_order(alone, lacks) == "zsu-23 is missing",
           "order: a different version or a missing type is refused");
    // A mission the host did not generate: only the ground objects are limited, aircraft stay available.
    const hk::SharedTypes g = hk::intersect_inventories({host, c1, c2}, true);
    expect(g.ground_only && !g.empty() && g.aircraft.empty() && g.ground == std::vector<std::string>{"sa-2"} && g.ordered.size() == 1,
           "ground-only filter: the ground objects every inventory has, no aircraft");
    const hk::SharedTypes none = hk::intersect_inventories({host, {{'A', "F-4E", 1}}}, true);
    expect(none.ground_only && !none.empty() && none.ordered.empty(), "ground-only filter: no shared ground types still filters");
    const std::string gl = hk::format_shared(g);
    const hk::SharedTypes gb = hk::parse_shared("# x\n" + gl + "content=A:F-4E:1\n");
    expect(gl == "shared=ground-only\nshared=G:sa-2:00000003\n" && gb.ground_only && gb.ordered.size() == 1 && gb.ground == g.ground &&
               gb.aircraft.empty() && !hk::parse_shared(hk::format_shared(s)).ground_only,
           "ground-only filter: format and parse round trip; a full set is not ground-only");
    expect(hk::verify_shared_order(g, {{'A', "MiG-21", 7}, {'G', "ZSU-23", 4}, {'G', "SA-2", 3}}).empty() &&
               hk::verify_shared_order(g, {{'G', "SA-2", 8}}) == "sa-2 differs",
           "ground-only filter: the order check skips aircraft and checks ground objects");
    // Host check with a ground-only pool: extra ground types of the client do not count; a missing aircraft still shows.
    const std::vector<hk::ContentEntry> mis = {{'A', "F-4E", 1}, {'G', "SA-2", 3}, {'P', "", 77}};
    const std::vector<std::string> gpool = {"SA-2"};
    const std::vector<hk::ContentEntry> client = {{'A', "F-4E", 1}, {'G', "SA-2", 3}, {'G', "Other", 5}};
    expect(hk::host_check_pilot(mis, gpool, client, true).empty(), "ground-only host check: the client's extra ground types do not count");
    expect(hk::host_check_pilot(mis, gpool, {{'G', "SA-2", 3}}, true) == "missing: F-4E", "ground-only host check: a missing aircraft is still reported");
    // What a v20 parse (no ground-only line) makes of a ground-only sidecar: a full filter with no aircraft. This is why
    // the protocol is v21 (now v22): such a client would hide every aircraft.
    const std::string old_text = gl.substr(gl.find("shared=G"));
    const hk::SharedTypes old_view = hk::parse_shared(old_text);
    expect(!old_view.ground_only && old_view.aircraft.empty() && !old_view.empty(), "v20 parse: a ground-only set reads as a full filter without aircraft");
    expect(hk::intersect_inventories({host, {{'A', "F-4E", 1}}}, true).ground.empty(), "ground-only with no shared ground type has no ground names (the host does not arm it)");
    // The pickers' fallback with the unshared records hidden: the same on a PC that has the unshared type and one
    // that does not.
    std::vector<int> cand;
    // PC A: records [X (unshared, year 1966), Y (shared, 1960)]; PC B: [Y]. Category 5, no weights, mission year 1967.
    const int a = hk::model_ground_fallback({5, 5}, {0, 0}, {true, true}, {1966, 1960}, {true, false}, 5, 1967, true, &cand);
    const int b = hk::model_ground_fallback({5}, {0}, {true}, {1960}, {false}, 5, 1967, true, &cand);
    const int a_open = hk::model_ground_fallback({5, 5}, {0, 0}, {true, true}, {1966, 1960}, {false, false}, 5, 1967, true, &cand);
    expect(a == 1 && b == 0 && a_open == 0, "fallback: with X hidden both PCs fall back to Y (unhidden, A would pick X)");
    cand.clear();
    const int w = hk::model_ground_fallback({5, 5, 6}, {0, 3, 9}, {true, true, true}, {1966, 1960, 1967}, {true, false, false}, 5, 1967, true, &cand);
    expect(w == -1 && cand == std::vector<int>{1}, "fallback: weighted candidates of the category only; hidden ones never");
}

void lobby_flow_splice_tests() {
    tprintf("lobby flow splices (L5: Single Mission and Hangar in a session; L8: Debrief)\n");
    using namespace LazyWorks::SF2Patch::hooks;
    {
        const std::wstring stock =
            L"[DebriefScreen]\r\nMenuItem004=ReflyButton\r\nMenuItem005=ExitButton\r\nMenuItem011=MissionEditorButton\r\n\r\n"
            L"[ReflyButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=\r\nTextPosition=48,694\r\n\r\n"
            L"[ExitButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=MainScreen\r\nTextPosition=976,694\r\n\r\n"
            L"[MissionEditorButton]\r\nMenuItemType=HOTSPOT\r\nPosition=729,588\r\nDestinationMenu=MissionEditor\r\n"
            L"Active=FALSE\r\nEnabled=FALSE\r\n";
        std::wstring h = stock, c = stock;
        expect(screen_item_number(stock, L"DebriefScreen", L"ExitButton") == 5 &&
                   screen_item_number(stock, L"DebriefScreen", L"NoSuchButton") == 0,
               "Debrief: Exit's item number from the screen's list");
        expect(splice_debrief_for_lobby(h, true) == 12 && h.find(L"MenuItem012=LazyLobbyReturn\r\n") != std::wstring::npos &&
                   h.find(L"[LazyLobbyReturn]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyHostScreen\r\n") !=
                       std::wstring::npos,
               "Debrief: a hidden way back to the lobby as the next item");
        expect(splice_debrief_for_lobby(c, false) &&
                   h.find(L"[ExitButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyHostScreen\r\n") != std::wstring::npos &&
                   c.find(L"[ExitButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyJoinScreen\r\n") != std::wstring::npos,
               "Debrief: Exit returns to the host or join screen");
        auto section = [](const std::wstring& s, const wchar_t* name) {
            const size_t b = s.find(name);
            if (b == std::wstring::npos) return std::wstring();
            const size_t e = s.find(L"\n[", b);
            return s.substr(b, e == std::wstring::npos ? std::wstring::npos : e - b);
        };
        const std::wstring refly = section(h, L"[ReflyButton]"), editor = section(h, L"[MissionEditorButton]");
        expect(refly.find(L"TextPosition=4000,4000\r\n") != std::wstring::npos && refly.find(L"Active=FALSE") != std::wstring::npos &&
                   refly.find(L"Enabled=FALSE") != std::wstring::npos &&
                   editor.find(L"Position=4000,4000\r\nDestinationMenu=DebriefScreen\r\nActive=FALSE\r\nEnabled=FALSE\r\n") !=
                       std::wstring::npos,
               "Debrief: Refly and the Mission Editor off the screen");
        std::wstring bad = L"[DebriefScreen]\r\n[ExitButton]\r\nDestinationMenu=MainScreen\r\n";
        const std::wstring before = bad;
        expect(!splice_debrief_for_lobby(bad, true) && bad == before, "Debrief without a Refly section: left stock");
    }
    std::wstring sm = L"[SingleMissionScreen]\r\nMenuItem004=CancelButton\r\nMenuItem009=MissionEditorButton\r\n\r\n"
                      L"[CancelButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=MainScreen\r\n\r\n"
                      L"[MissionEditorButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=MissionEditor\r\n";
    expect(splice_single_mission_for_lobby(sm) &&
               sm.find(L"[CancelButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyHostScreen\r\n") != std::wstring::npos &&
               sm.find(L"[MissionEditorButton]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=MissionEditor\r\n") !=
                   std::wstring::npos &&
               sm.find(L"Active=FALSE") == std::wstring::npos && sm.find(L"4000,4000") == std::wstring::npos,
           "Single Mission: Cancel back to the host screen, the editor's pencil left as it is");
    std::wstring none = L"[Other]\r\n";
    expect(!splice_single_mission_for_lobby(none) && none == L"[Other]\r\n", "an unexpected file stays stock");
    const std::wstring hangar =
        L"[HangarScreen]\r\nMenuItem006=LoadoutButton\r\nMenuItem009=FlyButton\r\nMenuItem011=HangarScreenTitle\r\n"
        L"MenuCodeDLL=HangarScreen.dll\r\n\r\n"
        L"[LoadoutButton]\r\nMenuItemType=TEXTBUTTON\r\nTextStringID=TXT_MENU_LOADOUT\r\n\r\n"
        L"[FlyButton]\r\nMenuItemType=TEXTBUTTON\r\nTextStringID=TXT_MENU_FLY\r\nInfoTextStringID=TXT_MENU_FLY_INFO\r\n";
    std::wstring hh = hangar;
    const int hid = splice_hangar_for_lobby(hh, true);
    expect(hid == 12 && hh.find(L"MenuItem011=HangarScreenTitle\r\nMenuItem012=LazyLobbyReturn\r\n") != std::wstring::npos &&
               hh.find(L"[LazyLobbyReturn]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyHostScreen\r\n") != std::wstring::npos &&
               hh.find(L"TextStringID=TXT_LAZY_LOBBY_DONE\r\n") != std::wstring::npos &&
               hh.find(L"[LoadoutButton]\r\nMenuItemType=TEXTBUTTON\r\nTextStringID=TXT_MENU_LOADOUT\r\n\r\n") != std::wstring::npos,
           "host Hangar: Fly reads Done, a hidden item 12 back to the host screen, Loadout kept");
    std::wstring hc = hangar;
    const int cid = splice_hangar_for_lobby(hc, false);
    expect(cid == 12 && hc.find(L"DestinationMenu=LazyLobbyJoinScreen\r\n") != std::wstring::npos &&
               hc.find(L"TextStringID=TXT_LAZY_LOBBY_READY\r\n") != std::wstring::npos &&
               hc.find(L"[LoadoutButton]\r\nMenuItemType=TEXTBUTTON\r\nTextStringID=TXT_MENU_LOADOUT\r\n\r\n") != std::wstring::npos,
           "client Hangar: Fly reads Ready, back to the join screen, Loadout kept");
    expect(splice_hangar_for_lobby(hc, false) == 0, "a Hangar already spliced is left alone");
}

void sixteen_pilot_tests() {
    tprintf("16 pilots (v14)\n");
    static_assert(kMaxPilots == 16 && kMaxClients == kMaxPilots - 1 && kLobbyRows == kMaxPilots && LobbyBook::kMax == kMaxPilots);
    // roster_16_rows_roundtrip
    LobbyRosterMsg r{};
    r.mission_id = 5;
    r.count = 16;
    for (int i = 0; i < 16; ++i) {
        std::snprintf(r.rows[i].callsign, sizeof(r.rows[i].callsign), "PILOT%02d", i);
        r.rows[i].seat = static_cast<uint8_t>(i);
        r.rows[i].flags = static_cast<uint8_t>(i % 3);
    }
    uint8_t buf[sizeof(LobbyRosterMsg) + 8];
    const size_t n = encode(r, buf, sizeof(buf));
    LobbyRosterMsg back{};
    expect(n == sizeof(LobbyRosterMsg) && n + kSealOverhead <= kEnetMaxPacket && decode(buf, n, back) == Status::Ok &&
               back.count == 16 && std::strcmp(back.rows[15].callsign, "PILOT15") == 0 && back.rows[15].seat == 15,
           "roster_16_rows_roundtrip: 16 rows come back and the sealed roster fits one packet");
    r.count = 17;
    const size_t n17 = encode(r, buf, sizeof(buf));
    expect(n17 == n && decode(buf, n17, back) == Status::BadType, "roster: 17 rows are refused");
    // host_accepts_15_refuses_16th
    LobbyBook book;
    book.set_host("HOST", -1);
    book.set_members(16, 0);
    int ok = 0;
    uint8_t last = kLobbyOk;
    for (uint32_t t = 1; t <= 16; ++t) {
        char cs[16];
        std::snprintf(cs, sizeof(cs), "C%u", t);
        last = book.update(t, cs, false, -1, false, 1000, 0x1000 + t);
        ok += last == kLobbyOk;
    }
    expect(ok == 15 && last == kLobbyFull, "host_accepts_15_refuses_16th: the host and 15 clients fit, the 16th client gets kLobbyFull");
    LobbyRow rows[kLobbyRows];
    expect(book.rows(rows, LobbyBook::kHostTag) == 16, "the lobby lists 16 rows");
    // burst_15_clients_one_tick: the real HostCore rings (no thread) take a full tick, and a second one, with nothing refused.
    {
        HostCore core;
        uint8_t ws[100] = {}, pf[sizeof(ws)] = {};
        size_t pf_ok = 0, ws_ok = 0, ws_bad = 0, pf_bad = 0;
        for (int tick = 0; tick < 2; ++tick) {
            for (uint8_t slot = 0; slot < kMaxClients; ++slot) {
                (core.send_peer_frames(slot, 1, pf, sizeof(pf)) ? pf_ok : pf_bad)++;
                for (int m = 0; m < 4; ++m) (core.send_world(slot, 1, ws, sizeof(ws), false) ? ws_ok : ws_bad)++;
            }
            for (int m = 0; m < 4; ++m) (core.send_world(0, 1, ws, sizeof(ws), false) ? ws_ok : ws_bad)++;  // the joiners' catch-up
        }
        expect(pf_ok == 2 * kMaxClients && pf_bad == 0 && ws_ok == 2 * (kMaxClients * 4 + 4) && ws_bad == 0 &&
                   ws_ok == HostCore::kWorldStatesCap,
               "burst_ring_capacity: 15 PeerFrames and 15 clients' WorldStates plus catch-up fill two ticks of the rings, none refused (no drain here)");
        expect(!core.send_world(0, 1, ws, sizeof(ws), false) && HostCore::kPeerFramesCap == 2 * kMaxClients,
               "burst: the states ring is exactly two ticks deep");
    }
    // loadout_cache_peers_distinct: peers 5, 9 and 15 each get their own cache slot, never our own jet's
    using namespace LazyWorks::SF2Patch::hooks;
    expect(loadout_slot(5) == 5 && loadout_slot(9) == 9 && loadout_slot(15) == 15 && loadout_slot(16) == -1 && loadout_slot(-1) == -1 &&
               kLoadoutSelf == 16 && kLoadoutSelf != loadout_slot(15),
           "loadout_cache_peers_distinct: loadouts from peers 5, 9 and 15 land on distinct avatars, none on the self slot; peer 16 is rejected");
    // peer_index_15_accepted_16_rejected
    expect(valid_peer_id(0) && valid_peer_id(15) && !valid_peer_id(16) && !valid_peer_id(255),
           "peer_index_15_accepted_16_rejected: ids 0..15 are pilots, 16 is not");
}


// A .MSN as the game saves it: UTF-16LE with a byte-order mark.
std::vector<uint8_t> utf16_msn(const char* text) {
    std::vector<uint8_t> out = {0xff, 0xfe};
    for (const char* c = text; *c; ++c) {
        out.push_back(static_cast<uint8_t>(*c));
        out.push_back(0);
    }
    return out;
}

void friendly_flight_seat_tests() {
    tprintf("seats in any friendly flight (v15)\n");
    using namespace LazyWorks::SF2Patch::hooks;
    // seat_wire_roundtrip
    {
        bool all = true;
        for (int f = 0; f < kSeatFlights; ++f)
            for (int m = 0; m < kSeatMembers; ++m) {
                const uint8_t b = seat_byte(Seat{static_cast<uint8_t>(f), static_cast<uint8_t>(m)});
                Seat back{};
                if (f == 63 && m == 3) {
                    all = all && b == kNoSeat;  // 0xff stays "no seat"
                    continue;
                }
                all = all && b == f * 4 + m && seat_from_byte(b, &back) && back.flight == f && back.member == m &&
                      seat_of(f, m) == b;
            }
        Seat none{};
        expect(all && !seat_from_byte(kNoSeat, &none) && seat_byte(Seat{0, 4}) == kNoSeat &&
                   seat_byte(Seat{64, 0}) == kNoSeat && seat_of(2, 4) == -1 && seat_of(-1, 0) == -1 &&
                   seat_wire(-1) == kNoSeat && seat_wire(9) == 9,
               "seat_wire_roundtrip: flight * 4 + member for 64 flights of four, 0xff is no seat");
        // The seat travels in the Welcome and the seat state as that byte.
        WelcomeMsg w{};
        w.seat = seat_byte(Seat{2, 1});
        w.host_seat = seat_byte(Seat{0, 0});
        uint8_t buf[256];
        WelcomeMsg wb{};
        const size_t n = encode(w, buf, sizeof(buf));
        Seat ws{};
        expect(n && decode(buf, n, wb) == Status::Ok && seat_from_byte(wb.seat, &ws) && ws.flight == 2 && ws.member == 1 &&
                   wb.host_seat == 0,
               "seat_wire_roundtrip: a Welcome carries flight 2 member 1 as byte 9");
        SeatStateMsg ss{};
        ss.seat = seat_byte(Seat{5, 3});
        SeatStateMsg sb{};
        const size_t ns = encode(ss, buf, sizeof(buf));
        expect(ns && decode(buf, ns, sb) == Status::Ok && sb.seat == 23, "seat_wire_roundtrip: a seat state keeps seat 23");
    }
    // lobby_lists_seats_of_all_friendly_flights
    {
        const std::vector<uint8_t> msn = utf16_msn(
            "[MissionHeader]\r\nMissionType=STRIKE\r\n[MissionData]\r\nPlayerMissionID=1\r\n"
            "[AircraftMission001]\r\nName=AUSTIN\r\nSize=2\r\nAlignment=FRIENDLY\r\n"
            "[AircraftMission002]\r\nName=DODGE\r\nSize=8\r\nAlignment=FRIENDLY\r\n"
            "[AircraftMission003]\r\nName=A003\r\nSize=4\r\nAlignment=ENEMY\r\n"
            "[AircraftMission004]\r\nName=RAMROD\r\nSize=3\r\nAlignment=friendly\r\n"
            "[GroundMission001]\r\nAlignment=FRIENDLY\r\n");
        const std::vector<SeatFlight> f = friendly_flights(msn);
        expect(f.size() == 3 && f[0].index == 0 && std::strcmp(f[0].callsign, "AUSTIN") == 0 && f[0].members == 2 &&
                   f[1].index == 1 && std::strcmp(f[1].callsign, "DODGE") == 0 && f[1].members == 8 && f[2].index == 3 &&
                   std::strcmp(f[2].callsign, "RAMROD") == 0 && f[2].members == 3,
               "lobby_lists_seats_of_all_friendly_flights: the friendly flights by list position, the enemy one and "
               "ground groups left out");
        const std::vector<uint8_t> seats = flight_seats(f);
        const std::vector<uint8_t> want = {0, 1, 4, 5, 6, 7, 12, 13, 14};
        expect(seats == want, "lobby_lists_seats_of_all_friendly_flights: 2 + 4 (of 8) + 3 seats");
        HostCore core;
        core.enable_lobby(7);
        core.lobby_host("HOST", -1);
        core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{2, 0, 0}, &f);
        const HostCore::LobbyView v = core.lobby_view();
        bool grouped = v.count == 9 && v.flight_count == 3 && v.host_seat == 0;
        for (size_t i = 0; grouped && i < v.count; ++i) grouped = v.rows[i].seat == want[i];
        expect(grouped && v.flights[1].index == 1 &&
                   v.flights[1].seats == 4 && v.flights[2].index == 3 && v.flights[2].seats == 3,
               "lobby_lists_seats_of_all_friendly_flights: the host's roster lists every seat, flight by flight");
        expect(seat_label(5, f.data(), f.size()) == "DODGE 1-2" && seat_label(0, f.data(), f.size()) == "AUSTIN 1-1" &&
                   seat_label(14, f.data(), f.size()) == "RAMROD 1-3" && seat_label(9, f.data(), f.size()) == "#10" &&
                   seat_label(-1, f.data(), f.size()) == "-",
               "lobby_lists_seats_of_all_friendly_flights: a seat reads as its flight's callsign and member");
        // The host takes a seat in the escort flight; the roster a client decodes carries the flights.
        expect(core.lobby_host("HOST", 6) == kLobbyOk && core.lobby_view().host_seat == 6 && core.host_seat() == 6,
               "lobby_lists_seats_of_all_friendly_flights: the host takes DODGE 1-3");
        LobbyRosterMsg r{};
        r.members = static_cast<uint8_t>(v.members);
        r.count = static_cast<uint8_t>(v.count);
        std::memcpy(r.rows, v.rows, sizeof(r.rows));
        r.flight_count = static_cast<uint8_t>(v.flight_count);
        std::memcpy(r.flights, v.flights, sizeof(r.flights));
        uint8_t out[sizeof(LobbyRosterMsg) + 8];
        const size_t n = encode(r, out, sizeof(out));
        LobbyRosterMsg back{};
        expect(n == sizeof(LobbyRosterMsg) && n + kSealOverhead <= kEnetMaxPacket && decode(out, n, back) == Status::Ok &&
                   back.flight_count == 3 && back.members == 9 && back.flights[2].index == 3 && back.flights[2].seats == 3,
               "lobby_lists_seats_of_all_friendly_flights: the roster carries the flights and still fits one packet");
        LobbyRosterMsg bad = r;
        bad.flights[0].seats = 5;
        const size_t nb = encode(bad, out, sizeof(out));
        expect(decode(out, nb, back) == Status::BadType, "roster: a flight with five seats is refused");
        // A mission without the flights list keeps the seats of the host's flight (members 0..n-1).
        HostCore old;
        old.enable_lobby(7);
        old.lobby_host("HOST", -1);
        old.set_mission(std::vector<uint8_t>(10, 1), 78, 10, SeatPlan{4, 1});
        expect(old.lobby_view().count == 4 && old.lobby_view().flight_count == 0 && old.lobby_view().host_seat == 1,
               "a mission published without flights: four seats in the host's flight as before");
    }
    // dead_seat_not_selectable
    {
        LobbyBook b;
        b.set_host("HOST", -1);
        const int seats[] = {0, 1, 4, 5};
        b.set_seats(seats, 4, 0);
        b.set_dead(4, true);
        expect(b.update(0x8, "A", false, 4, false, 1000, 0x10) == kLobbySeatDead && b.seat_of(0x8) == 1,
               "dead_seat_not_selectable: a wish for a lost seat is refused, the pilot keeps its seat");
        expect(b.update(0x9, "B", false, -1, false, 1000, 0x11) == kLobbyOk && b.seat_of(0x9) == 5,
               "dead_seat_not_selectable: a new pilot is not given the lost seat");
        expect(b.update(0xa, "C", false, -1, false, 1000, 0x12) == kLobbyOk && b.seat_of(0xa) == -1,
               "dead_seat_not_selectable: with only the lost seat left, a new pilot gets none");
        LobbyRow rows[kLobbyRows];
        const size_t n = b.rows(rows, LobbyBook::kHostTag);
        bool flagged = false;
        for (size_t i = 0; i < n; ++i)
            if (rows[i].seat == 4 && !rows[i].callsign[0]) flagged = (rows[i].flags & kLobbyRowDead) != 0;
        expect(flagged, "dead_seat_not_selectable: the roster shows the lost seat as dead");
        LobbyBook many;
        many.set_host("HOST", -1);
        many.set_members(20, 1);
        many.set_dead(0, true);
        LobbyRow mr[kLobbyRows];
        const size_t mn = many.rows(mr, LobbyBook::kHostTag);
        bool zero_shown = false;
        for (size_t i = 0; i < mn; ++i) zero_shown = zero_shown || mr[i].seat == 0;
        expect(mn == 16 && !zero_shown, "dead_seat_not_selectable: with more seats than rows, the open seats take the rows first");
        const int two[] = {1, 4}, only_dead[] = {4};
        LobbyBook h;
        h.set_host("HOST", -1);
        h.set_seats(two, 2, 1);
        h.set_dead(4, true);
        expect(h.host_seat() == 1 && h.host_seat_in(only_dead, 1) == -1 && h.host_seat() == 1,
               "dead_seat_not_selectable: the host is not given a lost seat either");
        b.set_dead(4, false);
        expect(b.update(0xa, "C", false, 4, false, 1000, 0x12) == kLobbyOk && b.seat_of(0xa) == 4,
               "dead_seat_not_selectable: open again, the seat can be taken");
        HostCore core;
        core.enable_lobby(7);
        core.lobby_host("HOST", -1);
        const std::vector<SeatFlight> f = {SeatFlight{0, "ASP", 2}, SeatFlight{2, "LION", 2}};
        core.set_mission(std::vector<uint8_t>(10, 1), 79, 10, SeatPlan{2, 0, 0}, &f);
        core.set_lobby_seat_dead(9, true);
        const HostCore::LobbyView v = core.lobby_view();
        expect(v.flights[1].dead == 2 && !seat_open(9, v.flights, v.flight_count) && seat_open(8, v.flights, v.flight_count) &&
                   !seat_open(10, v.flights, v.flight_count),
               "dead_seat_not_selectable: the roster's flight marks LION 1-2 lost (LION has no third seat)");
    }
    // seat_in_airborne_flight_takes_over_in_place
    {
        // The seat route: another friendly flight is taken after the start, the player flight's members before it.
        const SeatRoutePlan move = plan_seat(2, 1, 0, 2, 4, true, false);
        const SeatRoutePlan member = plan_seat(0, 1, 0, 2, 2, true, false);
        const SeatRoutePlan stock = plan_seat(0, 0, 0, 2, 2, true, false);
        const SeatRoutePlan forced = plan_seat(0, 0, 0, 2, 2, true, true);
        expect(move.route == SeatRoute::Move && move.flight == 2 && move.member == 1 && member.route == SeatRoute::Member &&
                   stock.route == SeatRoute::Stock && forced.route == SeatRoute::Member,
               "seat route: another flight moves after the start, the player flight's members before it");
        expect(plan_seat(2, 3, 0, 2, 2, true, false).route == SeatRoute::Refused &&
                   plan_seat(2, 0, 0, 2, 4, false, false).route == SeatRoute::Refused &&
                   plan_seat(2, 0, 0, 2, 0, true, false).route == SeatRoute::Refused,
               "seat route: too few members, an enemy flight or an unreadable one keeps the stock seat");
        expect(seat_flight_usable(0, 0x2, 0x2, 4) && !seat_flight_usable(0, 0x4, 0x2, 4) &&
                   !seat_flight_usable(kFlightFiller, 0x2, 0x2, 4) && !seat_flight_usable(kFlightHelp, 0x2, 0x2, 4) &&
                   !seat_flight_usable(0, 0x2, 0x2, 0) && !seat_flight_usable(0, 0x2, 0, 4),
               "seat flights: friendly flights with members; no fillers, no help flight");
        // A late joiner whose seat is in an escort flight already in the air: the lobby's seat byte names the escort's
        // list position, the start moves the player onto that flight's member, and the host's state of that seat is
        // taken over where it flies.
        const std::vector<SeatFlight> fl = friendly_flights(utf16_msn(
            "[AircraftMission001]\r\nName=AUSTIN\r\nSize=2\r\nAlignment=FRIENDLY\r\n"
            "[AircraftMission002]\r\nName=A002\r\nSize=4\r\nAlignment=ENEMY\r\n"
            "[AircraftMission003]\r\nName=DODGE\r\nSize=4\r\nAlignment=FRIENDLY\r\n"));
        const std::vector<uint8_t> fs = flight_seats(fl);
        Seat es{};
        const bool listed = fl.size() == 2 && fl[1].index == 2 && fs.size() == 6 && fs[3] == 9 && seat_from_byte(fs[3], &es) &&
                            es.flight == 2 && es.member == 1;
        const SeatRoutePlan route = plan_seat(es.flight, es.member, 0, 2, fl[1].members, true, true);
        const SeatMoveWrite mw = plan_move(route, 2, 4, 0x01000007u);
        expect(listed && route.route == SeatRoute::Move && mw.ok && mw.flight == 2 && mw.member == 1 && mw.id == 0x01000007u,
               "seat_in_airborne_flight_takes_over_in_place: DODGE 1-2 is seat 9, flight 2 (its list position); the "
               "start moves the player to slot 2 member 1's aircraft");
        expect(!plan_move(route, 2, 1, 0x01000007u).ok && !plan_move(route, 2, 4, 0xffffffffu).ok &&
                   !plan_move(route, -1, 4, 0x01000007u).ok && !plan_move(plan_seat(0, 1, 0, 2, 2, true, false), 0, 2, 5).ok,
               "seat move: a member the start did not build, no aircraft, no slot, or no move is refused (the lobby "
               "pilot then leaves the session)");
        // A lobby pilot without a seat never flies: the roster's "none" wins over an older offer's seat.
        expect(lobby_seat_now(true, 0xff, 9, 9) == -1 && lobby_seat_now(true, 6, 9, 9) == 6 &&
                   lobby_seat_now(false, 0xff, 0xff, -1) == -1 && lobby_seat_now(false, 0xff, 9, -1) == 9 &&
                   lobby_seat_now(false, 0xff, 0xff, 5) == 5,
               "lobby_pilot_without_seat_never_flies: no seat in the roster is no seat, whatever an earlier offer said");
        SeatStateMsg m{};
        m.seat = fs[3];
        m.flags = kSeatAlive | kSeatAirborne;
        uint8_t buf[sizeof(SeatStateMsg) + 8];
        SeatStateMsg back{};
        const size_t n = encode(m, buf, sizeof(buf));
        Seat s{};
        expect(n && decode(buf, n, back) == Status::Ok && seat_from_byte(back.seat, &s) && s.flight == 2 && s.member == 1 &&
                   seat_takeover_due(back, 5000.0) && !seat_takeover_due(back, 10.0),
               "seat_in_airborne_flight_takes_over_in_place: the escort's #2 in the air is taken over where it flies");
        SeatStateMsg ground = back;
        ground.flags = kSeatAlive;
        SeatStateMsg dead = back;
        dead.flags = kSeatAirborne;
        expect(!seat_takeover_due(ground, 5000.0) && !seat_takeover_due(dead, 5000.0),
               "a seat on the ground or destroyed is not taken over");
    }
}

// The player-epoch rules: a death alone is no "change" (a network session survives it); a new player is.
// The lobby's seat picker: the mission file's flight facts, the 64-flight roster, and what the lists and the seats pane show.
void seat_picker_tests() {
    tprintf("seat picker\n");
    using namespace LazyWorks::SF2Patch::hooks;
    {  // parse_flight_facts: AircraftType, MissionType, BaseArea, Loadout and StartTime of the friendly flights
        const std::vector<uint8_t> msn = utf16_msn(
            "[AircraftMission001]\r\nName=OYSTER\r\nAircraftType=A-4B\r\nSize=2\r\nAlignment=FRIENDLY\r\nMissionType=STRIKE\r\n"
            "BaseArea=D5 Airfield\r\nLoadout=Strike\r\nStartTime=0.000000\r\n"
            "[AircraftMission002]\r\nName=GOPHER\r\nAircraftType=F-100D\r\nSize=4\r\nAlignment=FRIENDLY\r\nMissionType=ESCORT\r\n"
            "BaseArea=K\xf6ln-Wahn Airbase\r\nLoadout=SEAD\r\nStartTime=-221.5\r\n"
            "[AircraftMission003]\r\nName=ENEMY\r\nAlignment=ENEMY\r\nMissionType=INTERCEPT\r\nBaseArea=Kryzwan Airbase\r\n"
            "[AircraftMission004]\r\nName=LATE\r\nAlignment=FRIENDLY\r\nStartTime=745\r\nStartTime=1\r\n");
        const std::vector<SeatFlight> f = friendly_flights(msn);
        expect(f.size() == 3 && std::strcmp(f[0].aircraft, "A-4B") == 0 && std::strcmp(f[0].task, "STRIKE") == 0 &&
                   std::strcmp(f[0].base, "D5 Airfield") == 0 && std::strcmp(f[0].loadout, "Strike") == 0 && f[0].start == 0,
               "parse_flight_facts: aircraft, task, base, loadout and start time of a friendly flight");
        expect(std::strcmp(f[1].base, "K?ln-Wahn Airbase") == 0 && f[1].start == -221 && std::strcmp(f[1].task, "ESCORT") == 0,
               "parse_flight_facts: a non-ASCII letter in a base name shows as '?', a negative start time is kept");
        expect(f[2].index == 3 && f[2].aircraft[0] == 0 && f[2].task[0] == 0 && f[2].base[0] == 0 && f[2].start == 745 && f[2].members == 1,
               "parse_flight_facts: missing keys stay empty, the first value of a repeated key counts, the index skips the enemy flight");
    }
    {  // The roster lists every friendly flight the seat byte allows, in one sealed packet.
        std::vector<SeatFlight> all(kSeatFlights + 6);
        for (size_t i = 0; i < all.size(); ++i) {
            all[i].index = static_cast<int>(i);
            all[i].members = 4;
        }
        HostCore core;
        core.enable_lobby(7);
        core.lobby_host("HOST", -1);
        core.set_mission(std::vector<uint8_t>(10, 1), 91, 10, SeatPlan{4, 0, 0}, &all);
        const HostCore::LobbyView v = core.lobby_view();
        expect(kLobbyFlights == 64 && v.flight_count == 64 && v.flights[63].index == 63 && v.members == 255 && v.host_seat == 0,
               "roster_lists_64_flights: 64 flights listed, 255 seats offered (flight 63 has three: byte 255 is none)");
        LobbyRosterMsg r{};
        r.members = static_cast<uint8_t>(v.members);
        r.count = static_cast<uint8_t>(v.count);
        std::memcpy(r.rows, v.rows, sizeof(r.rows));
        r.flight_count = static_cast<uint8_t>(v.flight_count);
        std::memcpy(r.flights, v.flights, sizeof(r.flights));
        uint8_t out[sizeof(LobbyRosterMsg) + 8];
        const size_t n = encode(r, out, sizeof(out));
        LobbyRosterMsg back{};
        expect(n == 635 && sizeof(LobbyFlight) == 3 && n + kSealOverhead <= kEnetMaxPacket && decode(out, n, back) == Status::Ok &&
                   back.flight_count == 64 && back.flights[63].index == 63 && back.flights[63].seats == 4,
               "roster_lists_64_flights: 635 bytes (629 before v22, 677 with 16 flights), sealed 659 of 1024, decoded intact");
        LobbyRosterMsg bad = r;
        bad.flights[5].index = static_cast<uint8_t>(kSeatFlights);
        expect(decode(out, encode(bad, out, sizeof(out)), back) == Status::BadType, "roster: a flight index past 63 is refused");
        expect(kVersion >= 21, "the ground-only shared set is protocol v21 or later");
    }
    // The model: three bases, flights in file order, a flight of 8, a lost seat, pilots in every state.
    auto flight = [](int index, const char* name, const char* type, const char* task, const char* base, int members, int start = 0) {
        SeatFlight f;
        f.index = index;
        f.members = members;
        std::snprintf(f.callsign, sizeof(f.callsign), "%s", name);
        std::snprintf(f.aircraft, sizeof(f.aircraft), "%s", type);
        std::snprintf(f.task, sizeof(f.task), "%s", task);
        std::snprintf(f.base, sizeof(f.base), "%s", base);
        std::snprintf(f.loadout, sizeof(f.loadout), "%s", task);
        f.start = start;
        return f;
    };
    const std::vector<SeatFlight> facts = {flight(0, "OYSTER", "A-4B", "STRIKE", "D5 Airfield", 2),
                                           flight(1, "GOPHER", "F-100D", "ESCORT", "Da Nang", 8, 600),
                                           flight(3, "TUNA", "F-4C", "CAP", "D5 Airfield", 3),
                                           flight(4, "LION", "F-4C", "ARMED_RECON", "", 1),
                                           flight(6, "MOLE", "A-4B", "BOMBING_RUN", "Da Nang", 4)};
    LobbyFlight lf[5] = {{0, 2, 0}, {1, 4, 0}, {3, 3, 0}, {4, 1, 0}, {6, 4, 2}};  // MOLE 1-2 lost
    LobbyRow rows[7] = {};
    auto row = [&](int i, const char* name, int seat, uint8_t flags) {
        std::snprintf(rows[i].callsign, sizeof(rows[i].callsign), "%s", name);
        rows[i].seat = seat < 0 ? kNoSeat : static_cast<uint8_t>(seat);
        rows[i].flags = flags;
    };
    row(0, "HOST", seat_of(0, 0), kLobbyRowHost | kLobbyRowYou);
    row(1, "ZED", seat_of(1, 2), kLobbyRowReady);
    row(2, "ANNA", seat_of(1, 0), kLobbyRowBriefing);
    row(3, "BOB", -1, 0);
    row(4, "CY", seat_of(3, 1), 0);
    row(5, "DEE", seat_of(0, 1), kLobbyRowReady);
    rows[6].seat = static_cast<uint8_t>(seat_of(6, 1));  // a free seat's row (no callsign): not a pilot
    rows[6].flags = kLobbyRowDead;
    using namespace LazyWorks::SF2Patch::hooks::picker;
    const Model m = build_model(lf, 5, facts, pilots_of(rows, 7, {"CY"}));
    expect(m.pilots.size() == 6 && m.named && m.flights.size() == 5, "picker: six pilots (the free-seat row is none), five flights");
    {
        std::vector<int> order;
        for (const FlightView& f : m.flights) order.push_back(f.index);
        expect(order == std::vector<int>({0, 3, 1, 6, 4}),
               "picker_groups_flights_by_base: D5 Airfield (0, 3), Da Nang (1, 6), no base (4): bases by first flight, flights in file order");
    }
    {
        const std::vector<ListRow> fr = flight_rows(m);
        expect(fr.size() == 8 && !fr[0].selectable() && fr[0].cell[0] == L"-- D5 AIRFIELD --" && fr[1].flight == 0 && fr[2].flight == 1 &&
                   !fr[3].selectable() && fr[3].cell[0] == L"-- DA NANG --" && fr[4].flight == 2 && fr[5].flight == 3 &&
                   !fr[6].selectable() && fr[6].cell[0] == L"-- NO BASE --" && fr[7].flight == 4,
               "picker rows: a heading row (not clickable) before each base's flights");
        expect(fr[1].cell[0] == L"OYSTER" && fr[1].cell[1] == L"A-4B" && fr[1].cell[2] == L"Strike" && fr[1].cell[3] == L"2/2" &&
                   fr[1].cell[4] == L"HOST, DEE",
               "picker rows: callsign, aircraft, task, seats taken of available and who is in it");
        expect(fr[4].cell[2] == L"Escort" && fr[4].cell[3] == L"2/4" && fr[4].cell[4] == L"ANNA, ZED" && fr[5].cell[3] == L"0/3" &&
                   fr[5].cell[2] == L"BOMBING RUN" && fr[7].cell[2] == L"Armed recon" && fr[7].cell[3] == L"0/1" && fr[7].cell[4].empty(),
               "picker rows: a flight of 8 shows its 4 seats; an unnamed task shows as written; an empty flight shows nobody");
        const FlightView& mole = m.flights[3];
        expect(mole.index == 6 && mole.seats == 4 && mole.available == 3 && mole.open == 3 && mole.taken == 0 && fr[5].flight == 3,
               "picker: a lost seat is neither available nor open (MOLE 1-2): 0 of 3");
        expect(fr[2].cell[4].size() <= 18, "picker rows: the pilots column stays short");
    }
    {
        const std::vector<ListRow> pr = pilot_rows(m);
        expect(pr.size() == 6 && pr[0].cell[0] == L"HOST (you)" && pr[0].cell[1] == L"OYSTER 1-1" && pr[0].cell[2] == L"A-4B" &&
                   pr[0].cell[3] == L"D5 Airfield" && pr[0].cell[4] == L"Host",
               "pilot rows: pilot, seat, aircraft, base and status; one row per pilot, no free seats");
        expect(pr[1].cell[4] == L"Ready" && pr[2].cell[4] == L"In briefing" && pr[3].cell[4] == L"No seat" && pr[3].cell[1] == L"-" &&
                   pr[3].cell[2].empty() && pr[4].cell[4] == L"Can't fly" && pr[5].cell[4] == L"Ready",
               "pilot rows: Ready, In briefing, No seat, Can't fly (the host's warning)");
        Pilot hb;
        hb.host = hb.briefing = true;
        hb.seat = 0;
        Pilot nr;
        nr.seat = 0;
        Pilot rb;
        rb.briefing = rb.ready = true;
        rb.seat = 0;
        Pilot nb;
        nb.briefing = true;
        nb.seat = 0;
        expect(pilot_status(rb, false) == L"Ready" && pilot_status(nb, false) == L"In briefing",
               "pilot status: a Ready pilot in the briefing reads Ready, one not Ready reads In briefing");
        expect(pilot_status(hb, true) == L"Host, in briefing" && pilot_status(hb, false) == L"In briefing" && pilot_status(nr, true) == L"Not ready",
               "pilot status: the host in the briefing reads Host, in briefing on the Pilots tab; Not ready");
        expect(pilots_of(rows, 7, {"HOST"})[0].lacks == false, "pilots_of: the host is never marked Can't fly");
    }
    {
        const int gopher = find_flight(m, 1);
        const FlightView& f = m.flights[static_cast<size_t>(gopher)];
        const std::vector<SeatRow> sr = seat_rows(m, f);
        expect(gopher == 2 && sr.size() == 4 && sr[0].kind == SeatKind::Other && sr[0].label == L"GOPHER 1-1   ANNA" &&
                   sr[0].status == L"In briefing" && sr[1].kind == SeatKind::Free && sr[1].label == L"GOPHER 1-2   free (AI)" &&
                   sr[1].status == L"Open" && sr[2].kind == SeatKind::Other && sr[2].status == L"Ready" && sr[3].kind == SeatKind::Free &&
                   sr[0].seat == seat_of(1, 0) && sr[3].seat == seat_of(1, 3),
               "seat rows: who holds each of the flight's four seats, free seats, and the seat a click means");
        const PaneText t = pane_text(f);
        expect(t.title == L"GOPHER  F-100D  Escort" && t.info == L"Da Nang, starts in 10 min" && t.note == L"+4 AI: the rest fly with the AI" &&
                   t.loadout == L"Loadout: ESCORT",
               "pane text: callsign, aircraft and task; base and start; the other four of a flight of 8 fly with the AI; the loadout");
        const FlightView& mole = m.flights[static_cast<size_t>(find_flight(m, 6))];
        const std::vector<SeatRow> mr = seat_rows(m, mole);
        expect(mr[1].kind == SeatKind::Lost && mr[1].label == L"MOLE 1-2   lost" && mr[1].status == L"Closed" &&
                   mr[0].kind == SeatKind::Free && pane_text(mole).note == L"Click a free seat to take it.",
               "seat rows: a lost seat reads lost and Closed");
        const FlightView& tuna = m.flights[static_cast<size_t>(find_flight(m, 3))];
        const std::vector<SeatRow> tr = seat_rows(m, tuna);
        expect(tr[1].kind == SeatKind::Other && tr[2].kind == SeatKind::Free && tr[3].kind == SeatKind::None && tr[3].seat == -1 &&
                   tr[3].label.empty(),
               "seat rows: a flight of 3 has three seats and a blank fourth row");
        const FlightView& oyster = m.flights[static_cast<size_t>(find_flight(m, 0))];
        const std::vector<SeatRow> orows = seat_rows(m, oyster);
        expect(orows[0].kind == SeatKind::Own && orows[0].label == L"OYSTER 1-1   HOST (you)" && orows[0].status == L"Host",
               "seat rows: your own seat");
    }
    {
        const std::vector<ListRow> fr = flight_rows(m), pr = pilot_rows(m);
        expect(flight_of_row(m, fr, 0) == -1 && flight_of_row(m, fr, 1) == 0 && flight_of_row(m, fr, 4) == 2 && flight_of_row(m, fr, 99) == -1 &&
                   flight_of_row(m, fr, -1) == -1,
               "click to flight: a heading and an out-of-range row select nothing, a flight row its flight");
        expect(flight_of_row(m, pr, 1) == 2 && m.flights[2].index == 1 && flight_of_row(m, pr, 3) == -1 && flight_of_row(m, pr, 0) == 0,
               "click to flight: a pilot's row selects that pilot's flight, a pilot with no seat none");
        expect(row_of_flight(fr, 2) == 4 && row_of_flight(fr, 4) == 7 && row_of_flight(fr, 9) == -1 && row_of_flight(fr, -1) == -1,
               "flight to row: the list row showing a flight");
        expect(default_flight(m) == 0 && default_flight(Model()) == -1 && find_flight(m, 5) == -1,
               "default flight: the one holding your seat; none without flights");
        expect(seat_text(m, seat_of(1, 2)) == L"GOPHER 1-3" && seat_text(m, seat_of(9, 0)) == L"#37" && seat_text(m, -1) == L"-",
               "seat text: callsign and member, #n for a flight not listed");
    }
    {  // flights the file does not name: placeholders; every flight of a 64-flight mission is listed, none dropped
        LobbyFlight big[kLobbyFlights];
        for (int i = 0; i < kLobbyFlights; ++i) big[i] = LobbyFlight{static_cast<uint8_t>(i), 4, 0};
        const Model u = build_model(big, kLobbyFlights, {}, {});
        expect(!u.named && u.flights.size() == 64 && u.flights[0].callsign == "FLIGHT 1" && flight_rows(u).size() == 65,
               "picker: 64 flights are all listed (one base heading), named FLIGHT n while the mission file is missing");
        std::vector<SeatFlight> many(kLobbyFlights);
        for (int i = 0; i < kLobbyFlights; ++i) {
            many[static_cast<size_t>(i)].index = i;
            many[static_cast<size_t>(i)].members = 4;
            std::snprintf(many[static_cast<size_t>(i)].base, sizeof(many[0].base), "BASE %d", i % 3);
        }
        const Model g = build_model(big, kLobbyFlights, many, {});
        expect(flight_rows(g).size() == 64 + 3 && g.flights[0].base == "BASE 0" && g.flights[21].base == "BASE 0" && g.flights[22].base == "BASE 1",
               "picker: 64 flights in three bases: 67 rows, grouped by base");
    }
    {  // text is clipped to its column; flight index 63 has no fourth seat; flights past section 64 are counted
        FlightView longv;
        longv.callsign = "VIPERLEAD";
        longv.aircraft = "F-105D_66";
        longv.task = "Armed recon";
        longv.base = "Kryzwan Airbase with a very long name";
        longv.loadout = "A very long loadout preset name indeed";
        longv.start = 3600;
        longv.members = 8;
        longv.seats = 4;
        longv.holder[0] = 0;
        Model lm;
        Pilot lp;
        lp.callsign = "CALLSIGNCALLSIGN";
        lp.you = true;
        lp.seat = 0;
        lm.pilots.push_back(lp);
        const std::vector<SeatRow> lr = seat_rows(lm, longv);
        const PaneText lt = pane_text(longv);
        expect(lr[0].label.size() <= kLabelChars && lr[0].label.back() == L'.' && lt.title.size() <= kTitleChars && lt.info.size() <= kPaneChars &&
                   lt.note.size() <= kPaneChars && lt.loadout.size() <= kPaneChars,
               "picker: seat label, title, base line, note and loadout are clipped to their column");
        LobbyFlight last[1] = {{63, 4, 0}};
        const Model lm63 = build_model(last, 1, {}, {});
        const std::vector<SeatRow> r63 = seat_rows(lm63, lm63.flights[0]);
        expect(lm63.flights[0].seats == 3 && lm63.flights[0].available == 3 && lm63.flights[0].open == 3 && r63[3].kind == SeatKind::None && r63[3].seat == -1,
               "picker: flight 63 has three seats (byte 255 is none): no phantom fourth row, not counted");
        std::string many = "[AircraftMission001]\r\nName=A\r\nAlignment=FRIENDLY\r\n";
        for (int i = 2; i <= 67; ++i)
            many += "[AircraftMission" + std::to_string(i) + "]\r\nName=E\r\nAlignment=" + (i >= 65 ? "FRIENDLY" : "ENEMY") + "\r\n";
        size_t left = 99;
        const std::vector<SeatFlight> ff = friendly_flights(utf16_msn(many.c_str()), &left);
        expect(ff.size() == 1 && left == 3, "friendly_flights: friendly flights in sections past the 64th are counted as left out");
        expect(LazyWorks::SF2Patch::hooks::LobbyGeometry{}.session.kListRows() == 15, "the list shows kListH / kRowStep rows");
    }
    expect(task_text("STRIKE") == "Strike" && task_text("sead") == "SEAD" && task_text("ARMED_RECON") == "Armed recon" && task_text("") == "" &&
               task_text("Bombing_Run") == "BOMBING RUN",
           "task text: the known mission types in words, others as written");
    expect(fit(L"ABCDEFGHIJ", 6) == L"ABCDE." && fit(L"ABC", 6) == L"ABC" && flight_rows(Model()).empty() && pilot_rows(Model()).empty(),
           "picker: long cells are cut with a dot, an empty model has no rows");
}

void player_epoch_tests() {
    tprintf("player epoch: loss and change\n");
    using LazyWorks::SF2Patch::hooks::PlayerEpoch;
    PlayerEpoch e;
    e.on_found(5);  // the first player of the run
    expect(e.change == 0 && e.epoch == 0, "the first player is no change");
    expect(e.on_lost() && e.lost && e.epoch == 1 && e.change == 0, "a loss moves epoch, not change");
    expect(!e.on_lost() && e.epoch == 1, "a second loss report is nothing");
    e.on_found(9);  // a new flight: the table emptied and refilled
    expect(e.change == 1 && !e.lost && e.epoch == 1, "a new player after a loss is a change");
    e.on_found(9);
    expect(e.change == 1, "the same player found again is no change");
    e.on_found(12);  // loss and refill noticed in one lookup
    expect(e.change == 2 && e.epoch == 2, "a new player without a seen loss is a change and a loss");
    e.retarget();
    e.on_found(30);
    expect(e.change == 2 && e.epoch == 2, "a hand-picked player is neither");
    using LazyWorks::SF2Patch::hooks::JetLatch;
    JetLatch j;
    expect(!j.update(false) && !j.gone, "a jet that has not stepped yet is not gone");
    j.update(true);
    expect(!j.update(true) && !j.gone, "a live jet is not gone");
    expect(j.update(false) && j.gone, "live then not live: gone, reported once");
    expect(!j.update(false) && j.gone, "not reported twice");
    j.reset();
    expect(!j.update(false) && !j.gone, "a new player starts clean");
    PlayerEpoch f;
    f.on_found(3);
    f.on_lost();
    f.on_found(3);
    expect(f.change == 0, "the same jet back after a loss is no change");
}

// Final review 1: with every session slot held, each pilot's mission fetch still gets a slot of its own, so the lobby
// rows and seats hold through a flight; a 16th session is refused; a row with an open session never expires.
void full_session_fetch_tests() {
    tprintf("15 sessions and their mission fetches\n");
    {  // the book: a tag with an open session stays, whatever its fetch rounds do
        LobbyBook b;
        b.set_host("HOST", -1);
        b.set_members(4, 0);
        b.update(5, "C5", true, -1, false, 1000, 0x1005);
        b.update(6, "C6", false, -1, false, 1000, 0x1006);
        const uint32_t keep[] = {5};
        const int gone = b.expire(1000 + LobbyBook::kExpireMs + 5000, keep, 1);
        int seat = -1;
        uint64_t seen = 0;
        expect(gone == 1 && b.info(5, &seat, &seen) && seat >= 0 && b.ready(5) && !b.info(6, &seat, &seen),
               "expire: a row whose tag has an open session stays (seat and Ready kept); one without goes");
        expect(b.expire(1000 + 2 * LobbyBook::kExpireMs + 6000) == 1, "expire: once its session closes, the row expires as before");
    }
    {  // the flights the lobby lists are the only ones with seats
        std::vector<SeatFlight> all(kLobbyFlights + 4);
        for (size_t i = 0; i < all.size(); ++i) {
            all[i].index = static_cast<int>(i);
            all[i].members = 4;
        }
        const std::vector<SeatFlight> listed = lobby_flights(all);
        const std::vector<uint8_t> seats = flight_seats(listed);
        expect(listed.size() == static_cast<size_t>(kLobbyFlights) && listed.back().index == kLobbyFlights - 1 &&
                   seats.size() == 255 && lobby_flights(listed).size() == listed.size(),
               "lobby_flights: the first 64 friendly flights, the same list the roster shows and the seats come from (flight 63 has three seats: byte 255 is none)");
    }
    {  // every session slot held by a connection without a Hello: a session that lands in a fetch slot moves into one
        FakeHost sh;
        if (!sh.start()) return expect(false, "host core running");
        ENetAddress a{};
        enet_address_set_host_ip(&a, "127.0.0.1");
        a.port = sh.core.port();
        TestClient hold[kMaxClients];
        int proven = 0;
        double next_ping = 0;
        auto keep_alive = [&] {  // without a Hello they would be quiet, and the host ends a connection quiet for 5 s
            if (ClientCore::wall_now() < next_ping) return;
            next_ping = ClientCore::wall_now() + 0.5;
            PingMsg pm{};
            pm.client_send_time = 1.0;
            uint8_t pb[sizeof(PingMsg)];
            for (TestClient& t : hold)
                if (t.proofs && !t.disconnected) t.send(pb, encode(pm, pb, sizeof(pb)), kChannelUnreliable);
        };
        for (TestClient& t : hold) {
            t.host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
            t.peer = enet_host_connect(t.host, &a, kChannelCount, 0);
            for (int i = 0; i < 2000 && t.proofs == 0 && !t.disconnected; ++i) {
                t.service(1);
                sh.pump();
                keep_alive();
            }
            proven += t.proofs;
        }
        auto cc = std::make_unique<ClientCore>();
        CcRx crx;
        HelloMsg hello = cc_hello(0);
        hello.world_tag = 0x77u;
        cc->start("127.0.0.1", sh.core.port(), hello, nullptr, test_auth());
        const double until = ClientCore::wall_now() + 5.0;
        while (!crx.has(ClientEvent::Welcome) && ClientCore::wall_now() < until) {
            sh.pump();
            crx.pull(*cc);
            for (TestClient& t : hold) t.service(0);
            keep_alive();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        int still = 0;
        for (TestClient& t : hold) still += !t.disconnected;
        char swhat[200];
        std::snprintf(swhat, sizeof(swhat), "a Hello in a fetch slot moves to a session slot: welcomed as client %u; %d of %d "
                      "connections without a Hello still open", static_cast<unsigned>(cc->client_id()), still, proven);
        expect(proven == kMaxClients && crx.has(ClientEvent::Welcome) && cc->client_id() >= 1 && cc->client_id() <= kMaxClients &&
                   still == kMaxClients,
               swhat);
        cc->stop(false);
        for (TestClient& t : hold) enet_peer_disconnect_now(t.peer, 0);
        sh.core.stop(false);
    }
    FakeHost h;
    h.core.enable_lobby(0x1234u);
    if (!h.start()) return expect(false, "host core running");
    h.core.lobby_host("HOST", -1);
    std::vector<SeatFlight> flights(4);
    for (int i = 0; i < 4; ++i) {
        flights[i].index = i;
        flights[i].members = 4;
        std::snprintf(flights[i].callsign, sizeof(flights[i].callsign), "FL%d", i);
    }
    h.core.set_mission(std::vector<uint8_t>(10, 1), 77, 10, SeatPlan{4, 0}, &flights);
    constexpr int kN = kMaxClients;
    std::unique_ptr<ClientCore> c[kN];
    std::unique_ptr<MissionFetch> f[kN];
    CcRx rx[kN];
    auto pump_all = [&](double seconds, auto done) {
        const double until = ClientCore::wall_now() + seconds;
        for (;;) {
            h.pump();
            for (int i = 0; i < kN; ++i)
                if (c[i]) rx[i].pull(*c[i]);
            if (done()) return true;
            if (ClientCore::wall_now() >= until) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    for (int i = 0; i < kN; ++i) {
        char cs[16];
        std::snprintf(cs, sizeof(cs), "P%02d", i + 1);
        f[i] = std::make_unique<MissionFetch>();
        f[i]->enable_lobby(cs, 0x1234u);
        f[i]->start("127.0.0.1", h.core.port(), 0x100u + i, test_auth(), nullptr, 400);
        HelloMsg hello = cc_hello(0);
        set_str(hello.callsign, cs);
        hello.world_tag = 0x100u + i;
        c[i] = std::make_unique<ClientCore>();
        c[i]->start("127.0.0.1", h.core.port(), hello, nullptr, test_auth());
    }
    auto welcomed = [&] {
        int n = 0;
        for (int i = 0; i < kN; ++i) n += rx[i].has(ClientEvent::Welcome);
        return n;
    };
    LobbyRosterMsg r{};
    uint32_t rtt = 0;
    uint64_t age = 0;
    uint8_t seat0[kN];
    auto rostered = [&](uint64_t max_age) {
        int n = 0;
        for (int i = 0; i < kN; ++i) n += f[i]->roster(&r, &rtt, &age) && age < max_age && r.your_seat != kNoSeat;
        return n;
    };
    pump_all(20.0, [&] { return welcomed() == kN && rostered(1500) == kN; });
    for (int i = 0; i < kN; ++i) seat0[i] = f[i]->roster(&r, &rtt) ? r.your_seat : kNoSeat;
    bool distinct = true;
    for (int i = 0; i < kN; ++i)
        for (int j = 0; j < i; ++j) distinct = distinct && seat0[i] != seat0[j] && seat0[i] != kNoSeat;
    char what[200];
    std::snprintf(what, sizeof(what), "15 sessions welcomed (%d) and all 15 fetches answered (%d), each with its own seat",
                  welcomed(), rostered(1500));
    expect(welcomed() == kN && rostered(1500) == kN && distinct, what);
    // The flight: every session open, every fetch asking each round. None may be refused, no row may go.
    pump_all(4.0, [] { return false; });
    bool kept = true;
    for (int i = 0; i < kN; ++i) kept = kept && f[i]->roster(&r, &rtt) && r.your_seat == seat0[i];
    const HostCore::LobbyView v = h.core.lobby_view();
    std::snprintf(what, sizeof(what), "in flight: every fetch still answered (%d fresh), %d client rows, seats kept", rostered(1500),
                  v.clients);
    expect(rostered(1500) == kN && v.clients == kN && kept, what);
    // A 16th session finds every session slot taken: Bye 1, and the game never hears of it.
    {
        HelloMsg hello = cc_hello(0);
        set_str(hello.callsign, "P16");
        hello.world_tag = 0x1ffu;
        auto extra = std::make_unique<ClientCore>();
        CcRx xr;
        extra->start("127.0.0.1", h.core.port(), hello, nullptr, test_auth());
        const bool ended = pump_all(6.0, [&] {
            xr.pull(*extra);
            return xr.has(ClientEvent::Disconnected);
        });
        const int b = xr.find(ClientEvent::Bye);
        expect(ended && b >= 0 && cc_bye_reason(xr.ev[b]) == 1 && !xr.has(ClientEvent::Welcome) && h.peers.count() == kN,
               "a 16th session: Bye 1 (no room), no Welcome; the 15 stay");
        extra->stop(false);
    }
    // The flight ends: the sessions close, the fetches go on; every pilot keeps its seat and its row.
    for (int i = 0; i < kN; ++i) c[i]->bye(0);
    pump_all(5.0, [&] {
        int n = 0;
        for (int i = 0; i < kN; ++i) n += rx[i].has(ClientEvent::Disconnected);
        return n == kN;
    });
    pump_all(1.5, [] { return false; });
    kept = true;
    for (int i = 0; i < kN; ++i) kept = kept && f[i]->roster(&r, &rtt) && r.your_seat == seat0[i] && f[i]->latest_seat() == seat0[i];
    expect(kept && rostered(1500) == kN && h.core.lobby_view().clients == kN,
           "after the flight: every pilot keeps its row and its seat, and its fetch is answered");
    for (int i = 0; i < kN; ++i) {
        c[i]->stop(false);
        f[i]->stop();
    }
    h.core.stop(false);
}

perf::Aircraft perf_test_jet(float sl_thrust) {
    perf::Aircraft a;
    a.stall = 70.0f;
    a.cruise = 200.0f;
    a.climb = 250.0f;
    a.empty_kg = 8000.0f;
    a.fuel_kg = 2000.0f;
    perf::Component c;
    c.cd0_a = 0.5f;
    c.cdl_a = 1.0f;
    c.cl0_a = 0.5f;
    c.cla_a = 100.0f;
    c.cd0_mach.y = {1.0f, 1.0f};
    c.cl0_mach.y = {1.0f, 1.0f};
    c.cla_mach.y = {1.0f, 1.0f};
    c.cdl_alpha.x0 = 0.0f;
    c.cdl_alpha.dx = 1.0f;
    for (int d = 0; d <= 8; ++d) c.cdl_alpha.y.push_back(0.05f * static_cast<float>(d * d));  // 0.05 * alpha^2
    a.parts.push_back(c);
    a.engine.sl_thrust_dry = sl_thrust;
    a.engine.mil_share = 0.8f;
    a.engine.dry_mach.dx = 0.1f;
    a.engine.dry_mach.y = {1.1f, 1.1f};
    a.engine.mach_limit_dry = 0.98f;
    a.power_ok = true;
    return a;
}

void perf_climb_tests() {
    tprintf("climb rate\n");
    namespace P = LazyWorks::SF2Patch::perf;
    const P::Aircraft jet = perf_test_jet(60000.0f);
    const float low = P::climb_rate(jet, {}, 200.0f, 0.0f);
    const float high = P::climb_rate(jet, {}, 200.0f, 8000.0f);
    expect(std::isfinite(low) && low > 0.0f, "perf_climb_rate_sign: positive at low altitude and moderate TAS");
    expect(!std::isfinite(high) || high < low, "perf_climb_rate_sign: lower at higher altitude");
    P::Aircraft no_power = jet;
    no_power.power_ok = false;
    expect(std::isnan(P::climb_rate(no_power, {}, 200.0f, 0.0f)), "perf_climb_rate_sign: NaN without power data");
    const float a = 200.0f / P::isa(0.0f).sound;
    const float want = (P::mil_thrust_n(jet.engine, a, 0.0f) - P::drag_n(jet, {}, 200.0f, 0.0f)) * 200.0f /
                       (P::total_mass(jet, {}) * P::kGravity);
    expect(std::fabs(low - want) < 1e-3f, "perf_climb_rate_sign: (thrust - drag) x TAS / weight");
}

void route_check_ceiling_climb_tests() {
    tprintf("route check ceiling and climb\n");
    namespace R = LazyWorks::SF2Patch::route;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // Take-off, depart, then a leg: from alt0 to alt1 over `secs` seconds at 100 m/s.
    auto mk = [](float alt0, float alt1, float secs, R::Cmd c1 = R::Cmd::Depart) {
        R::Flight f;
        f.alignment = "friendly";
        f.target_area = "Tiran";
        f.start = 1000.0f;
        for (int i = 0; i < 3; ++i) {
            R::Waypoint w;
            w.cmd = i == 0 ? R::Cmd::Takeoff : (i == 1 ? c1 : R::Cmd::Waypoint);
            w.z = i == 2 ? 100.0f * secs : 0.0f;
            w.alt = i == 2 ? alt1 : alt0;
            w.speed_tas = 100.0f;
            f.wps.push_back(w);
        }
        return f;
    };
    auto run = [&](const R::Flight& f, const R::CheckInput& ci, R::Plan* keep = nullptr) {
        R::Plan p;
        p.flights.push_back(f);
        if (keep) *keep = p;
        return R::check_plan(p, {0}, ci);
    };
    auto has = [](const std::vector<R::Issue>& v, R::Problem what) {
        for (const R::Issue& i : v)
            if (i.what == what) return true;
        return false;
    };
    {
        R::CheckInput in;
        in.ceiling = [](int) { return 12000.0f; };
        const auto over = run(mk(5000.0f, 12500.0f, 600.0f, R::Cmd::Waypoint), in);
        expect(has(over, R::Problem::OverCeiling) && std::fabs(over.back().value - 12500.0f) < 0.1f, "check_ceiling_over: 12500 m over a 12000 m ceiling");
        R::Plan p;
        p.flights.push_back(mk(5000.0f, 12500.0f, 600.0f, R::Cmd::Waypoint));
        expect(R::issue_text(p, over.back(), 0, -1) == L"Above the ceiling (39400 ft)", "check_ceiling_over: the sentence");
        expect(!has(run(mk(5000.0f, 11900.0f, 600.0f, R::Cmd::Waypoint), in), R::Problem::OverCeiling), "check_ceiling_over: 11900 m is fine");
        in.ceiling = [nan](int) { return nan; };
        expect(!has(run(mk(5000.0f, 12500.0f, 600.0f, R::Cmd::Waypoint), in), R::Problem::OverCeiling), "check_ceiling_over: unknown ceiling is not red");
    }
    {
        R::CheckInput in;
        in.climb = [](int, float, float) { return 20.0f; };
        const R::Flight steep = mk(0.0f, 3000.0f, 60.0f, R::Cmd::Waypoint);
        const auto v = run(steep, in);
        expect(has(v, R::Problem::TooSteep) && std::fabs(v.back().value - 50.0f) < 0.01f, "check_climb_too_steep: needs 50 m/s, has 20");
        in.climb = [](int, float, float) { return 60.0f; };
        expect(!has(run(steep, in), R::Problem::TooSteep), "check_climb_too_steep: 60 m/s is enough");
        in.climb = [nan](int, float, float) { return nan; };
        expect(!has(run(steep, in), R::Problem::TooSteep), "check_climb_too_steep: unknown is not red");
        in.climb = [](int, float, float) { return 0.0f; };
        expect(has(run(steep, in), R::Problem::TooSteep), "check_climb_too_steep: no climb at all is red");
    }
    {
        R::CheckInput in;
        in.climb = [](int, float, float) { return 0.5f; };
        expect(!has(run(mk(3000.0f, 0.0f, 10.0f, R::Cmd::Waypoint), in), R::Problem::TooSteep), "check_descent_never_steep");
        R::Flight f = mk(0.0f, 3000.0f, 60.0f, R::Cmd::Waypoint);
        f.wps[1].alt = 3000.0f;  // the take-off to depart leg climbs 3000 m in 0 s of horizontal travel
        f.wps[1].z = 6000.0f;
        f.wps[2].alt = 3000.0f;
        f.wps[2].z = 6000.0f;
        f.wps[1].cmd = R::Cmd::Depart;
        expect(!has(run(f, in), R::Problem::TooSteep), "check_climb_skips_takeoff_leg: take-off to depart is the game's own climb");
        f.wps[1].cmd = R::Cmd::Waypoint;
        expect(has(run(f, in), R::Problem::TooSteep), "check_climb_skips_takeoff_leg: the same leg to a plain waypoint is checked");
    }
    {
        R::CheckInput in;
        in.climb = [](int, float, float) { return 21.336f; };  // 4200 ft/min
        R::Plan p;
        // 6800 ft/min = 34.544 m/s: 2072.64 m in 60 s
        p.flights.push_back(mk(0.0f, 2072.64f, 60.0f, R::Cmd::Waypoint));
        const auto v = R::check_plan(p, {0}, in);
        expect(!v.empty() && R::issue_text(p, v.back(), 0, -1) == L"Climb too steep: needs 6800 ft/min, best 4200 ft/min",
               "check_climb_text: unit 0 in ft/min rounded to 100");
        expect(!v.empty() && R::issue_text(p, v.back(), 1, -1) == L"Climb too steep: needs 2070 m/min, best 1280 m/min",
               "check_climb_text: other units in m/min rounded to 10");
    }
}

void perf_card_tests() {
    tprintf("performance card math\n");
    {
        perf::Table t;
        expect(t.at(3.0f) == 1.0f, "an empty table is 1");
        t.x0 = 1.0f;
        t.dx = 2.0f;
        t.y = {0.0f, 4.0f, 8.0f};
        expect(std::fabs(t.at(2.0f) - 2.0f) < 1e-5f && std::fabs(t.at(4.0f) - 6.0f) < 1e-5f, "a table interpolates");
        expect(t.at(-5.0f) == 0.0f && t.at(99.0f) == 8.0f, "a table clamps at both ends");
    }
    const perf::Aircraft jet = perf_test_jet(60000.0f);
    const perf::Card c = perf::card(jet, {});
    expect(std::fabs(c.takeoff - 1.2f * 70.0f) < 1e-4f && std::fabs(c.approach - 1.8f * 70.0f) < 1e-4f,
           "take-off is 1.2 and approach 1.8 times the stall speed");
    expect(c.stall == 70.0f && c.climb == 250.0f && c.cruise == 200.0f, "stall, climb and cruise come from FlightControl");

    // 200 m/s at sea level: q = 24500 Pa; weight 10000 kg; alpha = (W/q - 0.5) / 100 rad; CDL table = 0.05 alpha^2.
    const float q = 0.5f * 1.225f * 200.0f * 200.0f;
    const float w = 10000.0f * 9.80665f;
    const float alpha_deg = (w / q - 0.5f) / 100.0f * (180.0f / 3.14159265f);
    const float cdl = 0.05f * alpha_deg * alpha_deg;
    const float want = q * (0.5f + 1.0f * cdl);
    const float got = perf::drag_n(jet, {}, 200.0f, 0.0f);
    expect(std::fabs(got - want) / want < 0.005f, "drag solves alpha for L = W (within 0.5%)");

    // A store: its drag area times q, plus the induced change from its mass.
    perf::Aircraft heavier = jet;
    heavier.fuel_kg += 500.0f;
    const float with_store = perf::drag_n(jet, {{500.0f, 0.44f}}, 200.0f, 0.0f);
    const float expect_store = perf::drag_n(heavier, {}, 200.0f, 0.0f) + q * 0.44f;
    expect(std::fabs(with_store - expect_store) / expect_store < 0.001f, "a store adds q x its area and its weight's induced drag");
    expect(with_store > got + q * 0.44f, "the store's mass raises the induced drag too");

    const float mach = 200.0f / perf::isa(0.0f).sound;
    const float thrust = 60000.0f * 0.8f * 1.1f;
    expect(std::fabs(perf::mil_thrust_n(jet.engine, mach, 0.0f) - thrust) < 1.0f, "mil thrust = SLThrustDry x mil share x dry Mach table");
    expect(std::fabs(c.cruise_power - got / thrust) < 0.002f && c.cruise_power > 0.3f && c.cruise_power < 0.4f,
           "cruise power = drag over mil thrust");
    expect(!c.over, "a strong engine is not over");
    const perf::Card weak = perf::card(perf_test_jet(15000.0f), {});
    expect(weak.over && weak.cruise_power >= 1.0f, "over is true at 1.0 or more of mil thrust");
    expect(perf::card(jet, {{2000.0f, 0.44f}}).cruise_power > c.cruise_power, "a load raises cruise power");

    {
        const perf::Store bomb{340.0f, 0.015f}, rack{100.0f, 0.011f}, pylon{57.0f, 0.03f};
        const perf::Store six = perf::station_store(bomb, 6, rack, pylon);
        expect(std::fabs(six.mass_kg - (57.0f + 100.0f + 6 * 340.0f)) < 1e-3f &&
                   std::fabs(six.cda_m2 - (0.03f + 0.011f + 6 * 0.015f)) < 1e-6f,
               "a station counts quantity x weapon, the rack once and the pylon once");
        const perf::Store bare = perf::station_store(bomb, 1, {}, {});
        expect(bare.mass_kg == 340.0f && perf::station_store(bomb, 0, {}, pylon).mass_kg == 57.0f,
               "no rack or pylon adds nothing; quantity 0 leaves the pylon only");
        perf::Aircraft jet2 = jet;
        const float one = perf::drag_n(jet2, {perf::station_store(bomb, 1, {}, {})}, 200.0f, 0.0f);
        const float many = perf::drag_n(jet2, {six}, 200.0f, 0.0f);
        expect(many > one, "a six-bomb rack costs more than one bomb");
    }
    perf::Aircraft no_power = jet;
    no_power.power_ok = false;
    const perf::Card np = perf::card(no_power, {});
    expect(std::isnan(np.cruise_power) && !np.over && np.stall == 70.0f, "missing power data leaves a dash, not the speeds");
    perf::Aircraft no_lift = jet;
    no_lift.parts[0].cla_a = 0.0f;
    expect(std::isnan(perf::card(no_lift, {}).cruise_power), "no lift slope gives no drag");
    expect(perf::mil_thrust_n(jet.engine, 0.99f, 0.0f) == 0.0f && perf::mil_thrust_n(jet.engine, 0.97f, 0.0f) > 0.0f &&
               perf::mil_thrust_n(jet.engine, 0.97f, 0.0f) < perf::mil_thrust_n(jet.engine, 0.5f, 0.0f),
           "dry thrust fades out at the Mach limit");
}

// The edit modal's pure preview.
void brief_modal_tests() {
    tprintf("brief modal\n");
    namespace R = LazyWorks::SF2Patch::route;
    namespace B = LazyWorks::SF2Patch::brief;
    // OYSTER as board 21 has it: Take-off, Depart, Marshal, Waypoint 4, IP, Tiran (target), Waypoint 7; 10 km a leg at 150 m/s TAS.
    auto flight_of = [](const std::vector<R::Cmd>& cmds) {
        R::Flight f;
        f.name = "OYSTER";
        f.alignment = "friendly";
        f.mission_type = "Strike";
        f.target_area = "Tiran";
        f.start = 1000.0f;
        float x = 0;
        for (const R::Cmd c : cmds) {
            R::Waypoint w;
            w.cmd = c;
            w.objective = c == R::Cmd::Objective;
            w.x = x;
            x += 10000;
            w.alt = c == R::Cmd::Takeoff ? 0.0f : 3000.0f;
            w.speed_tas = 150;
            f.wps.push_back(w);
        }
        return f;
    };
    const std::vector<R::Cmd> board = {R::Cmd::Takeoff, R::Cmd::Depart, R::Cmd::Marshal, R::Cmd::Waypoint, R::Cmd::Initial, R::Cmd::Objective, R::Cmd::Waypoint};
    R::Plan plan;
    plan.flights.push_back(flight_of(board));
    R::CheckInput none;  // no limits, no power: nothing is judged
    B::LegFields speed200;
    speed200.speed = L"300";

    {
        const B::Preview pv = B::preview_leg(plan, 0, 3, speed200, 0, 0, none);
        bool others_same = pv.valid && pv.after.flights[0].wps.size() == 7;
        for (size_t i = 0; others_same && i < 7; ++i)
            if (i != 4) others_same = B::detail::wp_same(pv.after.flights[0].wps[i], plan.flights[0].wps[i]);
        const R::Waypoint& w = pv.after.flights[0].wps[4];
        expect(others_same && w.set_speed && !w.set_alt && std::fabs(w.speed_tas - R::tas_from_ias(300.0f / 1.94268f, 3000.0f)) < 0.01f,
               "modal: a speed edit changes only the leg leaving the point, marked as set");
        expect(pv.after.flights[0].start == plan.flights[0].start && std::isnan(pv.after.flights[0].tot_target), "modal: the flight's start and TOT stay");
    }
    {
        R::CheckInput pw;
        pw.power = [](int, float tas, float) { return tas / 300.0f; };
        const B::Preview pv = B::preview_leg(plan, 0, 3, speed200, 0, 0, pw);
        const float was = 150.0f / 300.0f, now = R::tas_from_ias(300.0f / 1.94268f, 3000.0f) / 300.0f;
        const std::wstring power = L"Power on this leg: " + std::to_wstring(std::lround(was * 100)) + L"% \u2192 " + std::to_wstring(std::lround(now * 100)) + L"% mil";
        expect(pv.lines.size() == 4 && pv.lines[0].rfind(L"Arrive IP: ", 0) == 0 && pv.lines[1].rfind(L"Arrive Tiran: ", 0) == 0 &&
                   pv.lines[2].rfind(L"Arrive Waypoint 7: ", 0) == 0 && pv.lines[3] == power,
               "modal: the preview lists the new arrivals of the following points and the power on the leg");
        const float a = R::arrival(plan.flights[0], 4), b = R::arrival(pv.after.flights[0], 4);
        expect(pv.lines[0] == L"Arrive IP: " + B::clock_text(a, 0) + L" \u2192 " + B::clock_text(b, 0) && b < a, "modal: a faster leg arrives earlier, old then new");
    }
    {  // a late flight: the target TOT was met before the edit
        R::CheckInput lim;
        lim.limits = [](int) { return std::optional<R::Limits>(R::Limits{20.0f, 400.0f, 0.95f}); };
        R::Plan p = plan;
        p.flights[0].tot_target = R::tot(p.flights[0]).value();
        B::LegFields slow;
        slow.speed = L"60";
        const B::Preview pv = B::preview_leg(p, 0, 3, slow, 0, 0, lim);
        expect(pv.valid && pv.red_note.rfind(L"Reaches Tiran ", 0) == 0 && pv.red_note.find(L" late for TOT ") != std::wstring::npos,
               "modal: an edit that makes the flight late has the reason as the red note, and stays valid");
        expect(B::preview_leg(p, 0, 3, B::LegFields{}, 0, 0, lim).red_note.empty(), "modal: an edit that adds no problem has no red note");
    }
    {
        B::LegFields c;
        c.use_cruise = true;
        c.cruise_ias = 120.0f;
        R::Plan p = plan;
        p.flights[0].wps[4].set_speed = true;
        const B::Preview pv = B::preview_leg(p, 0, 3, c, 0, 0, none);
        const R::Waypoint& w = pv.after.flights[0].wps[4];
        expect(pv.valid && !w.set_speed && std::fabs(w.speed_tas - R::tas_from_ias(120.0f, 3000.0f)) < 0.01f, "modal: use cruise sets the type's cruise and clears set_speed");
        c.cruise_ias = std::numeric_limits<float>::quiet_NaN();
        const B::Preview nan = B::preview_leg(p, 0, 3, c, 0, 0, none);
        expect(!nan.valid && nan.error == L"Cruise speed unknown for this aircraft" && B::same_plan(nan.after, p), "modal: use cruise without a known cruise is refused");
    }
    {
        B::LegFields f;
        f.speed = L"abc";
        const B::Preview s = B::preview_leg(plan, 0, 3, f, 0, 0, none);
        expect(!s.valid && s.error == L"Speed: type a number" && B::same_plan(s.after, plan) && s.lines.empty(), "modal: a bad speed names the field and leaves the plan");
        f = {};
        f.alt = L"high";
        expect(B::preview_leg(plan, 0, 3, f, 0, 0, none).error.rfind(L"Altitude", 0) == 0, "modal: a bad altitude names the field");
        f = {};
        f.hold = L"-5";
        expect(B::preview_leg(plan, 0, 3, f, 0, 0, none).error.rfind(L"Hold", 0) == 0, "modal: a negative hold names the field");
        expect(!B::preview_leg(plan, 0, 7, speed200, 0, 0, none).valid && !B::preview_leg(plan, 5, 3, speed200, 0, 0, none).valid, "modal: no such leg or flight");
        const B::Preview last = B::preview_leg(plan, 0, 6, speed200, 0, 0, none);
        expect(!last.valid && last.error == L"No leg after the last point" && B::same_plan(last.after, plan), "modal: no speed edit after the last point");
        f = {};
        f.alt = L"10000";
        expect(B::preview_leg(plan, 0, 6, f, 0, 0, none).valid && B::preview_leg(plan, 0, 0, speed200, 0, 0, none).after.flights[0].wps[1].set_speed,
               "modal: the last point takes an altitude; the take-off row's speed is the leg to Depart");
    }
    {
        B::LegFields h;
        h.hold = L"1:40";
        const B::Preview pv = B::preview_leg(plan, 0, 2, h, 0, 0, none);
        expect(pv.valid && pv.after.flights[0].wps[2].loiter == 100.0f && pv.lines.size() == 4 && pv.lines[0].rfind(L"Arrive Waypoint 4: ", 0) == 0,
               "modal: a hold is set at the point and moves the later arrivals");
    }
    {  // clock text, board 21 convention
        const int origin = 13 * 3600 + 27 * 60 + 10;
        expect(B::parse_clock(L"14:02:30", origin) == 2120.0f && B::parse_clock(L"14:02", origin) == 2090.0f && B::parse_clock(L" 14:02:30 ", origin) == 2120.0f,
               "modal: parse_clock reads a time of day against the mission start");
        expect(B::parse_clock(L"0:10:00", -1) == 600.0f && B::parse_clock(L"25:00", origin) == std::nullopt && B::parse_clock(L"25:00", -1) == 90000.0f,
               "modal: without a mission start it is a mission time; hours stay below 24 with one");
        expect(B::parse_clock(L"00:05", 85800) == 900.0f, "modal: parse_clock takes the nearest time across midnight");
        expect(!B::parse_clock(L"", origin) && !B::parse_clock(L"abc", origin) && !B::parse_clock(L"14", origin) && !B::parse_clock(L"14:61", origin) &&
                   !B::parse_clock(L"14:02:61", origin) && !B::parse_clock(L"14:02:30:1", origin) && !B::parse_clock(L"-1:00", origin) && !B::parse_clock(L"14::30", origin),
               "modal: parse_clock refuses junk");
        expect(B::clock_text(*B::parse_clock(L"14:02:30", origin), origin) == L"14:02:30", "modal: parse_clock round-trips with clock_text");
    }
    expect(B::parse_hold(L"1:40") == 100.0f && B::parse_hold(L"100") == 100.0f && B::parse_hold(L"0:00") == 0.0f && B::parse_hold(L" 2:05 ") == 125.0f &&
               !B::parse_hold(L"-5") && !B::parse_hold(L"1:75") && !B::parse_hold(L"x") && !B::parse_hold(L"") && !B::parse_hold(L"1:") && !B::parse_hold(L"1.5"),
           "modal: parse_hold cases");
    {
        R::Plan agreed = plan;
        agreed.flights[0].start = 777.0f;
        agreed.flights[0].wps[3].alt = 1234.0f;
        const R::Flight r = B::reset_flight(agreed, 0);
        R::Plan back = plan;
        back.flights[0] = r;
        expect(B::same_plan(back, agreed) && B::reset_flight(agreed, 3).wps.empty() && B::reset_flight(agreed, -1).wps.empty(), "modal: reset route is the agreed flight");
    }
    {  // cascade: Take-off, Depart, three waypoints, IP, target
        R::Plan p;
        p.flights.push_back(flight_of({R::Cmd::Takeoff, R::Cmd::Depart, R::Cmd::Waypoint, R::Cmd::Waypoint, R::Cmd::Waypoint, R::Cmd::Initial, R::Cmd::Objective}));
        B::LegFields a;
        a.alt = L"10000";
        a.cascade_alt = true;
        const B::Preview pv = B::preview_leg(p, 0, 2, a, 0, 0, none);
        const float m = 10000.0f * 0.3048f;
        const auto& w = pv.after.flights[0].wps;
        expect(pv.valid && w[2].alt == m && w[3].alt == m && w[4].alt == m && w[5].alt == 3000.0f && w[6].alt == 3000.0f && w[3].set_alt && w[4].set_alt && !w[5].set_alt,
               "modal: cascade sets the point and the nav points after it up to the IP");
        expect(pv.lines.size() == 3 && pv.lines[0].rfind(L"Waypoint 3 altitude: ", 0) == 0 && pv.lines[2].rfind(L"Waypoint 5 altitude: ", 0) == 0,
               "modal: the cascade preview lists every point it changes");
        a.cascade_alt = false;
        const B::Preview one = B::preview_leg(p, 0, 2, a, 0, 0, none);
        expect(one.lines.size() == 1 && one.after.flights[0].wps[3].alt == 3000.0f, "modal: without cascade only that point changes");
    }
    {  // flight modal: take-off and TOT
        R::Plan p = plan;
        p.flights[0].tot_target = 2000.0f;
        p.flights[0].set_tot = true;
        B::FlightFields ff;
        ff.tot = L"-";
        const B::Preview clr = B::preview_flight(p, 0, ff, 0, none);
        expect(clr.valid && std::isnan(clr.after.flights[0].tot_target) && !clr.after.flights[0].set_tot, "modal: a TOT of - clears the target");
        ff.tot = L"none";
        expect(std::isnan(B::preview_flight(p, 0, ff, 0, none).after.flights[0].tot_target), "modal: a TOT of none clears the target");
        ff.tot = L"";
        const B::Preview keep = B::preview_flight(p, 0, ff, 0, none);
        expect(keep.valid && keep.after.flights[0].tot_target == 2000.0f && keep.lines.empty() && keep.red_note.empty(), "modal: empty fields change nothing");
        ff.tot = L"0:40:00";
        ff.takeoff = L"0:20:00";
        const B::Preview both = B::preview_flight(p, 0, ff, 0, none);
        const R::Flight& f = both.after.flights[0];
        expect(both.valid && f.tot_target == 2400.0f && f.set_tot && f.start == 1200.0f && both.lines.size() == 3 && both.lines[0] == L"Take-off: 0:16:40 \u2192 0:20:00",
               "modal: take-off and TOT are set, and the preview shows both");
        ff.tot = L"zz";
        const B::Preview bad = B::preview_flight(p, 0, ff, 0, none);
        expect(!bad.valid && bad.error.rfind(L"TOT", 0) == 0 && B::same_plan(bad.after, p), "modal: a bad TOT names the field");
        ff = {};
        ff.takeoff = L"1:2";
        expect(!B::preview_flight(p, 0, ff, 0, none).valid, "modal: a bad take-off is refused");
        R::CheckInput lim;
        ff = {};
        ff.takeoff = L"0:30:00";  // 800 s later than planned, against a TOT of 2000
        const B::Preview late = B::preview_flight(p, 0, ff, 0, lim);
        expect(late.valid && late.red_note.find(L" late for TOT ") != std::wstring::npos, "modal: a later take-off turns the flight late");
    }
    {  // the popup's pre-fill texts, the unchanged-field rule and the change summaries
        expect(B::speed_number(150.0f, 0) == L"291" && B::speed_number(150.0f, 1) == L"540", "modal: a speed is filled as a number in the display unit");
        expect(B::alt_number(1000.0f, 0) == L"3281" && B::alt_number(1000.0f, 1) == L"1000", "modal: an altitude is filled as a number in the display unit");
        expect(B::hold_text(100.0f) == L"1:40" && B::hold_text(0.0f) == L"0:00" && B::hold_text(3725.0f) == L"62:05", "modal: a hold is filled as m:ss");
        expect(B::unless_unchanged(L"292", L"292").empty() && B::unless_unchanged(L"300", L"292") == L"300" && B::unless_unchanged(L" 292 ", L"292").empty(),
               "modal: a field left as filled counts as empty");
        expect(B::edit_summary_reset("OYSTER") == "OYSTER reset its route", "modal: the reset summary names the flight");
        namespace N = LazyWorks::SF2Patch::net;
        R::Flight was;
        was.name = "OYSTER";
        const R::Cmd cmds[] = {R::Cmd::Takeoff, R::Cmd::Depart, R::Cmd::Waypoint, R::Cmd::Waypoint, R::Cmd::Waypoint, R::Cmd::Waypoint};
        for (const R::Cmd c : cmds) {
            R::Waypoint w;
            w.cmd = c;
            w.alt = 3000.0f;
            w.speed_tas = 150;
            was.wps.push_back(w);
        }
        was.start = 14 * 3600 + 2 * 60 + 30;
        // Speed is the leg leaving the point (stored on the next one); altitude and hold are the point's own.
        R::Flight now = B::edit_leg(was, 3, std::nullopt, 6096.0f);  // 20,000 ft
        now = B::edit_leg(now, 4, 92.6f, std::nullopt);              // 180 kt
        const std::string leg = B::edit_summary_leg(was, now, 3, 0);
        tprintf("  leg summary: %s\n", leg.c_str());
        expect(leg.rfind("OYSTER Waypoint 4 speed ", 0) == 0 && leg.find(" -> 180, alt 9,800 -> 20,000") != std::string::npos,
               "modal summary: speed and altitude, old -> new in feet and knots");
        expect(leg.find("(+") == std::string::npos, "modal summary: no cascade text without a cascade");
        R::Flight casc = was;
        R::set_alt_cascade(casc, 3, 6096.0f);
        expect(B::edit_summary_leg(was, casc, 3, 0) == "OYSTER Waypoint 4 alt 9,800 -> 20,000 (+2 after)", "modal summary: a cascade counts the later points");
        expect(B::edit_summary_leg(was, B::edit_leg(was, 3, std::nullopt, 6000.0f), 3, 1) == "OYSTER Waypoint 4 alt 3,000 -> 6,000", "modal summary: metric altitude in metres");
        R::Flight held = was;
        R::set_hold(held, 2, 240.0f);
        R::Flight with_hold = was;
        R::set_hold(with_hold, 2, 120.0f);
        expect(B::edit_summary_leg(with_hold, held, 2, 0) == "OYSTER Waypoint 3 hold 2:00 -> 4:00", "modal summary: hold as m:ss");
        expect(B::edit_summary_leg(was, with_hold, 2, 0) == "OYSTER Waypoint 3 hold none -> 2:00", "modal summary: no hold reads none");
        expect(B::edit_summary_leg(was, was, 3, 0) == "OYSTER Waypoint 4 edited", "modal summary: no change");
        expect(B::edit_summary_leg(was, was, 99, 0) == "OYSTER edited a waypoint", "modal summary: a bad point");
        R::Flight longf = B::edit_leg(B::edit_leg(was, 3, 92.6f, 6096.0f), 4, 92.6f, std::nullopt);
        R::set_hold(longf, 3, 3725.0f);
        R::set_alt_cascade(longf, 3, 6096.0f);
        const std::string cut = B::edit_summary_leg(was, longf, 3, 0);
        expect(cut.size() <= N::kRouteMaxSummary && cut.rfind("OYSTER Waypoint 4 ", 0) == 0, "modal summary: over-long text stays within the limit");
        R::Flight namef = longf;
        namef.name = std::string(50, 'A');
        const std::string cut2 = B::edit_summary_leg(was, namef, 3, 0);
        expect(cut2.size() == N::kRouteMaxSummary && cut2.rfind(std::string(50, 'A') + " Waypoint 4 ", 0) == 0, "modal summary: the cut takes the end, keeps the callsign and point");
        // the flight times
        R::Flight tf = was;
        tf.start = 14 * 3600 + 5 * 60;
        expect(B::edit_summary_flight(was, tf, 0) == "OYSTER take-off 14:02:30 -> 14:05:00", "modal summary: take-off");
        R::Flight tt = was;
        R::set_tot_target(tt, 14 * 3600 + 32 * 60);
        expect(B::edit_summary_flight(was, tt, 0) == "OYSTER TOT none -> 14:32:00", "modal summary: TOT set");
        expect(B::edit_summary_flight(tt, was, 0) == "OYSTER TOT 14:32:00 -> none", "modal summary: TOT cleared");
        R::Flight both = tt;
        both.start = tf.start;
        expect(B::edit_summary_flight(was, both, 0) == "OYSTER take-off 14:02:30 -> 14:05:00, TOT none -> 14:32:00", "modal summary: take-off and TOT");
        expect(B::edit_summary_flight(was, was, 0) == "OYSTER changed its times", "modal summary: no change in times");
        // the move and Undo texts
        expect(B::moved_text(5926.4f, 0) == "3.2 nm" && B::moved_text(3200.0f, 1) == "3.2 km", "modal summary: moved distance in nm or km");
        expect(B::tool_summary(B::Tool::Move, was, 3, 5926.4f, 0) == "OYSTER moved Waypoint 4 (3.2 nm)", "modal summary: a move says how far");
        std::vector<N::RouteEdit> log(2);
        log[0].seq = 1;
        log[0].summary = "OYSTER Waypoint 3 hold 2:00 -> 4:00";
        log[1].seq = 2;
        log[1].summary = std::string(90, 'x');
        expect(B::undo_summary(1, log) == "Undo of #1: OYSTER Waypoint 3 hold 2:00 -> 4:00", "modal summary: undo carries the entry's text");
        expect(B::undo_summary(2, log).size() == N::kRouteMaxSummary, "modal summary: undo text is cut to fit");
        expect(B::undo_summary(9, log) == "Undo of #9", "modal summary: undo of an unknown entry");
        std::vector<N::RouteEdit> one(1);
        one[0].summary = "OYSTER Waypoint 3 hold 2:00 -> 4:00";
        const std::wstring hint = B::changes_newest_hint(one);
        expect(hint.find(L"->") == std::wstring::npos && hint.find(B::kArrow) != std::wstring::npos, "modal summary: the hint strip turns -> into the arrow glyph");
    }
}

// The stock Planning Map's unit icon rules.
void map_units_tests() {
    tprintf("map units\n");
    namespace U = LazyWorks::SF2Patch::units;
    using K = U::Kind;
    auto flight = [](uint32_t side, double x, double y) {
        U::Flight f;
        f.side = side;
        f.x = x;
        f.y = y;
        f.type = 1;
        f.f780 = 0;
        f.count = 2;
        return f;
    };
    auto scene2 = [&]() {
        U::Scene s;
        s.side_mask = 7;
        s.neutral_bit = 4;
        s.flights.push_back(flight(1, 1000, 2000));
        s.flights.push_back(flight(1, 50000, 60000));
        s.viewer = 0;
        return s;
    };
    auto find = [](const std::vector<U::Icon>& v, int flight_index) -> const U::Icon* {
        for (const U::Icon& i : v) {
            if (i.flight == flight_index) return &i;
        }
        return nullptr;
    };
    auto has = [](const std::vector<U::Icon>& v, K k, double x, double y, int fl) {
        for (const U::Icon& i : v) {
            if (i.kind == k && i.x == x && i.y == y && i.flight == fl) return true;
        }
        return false;
    };
    expect(U::relation(1, 1, 7, 4) == 1, "units_relation: same side");
    expect(U::relation(1, 2, 7, 4) == 0, "units_relation: opposing");
    expect(U::relation(1, 4, 7, 4) == 2, "units_relation: neutral involved");
    expect(U::relation(1 | 8, 1, 7, 4) == 1, "units_relation: bits outside the mask are ignored");
    {
        U::Scene s = scene2();
        expect(U::lines_up_with_plan(s, 2), "units_lines_up: same size");
        expect(!U::lines_up_with_plan(s, 3), "units_lines_up: fewer records than the plan");
        U::Flight filler = flight(2, 0, 0);
        filler.flags = 0x1400;
        s.flights.push_back(filler);
        U::Flight help = flight(1, 0, 0);
        help.flags = 0x1000000;
        s.flights.push_back(help);
        expect(U::lines_up_with_plan(s, 2), "units_lines_up: parked fillers and the help flight after the plan");
        s.flights.push_back(flight(2, 0, 0));
        expect(!U::lines_up_with_plan(s, 2), "units_lines_up: a real flight after the plan");
    }
    {
        const std::vector<U::Icon> v = U::unit_icons(scene2());
        expect(has(v, K::FriendAir, 50000, 60000, 1), "units_own_side_real_position: other flight at its position");
        expect(has(v, K::FriendAir, 1000, 2000, 0), "units_own_side_real_position: the viewer");
    }
    {
        const uint32_t flag_cases[] = {0x1000, 0x1000000};
        for (const uint32_t fl : flag_cases) {
            U::Scene s = scene2();
            s.flights[1].flags = fl;
            expect(find(U::unit_icons(s), 1) == nullptr, "units_filters: flight flags hide the flight");
        }
        U::Scene a = scene2();
        a.flights[1].type = -1;
        expect(find(U::unit_icons(a), 1) == nullptr, "units_filters: type -1");
        U::Scene b = scene2();
        b.flights[1].type = 0x1b;
        expect(find(U::unit_icons(b), 1) == nullptr, "units_filters: type 0x1b");
        U::Scene b2 = scene2();
        b2.flights[1].type = -2;
        expect(find(U::unit_icons(b2), 1) == nullptr, "units_filters: type -2");
        U::Scene b3 = scene2();
        b3.flights[1].type = 0x1c;
        expect(find(U::unit_icons(b3), 1) == nullptr, "units_filters: type 0x1c");
        U::Scene c = scene2();
        c.flights[1].f780 = -1;
        expect(find(U::unit_icons(c), 1) == nullptr, "units_filters: f780 -1");
        U::Scene d = scene2();
        d.flights[1].count = 0;
        expect(find(U::unit_icons(d), 1) == nullptr, "units_filters: count 0");
        U::Scene e = scene2();
        e.flights[1].base = 0;
        e.bases.push_back({true, 0x4, 9, 9});
        expect(find(U::unit_icons(e), 1) == nullptr, "units_filters: base flag bit 2 hides the flight");
        U::Scene g = scene2();
        g.flights[0].flags = 0x1000;
        g.flights[0].type = -1;
        g.flights[0].count = 0;
        expect(find(U::unit_icons(g), 0) != nullptr, "units_filters: the viewer is not filtered");
    }
    {
        U::Scene s = scene2();
        s.flights[1].type = 0x1a;
        s.flights[1].first_cmd = 0;
        s.flights[1].first_x = 70000;
        s.flights[1].first_y = 80000;
        expect(has(U::unit_icons(s), K::FriendAir, 70000, 80000, 1), "units_type_1a_first_waypoint: first waypoint position");
        s.flights[1].first_cmd = 1;
        expect(has(U::unit_icons(s), K::FriendAir, 50000, 60000, 1), "units_type_1a_first_waypoint: own position when first_cmd is 1");
    }
    {
        U::Scene s = scene2();
        s.flights[1].side = 2;
        s.flights[1].base = 0;
        s.bases.push_back({true, 0, 90000, 91000});
        expect(has(U::unit_icons(s), K::EnemyAir, 90000, 91000, 1), "units_other_side_at_base: enemy at its base");
        s.flights[1].f798 = 3;
        expect(find(U::unit_icons(s), 1) == nullptr, "units_other_side_away_hidden");
    }
    {
        U::Scene s = scene2();
        s.flights[1].side = 2;
        s.flights[1].base = 0;
        s.flights.push_back(flight(1, 300, 400));
        expect(find(U::unit_icons(s), 1) == nullptr, "units_other_side_needs_base: no bases");
        expect(find(U::unit_icons(s), 2) != nullptr, "units_other_side_needs_base: same-side flight still drawn");
        s.bases.push_back({true, 0, 90000, 91000});
        s.flights[1].base = 5;
        expect(find(U::unit_icons(s), 1) == nullptr, "units_other_side_needs_base: base out of range");
        s.flights[1].base = 0;
        s.bases[0].ok = false;
        expect(find(U::unit_icons(s), 1) == nullptr, "units_other_side_needs_base: unreadable base");
    }
    {
        U::Scene s = scene2();
        s.flights[1].side = 4;
        s.flights[1].base = 0;
        s.bases.push_back({true, 0, 90000, 91000});
        expect(has(U::unit_icons(s), K::FriendAir, 90000, 91000, 1), "units_neutral_looks_friendly");
    }
    {
        U::Scene s = scene2();
        s.naval.push_back({0x40000, 2, 10, 20});
        s.naval.push_back({0x80000, 1, 30000, 40000});
        s.naval.push_back({0, 2, 50000, 60000});
        const std::vector<U::Icon> v = U::unit_icons(s);
        expect(has(v, K::EnemyNaval, 10, 20, -1), "units_naval: enemy");
        expect(has(v, K::FriendNaval, 30000, 40000, -1), "units_naval: friendly");
        expect(!has(v, K::EnemyNaval, 50000, 60000, -1) && !has(v, K::FriendNaval, 50000, 60000, -1), "units_naval: no flag, no icon");
    }
    {
        U::Scene s = scene2();
        s.flights[0].target_area = 3;
        s.have_target_pos = true;
        s.target_x = 5;
        s.target_y = 6;
        expect(has(U::unit_icons(s), K::TargetArea, 5, 6, -1), "units_target_area: drawn");
        s.flights[0].flags = 0x8000000;
        expect(!has(U::unit_icons(s), K::TargetArea, 5, 6, -1), "units_target_area: hidden by flag");
        s.flights[0].flags = 0;
        s.flights[0].target_area = -1;
        expect(!has(U::unit_icons(s), K::TargetArea, 5, 6, -1), "units_target_area: none without an area");
    }
    {
        U::Scene s = scene2();
        s.flights[0].target_area = 3;
        s.have_target_pos = true;
        s.target_x = 5;
        s.target_y = 6;
        s.naval.push_back({0x40000, 2, 10, 20});
        s.flights.push_back(flight(1, 300, 400));
        const std::vector<U::Icon> v = U::unit_icons(s);
        expect(v.size() == 5, "units_order: five icons");
        if (v.size() == 5) {
            expect(v[0].flight == -1 && v[0].kind == K::EnemyNaval, "units_order: naval first");
            expect(v[1].flight == 0, "units_order: then the viewer");
            expect(v[2].kind == K::TargetArea, "units_order: then the target area");
            expect(v[3].flight == 1 && v[4].flight == 2, "units_order: then other flights in list order");
        }
    }
    {
        U::Scene s;
        s.side_mask = 7;
        s.neutral_bit = 4;
        for (int i = 0; i < 3; ++i) s.flights.push_back(flight(1, 1000, 1000));
        s.viewer = 0;
        const std::vector<U::Icon> v = U::unit_icons(s);
        expect(v.size() == 3, "units_nudge_apart: three icons");
        if (v.size() == 3) {
            expect(v[0].x == 1000 && v[0].y == 1000, "units_nudge_apart: the first keeps the exact point");
            bool apart = true;
            for (size_t i = 0; i < 3; ++i) {
                for (size_t j = i + 1; j < 3; ++j) {
                    if ((std::max)(std::fabs(v[i].x - v[j].x), std::fabs(v[i].y - v[j].y)) < 0.9 * 6000.0) apart = false;
                }
            }
            expect(apart, "units_nudge_apart: pairwise apart");
        }
    }
    {
        U::Scene s = scene2();
        s.flights[0].target_area = 3;
        s.have_target_pos = true;
        s.target_x = 50000;
        s.target_y = 60000;
        expect(has(U::unit_icons(s), K::FriendAir, 50000, 60000, 1), "units_target_area: does not block or nudge a flight icon");
        expect(has(U::unit_icons(s), K::TargetArea, 50000, 60000, -1), "units_target_area: itself not nudged");
        U::Scene t = scene2();
        t.flights[1].base = 9;
        expect(has(U::unit_icons(t), K::FriendAir, 50000, 60000, 1), "units_same_side_bad_base: drawn at its real position");
        U::Scene w = scene2();
        w.flights[0].base = 0;
        w.bases.push_back({true, 0x4, 9, 9});
        expect(find(U::unit_icons(w), 0) != nullptr, "units_viewer_base_flag: the viewer is not hidden");
    }
    {
        U::Scene s = scene2();
        s.viewer = -1;
        expect(U::unit_icons(s).empty(), "units_no_viewer: nothing");
    }
    {   // units_spread, units_layers, units_hit: the pure icon rules
        namespace M = LazyWorks::SF2Patch::briefmap;
        std::vector<M::Px> at = {{100, 100}, {100, 100}, {100, 100}};
        M::spread_px(at, {true, true, true}, 32);
        expect(at[0].x == 100 && at[0].y == 100 && at[1].x == 132 && at[1].y == 100 && at[2].x == 132 && at[2].y == 68, "units_spread: three stacked icons fan out E then NE");
        std::vector<M::Px> nb = {{100, 100}, {100, 100}};
        M::spread_px(nb, {false, true}, 32);
        expect(nb[0].x == 100 && nb[0].y == 100 && nb[1].x == 100 && nb[1].y == 100, "units_spread: a non-blocking icon neither moves nor blocks");
        std::vector<M::Px> apart = {{100, 100}, {200, 100}};
        M::spread_px(apart, {true, true}, 32);
        expect(apart[0].x == 100 && apart[1].x == 200 && apart[1].y == 100, "units_spread: icons 100 px apart stay");

        const std::vector<U::Icon> ic = {{U::Kind::TargetArea, 0, 0, -1}, {U::Kind::EnemyAir, 0, 0, 5}, {U::Kind::FriendAir, 0, 0, 2},
                                         {U::Kind::FriendAir, 0, 0, 0},   {U::Kind::FriendAir, 0, 0, 1}, {U::Kind::FriendNaval, 0, 0, -1}};
        auto lo = M::layer_order(ic, {0, 1, 2}, 1, -1);
        expect(lo.size() == 6 && lo[0].icon == 0 && lo[0].band == M::Band::Target && lo[1].icon == 1 && lo[1].band == M::Band::Background &&
                   lo[2].icon == 5 && lo[2].band == M::Band::Background && lo[3].icon == 3 && lo[3].band == M::Band::Listed && lo[3].slot == 0 &&
                   lo[4].icon == 2 && lo[4].band == M::Band::Listed && lo[4].slot == 2 && lo[5].icon == 4 && lo[5].band == M::Band::Selected,
               "units_layers: target, background, listed by slot, selected");
        lo = M::layer_order(ic, {0, 1, 2}, 1, 1);
        expect(lo.size() == 6 && lo[5].icon == 1 && lo[5].band == M::Band::Hovered && lo[4].icon == 4 && lo[4].band == M::Band::Selected &&
                   std::none_of(lo.begin(), lo.end(), [](const M::Layer& l) { return l.icon == 1 && l.band == M::Band::Background; }),
               "units_layers: the hovered icon is last and leaves its band");
        lo = M::layer_order(ic, {0, 1, 2}, 1, 4);
        expect(lo.size() == 6 && lo[5].icon == 4 && lo[5].band == M::Band::Selected &&
                   std::none_of(lo.begin(), lo.end(), [](const M::Layer& l) { return l.band == M::Band::Hovered; }),
               "units_layers: the selected icon stays Selected when hovered");

        const std::vector<M::Px> pos = {{50, 50}, {100, 100}, {110, 100}};
        const std::vector<M::Layer> ord = {{0, M::Band::Target, -1}, {1, M::Band::Background, -1}, {2, M::Band::Background, -1}};
        expect(M::hit_icon(ord, pos, M::Px{105, 100}, 16) == 2, "units_hit: the later icon in order wins");
        expect(M::hit_icon(ord, pos, M::Px{100 - 17, 100}, 16) == -1, "units_hit: 17 px away misses");
        expect(M::hit_icon(ord, pos, M::Px{100 - 16, 100 + 16}, 16) == 1, "units_hit: 16 px away hits");
        expect(M::hit_icon(ord, pos, M::Px{50, 50}, 16) == -1, "units_hit: a target area is ignored");
    }
}

// The stock Planning Map's hover text, in the short form.
void map_tips_tests() {
    tprintf("map tips\n");
    namespace T = LazyWorks::SF2Patch::tips;
    namespace R = LazyWorks::SF2Patch::route;
    using V = std::vector<std::wstring>;
    const T::Strings en = T::english();
    auto flight = [](const char* mission, int size, const char* base) {
        R::Flight f;
        f.name = "Viper 1";
        f.type = "F-4E";
        f.mission_type = mission;
        f.base_area = base;
        f.size = size;
        return f;
    };
    {
        R::Flight f = flight("STRIKE", 4, "P6");
        f.target_area = "D1 Airfield";
        expect(T::flight_tip(en, f, true, L"F-4E Phantom II") ==
                   V({L"Viper 1", L"Strike", L"Target Area: D1 Airfield", L"4 F-4E Phantom II", L"Home Base: P6"}),
               "tips_friendly: name, mission, target, size and aircraft, base");
        f.target_area.clear();
        f.base_area.clear();
        expect(T::flight_tip(en, f, true, L"") == V({L"Viper 1", L"Strike", L"4 F-4E"}),
               "tips_friendly: no target or base drops those parts, the type stands in for the name");
    }
    {
        R::Flight f = flight("CAP", 4, "P1");
        expect(T::flight_tip(en, f, false, L"MiG-21") == V({L"ENEMY AIR UNIT", L"Unidentified", L"Home Base: P1", L"Strength: Unknown"}),
               "tips_enemy: a flight of four shows no aircraft");
        f.size = 6;
        expect(T::flight_tip(en, f, false, L"MiG-21") ==
                   V({L"ENEMY AIR UNIT", L"Unidentified", L"Home Base: P1", L"MiG-21", L"Strength: 5+ (estimated)"}),
               "tips_enemy: six show the aircraft and 5+");
        f.size = 12;
        expect(T::flight_tip(en, f, false, L"MiG-21").back() == L"Strength: 10+ (estimated)", "tips_enemy: twelve are 10+");
        f.size = 20;
        expect(T::flight_tip(en, f, false, L"MiG-21").back() == L"Strength: 20+ (estimated)", "tips_enemy: twenty are 20+");
        f.mission_type = "TRANSPORT";
        f.size = 6;
        expect(T::flight_tip(en, f, false, L"MiG-21") == V({L"ENEMY AIR UNIT", L"Unidentified", L"Home Base: P1", L"Strength: Unknown"}),
               "tips_enemy: a transport (index 12) shows no aircraft");
    }
    expect(T::naval_tip(en, true) == V({L"Friendly Naval Unit"}) && T::naval_tip(en, false) == V({L"Enemy Naval Unit"}), "tips_naval");
    expect(T::target_tip(en, L"D1 Airfield") == V({L"Target Area: D1 Airfield"}), "tips_target");
    {
        R::Flight f = flight("STRIKE", 2, "P6");
        R::Waypoint w;
        w.cmd = R::Cmd::Waypoint;
        w.alt = 3048;
        w.speed_tas = 200;
        f.wps.push_back(w);
        expect(T::waypoint_tip(en, f, 0, false, L"14:02:30") ==
                   V({L"Waypoint 1", L"Navigation Point", L"10000 ft", L"380 knots", L"Timing: 14:02:30"}),
               "tips_wp: imperial");
        expect(T::waypoint_tip(en, f, 0, true, L"14:02:30") ==
                   V({L"Waypoint 1", L"Navigation Point", L"3000 m", L"720 km/h", L"Timing: 14:02:30"}),
               "tips_wp: metric");
        f.wps[0].loiter = 300;
        expect(T::waypoint_tip(en, f, 0, false, L"").back() == L"Loiter Time: 5:00", "tips_wp: a loiter adds its part");
        f.wps[0].speed_tas = 0;
        f.wps[0].cmd = R::Cmd::Other;
        f.wps[0].command = "TAXI";
        expect(T::waypoint_tip(en, f, 0, false, L"") == V({L"Waypoint 1", L"TAXI", L"10000 ft", L"Loiter Time: 5:00"}),
               "tips_wp: no speed, no timing, the route's own command name");
    }
    expect(T::one_line({L"A", L"B", L"C"}) == L"A \u00B7 B \u00B7 C" && T::one_line({L"A"}) == L"A" && T::one_line({}).empty(), "tips_one_line");
    expect(T::mission_index("strike") == 4 && T::mission_index("TRANSPORT") == 12 && T::mission_index("BOGUS") == -1, "tips_index: mission");
    expect(T::command_index(R::Cmd::Takeoff) == 5 && T::command_index(R::Cmd::Marshal) == 3 && T::command_index(R::Cmd::Other) == -1,
           "tips_index: command");
    {
        const T::Strings g = T::from_game([](const wchar_t*, const wchar_t* key) -> const wchar_t* {
            return wcscmp(key, L"TXT_MENU_TIMING") == 0 ? L"Zeit:" : nullptr;
        });
        expect(g.timing == L"Zeit:" && g.base == L"Home Base:" && g.mission[4] == L"Strike", "tips_from_game: found keys replace, the rest stay English");
    }
}

// The lobby brief's rows and texts.
void brief_v2_state_tests() {
    tprintf("brief v2 state\n");
    namespace R = LazyWorks::SF2Patch::route;
    namespace B = LazyWorks::SF2Patch::brief;
    const LazyWorks::SF2Patch::hooks::LobbyGeometry geo_d;
    const auto& D = geo_d.deco;
    // Board 20's OYSTER: Take-off, Depart, Marshal (hold 1:40), Waypoint 4, IP, Tiran (target), Waypoint 7.
    auto board_flight = []() {
        R::Flight f;
        f.name = "OYSTER";
        f.type = "A-4B";
        f.alignment = "friendly";
        f.mission_type = "Strike";
        f.target_area = "Tiran";
        f.start = 13 * 3600 + 29 * 60 + 30;
        const R::Cmd cmds[] = {R::Cmd::Takeoff, R::Cmd::Depart, R::Cmd::Marshal, R::Cmd::Waypoint, R::Cmd::Initial, R::Cmd::Objective, R::Cmd::Waypoint};
        float x = 0;
        for (const R::Cmd c : cmds) {
            R::Waypoint w;
            w.cmd = c;
            w.objective = c == R::Cmd::Objective;
            w.x = x;
            x += 10000;
            w.alt = c == R::Cmd::Takeoff ? 0.0f : 3000.0f;
            w.speed_tas = 150;
            f.wps.push_back(w);
        }
        f.wps[2].loiter = 100;
        return f;
    };
    auto plan_of = [&](size_t points) {
        R::Plan p;
        R::Flight f = board_flight();
        while (f.wps.size() < points) f.wps.push_back(f.wps.back());
        f.wps.resize(points);
        p.flights.push_back(f);
        return p;
    };
    {  // v2_state_select_flight_resets_leg
        const R::Plan p = plan_of(7);
        B::State s;
        s.wp = 5;
        s.scroll = 3;
        s.group = 2;
        s = B::select_flight(s, p, 0);
        expect(s.flight == 0 && s.wp == 0 && s.scroll == 0 && s.group == 2, "v2_state_select_flight_resets_leg");
        s = B::select_flight(s, p, 9);
        expect(s.flight == -1 && s.wp == -1, "v2_state_select_flight_resets_leg: out of range selects none");
    }
    {  // v2_state_select_wp_scrolls
        const R::Plan p = plan_of(12);
        B::State s = B::select_flight({}, p, 0);
        s = B::select_wp(s, p, 9, 7);
        expect(s.wp == 9 && s.scroll == 3, "v2_state_select_wp_scrolls: wp 9 of 12, 7 rows -> scroll 3");
        s = B::select_wp(s, p, 4, 7);
        expect(s.wp == 4 && s.scroll == 3, "v2_state_select_wp_scrolls: a visible row does not scroll");
        s = B::select_wp(s, p, 1, 7);
        expect(s.wp == 1 && s.scroll == 1, "v2_state_select_wp_scrolls: up scrolls to the row");
    }
    {  // v2_state_step_clamps
        const R::Plan p = plan_of(12);
        B::State s = B::select_flight({}, p, 0);
        s = B::step_wp(s, p, -1, 7);
        expect(s.wp == 0 && s.scroll == 0, "v2_state_step_clamps: at the top");
        s = B::step_wp(s, p, 100, 7);
        expect(s.wp == 11 && s.scroll == 5, "v2_state_step_clamps: at the end");
        s = B::step_wp(s, p, 1, 7);
        expect(s.wp == 11 && s.scroll == 5, "v2_state_step_clamps: stays at the end");
    }
    {  // v2_state_plan_changed_cancels
        const R::Plan big = plan_of(12), shrunk = plan_of(7);
        B::State s = B::select_flight({}, big, 0);
        s = B::select_wp(s, big, 10, 7);
        const uint64_t g = s.plan_gen;
        s = B::on_plan_changed(s, shrunk);
        expect(s.wp == 6 && s.flight == 0 && s.plan_gen != g && s.scroll <= 6, "v2_state_plan_changed_cancels: wp clamped, plan_gen bumped");
        B::State none = B::select_flight({}, big, 0);
        none.wp = -1;
        none = B::on_plan_changed(none, shrunk);
        expect(none.flight == 0 && none.wp == -1, "v2_state_plan_changed_cancels: no leg selected stays so");
        s = B::on_plan_changed(s, R::Plan{});
        expect(s.flight == -1 && s.wp == -1, "v2_state_plan_changed_cancels: no flights");
    }
    {  // v2_toolbar_rules
        const R::Plan p = plan_of(7);
        B::State s = B::select_flight({}, p, 0);
        const wchar_t* why = L"Only the lead edits";
        for (int wp = 0; wp < 7; ++wp) {
            s.wp = wp;
            const bool plain = wp == 2 || wp == 3 || wp == 6;  // marshal and the two plain waypoints
            expect(B::tool_state(B::Tool::Trash, s, p, true, false, why).enabled == plain, "v2_toolbar_rules: trash only on plain points and the marshal");
        }
        s.wp = 3;
        for (const B::Tool t : {B::Tool::NewWp, B::Tool::Trash, B::Tool::Edit}) {
            const B::ToolState ts = B::tool_state(t, s, p, false, false, why);
            expect(!ts.enabled && ts.hint == why, "v2_toolbar_rules: not the lead -> disabled with the lead hint");
            const B::ToolState fr = B::tool_state(t, s, p, true, true, why);
            expect(!fr.enabled && fr.hint == L"Launched: the plan is frozen", "v2_toolbar_rules: frozen");
        }
        s.wp = 6;
        const B::ToolState last = B::tool_state(B::Tool::NewWp, s, p, true, false, why);
        expect(!last.enabled && last.hint == L"Select a waypoint before the last one", "v2_toolbar_rules: no new waypoint after the last point");
        s.wp = 3;
        for (const B::Tool t : {B::Tool::Prev, B::Tool::Next, B::Tool::ZoomIn, B::Tool::ZoomOut})
            expect(B::tool_state(t, s, p, false, true, why).enabled, "v2_toolbar_rules: view tools always enabled");
        expect(B::tool_state(B::Tool::NewWp, s, p, true, false, why).enabled && B::tool_state(B::Tool::Edit, s, p, true, false, why).enabled,
               "v2_toolbar_rules: editing enabled for the lead");
        s.wp = -1;
        expect(B::tool_state(B::Tool::Edit, s, p, true, false, why).enabled, "v2_toolbar_rules: EDIT with no waypoint opens the flight's times");
        expect(!B::tool_state(B::Tool::Edit, s, p, false, false, why).enabled, "v2_toolbar_rules: EDIT still needs the lead");
        for (const R::Cmd c : {R::Cmd::Takeoff, R::Cmd::Depart, R::Cmd::Approach, R::Cmd::LandLineup, R::Cmd::LandTouchdown}) {
            R::Plan q = p;
            q.flights[0].wps[3].cmd = c;
            s.wp = 3;
            const B::ToolState ts = B::tool_state(B::Tool::Edit, s, q, true, false, why);
            expect(!ts.enabled && ts.hint == L"Take-off, departure and landing points are fixed", "v2_toolbar_rules: EDIT on a fixed point is disabled with the reason");
        }
        s.wp = 3;
        expect(B::tool_state(B::Tool::Edit, s, p, true, false, why).enabled, "v2_toolbar_rules: EDIT on a Waypoint is enabled");
    }
    {  // v2_toolbar_anchor: the point NEW_WP inserts after
        const R::Plan p = plan_of(7);
        B::State s = B::select_flight({}, p, 0);
        s.wp = 3;
        expect(B::new_wp_anchor(p, s) == std::optional<size_t>(3), "v2_toolbar_anchor: after the selected waypoint");
        s.wp = -1;
        expect(B::new_wp_anchor(p, s) == std::optional<size_t>(1), "v2_toolbar_anchor: no waypoint selected -> the first allowed point, Depart");
        s.wp = 0;
        expect(!B::new_wp_anchor(p, s), "v2_toolbar_anchor: none after Take-off");
        s.wp = 1;
        expect(B::new_wp_anchor(p, s) == std::optional<size_t>(1), "v2_toolbar_anchor: allowed after Depart");
        for (const R::Cmd c : {R::Cmd::Approach, R::Cmd::LandLineup, R::Cmd::LandTouchdown}) {
            R::Plan q = p;
            q.flights[0].wps[3].cmd = c;
            s.wp = 3;
            expect(!B::new_wp_anchor(q, s), "v2_toolbar_anchor: none after Approach, Line-up and Touchdown");
        }
        {
            R::Plan q = p;
            q.flights[0].wps[3].cmd = R::Cmd::Approach;
            s.wp = 3;
            const B::ToolState ts = B::tool_state(B::Tool::NewWp, s, q, true, false, L"");
            expect(!ts.enabled && ts.hint == L"A new waypoint cannot go here", "v2_toolbar_anchor: the reason for a fixed anchor");
        }
        s.wp = 5;
        expect(B::new_wp_anchor(p, s) == std::optional<size_t>(5), "v2_toolbar_anchor: allowed after the last point before the end");
        s.wp = 6;
        expect(!B::new_wp_anchor(p, s), "v2_toolbar_anchor: nothing follows the last point");
        s.flight = -1;
        expect(!B::new_wp_anchor(p, s), "v2_toolbar_anchor: no flight");
    }
    {  // v2_toolbar_position: where NEW_WP puts the point
        R::Plan p = plan_of(7);
        p.flights[0].wps[1].x = 0;
        p.flights[0].wps[1].z = 0;
        p.flights[0].wps[2].x = 1000;
        p.flights[0].wps[2].z = -400;
        B::State s = B::select_flight({}, p, 0);
        s.wp = 1;
        const auto at0 = B::new_wp_position(p, s);
        expect(at0 && at0->first == 500 && at0->second == -200, "v2_toolbar_position: halfway to the next point");
        s.wp = -1;
        const auto first = B::new_wp_position(p, s);
        expect(first && first->first == 500 && first->second == -200, "v2_toolbar_position: no waypoint selected uses the leg after Depart");
        s.wp = 6;
        expect(!B::new_wp_position(p, s), "v2_toolbar_position: none after the last point");
        s.flight = -1;
        expect(!B::new_wp_position(p, s), "v2_toolbar_position: none without a flight");
    }
    {  // v2_wheel_scroll
        expect(B::wheel_scroll(0, -1, 11, 7) == 0, "v2_wheel_scroll: clamps at the top");
        expect(B::wheel_scroll(0, 1, 11, 7) == 1, "v2_wheel_scroll: one row down");
        expect(B::wheel_scroll(3, -1, 11, 7) == 2, "v2_wheel_scroll: one row up");
        expect(B::wheel_scroll(4, 1, 11, 7) == 4, "v2_wheel_scroll: clamps at max_scroll");
        expect(B::wheel_scroll(0, 1, 7, 7) == 0 && B::wheel_scroll(0, 1, 3, 7) == 0, "v2_wheel_scroll: nothing when everything fits");
    }
    {  // v2_bar_sync
        const B::BarSync moved = B::bar_sync(2, 2, 9, 11, 7);
        expect(moved.dirty && !moved.push && moved.scroll == 4 && moved.bar_top == 9, "v2_bar_sync: a bar the player moved sets the scroll, clamped");
        const B::BarSync low = B::bar_sync(5, 5, 1, 11, 7);
        expect(low.dirty && low.scroll == 1 && low.bar_top == 1, "v2_bar_sync: the bar moved up");
        const B::BarSync wheel = B::bar_sync(3, 2, 2, 11, 7);
        expect(wheel.push && !wheel.dirty && wheel.scroll == 3 && wheel.bar_top == 3, "v2_bar_sync: a wheel move is pushed to the bar");
        const B::BarSync same = B::bar_sync(3, 3, 3, 11, 7);
        expect(!same.push && !same.dirty && same.scroll == 3 && same.bar_top == 3, "v2_bar_sync: nothing when both agree");
        const B::BarSync none = B::bar_sync(3, 2, -1, 11, 7);
        expect(!none.push && !none.dirty && none.scroll == 3 && none.bar_top == 2, "v2_bar_sync: nothing without a list");
    }
    {  // v2_toolbar_cap
        const R::Plan p = plan_of(44);
        B::State s = B::select_flight({}, p, 0);
        const B::ToolState ts = B::tool_state(B::Tool::NewWp, s, p, true, false, L"");
        expect(!ts.enabled && ts.hint == L"No more waypoints (44)", "v2_toolbar_cap");
    }
    {  // v2_rows_named_by_start
        const R::Flight f = board_flight();
        const std::vector<B::LegRowV2> rows = B::leg_rows(f, {}, 0, 0, 0, -1, D);
        const wchar_t* names[] = {L"Take-off", L"Depart", L"Marshal \u00B7 hold 1:40", L"Waypoint 4", L"IP", L"Tiran (target)", L"Waypoint 7"};
        bool ok = rows.size() == 7;
        for (size_t i = 0; ok && i < 7; ++i) ok = rows[i].name == names[i];
        expect(ok, "v2_rows_named_by_start");
        expect(rows[0].arrive == L"13:29:30" && rows[0].alt == L"0", "v2_rows_named_by_start: first row arrives at the take-off time");
        R::Flight g = board_flight();
        g.wps[1].speed_tas = 100;
        g.wps[1].set_speed = true;
        const std::vector<B::LegRowV2> sr = B::leg_rows(g, {}, 0, 0, 0, -1, D);
        expect(sr[0].speed == B::detail::grouped(std::lround(R::ias_from_tas(100.0f, 3000.0f) * 1.94268f)) && sr[0].speed_colour == D.kAmber &&
                   sr[1].speed_colour == D.kTextDefault && sr[6].speed == B::kDashW,
               "v2_rows_speed_is_the_leg_leaving: speed and amber from the next point; the last row has a dash");
    }
    {  // v2_rows_colours: per cell, as board 20 shows
        R::Flight f = board_flight();
        f.wps[5].set_speed = true;  // the leg leaving the IP
        f.wps[6].set_alt = true;
        const std::vector<R::Issue> issues = {{0, 3, R::Problem::Late, 52}, {1, 1, R::Problem::Late, 52}, {0, -1, R::Problem::OutsidePackage, 90}};
        std::vector<B::LegRowV2> rows = B::leg_rows(f, issues, 0, 0, 0, 6, D);
        expect(rows[3].arrive_colour == D.kTextRed && rows[3].colour == D.kTextDefault && rows[3].issue, "v2_rows_colours: only the Arrive cell of an issue leg is red");
        expect(rows[4].speed_colour == D.kAmber && rows[4].alt_colour == D.kTextDefault && rows[4].arrive_colour == D.kTextDefault, "v2_rows_colours: amber only on the cell set by hand");
        expect(rows[6].selected && rows[6].colour == D.kTextSelected && rows[6].alt_colour == D.kTextSelected && rows[6].speed_colour == D.kTextSelected &&
                   rows[6].arrive_colour == D.kTextSelected,
               "v2_rows_colours: a selected row is blue all through, even with a set-by-hand cell");
        expect(!rows[1].issue && rows[1].arrive_colour == D.kTextDefault, "v2_rows_colours: another flight's and flight-row issues do not colour it");
        rows = B::leg_rows(f, issues, 0, 0, 0, 3, D);
        expect(rows[3].selected && rows[3].arrive_colour == D.kTextSelected && rows[3].issue, "v2_rows_colours: selected wins over the red cell");
        expect(D.kTextSelected == ((48u << 16) | (8u << 8) | 220u) && D.kTextRed == ((240u << 16) | (168u << 8) | 160u), "v2_rows_colours: board values");
    }
    {  // v2_range_text
        expect(B::range_text(0, 7, 9) == std::wstring(L"1") + B::kRangeDash + L"7 of 9", "v2_range_text: first page");
        expect(B::range_text(2, 7, 9) == std::wstring(L"3") + B::kRangeDash + L"9 of 9", "v2_range_text: clamped to the total");
        expect(B::range_text(0, 7, 0).empty(), "v2_range_text: no rows");
    }
    {  // v2_window_top
        expect(B::window_top(0, 5, 6, 4) == 2, "v2_window_top: scrolls down to the selected row");
        expect(B::window_top(3, 1, 6, 4) == 1, "v2_window_top: scrolls up to it");
        expect(B::window_top(1, 2, 6, 4) == 1, "v2_window_top: a visible row does not move it");
        expect(B::window_top(9, -1, 3, 4) == 0 && B::window_top(0, 0, 0, 4) == 0, "v2_window_top: short lists stay at the top");
    }
    {  // v2_perf_line
        expect(B::perf_line(L"A-4B", L"Strike", L"294 kt", L"40% mil") == L"A-4B \u00B7 Strike \u00B7 cruise 294 kt \u00B7 power 40% mil", "v2_perf_line");
    }
    {  // v2_wrap_text
        auto w = B::wrap_text(L"Reaches Tiran 0:52 late for TOT 14:02:30", 160, 8, 3);  // 20 chars a line
        expect(w.size() == 3 && w[0] == L"Reaches Tiran 0:52" && w[1] == L"late for TOT" && w[2] == L"14:02:30", "v2_wrap_text: breaks at spaces");
        w = B::wrap_text(L"one two three four five six seven eight nine ten", 80, 8, 2);  // 10 chars a line
        expect(w.size() == 2 && w[1].size() <= 10 && w[1].find(B::kEllipsis) != std::wstring::npos, "v2_wrap_text: the last line is cut with the ellipsis");
        expect(B::wrap_text(L"", 80, 8, 3).empty(), "v2_wrap_text: empty text");
        w = B::wrap_text(L"Supercalifragilistic", 80, 8, 3);
        expect(w.size() >= 1 && w[0].size() <= 10, "v2_wrap_text: a long word is cut");
    }
    {  // v2_check_key
        R::Plan p;
        p.flights.push_back(board_flight());
        B::CheckKey a;
        a.flights = {0};
        a.tots = B::tot_stamps(p, a.flights);
        B::CheckKey b = a;
        expect(a == b && std::isnan(a.tots[0].target), "v2_check_key: equal keys, NaN equals NaN");
        p.flights[0].tot_target = 50000.0f;
        b.tots = B::tot_stamps(p, b.flights);
        expect(!(a == b), "v2_check_key: differs when only tot_target changes");
        B::CheckKey c = b;
        expect(b == c, "v2_check_key: the same target is equal");
        p.flights[0].set_tot = true;
        c.tots = B::tot_stamps(p, c.flights);
        expect(!(b == c), "v2_check_key: differs when only set_tot changes");
        c = b;
        c.packages = {{0, 1}};
        expect(!(b == c), "v2_check_key: differs when the agreed packages change");
    }
    {  // v2_check_input
        perf::Aircraft a;
        a.stall = 50; a.max_sl = 300; a.mach_limit = 0.9f; a.ceiling_m = 12000;
        std::vector<B::FlightPerf> ps(2);
        ps[0].aircraft = a;
        const R::CheckInput in = B::check_input(ps, {{0, 1}});
        const std::optional<R::Limits> lm = in.limits(0);
        expect(lm && lm->stall_ias == 50 && lm->max_ias_sl == 300 && lm->mach_limit == 0.9f, "v2_check_input: limits from the type");
        expect(!in.limits(1) && !in.limits(5), "v2_check_input: unknown type or flight has no limits");
        expect(in.ceiling(0) == 12000 && std::isnan(in.ceiling(1)), "v2_check_input: ceiling");
        a.ceiling_m = 0;
        ps[0].aircraft = a;
        expect(std::isnan(B::check_input(ps, {}).ceiling(0)), "v2_check_input: a zero ceiling is unknown");
        expect(std::isnan(in.power(0, 200, 3000)) && std::isnan(in.climb(0, 200, 3000)), "v2_check_input: no power data is NaN");
        expect(in.packages.size() == 1 && in.packages[0][0] == 0, "v2_check_input: packages kept");
        a.stall = perf::kNaN; a.max_sl = perf::kNaN; a.mach_limit = perf::kNaN;
        ps[0].aircraft = a;
        const std::optional<R::Limits> open = B::check_input(ps, {}).limits(0);
        expect(open && open->stall_ias == 0 && open->max_ias_sl > 1e8f && open->mach_limit > 1e8f, "v2_check_input: missing limits refuse nothing");
    }
    {  // v2_tool_new_wp_halfway
        R::Plan p;
        p.flights.push_back(board_flight());
        p.flights[0].wps[3].x = 0;
        p.flights[0].wps[3].z = 0;
        p.flights[0].wps[4].x = 1000;
        p.flights[0].wps[4].z = -400;
        B::State s = B::select_flight({}, p, 0);
        s = B::select_wp(s, p, 3, 7);
        const auto mid = B::new_wp_position(p, s);
        expect(mid && mid->first == 500 && mid->second == -200, "v2_tool_new_wp_halfway: midpoint of the selected and the next point");
        const std::optional<size_t> at = mid ? R::add_after(p.flights[0], static_cast<size_t>(s.wp), mid->first, mid->second) : std::nullopt;
        expect(at && *at == 4 && p.flights[0].wps[4].x == 500 && p.flights[0].wps[4].z == -200, "v2_tool_new_wp_halfway: add_after puts it there");
        s = B::select_wp(s, p, static_cast<int>(at.value_or(0)), 7);
        expect(s.wp == 4, "v2_tool_new_wp_halfway: the new point is selected");
    }
    {  // v2_find_point_near: NEW_WP selects the point it added by place
        R::Flight f = board_flight();
        f.wps[3].x = 500;
        f.wps[3].z = -200;
        f.wps[4].x = 500.4f;
        f.wps[4].z = -200;
        expect(B::find_point_near(f, 500, -200) == std::optional<size_t>(3), "v2_find_point_near: the exact point");
        expect(B::find_point_near(f, 500.4f, -200) == std::optional<size_t>(4), "v2_find_point_near: the closer one wins");
        expect(!B::find_point_near(f, 502, -200), "v2_find_point_near: nothing within 1 m");
        R::Flight shifted = f;  // another edit inserted a point before it: the index moved, the place did not
        shifted.wps.insert(shifted.wps.begin() + 1, shifted.wps[1]);
        shifted.wps[1].x = 9999;
        expect(B::find_point_near(shifted, 500, -200) == std::optional<size_t>(4), "v2_find_point_near: an inserted point does not move the match");
        expect(!B::find_point_near(R::Flight{}, 0, 0), "v2_find_point_near: an empty flight");
    }
    {  // v2_tool_summary_texts
        const R::Flight f = board_flight();
        expect(B::tool_summary(B::Tool::NewWp, f, 4) == "OYSTER added Waypoint 5", "v2_tool_summary_texts: added");
        expect(B::tool_summary(B::Tool::Trash, f, 3) == "OYSTER deleted Waypoint 4", "v2_tool_summary_texts: deleted");
        {  // v2_drag_end_hint: the map ending a drag says so only when the plan changed
            std::vector<LazyWorks::SF2Patch::net::RouteEdit> lg(1);
            lg[0].author = "VIPER";
            expect(B::drag_end_hint(false, false, "OYSTER", lg).empty(), "v2_drag_end_hint: nothing changed, quiet");
            expect(B::drag_end_hint(true, false, "OYSTER", lg) == B::drag_cancel_hint("OYSTER", lg), "v2_drag_end_hint: plan moved");
            expect(B::drag_end_hint(false, true, "OYSTER", lg) == B::drag_cancel_hint("OYSTER", lg), "v2_drag_end_hint: point gone");
            B::DragState d;
            const R::Plan p = plan_of(7);
            const B::State st = B::select_flight({}, p, 0);
            expect(d.start(p, st, 0, 3) && !d.plan_moved(st.plan_gen) && !d.point_gone(p), "v2_drag_end_hint: a fresh drag has neither");
            expect(d.plan_moved(st.plan_gen + 1), "v2_drag_end_hint: a newer generation is a moved plan");
            expect(d.point_gone(plan_of(2)), "v2_drag_end_hint: a shorter route lost the point");
        }
        expect(B::tool_summary(B::Tool::Move, f, 3, 1852.0f, 0) == "OYSTER moved Waypoint 4 (1.0 nm)", "v2_tool_summary_texts: moved");
        expect(B::leg_rows(f, {}, 0, 0, 0, -1, D)[3].name == L"Waypoint 4", "v2_tool_summary_texts: numbering matches the leg rows");
    }
    {  // v2_ready_label
        expect(B::ready_label(false, false) == L"Ready", "v2_ready_label: a pilot not ready");
        expect(B::ready_label(false, true) == L"Ready \u2713" && B::ready_label(false, true) == std::wstring(B::kReadyOn), "v2_ready_label: ready has the tick (one glyph source)");
        expect(B::ready_label(true, false).empty() && B::ready_label(true, true).empty(), "v2_ready_label: the host has none");
    }
    {  // v2_ready_hint
        expect(B::ready_hint(true) == L"You are ready. Click Ready to cancel.", "v2_ready_hint: ready");
        expect(B::ready_hint(false).empty(), "v2_ready_hint: not ready has none");
    }
    {  // v2_ready_hint_priority
        std::vector<LazyWorks::SF2Patch::net::RouteEdit> log;
        expect(B::strip_hint(L"", false, true, 0, log) == L"You are ready. Click Ready to cancel.", "v2_ready_hint_priority: ready, no edits: the ready hint");
        LazyWorks::SF2Patch::net::RouteEdit e;
        e.seq = 3;
        e.author = "VIPER";
        e.summary = "OYSTER moved Waypoint 4";
        log.push_back(e);
        expect(B::strip_hint(L"", false, true, 3, log) == L"You are ready. Click Ready to cancel.", "v2_ready_hint_priority: an edit from before Ready does not hide it");
        expect(B::strip_hint(L"", false, true, 2, log) == L"VIPER: OYSTER moved Waypoint 4", "v2_ready_hint_priority: a newer edit shows its banner");
        expect(B::strip_hint(L"Not ready.", true, true, 2, log) == L"Not ready.", "v2_ready_hint_priority: a live note wins");
        expect(B::strip_hint(L"old", false, true, 2, log) == L"VIPER: OYSTER moved Waypoint 4", "v2_ready_hint_priority: an expired note is ignored");
        expect(B::strip_hint(L"", false, false, 0, log) == L"VIPER: OYSTER moved Waypoint 4", "v2_ready_hint_priority: not ready: the banner");
    }
    {  // v2_popup_request: the popup kind is what was asked for, taken once
        using namespace LazyWorks::SF2Patch::hooks;
        PopupRequest pr;
        expect(pr.take() == PopupKind::None, "v2_popup_request: nothing asked, nothing taken");
        expect(pr.request(kLobbyBriefChanges) == PopupKind::Changes && pr.pending() == PopupKind::Changes, "v2_popup_request: the changes list");
        expect(pr.take() == PopupKind::Changes && pr.take() == PopupKind::None, "v2_popup_request: taken once");
        expect(pr.request(kLobbyBriefPopup) == PopupKind::Edit && pr.take() == PopupKind::Edit, "v2_popup_request: the edit popup");
        expect(pr.request(L"Other") == PopupKind::None && pr.request(nullptr) == PopupKind::None, "v2_popup_request: an unknown name is none");
        pr.request(kLobbyBriefChanges);
        pr.clear();
        expect(pr.take() == PopupKind::None, "v2_popup_request: a cleared request is gone");
    }
    {  // v2_changes_newest_hint
        std::vector<LazyWorks::SF2Patch::net::RouteEdit> log;
        expect(B::changes_newest_hint(log).empty(), "v2_changes_newest_hint: no edits, no hint");
        LazyWorks::SF2Patch::net::RouteEdit e;
        e.seq = 5;
        e.author = "Cyberwiz";
        e.summary = "OYSTER Waypoint 4 speed 294 -> 180";
        log.push_back(e);
        const std::wstring arrow = B::kFontHasGlyphs ? L"\u2192" : L"->";
        expect(B::changes_newest_hint(log) == L"Cyberwiz: OYSTER Waypoint 4 speed 294 " + arrow + L" 180", "v2_changes_newest_hint: author, summary, arrow glyph");
        if (B::kFontHasGlyphs) expect(B::changes_newest_hint(log) == L"Cyberwiz: OYSTER Waypoint 4 speed 294 \u2192 180", "v2_changes_newest_hint: the arrow");
        log.back().author.clear();
        log.back().summary = "OYSTER moved Waypoint 4";
        expect(B::changes_newest_hint(log) == L"Host: OYSTER moved Waypoint 4", "v2_changes_newest_hint: a blank author is the host");
        expect(B::strip_hint(L"", false, false, 0, log) == B::changes_newest_hint(log), "v2_changes_newest_hint: the strip shows it (one path)");
    }
    {  // v2_changes_rows
        using E = LazyWorks::SF2Patch::net::RouteEdit;
        std::vector<E> log(4);
        log[0].seq = 1; log[0].kind = LazyWorks::SF2Patch::net::RouteKind::LineUp; log[0].author = "host"; log[0].summary = "Line-up";
        log[1].seq = 2; log[1].author = "ASP 1"; log[1].summary = "ASP leg 2: 450 kt";
        log[2].seq = 3; log[2].author = "VIPER"; log[2].summary = "OYSTER moved Waypoint 4";
        log[3].seq = 4; log[3].kind = LazyWorks::SF2Patch::net::RouteKind::Undo; log[3].undoes = 2; log[3].author = "host"; log[3].summary = "Undo of #2";
        const auto h = B::changes_rows(log, true);
        expect(h.size() == 4 && h[0].seq == 4 && h[1].seq == 3 && h[2].seq == 2 && h[3].seq == 1, "v2_changes_rows: newest first, as log_rows");
        expect(h[0].row.cell[2] == L"Undo" && h[1].row.cell[1] == L"VIPER" && h[1].text == L"#3 VIPER: OYSTER moved Waypoint 4", "v2_changes_rows: the text is number, author, summary");
        expect(!h[0].undo && h[1].undo && !h[2].undo && !h[3].undo, "v2_changes_rows: host Undo only on an Edit not yet undone");
        expect(h[2].undone && !h[1].undone && !h[0].undone, "v2_changes_rows: an undone edit is marked");
        const auto p = B::changes_rows(log, false);
        expect(p.size() == 4 && !p[0].undo && !p[1].undo && !p[2].undo && !p[3].undo, "v2_changes_rows: a pilot has no Undo");
        expect(B::changes_rows({}, true).empty(), "v2_changes_rows: none without edits");
    }
    {  // v2_loadout_state
        const B::ToolState seated = B::loadout_state(2);
        expect(seated.enabled && seated.hint.empty(), "v2_loadout_state: a seated pilot may edit");
        const B::ToolState none = B::loadout_state(-1);
        expect(!none.enabled && none.hint == L"Take a seat to edit your loadout.", "v2_loadout_state: no seat, no loadout");
    }
    {  // v2_drag_cancel_restores
        R::Plan p;
        p.flights.push_back(board_flight());
        const R::Plan start = p;
        B::State s = B::select_flight({}, p, 0);
        B::DragState d;
        expect(!d.start(p, s, 0, 0), "v2_drag_cancel_restores: a take-off point cannot be dragged");
        expect(d.start(p, s, 0, 3) && d.active(), "v2_drag_cancel_restores: a waypoint can");
        const R::Plan mid = d.move(1234.0f, 5678.0f);
        expect(mid.flights[0].wps[3].x == 1234.0f && mid.flights[0].wps[3].z == 5678.0f && mid.flights[0].wps[2].x == start.flights[0].wps[2].x,
               "v2_drag_cancel_restores: move shows the point at the cursor");
        const R::Plan back = d.cancel();
        expect(!d.active() && back.flights[0].wps[3].x == start.flights[0].wps[3].x && back.flights[0].wps[3].z == start.flights[0].wps[3].z &&
                   LazyWorks::SF2Patch::brief::same_plan(back, start),
               "v2_drag_cancel_restores: cancel gives the start plan");
        // drop: submits the moved plan while the plan is unchanged
        expect(d.start(p, s, 0, 3), "v2_drag_cancel_restores: restart");
        d.move(900.0f, 800.0f);
        const std::optional<R::Plan> dropped = d.drop(p, s.plan_gen);
        expect(dropped && dropped->flights[0].wps[3].x == 900.0f && !d.active(), "v2_drag_cancel_restores: drop gives the moved plan");
        // stale: plan_gen changed
        expect(d.start(p, s, 0, 3), "v2_drag_cancel_restores: restart 2");
        d.move(900.0f, 800.0f);
        expect(!d.drop(p, s.plan_gen + 1) && !d.active(), "v2_drag_cancel_restores: a changed plan_gen cancels");
        // stale: the index is gone
        expect(d.start(p, s, 0, 3), "v2_drag_cancel_restores: restart 3");
        R::Plan shorter = p;
        shorter.flights[0].wps.resize(3);
        expect(!d.drop(shorter, s.plan_gen) && !d.active(), "v2_drag_cancel_restores: an index out of range cancels");
        expect(!d.valid(shorter, s.plan_gen), "v2_drag_cancel_restores: inactive is not valid");
        expect(d.start(p, s, 0, 3) && d.valid(p, s.plan_gen) && !d.valid(shorter, s.plan_gen) && !d.valid(p, s.plan_gen + 1),
               "v2_drag_cancel_restores: valid only on the same generation with the index in range");
        d.cancel();
        // a click without any move submits nothing
        expect(d.start(p, s, 0, 3), "v2_drag_cancel_restores: restart 4");
        expect(!d.drop(p, s.plan_gen) && !d.active() && LazyWorks::SF2Patch::brief::same_plan(p, start), "v2_drag_cancel_restores: drop without a move is nothing to submit");
    }
    {  // v2_drag_network_cancel_hint
        std::vector<LazyWorks::SF2Patch::net::RouteEdit> log;
        expect(B::drag_cancel_hint("OYSTER", log) == L"OYSTER changed. Check and try again.", "v2_drag_network_cancel_hint: no log");
        LazyWorks::SF2Patch::net::RouteEdit e;
        e.author = "VIPER";
        log.push_back(e);
        expect(B::drag_cancel_hint("OYSTER", log) == L"OYSTER changed (by VIPER). Check and try again.", "v2_drag_network_cancel_hint: author");
        log.back().author.clear();
        expect(B::drag_cancel_hint("OYSTER", log) == L"OYSTER changed (by host). Check and try again.", "v2_drag_network_cancel_hint: host");
    }
}

void lobby_brief_tests() {
    tprintf("lobby brief\n");
    namespace R = LazyWorks::SF2Patch::route;
    namespace B = LazyWorks::SF2Patch::brief;
    // A flight holds 45 s at its first waypoint (a marshal point), then flies 10 km at 200 m/s to its objective: TOT = StartTime + 95.
    auto flight = [](const char* name, const char* task, const char* area, float tot, const char* type = "Test Jet") {
        R::Flight f;
        f.name = name;
        f.type = type;
        f.alignment = "friendly";
        f.mission_type = task;
        f.target_area = area;
        f.start = tot - 95;
        R::Waypoint a;
        a.cmd = R::Cmd::Marshal;
        a.speed_tas = 200;
        a.alt = 3000;
        a.loiter = 45;
        R::Waypoint b;
        b.cmd = R::Cmd::Objective;
        b.objective = true;
        b.x = 10000;
        b.speed_tas = 200;
        b.alt = 3000;
        f.wps = {a, b};
        return f;
    };
    R::Plan before;
    before.flights = {flight("ANVIL", "STRIKE", "Depot", 39267), flight("GOPHER", "ESCORT", "Depot", 39270),
                      flight("SWEEP", "SWEEP", "Depot", 39200), flight("OTHER", "STRIKE", "Bridge", 20000)};
    R::Plan after = before;
    after.flights[0].start = 39376 - 95;  // the strike's TOT moved 1:49 later
    after.flights[1].start = 39379 - 95;
    const std::vector<B::Group> gs = B::groups(after);
    expect(gs.size() >= 2 && gs[0].area == "Depot" && gs[0].kind == "package" && gs[0].flights.size() >= 2 && gs[0].flights[0] == 0,
           "the objective's groups: the strike's package first");
    expect(B::areas(after) == std::vector<std::string>({"Depot", "Bridge"}), "the tabs list the target areas with friendly flights");
    expect(B::group_label(gs[0]).find(L"Depot \u00B7 package (") == 0 && B::group_of(gs, 0) == 0 && B::group_of(gs, 99) == -1, "a tab reads target, group and count");
    expect(B::group_note(gs[0]).size() == 2, "two lines above the flight list");
    const std::vector<int> pkg = {0, 1, 2};
    const auto rows = B::timing_table(after, pkg, &before, 0);
    expect(rows.size() == 3 && rows[0].tot == L"10:56:16 ^ +1:49", "a changed TOT cell reads the time, an arrow and the shift");
    expect(rows[0].takeoff == L"10:54:41 ^ +1:49", "the take-off cell shows its shift too");
    expect(rows[0].hold == L"0:45", "an unchanged hold shows no marker");
    expect(rows[2].tot == L"10:53:20", "a TOT that did not move has no marker");
    expect(rows[0].kind == B::Check::Good && rows[0].check == L"Package time", "the strike reads Package time");
    expect(B::timing_table(after, pkg, nullptr, 0)[0].tot == L"10:56:16", "no earlier plan: no markers");
    expect(B::timing_table(after, pkg, &before, 0, 1000)[0].tot == L"11:12:56 ^ +1:49", "timing rows take the mission start as origin");
    {
        const auto sw = B::timing_table(after, pkg, &before, 0)[2];
        expect(sw.kind != B::Check::Good && sw.check.find(L"the strike") != std::wstring::npos, "a sweep outside the package is compared with the strike");
    }

    // Legs: default or set, in the display unit; indicated speed.
    R::Flight lf = before.flights[0];
    lf.wps[1].set_speed = true;
    lf.wps[1].speed_tas = 250;
    const auto legs = B::leg_table(lf, nullptr, 0);
    expect(legs.size() == 1 && legs[0].wp == 1 && legs[0].speed.find(L"set") != std::wstring::npos && legs[0].alt.find(L"9800 ft") == 0,
           "a leg row names its end point, the speed tag and the altitude");
    expect(B::leg_table(before.flights[0], nullptr, 0)[0].speed.find(L"default") != std::wstring::npos, "an untouched leg reads default");
    expect(B::leg_table(lf, nullptr, 1)[0].alt.find(L"3000 m") == 0, "metric altitude");
    {
        R::Flight bf = lf;
        bf.wps[1].speed_tas = 200;
        const auto lr = B::leg_table(lf, &bf, 0);
        expect(lr[0].changed && !B::leg_table(lf, &lf, 0)[0].changed, "a leg the last edit changed is marked");
    }
    expect(B::clock_text(109.0f, 39267) == L"10:56:16" && B::clock_text(100.0f, 86399) == L"0:01:39" && B::clock_text(109.0f) == L"0:01:49",
           "the clock time is the mission's start time of day plus the seconds, wrapping at 24 h");

    // The card.
    perf::Card c;
    c.takeoff = 93.0f;
    c.climb = 268.0f;
    c.cruise = 220.8f;
    c.approach = 140.0f;
    c.stall = 77.7f;
    c.cruise_power = 0.612f;
    const B::CardText ct = B::card_text(c, 0);
    expect(ct.speeds.size() == 5 && ct.speeds[0].value == L"~181 kt" && ct.speeds[3].value == L"~272 kt" && ct.power == L"61% mil" && !ct.over,
           "the card has five speed rows, with ~ on take-off and approach");
    expect(ct.speeds[1].value == L"521 kt" && ct.speeds[2].value == L"429 kt" && ct.speeds[4].value == L"151 kt" && std::fabs(ct.power_fraction - 0.612f) < 1e-4f,
           "the card's speeds in knots and the bar's fraction");
    expect(B::card_text(c, 1).speeds[2].value == L"795 km/h", "the card in km/h");
    perf::Card none;
    expect(B::card_text(none, 0).speeds[0].value == L"\u2014" && B::card_text(none, 0).power == L"\u2014" && B::card_text(none, 0).power_fraction == 0.0f,
           "an unknown value is a dash");

    // Text helpers.
    const auto w = B::wrap(L"alpha beta gamma delta", 11);
    expect(w.size() == 2 && w[0] == L"alpha beta" && w[1] == L"gamma delta" && B::wrap(L"", 10).empty(), "wrap breaks at spaces");
    expect(B::wrap(L"abcdefghij", 4).size() == 3, "a word longer than the line is cut");
    expect(B::lead_name({9, 8, 4}, {L"B", L"A", L"C"}, 2) == L"A" && B::lead_name({9}, {L"B"}, 0).empty(), "the lead is the lowest human seat's pilot");
    expect(B::later_text(52) == L"0:52 later" && B::later_text(-52) == L"0:52 earlier", "later and earlier text");
    expect(B::mission_line(after, L"Vietnam", 1000).find(L"Strike \u00B7 Vietnam \u00B7 first take-off ") == 0, "the mission line");
    {
        R::Flight moved = before.flights[0];
        moved.start += 52;
        const std::wstring bn = B::drag_banner(before.flights[0], moved, "marshal point");
        expect(bn.find(L"Dragging the marshal point: ANVIL now reaches Depot 0:52 later") == 0, "the drag banner names the point, the target and the shift");
        expect(B::drag_banner(before.flights[0], before.flights[0], "IP").find(L"same time") != std::wstring::npos, "no shift reads as the same time");
        R::Waypoint wp;
        wp.cmd = R::Cmd::Marshal;
        expect(B::point_name(wp) == "marshal point", "a marshal point is named so");
    }

    // The absorb prompt.
    R::Plan edited = before;
    edited.flights[0].wps[1].x = 60000;  // a longer route
    auto lim = [](const std::string&) { return R::Limits{0.0f, 1e9f, 1e9f}; };
    const std::vector<R::Option> opts = R::options(before, edited, 0, lim, 0);
    const B::AbsorbText at = B::absorb_text(before, edited, 0, opts, 0, "marshal point moved");
    expect(at.header == L"ANVIL: marshal point moved" && at.choices.size() == 4 && at.sentence.find(L"longer") != std::wstring::npos, "the prompt's header and sentence");
    expect(!opts[0].allowed && !at.choices[0].allowed && at.choices[0].lines[0].find(L"Not possible") == 0 && at.choices[0].lines[0].find(B::detail::wide(opts[0].reason)) != std::wstring::npos,
           "a refused choice says why");
    expect(opts[2].allowed && at.choices[2].title.find(L"Take-off") == 0 && at.choices[2].title.find(L"\u2192") != std::wstring::npos, "the take-off choice shows before and after");
    expect(at.choices[3].title.find(L"TOT") == 0 && B::absorb_text(before, edited, 9, opts, 0, "x").choices.empty(), "the TOT choice; a bad flight gives nothing");

    expect(B::scroll_into_view(0, 3, 6) == 0 && B::scroll_into_view(0, 6, 6) == 1 && B::scroll_into_view(4, 2, 6) == 2 && B::scroll_into_view(2, -1, 6) == 0 &&
               B::scroll_into_view(1, 9, 6) == 4,
           "the legs table scrolls a picked leg into view and no further");
    {   // The glyphs in the text table are single characters, not UTF-8 read as code pages (C1).
        std::wstring up, down;
        for (const LazyWorks::SF2Patch::hooks::LobbyText& t : LazyWorks::SF2Patch::hooks::kLobbyTexts) {
            if (std::wstring(t.key) == L"TXT_LAZY_BRIEF_UP") up = t.text;
            if (std::wstring(t.key) == L"TXT_LAZY_BRIEF_DOWN") down = t.text;
        }
        expect(up == L"^" && down == L"v", "the scroll arrows are the ASCII fallbacks (the game font has no triangles)");
        expect(B::kUp == up && B::kDown == down && std::wstring(B::kReadyOn).find(L"Ready") != std::wstring::npos, "the glyphs are chosen in one place (brief::kUp, kDown, kReadyOn)");
    }
    {   // v2_fit_text_cuts: a long name is cut to its box with the ellipsis; a short one is left alone.
        const std::wstring cut = B::fit_text(L"VMA-121 Green Knights 1", 120, 8);
        const std::wstring ell = B::kEllipsis;
        expect(cut.size() <= 15 && cut.size() > ell.size() && cut.compare(cut.size() - ell.size(), ell.size(), ell) == 0 && cut.compare(0, 6, L"VMA-12") == 0,
               "v2_fit_text_cuts: cut to the box, ends with the ellipsis");
        expect(B::fit_text(L"OYSTER", 120, 8) == L"OYSTER" && B::fit_text(L"", 120, 8).empty() && B::fit_text(L"ABCDEFGHIJKLMNO", 120, 8) == L"ABCDEFGHIJKLMNO" &&
                   B::fit_text(L"ABCDEFGHIJKLMNOP", 120, 8).size() == 15 && B::fit_text(L"abc", 0, 8).empty() && B::fit_text(L"abc", 120, 0) == L"abc",
               "a short text is unchanged, the box edge is exact, a zero box is empty");
    }
    // Who may edit, and what the fields take.
    expect(B::can_edit(true, -1, {}, 3) && !B::can_edit(false, -1, {}, 3), "the host edits any flight");
    expect(B::can_edit(false, 8, {8, 9, 4}, 2) && !B::can_edit(false, 9, {8, 9, 4}, 2) && !B::can_edit(false, 4, {8, 9, 4}, 2),
           "the lead is the lowest human seat in the flight (seat / 4)");
    expect(!B::can_edit(false, 8, {8}, 0), "a pilot cannot edit another flight");
    expect(B::editable_flights(true, -1, {}, {0, 2}, false) == std::vector<int>({0, 2}), "the host drags every shown flight");
    expect(B::editable_flights(true, -1, {}, {0, 2}, true).empty(), "nothing is draggable once the plan is frozen");
    expect(B::editable_flights(false, 8, {8}, {0, 2}, false) == std::vector<int>({2}), "a lead drags only its own flight");
    expect(B::parse_alt("5000", 0).value() > 1523.0f && B::parse_alt("5000 ft", 0).value() < 1525.0f && B::parse_alt("1500 m", 1).value() == 1500.0f,
           "typed altitudes");
    expect(!B::parse_alt("abc", 0) && !B::parse_alt("-5", 0) && !B::parse_alt("100 m", 0), "bad altitudes are refused");
    const R::Flight el = B::edit_leg(before.flights[0], 1, R::parse_speed("432 kt", 0), B::parse_alt("5000", 0));
    expect(el.wps[1].set_speed && el.wps[1].set_alt && std::fabs(el.wps[1].alt - 1524.0f) < 0.5f &&
               std::fabs(R::ias_from_tas(el.wps[1].speed_tas, el.wps[1].alt) - 432.0f / 1.94268f) < 0.1f,
           "a leg edit stores the typed indicated speed as a true airspeed at the typed altitude");
    const R::Flight ea = B::edit_leg(before.flights[0], 1, std::nullopt, B::parse_alt("5000", 0));
    expect(ea.wps[1].speed_tas == before.flights[0].wps[1].speed_tas && ea.wps[1].set_alt && !ea.wps[1].set_speed,
           "an altitude edit keeps the true airspeed");
    const std::string sum = B::change_summary(before.flights[0], el, R::Absorb::Takeoff, 0);
    expect(sum.size() <= 80 && sum.find("ANVIL") == 0 && sum.find("432 kt") != std::string::npos && sum.find("take-off") != std::string::npos,
           "a change summary names the flight, the leg and what absorbs it");
    {
        const std::string tot_sum = B::change_summary(before.flights[0], el, R::Absorb::Tot, 1);
        expect(std::all_of(tot_sum.begin(), tot_sum.end(), [](char ch) { return ch >= 0x20 && ch < 0x7f; }), "a summary is printable ASCII");
    }
    expect(B::same_plan(before, before) && !B::same_plan(before, after) && !B::same_plan(before, edited), "plans compare by start and route");

    // The change log.
    std::vector<RouteEdit> edits(3);
    edits[0].seq = 1;
    edits[0].kind = RouteKind::LineUp;
    edits[0].author = "host";
    edits[0].summary = "Line-up";
    edits[1].seq = 2;
    edits[1].author = "ASP 1";
    edits[1].summary = "ASP leg 2: 450 kt";
    edits[2].seq = 3;
    edits[2].kind = RouteKind::Undo;
    edits[2].undoes = 2;
    edits[2].author = "host";
    edits[2].summary = "Undo of #2";
    const auto log = B::log_rows(edits);
    expect(log.size() == 3 && log[0].cell[0] == L"#3" && log[0].cell[2] == L"Undo" && log[0].flight == 2 && log[2].cell[0] == L"#1" && log[2].cell[2] == L"Line-up",
           "the log lists the newest edit first, with its kind");
    expect(log[1].cell[1] == L"ASP 1" && log[1].cell[3] == L"ASP leg 2: 450 kt", "the log row shows the author and the summary");
    expect(B::banner_text(edits) == L"host: Undo of #2" && B::banner_text({}).empty(), "the banner is the newest edit's summary");
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash still shows the last test reached
    if (argc > 1 && std::strcmp(argv[1], "botloop") == 0) {
        bot_lobby_loop_test();
        print_failures();
        return g_fail ? 1 : 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "fetch16") == 0) {  // 15 sessions and their fetches
        full_session_fetch_tests();
        return finish();
    }
    if (argc > 1 && std::strcmp(argv[1], "loadout") == 0) {  // the aircraft loadout tests alone
        loadout_codec_tests();
        loadout_table_tests();
        loadout_loopback_tests();
        return finish();
    }
    if (argc > 1 && std::strcmp(argv[1], "route") == 0) {  // the route model alone
        route_plan_tests();
        route_absorb_tests();
        route_check_tests();
        route_check_ceiling_climb_tests();
        route_edit_tests();
        route_lineup_tests();
        route_text_tests();
        brief_map_tests();
        route_wire_tests();
        route_edit_codec_tests();
        route_table_tests();
        route_loopback_tests();
        return finish();
    }
    if (argc > 1 && std::strcmp(argv[1], "briefv2") == 0) {  // the one-screen brief layout and splice alone
        lobby_splice_tests();
        lobby_ini_tests();
        lobby_geometry_tests();
        lobby_brief_tests();
        brief_v2_state_tests();
        brief_modal_tests();
        map_units_tests();
        map_tips_tests();
        return finish();
    }
    if (argc > 1 && std::strcmp(argv[1], "perf") == 0) {  // the performance card math alone
        perf_card_tests();
        perf_climb_tests();
        return finish();
    }
    if (argc > 1 && std::strcmp(argv[1], "lobby") == 0) {  // a quick loop over the lobby loopback
        lobby_loopback_tests();
        lobby_launch_tests();
        lobby_brief_tests();
        return finish();
    }
    traffic_line_format();
    object_type_tests();
    tprintf("protocol_selftest\n");
    const char* why = nullptr;
    bool ok = protocol_selftest(&why);
    expect(ok, ok ? "round trips and rejections" : why);

    {  // protocol v2 helpers
        static_assert(fnv1a("") == 0x811C9DC5u && fnv1a("a") == 0xE40C292Cu && fnv1a("foobar") == 0xBF9CF968u);
        expect(fnv1a("") == 0x811C9DC5u && fnv1a("a") == 0xE40C292Cu && fnv1a("foobar") == 0xBF9CF968u &&
                   fnv1a(nullptr) == 0 && fnv1a("Korea") != fnv1a("korea"),
               "fnv1a of known strings");
        char f[8];
        std::memset(f, 'z', sizeof(f));
        set_str(f, "abc");
        expect(std::memcmp(f, "abc\0\0\0\0\0", 8) == 0, "set_str zero-pads the field");
        set_str(f, "0123456789");
        expect(std::memcmp(f, "0123456\0", 8) == 0, "set_str truncates to N-1 and terminates");
        set_str(f, nullptr);
        expect(std::all_of(f, f + 8, [](char ch) { return ch == 0; }), "set_str(null) clears the field");
        uint8_t b[96];
        HelloMsg v1{};
        const size_t n = encode(v1, b, sizeof(b));
        b[2] = 1;
        MsgType t{};
        expect(n == 60 && decode(b, 52, v1) == Status::BadVersion && peek_type(b, 52, t) == Status::BadVersion &&
                   decode(b, n, v1) == Status::BadVersion,
               "a v1 Hello is rejected with BadVersion");
        expect(kVersion == 23 && sizeof(WelcomeMsg) == 64 && sizeof(PeerInfoMsg) == 55 && sizeof(PeerLeftMsg) == 7 &&
                   sizeof(AuthChallengeMsg) == 40 && sizeof(AuthAnswerMsg) == 52 && sizeof(AuthProofMsg) == 36,
               "v7 sizes (v4's, plus the password challenge, answer and host proof; v6 and v7 change none of these)");
    }

    loopback();
    parse_tests();
    host_session_logic_tests();

    if (enet_initialize() == 0) {
        host_core_tests();
        client_core_tests();
        enet_deinitialize();
    } else {
        expect(false, "enet_initialize");
    }

    bot_loopback_tests();
    bot_two_player_tests();
    stream_tests();
    acmi_tests();
    stream_kinds_tests();
    net_report_tests();
    acmi_ghost_tests();
    tracker_logic_tests();
    cursor_clip_tests();
    focus_logic_tests();
    focus_session_tests();
    flip_logic_tests();
    tacview_tests();
    terrain_tests();
    texture_tests();
    aerodrome_core_tests();
    structure_tests();
    placement_tests();
    remote_jet_tests();
    remote_avatar_tests();
    client_logic_tests();
    gameplay_row_splice_tests();
    lobby_splice_tests();
    lobby_ini_tests();
    lobby_geometry_tests();
    lobby_logic_tests();
    session_lifecycle_tests();
    session_password_tests();
    fake_host_proof_tests();
    encryption_tests();
    flood_limit_tests();
    lobby_book_tests();
    lobby_loopback_tests();
    lobby_launch_tests();
    lobby_brief_tests();
    brief_v2_state_tests();
    brief_modal_tests();
    map_units_tests();
    map_tips_tests();
    briefing_seat_tests();
    route_plan_tests();
    route_absorb_tests();
    route_check_tests();
    route_check_ceiling_climb_tests();
    route_edit_tests();
    route_lineup_tests();
    route_text_tests();
    brief_map_tests();
    route_wire_tests();
    loadout_codec_tests();
    loadout_table_tests();
    loadout_loopback_tests();
    route_edit_codec_tests();
    route_table_tests();
    perf_card_tests();
    perf_climb_tests();
    route_loopback_tests();
    lobby_flow_splice_tests();
    mission_content_tests();
    gen_filter_tests();
    fetch_lookup_tests();
    pilot_twist_tests();
    probe_snapshot_tests();
    world_files_tests();
    world_seat_tests();
    world_remote_tests();
    world_mission_tests();
    world_key_table_same_order();
    worldobj2_roundtrip();
    parked_object_sent_every_5s_only();
    world_catch_up_tests();
    spawn_slots_match();
    world_table_resend_tests();
    world_stream_tests();
    world_seat_rule_tests();
    world_avatar_tests();
    world_snapshot_tests();
    pilot_twist_settings_tests();
    jet_census_tests();
    jet_controls_tests();
    jet_anim_tests();
    jet_frame_tests();
    peerframes_tests();
    jet_mirror_tests();
    hit_claim_tests();
    weapon_launch_tests();
    stores_tests();
    damage_tests();
    clock_ground_tests();
    seat_takeover_tests();
    handover_tests();
    bot_world_join_tests();
    sixteen_pilot_tests();
    friendly_flight_seat_tests();
    seat_picker_tests();
    full_session_fetch_tests();
    player_epoch_tests();

    return finish();
}
