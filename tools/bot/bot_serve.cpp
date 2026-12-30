#include "bot_serve.h"
#include "look_log.h"

#include "net/world_proto.h"
#include "net/handover_format.h"
#include "net/world_stream_logic.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <thread>

#include "net/host_core.h"
#include "net/host_session.h"
#include "net/receiver_math.h"
#include "net/remote_jet.h"
#include "net/stream_record.h"

namespace LazyWorks::SF2Patch::bot {

using namespace LazyWorks::SF2Patch::net;

namespace {

double wall_now() {
    static const auto origin = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - origin).count();
}

constexpr double kServeStep = 1.0 / 60.0;          // the game-thread step, wall seconds
constexpr double kStartAhead = 2000.0;        // metres ahead of the client's first State
// The join Welcome goes out this long after the client's first State (which it sends only after receiving the first
// Welcome), and is re-sent this often until the client is on the wing: ClientCore drops one within kReWelcomeMinGap.
constexpr double kReWelcomeAfter = kReWelcomeMinGap + 0.5;
constexpr double kReWelcomeEvery = kReWelcomeMinGap + 0.25;
constexpr double kJoinNear = 300.0;     // metres from the join point: the client has moved there
constexpr double kJoinGiveUp = 10.0;    // seconds of re-sending before giving up
constexpr double kShownEvery = 0.1;           // RemoteShown records, host seconds (and every Snap)
constexpr double kHostTime0 = 100.0;          // host time at the start
constexpr uint8_t kByeBusy = 1, kByeSessionEnded = 3;  // as host.cpp
constexpr size_t kMaxQueued = 4096;           // events and States --lag may hold

// HostCore and StreamWriter take plain function pointers, called from their own threads.
std::atomic<const std::function<void(const char*)>*> g_log{nullptr};
void core_log(const char* line) {
    const std::function<void(const char*)>* f = g_log.load(std::memory_order_acquire);
    if (f && *f) (*f)(line);
}

double dist3(const double a[3], const double b[3]) {
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

struct PathCount {
    uint32_t n = 0, first_ms = 0, last_ms = 0;
};

struct Client {
    Client() = default;  // not an aggregate: RemoteJet's constructor is explicit
    bool on = false;
    uint8_t slot = 0;
    uint32_t gen = 0;
    char callsign[16] = {};
    char aircraft[32] = {};
    uint32_t world_tag = 0;
    RemoteJet jet;
    bool got_state = false, coasting = false;
    // The two-step join (protocol.h, welcome_has_join): only when the first Welcome had no join position.
    bool join_pending = false;  // a join Welcome is still to be sent, or to be confirmed by the client's States
    double first_state_wall = -1, join_first_wall = -1, join_last_wall = -1;
    double last_pos[3] = {}, last_vel[3] = {}, last_state_wall = 0;  // the newest accepted State's, and when
    double last_game_time = 0, next_shown = 0;
    uint32_t rx = 0;
    uint32_t paths_rx = 0;
    std::map<std::pair<unsigned, unsigned>, PathCount> paths;  // its missiles in flight, by launch (peer, seq)
    double shown[3] = {}, shown_a[3] = {};  // the last position and angles written (Coast keeps them)
    bool have_shown = false;
    LookLog look;
};

struct Serve {
    const ServeConfig& cfg;
    ServeResult res;
    HostCore core;
    HostPeers peers{core};
    SendTicker tick;
    StreamWriter rec;
    Flight flight;
    Client c;
    double lag = 0, host_t = kHostTime0;
    uint32_t seq = 0, rec_seq = 0;
    struct Ev {
        double at;
        HostEvent e;
    };
    struct Out {
        double at;
        uint8_t len;
        uint8_t data[kMaxMessage];
    };
    std::deque<Ev> in_q;
    std::deque<Out> out_q;

    /// <summary>The host's jet (an encoded JetFrame) to the client, as a one-jet PeerFrames.</summary>
    void send_host_frame(const uint8_t* data, size_t len) {
        JetFrame f{};
        if (decode(data, len, f) != Status::Ok) return;
        peers.set_host_frame(f);
        peers.flush_frames(f.ms);
    }

    explicit Serve(const ServeConfig& s) : cfg(s), lag(s.lag_ms * 0.001), placed(s.placed), kill_log(s.kill_log) {
        std::stable_sort(kill_log.begin(), kill_log.end(),
                         [](const KillLogScript& a, const KillLogScript& b) { return a.at < b.at; });
        std::stable_sort(placed.begin(), placed.end(), [](const PlacedDamage& a, const PlacedDamage& b) { return a.at < b.at; });
    }

    // The synthetic world stream (T6): from the client's Welcome on, every aircraft of cfg.world flies straight on at
    // 150 m/s at its altitude, sent at 10 Hz of host time; cfg.world_events fire once at their times.
    double world_t0 = -1, world_next = 0;
    uint32_t world_seq = 0, world_eseq = 0;
    size_t world_ev_done = 0, placed_done = 0, kill_log_done = 0;
    std::vector<PlacedDamage> placed;  // cfg.placed in time order
    std::vector<KillLogScript> kill_log;  // cfg.kill_log in time order
    bool world_logged = false;
    void world_tick() {
        if (!c.on) {
            world_t0 = -1;
            world_ev_done = 0;
            placed_done = 0;
            kill_log_done = 0;
            return;
        }
        const uint32_t ms = static_cast<uint32_t>(host_t * 1000.0);
        uint8_t buf[kWorldMaxMessage];
        if (world_t0 < 0) {
            world_t0 = host_t;
            world_next = host_t;
            if (!cfg.world.empty()) send_key_table(buf);
        }
        while (world_ev_done < cfg.world_events.size() && host_t - world_t0 >= cfg.world_events[world_ev_done].at) {
            const auto& e = cfg.world_events[world_ev_done++];
            const WorldEventRec r{e.event, e.kind, e.a, e.b, 0};
            const size_t n = encode_world_events(++world_eseq, ms, &r, 1, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.world_events;
            say("bot serve: world event %u for %u %u.%u at +%.1f s", static_cast<unsigned>(e.event),
                static_cast<unsigned>(e.kind), static_cast<unsigned>(e.a), static_cast<unsigned>(e.b), host_t - world_t0);
        }
        while (placed_done < placed.size() && host_t - world_t0 >= placed[placed_done].at) {
            const PlacedDamage& p = placed[placed_done++];
            const WorldEventRec r{kEventPlacedDamage, static_cast<uint8_t>(KeyKind::Placed), p.a, p.b, p.value};
            const size_t n = encode_world_events(++world_eseq, ms, &r, 1, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.world_events;
            say("bot serve: building damage %d on P%u.%u at +%.1f s", static_cast<int>(p.value), static_cast<unsigned>(p.a),
                static_cast<unsigned>(p.b), host_t - world_t0);
        }
        while (kill_log_done < kill_log.size() && host_t - world_t0 >= kill_log[kill_log_done].at) {
            const KillLogScript& k = kill_log[kill_log_done++];
            const LogEntryMsg m = kill_log_msg(k, core.seat_for(c.world_tag));
            const size_t n = encode(m, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.world_events;
            say("bot serve: kill log event %u on %c%u.%u by %s at +%.1f s", static_cast<unsigned>(m.event),
                key_letter(m.victim_kind), static_cast<unsigned>(k.a), static_cast<unsigned>(k.b),
                m.shooter_kind ? "the client's seat" : "nobody (the client has no seat)", host_t - world_t0);
        }
        if (cfg.world.empty() || host_t < world_next) return;
        world_next = host_t + 0.1;
        const double dt = host_t - world_t0;
        std::vector<WorldObjState2> st;
        for (const auto& o : cfg.world) {
            const int key = world_keys.key_of(o.a, o.b);
            if (key < 0) continue;
            ObjPose p{};
            const double sh = std::sin(o.heading), ch = std::cos(o.heading);
            p.vel[0] = static_cast<float>(150.0 * sh);
            p.vel[1] = static_cast<float>(150.0 * ch);
            p.pos[0] = o.pos[0] + p.vel[0] * dt;
            p.pos[1] = o.pos[1] + p.vel[1] * dt;
            p.pos[2] = o.pos[2];
            p.ang[1] = o.heading;
            WorldObjState2 q{};
            q.key = static_cast<uint16_t>(key);
            quantise(p, &q);
            st.push_back(q);
        }
        if (st.empty()) return;
        for (size_t i = 0; i < st.size(); i += kWorldStatesMax) {
            const size_t k = st.size() - i < kWorldStatesMax ? st.size() - i : kWorldStatesMax;
            const size_t n = encode_world_states(++world_seq, ms, kBotKeyTable, st.data() + i, k, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, false)) ++res.world_msgs;
        }
        if (!world_logged) {
            world_logged = true;
            say("bot serve: world stream on: %zu aircraft at 10 Hz (%zu bytes a second)", st.size(),
                ((st.size() + kWorldStatesMax - 1) / kWorldStatesMax * sizeof(WorldStatesHead) +
                 st.size() * sizeof(WorldObjState2)) * 10);
        }
    }

    // The key table of the synthetic world, over cfg.key_members (or else the streamed objects, without type hashes).
    static constexpr uint8_t kBotKeyTable = 1;
    WorldKeyTable world_keys;
    void send_key_table(uint8_t* buf) {
        std::vector<KeyMember> members = cfg.key_members;
        if (members.empty())
            for (const auto& o : cfg.world)
                members.push_back({o.a, static_cast<uint8_t>((std::min)(static_cast<int>(o.b), 254)), {}});
        const std::vector<WorldKeySlot> slots = world_key_slots(members);
        world_keys.build(slots);
        const size_t parts = (slots.size() + kKeySlotsPerPart - 1) / kKeySlotsPerPart;
        for (size_t p = 0; p < parts && p < kKeyTableMaxParts; ++p) {
            const size_t first = p * kKeySlotsPerPart, k = (std::min)(kKeySlotsPerPart, slots.size() - first);
            const size_t n = encode_key_table_part(cfg.mission_id, kBotKeyTable, static_cast<uint8_t>(p),
                                                   static_cast<uint8_t>(parts), slots.data() + first, k, buf, kWorldMaxMessage);
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.world_events;
        }
    }

    void jet_key(uint16_t slot, uint16_t* a, uint16_t* b) {
        bot_jet_key(cfg.lobby, cfg.lobby ? core.host_seat() : -1, slot, cfg.host_member, a, b);
    }

    // --jet, --jet-lock: the host's AvatarState (peer 0) from the client's Welcome on, sent on change as the mod's owner
    // rule does.
    double jet_launch_t = -1;  // --jet-lock: the newest scripted launch of the jet
    bool jet_no_seat = false;
    double jet_t0 = -1, jet_sent_at = 0;
    bool jet_have = false;
    AvatarStateMsg jet_last{};
    uint16_t jet_seq = 0;
    void jet_tick() {
        if (!c.on) {
            jet_t0 = -1;
            jet_have = false;
            jet_launch_t = -1;
            jet_no_seat = false;
            return;
        }
        if (jet_t0 < 0) jet_t0 = host_t;
        float thr = 0;
        AvatarStateMsg m{};
        jet_script_at(cfg.jet, host_t - jet_t0, &thr, &m.engines, &m.guns);
        m.throttle = throttle_to_wire(thr);
        m.engine_count = cfg.jet != JetScript::None ? 8 : 0;  // the script switches all of them
        if (cfg.jet_lock) {
            uint16_t a = 0, b = 0;
            if (!seat_key(core.seat_for(c.world_tag), &a, &b)) {
                if (!jet_no_seat) say("bot serve: jet radar: the client has no seat, so no lock");
                jet_no_seat = true;
            } else if (jet_locked(jet_launch_t < 0 ? -1 : host_t - jet_launch_t, cfg.jet_lock_hold, cfg.launch.every)) {
                m.radar_mode = 3;
                m.target_kind = static_cast<uint8_t>(KeyKind::Aircraft);
                m.target_a = a;
                m.target_b = b;
            } else {
                m.radar_mode = 1;
            }
        }
        if (jet_have && !avatar_state_due(jet_last, m, host_t - jet_sent_at)) return;
        m.peer = 0;
        m.seq = ++jet_seq;
        uint8_t buf[sizeof(AvatarStateMsg)];
        const size_t n = encode(m, buf, sizeof(buf));
        if (!n || !core.send_world(c.slot, c.gen, buf, n, true)) return;  // tried again next step
        ++res.jet_states_sent;
        if (!jet_have || m.engines != jet_last.engines || m.guns != jet_last.guns ||
            throttle_moved(jet_last.throttle, m.throttle))
            say("bot serve: jet controls: throttle %u/255, engines 0x%02x, guns %u at +%.1f s",
                static_cast<unsigned>(m.throttle), static_cast<unsigned>(m.engines), static_cast<unsigned>(m.guns),
                host_t - jet_t0);
        if (cfg.jet_lock && m.radar_mode != (jet_have ? jet_last.radar_mode : 0))
            say("bot serve: jet radar: %s at +%.1f s", m.radar_mode == 3 ? "locked on the client's jet" : "lock dropped",
                host_t - jet_t0);
        jet_last = m;
        jet_have = true;
        jet_sent_at = host_t;
    }

    // --hit: a scripted HitApply on the client's jet.
    double hit_t0 = -1, hit_next = 0;
    uint16_t hit_seq = 0;
    void hit_tick() {
        if (!c.on) {
            hit_t0 = -1;
            return;
        }
        if (hit_t0 < 0) {
            hit_t0 = host_t;
            hit_next = host_t + cfg.hit_every;
        }
        if (host_t < hit_next) return;
        hit_next += cfg.hit_every;
        HitMsg m{};
        m.seq = ++hit_seq;
        m.target_kind = cfg.hit_kind;
        m.target_a = cfg.hit_a;
        m.target_b = cfg.hit_b;
        m.shooter_kind = 1;
        jet_key(shooter_slot(true, cfg.hit_kind, cfg.hit_a), &m.shooter_a, &m.shooter_b);
        m.slot = 4;
        m.energy_100j = hit_energy_to_wire(20000.0);
        const int16_t from[3] = {0, -300, 0}, to[3] = {0, 100, 0};  // 3 m behind to 1 m ahead of the jet's centre
        std::memcpy(m.p0, from, sizeof(from));
        std::memcpy(m.p1, to, sizeof(to));
        uint8_t buf[sizeof(HitMsg)];
        const size_t n = encode_hit(m, WorldType::HitApply, buf, sizeof(buf));
        if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.hits_sent;
        say("bot serve: scripted gun hit %u on %c %u.%u (20 kJ kinetic)", static_cast<unsigned>(res.hits_sent),
            key_letter(cfg.hit_kind), static_cast<unsigned>(cfg.hit_a), static_cast<unsigned>(cfg.hit_b));
    }

    // A client's world offer (handover task 4): taken unless the bot's --clock is ahead of the offer's.
    HandoverAssembly ho;
    void handover(const HostEvent& e) {
        const uint8_t wt = peek_world_type(e.data, e.len);
        auto answer = [&](uint32_t epoch, uint8_t code) {
            HandoverDoneMsg d{};
            d.epoch = epoch;
            d.taken = code;
            uint8_t buf[sizeof(d)];
            const size_t n = encode(d, buf, sizeof(buf));
            if (n) core.send_world(c.slot, c.gen, buf, n, true);
        };
        if (wt == static_cast<uint8_t>(WorldType::HandoverBegin)) {
            HandoverBeginMsg b{};
            if (decode(e.data, e.len, b) != Status::Ok) return;
            const uint32_t own = cfg.clock ? clock_to_wire(static_cast<float>(cfg.clock_start + (clock_t0 < 0 ? 0 : host_t - clock_t0))) : 0;
            if (!take_handover(b.clock_ms, own) || !ho.begin(b)) {
                ++res.handovers_refused;
                say("bot serve: client %u offers its world (clock %.1f s, ours %.1f s): refused", static_cast<unsigned>(c.slot + 1),
                    b.clock_ms / 1000.0, own / 1000.0);
                answer(b.epoch, kHandoverRefusedOwner);
            }
            return;
        }
        HandoverChunkMsg ch{};
        if (decode(e.data, e.len, ch) != Status::Ok || !ho.active() || !ho.add(ch)) return;
        const HandoverBeginMsg b = ho.offer();
        std::vector<uint8_t> raw;
        HandoverSnapshot s;
        const bool ok = unpack_handover(ho.bytes(), b.crc, b.raw, &raw) && deserialize(raw.data(), raw.size(), &s);
        ho.reset();
        if (ok) {
            ++res.handovers;
            res.handover_aircraft = static_cast<uint32_t>(s.aircraft.size());
            res.handover_vehicles = static_cast<uint32_t>(s.vehicles.size());
        }
        say("bot serve: client %u's world %s: %zu aircraft, %zu vehicles, %zu flights, clock %.1f s", static_cast<unsigned>(c.slot + 1),
            ok ? "taken" : "did NOT unpack", s.aircraft.size(), s.vehicles.size(), s.flights.size(), s.head.clock_ms / 1000.0);
        answer(b.epoch, ok ? kHandoverTaken : kHandoverRefusedBad);
    }

    // --clock: the mission clock.
    double clock_t0 = -1, clock_next = 0;
    uint16_t clock_seq = 0;
    void clock_tick() {
        if (!c.on) {
            clock_t0 = -1;
            return;
        }
        if (clock_t0 < 0) clock_t0 = clock_next = host_t;
        if (host_t < clock_next) return;
        clock_next += 2.0;
        MissionClockMsg m{};
        m.seq = ++clock_seq;
        m.owner_ms = static_cast<uint32_t>(host_t * 1000.0);
        const float t = static_cast<float>(cfg.clock_start + (host_t - clock_t0));
        m.clock_ms = clock_to_wire(t);
        m.clock2_ms = clock_to_wire(t);
        uint8_t buf[sizeof(m)];
        const size_t n = encode(m, buf, sizeof(buf));
        if (n && core.send_world(c.slot, c.gen, buf, n, false)) ++res.clocks_sent;
    }

    // --damage: the jet's damage story and flares.
    double dmg_t0 = -1, dmg_next_cm = 0;
    DamageStep dmg_last{};
    bool dmg_have = false;
    uint16_t dmg_seq = 0;
    void damage_tick() {
        if (!c.on) {
            dmg_t0 = -1;
            dmg_have = false;
            return;
        }
        if (dmg_t0 < 0) dmg_t0 = dmg_next_cm = host_t;
        const DamageStep d = damage_script_at(host_t - dmg_t0);
        if (!dmg_have || d.level != dmg_last.level || d.flags != dmg_last.flags || d.lost != dmg_last.lost ||
            d.shown != dmg_last.shown || d.dead != dmg_last.dead) {
            DamageStateMsg m{};
            m.seq = ++dmg_seq;
            m.level = d.level;
            m.flags = d.flags;
            m.components = 8;
            m.systems = 8;
            m.lost = d.lost;
            m.shown = d.shown;
            m.dead = d.dead;
            m.attacker_kind = cfg.damage_attacker_kind;
            m.attacker_a = cfg.damage_attacker_a;
            m.attacker_b = cfg.damage_attacker_b;
            uint8_t buf[sizeof(m)];
            const size_t n = encode(m, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) {
                ++res.damage_sent;
                say("bot serve: jet damage: level %u, flags 0x%02x at +%.1f s", static_cast<unsigned>(d.level),
                    static_cast<unsigned>(d.flags), host_t - dmg_t0);
                dmg_last = d;
                dmg_have = true;
            }
        }
        if (host_t >= dmg_next_cm) {
            dmg_next_cm += 5.0;
            CountermeasureMsg m{};
            m.seq = ++dmg_seq;
            m.flares = 2;
            uint8_t buf[sizeof(m)];
            const size_t n = encode(m, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.cm_sent;
        }
    }

    // --stores: the jet's loadout and consumables.
    double stores_t0 = -1, stores_next_lo = 0, stores_next_co = 0;
    uint16_t stores_seq = 0;
    void stores_tick() {
        if (!c.on) {
            stores_t0 = -1;
            return;
        }
        if (stores_t0 < 0) stores_t0 = stores_next_lo = stores_next_co = host_t;
        const double t = host_t - stores_t0;
        if (host_t >= stores_next_lo) {
            stores_next_lo += 10.0;
            LoadoutMsg m{};
            m.seq = ++stores_seq;
            m.parts = 1;
            m.n = 1;
            m.e[0].station = 1;
            m.e[0].weapon = 0xffff;  // no id the client knows: it finds the weapon by its name's hash
            m.e[0].hash = weapon_name_hash(cfg.stores_weapon.c_str());
            m.e[0].count = 2;
            m.e[0].state = 1;
            uint8_t buf[sizeof(m)];
            const size_t n = encode(m, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, true)) ++res.loadouts_sent;
        }
        if (host_t >= stores_next_co) {
            stores_next_co += 2.0;
            ConsumablesMsg m{};
            m.seq = ++stores_seq;
            const double fuel = 4000.0 - 2.0 * t, rounds = 640.0 - 10.0 * t;
            m.fuel = fuel_to_wire(static_cast<float>(fuel > 0 ? fuel : 0));
            m.fuel_ext = fuel_to_wire(t < 6 ? 1200.0f : 0.0f);  // a drop tank, dropped at 6 s
            m.guns = 1;
            m.rounds[0] = static_cast<uint16_t>(rounds > 0 ? rounds : 0);
            m.chaff = m.flares = 30;
            uint8_t buf[sizeof(m)];
            const size_t n = encode(m, buf, sizeof(buf));
            if (n && core.send_world(c.slot, c.gen, buf, n, false)) ++res.consumables_sent;
        }
    }

    // --launch: a scripted release from the bot's jet.
    double launch_t0 = -1, launch_next = 0;
    uint16_t launch_seq = 0;
    double radar_lock_off = -1;  // --radar-lock SECONDS: when the launch's lock goes, below 0 none pending
    RadarStateRec radar_locked{};
    double end_due = -1;  // --launch-end: when the newest launch's end goes, below 0 none pending
    WeaponLaunchMsg end_of{};

    // --lag holds the missile's states and ends too; they are encoded, and so stamped, when made.
    struct Held {
        double at;
        size_t len;
        bool reliable;
        uint8_t data[kPathToHostBytes > sizeof(MissileEndMsg) ? kPathToHostBytes : sizeof(MissileEndMsg)];
    };
    std::deque<Held> missile_q;
    bool deliver_missile(const uint8_t* data, size_t len, bool reliable) {
        if (!core.send_world(c.slot, c.gen, data, len, reliable)) return false;
        MissileEndMsg e{};
        if (cfg.launch_hit.on && decode(data, len, e) == Status::Ok)
            say("bot serve: hit missile %u.%u: end sent at host time %.3f, kind %u", static_cast<unsigned>(e.peer),
                static_cast<unsigned>(e.seq), host_t, static_cast<unsigned>(e.kind));
        return true;
    }
    bool send_missile(const uint8_t* data, size_t len, bool reliable) {
        if (!(lag > 0.0)) return deliver_missile(data, len, reliable);
        if (missile_q.size() >= kMaxQueued) return false;
        Held h{wall_now() + lag, len, reliable, {}};
        std::memcpy(h.data, data, len);
        missile_q.push_back(h);
        return true;
    }
    void flush_missiles(double wall) {
        for (; !missile_q.empty() && missile_q.front().at <= wall; missile_q.pop_front())
            if (c.on) deliver_missile(missile_q.front().data, missile_q.front().len, missile_q.front().reliable);
    }
    void send_missile_state(const WeaponLaunchMsg& of, const MissilePath::State& s) {
        const MissilePathRec r = path_rec({of.peer, of.seq}, s, host_t);
        uint8_t buf[kPathToHostBytes];
        const size_t n = encode_missile_path(path_ms(host_t), &r, 1, buf, sizeof(buf));
        if (n) send_missile(buf, n, false);
    }

    // --launch-hit: the newest launch's missile, homing on the jet until it ends.
    HomingMissile homing;
    WeaponLaunchMsg homing_of{};
    bool homing_on = false, homing_no_seat = false;
    double homing_t = 0, homing_end = -1;  // the missile's host time; when it ends after a pass, below 0 not passed
    SendTicker homing_tick{kPathHz};

    void start_homing(const WeaponLaunchMsg& m) {
        double from[3], dir[3];
        for (int i = 0; i < 3; ++i) {
            from[i] = m.pos[i] / 100.0;
            dir[i] = m.wvel[i] / 20.0;
        }
        homing.start(from, dir, cfg.launch_hit.speed, cfg.launch_hit.miss);
        homing_of = m;
        homing_on = true;
        homing_t = host_t;
        homing_end = -1;
        homing_tick.reset();
        say("bot serve: hit missile %u.%u: approach from (%.0f, %.0f, %.0f) at host time %.3f, %.0f m from the jet",
            static_cast<unsigned>(m.peer), static_cast<unsigned>(m.seq), from[0], from[1], from[2], host_t,
            dist3(from, flight.sample().pos));
    }
    void end_homing(uint8_t kind, double at, const EndNear* jet) {
        MissileEndMsg m{};
        m.peer = homing_of.peer;
        m.seq = homing_of.seq;
        m.host_ms = static_cast<uint32_t>(at * 1000.0);
        m.kind = kind;
        set_end_near(m, homing.pos, jet, jet ? 1 : 0);
        const float v[3] = {static_cast<float>(homing.vel[0]), static_cast<float>(homing.vel[1]),
                            static_cast<float>(homing.vel[2])};
        set_end_vel(m, v);
        uint8_t buf[sizeof(MissileEndMsg)];
        if (const size_t n = encode(m, buf, sizeof(buf))) send_missile(buf, n, true);
        homing_on = false;
    }
    /// <summary>The missile up to where the jet has flown, s.</summary>
    void homing_step(const Flight::Sample& s) {
        const double dt = flight.time() - homing_t;
        if (!homing_on || !(dt > 0)) return;
        const double jet_vel[3] = {s.vel[0], s.vel[1], s.vel[2]};
        const HomingMissile::Step r = homing.step(dt, s.pos, jet_vel);
        homing_t = flight.time();
        if (homing_end < 0 && r != HomingMissile::Step::Flying) {
            const bool hit = r == HomingMissile::Step::Hit;
            const double at = homing_t - homing.back;
            double place[3];  // of the missile at the closest point
            for (int i = 0; i < 3; ++i) place[i] = homing.pos[i] - (hit ? 0 : homing.vel[i] * homing.back);
            say("bot serve: hit missile %u.%u: %s at host time %.3f at (%.0f, %.0f, %.0f), %.1f m from the jet",
                static_cast<unsigned>(homing_of.peer), static_cast<unsigned>(homing_of.seq), hit ? "hit" : "passed", at,
                place[0], place[1], place[2], homing.distance);
            if (hit) {
                EndNear jet{{static_cast<uint8_t>(KeyKind::Aircraft), homing_of.target_a, homing_of.target_b}, {}};
                for (int i = 0; i < 3; ++i) jet.pos[i] = homing.jet_at[i];
                return end_homing(kEndHit, at, &jet);
            }
            homing_end = at + 3.0;
        }
        if (homing_end >= 0 && homing_t >= homing_end) return end_homing(kEndSelfDestruct, homing_t, nullptr);
        if (!homing_tick.due(host_t)) return;
        MissilePath::State st{homing_t, {}, {}};
        for (int i = 0; i < 3; ++i) {
            st.pos[i] = homing.pos[i];
            st.vel[i] = homing.vel[i];
        }
        send_missile_state(homing_of, st);
    }

    void send_launch_end() {
        const MissileEndMsg m = scripted_end(cfg.launch_end, end_of, host_t);
        uint8_t buf[sizeof(MissileEndMsg)];
        const size_t n = encode(m, buf, sizeof(buf));
        if (!n || !send_missile(buf, n, true)) return;
        say("bot serve: scripted end of launch %u.%u: kind %u at (%.0f, %.0f, %.0f)", static_cast<unsigned>(m.peer),
            static_cast<unsigned>(m.seq), static_cast<unsigned>(m.kind), m.pos[0] / 100.0, m.pos[1] / 100.0,
            m.pos[2] / 100.0);
    }

    // --launch-path: the newest launch's missile, sent until path_until.
    WeaponLaunchMsg path_of{};
    double path_t0 = 0, path_until = -1;
    SendTicker path_tick{kPathHz};
    void send_launch_path() {
        if (path_until < 0 || !path_tick.due(host_t)) return;
        if (host_t > path_until) {
            path_until = -1;
            say("bot serve: scripted path of launch %u.%u stops", static_cast<unsigned>(path_of.peer),
                static_cast<unsigned>(path_of.seq));
            return;
        }
        send_missile_state(path_of, scripted_path(cfg.launch_path, path_of, path_t0, host_t - path_t0));
    }

    /// <summary>--radar-lock: the shooter's radar to mode 4 on the launch's target, or (no launch) off again.</summary>
    void send_radar_lock(const WeaponLaunchMsg* launch) {
        if (launch) {
            radar_locked = {};
            radar_locked.radar_kind = launch->shooter_kind;
            radar_locked.radar_a = launch->shooter_a;
            radar_locked.radar_b = launch->shooter_b;
        }
        RadarStateRec r = radar_locked;
        if (launch) {
            r.mode = 4;
            r.target_kind = launch->target_kind;
            r.target_a = launch->target_a;
            r.target_b = launch->target_b;
        }
        uint8_t buf[sizeof(RadarStatesHead) + sizeof(RadarStateRec)];
        const size_t n = encode_radar_states(&r, 1, 0, buf, sizeof(buf));
        if (!n || !core.send_world(c.slot, c.gen, buf, n, true)) return;
        say("bot serve: radar lock: %c%u.%u %s", key_letter(r.radar_kind), static_cast<unsigned>(r.radar_a),
            static_cast<unsigned>(r.radar_b), launch ? "on the launch's target" : "off");
    }

    void launch_tick() {
        if (!c.on || !res.jet_started) {
            launch_t0 = -1;
            radar_lock_off = -1;
            end_due = -1;
            path_until = -1;
            homing_on = false;
            homing_no_seat = false;
            missile_q.clear();
            return;
        }
        send_launch_path();
        if (end_due >= 0 && host_t >= end_due) {
            end_due = -1;
            send_launch_end();
        }
        if (radar_lock_off >= 0 && host_t >= radar_lock_off) {
            radar_lock_off = -1;
            send_radar_lock(nullptr);
        }
        if (launch_t0 < 0) {
            launch_t0 = host_t;
            launch_next = host_t + cfg.launch.every;
        }
        if (host_t < launch_next) return;
        launch_next += cfg.launch.every;
        const bool aimed = cfg.jet_lock && !cfg.launch.shooter.on;
        if ((cfg.launch.shooter.on || aimed) && !c.got_state) return;  // nothing to point at yet
        const Flight::Sample f = flight.sample();
        LaunchScript l = cfg.launch;
        jet_key(cfg.launch.shooter_a, &l.shooter_a, &l.shooter_b);
        if (homing_on) end_homing(homing_end < 0 ? kEndNothing : kEndSelfDestruct, host_t, nullptr);  // not arrived, or still flying on
        if (cfg.launch_hit.on) {
            l.kind = static_cast<uint8_t>(KeyKind::Aircraft);
            const int seat = cfg.lobby ? core.host_seat() : cfg.mission.empty() ? -1 : cfg.host_member;
            if (!seat_key(seat, &l.a, &l.b)) {
                if (!homing_no_seat) say("bot serve: hit missile: the bot's jet has no seat, so no launch");
                homing_no_seat = true;
                return;
            }
        }
        ++launch_seq;
        // --jet-lock, --radar-lock: off the client, so that a missile that does not guide visibly misses.
        constexpr double kOffRight = 20.0 * kPi / 180.0;
        const WeaponLaunchMsg m = l.shooter.on ? object_launch(l, launch_seq, host_t,
                                                               cfg.launch_hit.on ? f.pos : c.last_pos,
                                                               cfg.radar_lock ? kOffRight : 0.0)
                                  : aimed      ? aimed_launch(l, launch_seq, host_t, f.pos, c.last_pos, kSpeed, kOffRight)
                                               : scripted_launch(l, launch_seq, host_t, f.pos, f.vel, f.ang[1]);
        if (cfg.radar_lock && l.shooter.on) {
            send_radar_lock(&m);
            radar_lock_off = cfg.radar_lock_hold > 0 ? host_t + cfg.radar_lock_hold : -1;
        }
        uint8_t buf[sizeof(WeaponLaunchMsg)];
        const size_t n = encode(m, buf, sizeof(buf));
        const bool sent = n && core.send_world(c.slot, c.gen, buf, n, true);
        if (sent) {
            ++res.launches_sent;
            if (!l.shooter.on) jet_launch_t = host_t;
            if (cfg.launch_end.on) {
                end_of = m;
                end_due = host_t + cfg.launch_end.after;
            }
            if (cfg.launch_path.on) {
                path_of = m;
                path_t0 = host_t;
                path_until = host_t + cfg.launch_path.for_s;
                path_tick.reset();
            }
        }
        const char at[3] = {key_letter(m.target_kind), ' ', '\0'};
        say("bot serve: scripted launch %u: %s%s at %s%u.%u", static_cast<unsigned>(res.launches_sent), m.weapon,
            cfg.launch.guided ? " (guided)" : "", m.target_kind ? at : "none ",
            static_cast<unsigned>(m.target_a), static_cast<unsigned>(m.target_b));
        if (sent && cfg.launch_hit.on) start_homing(m);
    }

    // --radar-mode: each radar on at every radar_every s from the client's Welcome, off radar_for s later.
    double radar_next = -1;
    bool radar_on = false;
    void radar_tick() {
        if (!c.on) {
            radar_next = -1;
            return;
        }
        if (radar_next < 0) {
            radar_next = host_t + cfg.radar_every;
            radar_on = false;
        }
        if (host_t < radar_next) return;
        radar_on = !radar_on;
        radar_next += radar_on ? cfg.radar_for : cfg.radar_every - cfg.radar_for;
        const int seat = core.seat_for(c.world_tag);
        RadarStateRec r[kRadarScripts];
        const size_t count = (std::min)(cfg.radar.size(), kRadarScripts);
        for (size_t i = 0; i < count; ++i) r[i] = radar_record(cfg.radar[i], radar_on, seat);
        uint8_t buf[sizeof(RadarStatesHead) + kRadarScripts * sizeof(RadarStateRec)];
        const size_t n = encode_radar_states(r, count, 0, buf, sizeof(buf));
        if (n) core.send_world(c.slot, c.gen, buf, n, true);
        for (size_t i = 0; i < count; ++i)
            say("bot serve: radar %c%u.%u %s, mode %u%s", key_letter(r[i].radar_kind), static_cast<unsigned>(r[i].radar_a),
                static_cast<unsigned>(r[i].radar_b), radar_on ? "on" : "off", static_cast<unsigned>(r[i].mode),
                r[i].target_kind ? " at the client's jet" : radar_on && r[i].mode > 1 ? " (the client has no seat)" : "");
    }

    // --gun-fire: each gun fires at every gun_every s from the client's Welcome, and stops gun_for s later.
    double gun_next = -1;
    bool gun_on = false;
    void gun_tick() {
        if (!c.on) {
            gun_next = -1;
            return;
        }
        if (gun_next < 0) {
            gun_next = host_t + cfg.gun_every;
            gun_on = false;
        }
        if (host_t < gun_next) return;
        gun_on = !gun_on;
        gun_next += gun_on ? cfg.gun_for : cfg.gun_every - cfg.gun_for;
        const int seat = core.seat_for(c.world_tag);
        GunStateRec r[kGunScripts];
        const size_t count = (std::min)(cfg.gun_fire.size(), kGunScripts);
        for (size_t i = 0; i < count; ++i) r[i] = gun_record(cfg.gun_fire[i], gun_on, seat);
        uint8_t buf[sizeof(GunStatesHead) + kGunScripts * sizeof(GunStateRec)];
        const size_t n = encode_gun_states(r, count, 0, buf, sizeof(buf));
        if (n) core.send_world(c.slot, c.gen, buf, n, true);
        for (size_t i = 0; i < count; ++i)
            say("bot serve: gun %c%u.%u gun %u %s", key_letter(r[i].shooter_kind), static_cast<unsigned>(r[i].shooter_a),
                static_cast<unsigned>(r[i].shooter_b), static_cast<unsigned>(r[i].gun), gun_on ? "fires" : "stops");
    }

    // --flak: on for flak_for s of every flak_every s from the client's first State, per_s bursts a second.
    double flak_switch = -1, flak_next = 0;
    bool flak_on = false;
    uint32_t flak_count = 0;
    void flak_tick() {
        if (!c.on || !c.rx) {
            flak_switch = -1;
            return;
        }
        if (flak_switch < 0) {
            flak_switch = host_t + cfg.flak_every;
            flak_on = false;
        }
        if (host_t >= flak_switch) {
            flak_on = !flak_on;
            flak_switch += flak_on ? cfg.flak_for : cfg.flak_every - cfg.flak_for;
            if (flak_on) {
                flak_next = host_t;
                flak_count = 0;
                say("bot serve: flak on: gun type %u, %u bursts a second, %.0f m to the side",
                    static_cast<unsigned>(cfg.flak.gun), static_cast<unsigned>(cfg.flak.per_s), cfg.flak.off);
            } else {
                say("bot serve: flak off after %u bursts", static_cast<unsigned>(flak_count));
            }
        }
        for (; flak_on && host_t >= flak_next; flak_next += 1.0 / cfg.flak.per_s) {
            // To the right of the jet's path (+x when it flies north or stands), then to the left.
            const double speed = std::hypot(c.last_vel[0], c.last_vel[1]);
            const double right[2] = {speed > 0 ? c.last_vel[1] / speed : 1.0, speed > 0 ? -c.last_vel[0] / speed : 0.0};
            const double off = flak_count++ % 2 ? -cfg.flak.off : cfg.flak.off;
            double pos[3];
            for (int i = 0; i < 3; ++i) pos[i] = c.last_pos[i] + c.last_vel[i] + (i < 2 ? off * right[i] : 0.0);
            FlakBurstRec r{};
            if (!quantise_flak(cfg.flak.gun, pos, 1.0, &r)) continue;
            uint8_t buf[sizeof(FlakBurstsHead) + sizeof(FlakBurstRec)];
            const size_t n = encode_flak_bursts(path_ms(host_t), &r, 1, buf, sizeof(buf));
            if (n) core.send_world(c.slot, c.gen, buf, n, false);
        }
    }

    // --serve-lobby: the roster is logged on every change; 3 s after every pilot is Ready the host launches.
    std::string lobby_shown;
    double lobby_all_ready_since = -1;
    bool launched = false;
    double launched_wall = 0;
    void lobby_tick(double wall) {
        if (launched) return;
        const HostCore::LobbyView v = core.lobby_view();
        std::string rows;
        int pilots = 0, ready = 0;
        for (size_t i = 0; i < v.count; ++i) {
            const LobbyRow& r = v.rows[i];
            const bool host = (r.flags & kLobbyRowHost) != 0, rd = (r.flags & kLobbyRowReady) != 0;
            if (!r.callsign[0]) continue;
            if (!host) {
                ++pilots;
                ready += rd ? 1 : 0;
            }
            char one[64];
            std::snprintf(one, sizeof(one), "%s%s seat #%d%s", rows.empty() ? "" : ", ", r.callsign,
                          r.seat == kNoSeat ? 0 : r.seat + 1, host ? " (host)" : rd ? " (ready)" : "");
            rows += one;
        }
        if (rows != lobby_shown) {
            lobby_shown = rows;
            say("bot serve: lobby roster: %s", rows.c_str());
        }
        const bool all = pilots > 0 && ready == pilots;
        if (!all) {
            if (lobby_all_ready_since >= 0) say("bot serve: lobby: a pilot is not Ready any more; countdown cancelled");
            lobby_all_ready_since = -1;
            return;
        }
        if (lobby_all_ready_since < 0) {
            lobby_all_ready_since = wall;
            say("bot serve: lobby: %d pilot(s) Ready; launching in 3 s", pilots);
            return;
        }
        if (wall - lobby_all_ready_since < 3.0) return;
        launched = true;
        launched_wall = wall;
        core.set_lobby_launch(1u | kLaunchFlying);
        say("bot serve: lobby: Launch 1 (flying)");
    }

    template <typename... A>
    void say(const char* fmt, A... args) const {
        char line[320];
        std::snprintf(line, sizeof(line), fmt, args...);
        core_log(line);
    }
    template <class M>
    void record(StreamKind k, const M& m) {
        if (!rec.is_open()) return;
        uint8_t b[kMaxMessage];
        const size_t n = encode(m, b, sizeof(b));
        if (n) rec.record(k, host_t, b, n);
    }

    WelcomeMsg make_welcome(uint8_t slot) {
        WelcomeMsg w{};
        w.client_id = static_cast<uint16_t>(slot + 1);
        w.host_game_time = host_t;
        w.theatre_hash = cfg.theatre_hash;
        w.mission_id = core.mission_id();
        const int seat = core.seat_for(c.world_tag);
        w.seat = seat >= 0 ? static_cast<uint8_t>(seat) : kNoSeat;
        w.host_seat = cfg.lobby ? seat_wire(core.host_seat())
                      : cfg.mission.empty() ? kNoSeat : static_cast<uint8_t>(cfg.host_member);
        if (res.jet_started) {  // the join position on the jet's wing; otherwise none (welcome_has_join is false)
            const Flight::Sample s = flight.sample();
            join_position(s.pos, s.ang[1], slot, w.spawn_pos);
            w.spawn_heading = s.ang[1];
            std::memcpy(w.spawn_vel, s.vel, sizeof(w.spawn_vel));
        }
        return w;
    }
    void send_welcome() {
        const WelcomeMsg w = make_welcome(c.slot);
        if (!peers.welcome(c.slot, c.gen, w, c.callsign, c.aircraft)) {
            say("bot serve: client %u: the Welcome could not be queued", static_cast<unsigned>(c.slot + 1));
            return;
        }
        // (A failed re-Welcome would also block the client's States in HostPeers until the next try succeeds.)
        ++res.welcomes;
        if (!welcome_has_join(w)) c.join_pending = true;
        record(StreamKind::WelcomeSent, w);
        if (welcome_has_join(w))
            say("bot serve: Welcome to client %u: join (%.0f, %.0f, %.0f) heading %.1f deg, host time %.3f",
                static_cast<unsigned>(c.slot + 1), w.spawn_pos[0], w.spawn_pos[1], w.spawn_pos[2],
                static_cast<double>(w.spawn_heading) * 180.0 / kPi, w.host_game_time);
        else
            say("bot serve: Welcome to client %u without a join position (waiting for its first State), host time %.3f",
                static_cast<unsigned>(c.slot + 1), w.host_game_time);
    }

    /// <summary>
    /// The second step of the join: the Welcome with the join position, timed from the client's first State, re-sent
    /// until its States show it near the join point, for at most kJoinGiveUp.
    /// </summary>
    void join_step(double wall) {
        if (c.join_first_wall < 0) {
            if (wall - c.first_state_wall < kReWelcomeAfter) return;
            c.join_first_wall = c.join_last_wall = wall;
            send_welcome();
            return;
        }
        const Flight::Sample s = flight.sample();
        double want[3];
        join_position(s.pos, s.ang[1], c.slot, want);
        const double d = dist3(c.last_pos, want);
        if (d < kJoinNear && c.last_state_wall > c.join_first_wall) {  // a State sent after the move
            c.join_pending = false;
            res.join_confirmed = true;
            say("bot serve: client %u is on the wing (%.0f m from the join point)", static_cast<unsigned>(c.slot + 1), d);
        } else if (wall - c.join_first_wall > kJoinGiveUp) {
            c.join_pending = false;
            res.join_gave_up = true;
            say("bot serve: client %u is still %.0f m from the join point %.0f s after the join Welcome; not sending it again",
                static_cast<unsigned>(c.slot + 1), d, kJoinGiveUp);
        } else if (wall - c.join_last_wall >= kReWelcomeEvery) {
            c.join_last_wall = wall;
            say("bot serve: client %u is %.0f m from the join point; sending the join Welcome again",
                static_cast<unsigned>(c.slot + 1), d);
            send_welcome();
        }
    }

    void start_jet(const double pos[3], double heading) {
        flight.start(cfg.script, pos, heading, host_t);
        res.jet_started = true;
        for (int i = 0; i < 3; ++i) res.jet_start[i] = pos[i];
        res.jet_start_heading = heading;
        res.jet_start_time = host_t;
        tick.reset();
        say("bot serve: jet flying '%s' from (%.0f, %.0f, %.0f) heading %.1f deg, host time %.3f", script_name(cfg.script),
            pos[0], pos[1], pos[2], heading * 180.0 / kPi, host_t);
    }

    void leave(const char* why, uint8_t reason) {
        if (!c.on) return;
        peers.leave(c.slot, c.gen, reason, false);
        if (rec.is_open()) {
            ClientLeftPayload p{};
            p.client_id = static_cast<uint16_t>(c.slot + 1);
            p.reason = reason;
            rec.record(StreamKind::ClientLeft, host_t, &p, sizeof(p));
        }
        say("bot serve: client %u \"%s\" left (%s) after %u States, %u missile states", static_cast<unsigned>(c.slot + 1),
            c.callsign, why, c.rx, c.paths_rx);
        c = Client{};
    }

    void handle(const HostEvent& e, double wall) {
        if (e.kind == HostEvent::Connect) return;
        if (e.kind == HostEvent::Disconnect) {
            if (c.on && e.slot == c.slot && e.gen == c.gen)
                leave(e.reason == 1 ? "timed out" : "disconnected", e.reason == 1 ? kPeerLeftTimeout : kPeerLeftLeft);
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::AvatarState)) {
            AvatarStateMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            const bool first = res.jet_states_rx == 0;
            if (first || m.engines != res.last_rx_engines || m.guns != res.last_rx_guns ||
                throttle_moved(res.last_rx_throttle, m.throttle))
                say("bot serve: client %u jet: throttle %u/255, engines 0x%02x, guns %u, radar mode %u, config 0x%04x",
                    static_cast<unsigned>(m.peer), static_cast<unsigned>(m.throttle), static_cast<unsigned>(m.engines),
                    static_cast<unsigned>(m.guns), static_cast<unsigned>(m.radar_mode), static_cast<unsigned>(m.config));
            ++res.jet_states_rx;
            res.last_rx_throttle = m.throttle;
            res.last_rx_engines = m.engines;
            res.last_rx_guns = m.guns;
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::HandoverBegin) ||
            peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::HandoverChunk)) {
            if (c.on && e.slot == c.slot && e.gen == c.gen) handover(e);
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::DamageState)) {
            DamageStateMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            ++res.damage_rx;
            res.last_rx_level = m.level;
            say("bot serve: client %u jet damage: level %u, flags 0x%02x, lost 0x%llx", static_cast<unsigned>(m.peer),
                static_cast<unsigned>(m.level), static_cast<unsigned>(m.flags), static_cast<unsigned long long>(m.lost));
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::Countermeasure)) {
            CountermeasureMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            ++res.cm_rx;
            say("bot serve: client %u released %u chaff, %u flares", static_cast<unsigned>(m.peer),
                static_cast<unsigned>(m.chaff), static_cast<unsigned>(m.flares));
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::Loadout)) {
            LoadoutMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            if (res.loadouts_rx++ == 0 || m.part == 0)
                say("bot serve: client %u loadout (part %u/%u): %u stations%s", static_cast<unsigned>(m.peer),
                    static_cast<unsigned>(m.part + 1), static_cast<unsigned>(m.parts), static_cast<unsigned>(m.n),
                    m.n ? "" : " (none loaded)");
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::Consumables)) {
            ConsumablesMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            if (res.consumables_rx++ % 15 == 0)
                say("bot serve: client %u consumables: fuel %.0f kg + %.0f external, %u gun(s), first %u rounds, chaff %u, flares %u",
                    static_cast<unsigned>(m.peer), fuel_from_wire(m.fuel), fuel_from_wire(m.fuel_ext), static_cast<unsigned>(m.guns),
                    static_cast<unsigned>(m.rounds[0]), static_cast<unsigned>(m.chaff), static_cast<unsigned>(m.flares));
            res.last_rx_fuel = m.fuel;
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::WeaponLaunch)) {
            WeaponLaunchMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            ++res.launches_rx;
            res.last_rx_weapon = m.weapon;
            const char at[3] = {key_letter(m.target_kind), ' ', '\0'};
            say("bot serve: client %u launch %u: %s%s at %s%u.%u from station %u, pos (%.0f, %.0f, %.0f)",
                static_cast<unsigned>(m.peer), static_cast<unsigned>(m.seq), m.weapon,
                (m.flags & kLaunchGuided) ? " (guided)" : "",
                m.target_kind ? at : "none ", static_cast<unsigned>(m.target_a),
                static_cast<unsigned>(m.target_b), static_cast<unsigned>(m.station), m.pos[0] / 100.0,
                m.pos[1] / 100.0, m.pos[2] / 100.0);
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::MissileEnd)) {
            MissileEndMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, m) != Status::Ok) return;
            ++res.ends_rx;
            const PathCount p = c.paths[{m.peer, m.seq}];
            c.paths.erase({m.peer, m.seq});
            say("bot serve: client %u missile end of launch %u.%u: kind %u at (%.0f, %.0f, %.0f), after %u path states in %.1f s",
                static_cast<unsigned>(c.slot + 1), static_cast<unsigned>(m.peer), static_cast<unsigned>(m.seq),
                static_cast<unsigned>(m.kind), m.pos[0] / 100.0, m.pos[1] / 100.0, m.pos[2] / 100.0, p.n,
                (p.last_ms - p.first_ms) / 1000.0);
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::MissilePath)) {
            MissilePathHead h{};
            const MissilePathRec* r = nullptr;
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode_missile_path(e.data, e.len, h, &r) != Status::Ok) return;
            if (!res.paths_rx)
                say("bot serve: client %u sends missile paths, first of launch %u.%u at (%.0f, %.0f, %.0f)",
                    static_cast<unsigned>(c.slot + 1), static_cast<unsigned>(r->peer), static_cast<unsigned>(r->seq),
                    r->pos[0] / 100.0, r->pos[1] / 100.0, r->pos[2] / 100.0);
            res.paths_rx += h.count;
            c.paths_rx += h.count;
            for (size_t i = 0; i < h.count; ++i) {
                PathCount& p = c.paths[{r[i].peer, r[i].seq}];
                if (!p.n++) p.first_ms = p.last_ms = h.host_ms;
                p.last_ms = (std::max)(p.last_ms, h.host_ms);
            }
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::HitClaim)) {
            HitMsg m{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen ||
                decode_hit(e.data, e.len, WorldType::HitClaim, m) != Status::Ok)
                return;
            ++res.hit_claims_rx;
            if (res.hit_claims_rx == 1 || res.hit_claims_rx % 50 == 0)
                say("bot serve: client %u hit claim %u: %c %u.%u slot %u weapon 0x%04x, %.0f J", static_cast<unsigned>(m.peer),
                    res.hit_claims_rx, key_letter(m.target_kind), static_cast<unsigned>(m.target_a),
                    static_cast<unsigned>(m.target_b), static_cast<unsigned>(m.slot), static_cast<unsigned>(m.weapon),
                    hit_energy_from_wire(m.energy_100j));
            return;
        }
        if (peek_world_type(e.data, e.len) == static_cast<uint8_t>(WorldType::JetFrame)) {
            JetFrame f{};
            if (!c.on || e.slot != c.slot || e.gen != c.gen || decode(e.data, e.len, f) != Status::Ok) return;
            const bool has = (f.flags & kFrameLook) != 0;
            const double yaw = has ? look_from_wire(f.look_yaw, kLookYawLimit) * 180.0 / kPi : 0.0;
            const double pitch = has ? look_from_wire(f.look_pitch, kLookPitchLimit) * 180.0 / kPi : 0.0;
            look_say(c.look.feed(wall, has, yaw, pitch));
            client_state(state_from_frame(f, frame_seq.extend(f.seq), host_t), wall);
            return;
        }
        MsgType t{};
        if (peek_type(e.data, e.len, t) != Status::Ok) return;
        if (t == MsgType::Hello) {
            HelloMsg h{};
            if (decode(e.data, e.len, h) != Status::Ok) return;
            uint8_t reason = 0;
            if (c.on && !(e.slot == c.slot && e.gen == c.gen)) reason = kByeBusy;
            else if (theatre_mismatch(cfg.theatre_hash, h.theatre_hash)) reason = kByeWrongTheatre;
            if (reason) {
                ByeMsg b{};
                b.reason = reason;
                uint8_t buf[16];
                core.send(e.slot, e.gen, buf, encode(b, buf, sizeof(buf)), kChannelReliable, true);
                core.disconnect(e.slot, e.gen);
                ++res.refused;
                say("bot serve: client %u \"%s\" refused (Bye %u: %s)", static_cast<unsigned>(e.slot + 1), h.callsign,
                    static_cast<unsigned>(reason), reason == kByeBusy ? "one client only" : "another theatre");
                return;
            }
            if (c.on) return;  // a repeated Hello
            c = Client{};
            c.on = true;
            c.slot = e.slot;
            c.gen = e.gen;
            c.world_tag = h.world_tag;
            set_str(c.callsign, h.callsign);
            set_str(c.aircraft, h.aircraft);
            ++res.clients;
            if (rec.is_open()) {
                ClientJoinedPayload p{};
                p.client_id = static_cast<uint16_t>(c.slot + 1);
                std::memcpy(p.callsign, c.callsign, sizeof(p.callsign));
                std::memcpy(p.aircraft, c.aircraft, sizeof(p.aircraft));
                rec.record(StreamKind::ClientJoined, host_t, &p, sizeof(p));
            }
            say("bot serve: client %u \"%s\" (%s) connected", static_cast<unsigned>(c.slot + 1), c.callsign,
                c.aircraft[0] ? c.aircraft : "type unknown");
            send_welcome();
        } else if (t == MsgType::Bye) {
            ByeMsg b{};
            if (c.on && e.slot == c.slot && e.gen == c.gen && decode(e.data, e.len, b) == Status::Ok) {
                say("bot serve: client %u said Bye (reason %u)", static_cast<unsigned>(c.slot + 1), static_cast<unsigned>(b.reason));
                leave("Bye", kPeerLeftLeft);
            }
        }
    }

    /// <summary>The look line (positive yaw = left, the plain wire angle) for what LookLog decided.</summary>
    void look_say(LookLog::Act a) {
        if (a == LookLog::Act::Look)
            say("bot serve: client %u look: yaw %.0f, pitch %.0f degrees", static_cast<unsigned>(c.slot + 1), c.look.yaw(),
                c.look.pitch());
        else if (a == LookLog::Act::None)
            say("bot serve: client %u look: none", static_cast<unsigned>(c.slot + 1));
    }

    SeqExtender frame_seq;  // the 32-bit seq of the client's JetFrames

    /// <summary>The client's jet (its JetFrame as a State): into its receiver, the recording and the join.</summary>
    void client_state(const StateMsg& s, double wall) {
        if (!c.jet.push(s, host_t)) return;  // old or repeated: not recorded either
        if (rec.is_open()) {
            uint8_t rb[kMaxMessage];
            if (const size_t rn = encode(s, rb, sizeof(rb))) rec.record(StreamKind::StateReceived, host_t, rb, rn);
        }
        for (int i = 0; i < 3; ++i) c.last_pos[i] = s.pos[i];
        for (int i = 0; i < 3; ++i) c.last_vel[i] = s.vel[i];
        c.last_state_wall = wall;
        ++c.rx;
        ++res.client_states;
        c.last_game_time = s.game_time;
        if (!c.got_state && cfg.seat_state) {
            SeatStateMsg ss{};
            ss.seat = 1;
            ss.flags = kSeatAlive | kSeatAirborne;
            ss.host_ms = static_cast<uint32_t>(host_t * 1000.0);
            ObjPose op{};
            const double h = s.ang[1];
            op.pos[0] = s.pos[0] + 3000.0 * std::sin(h);
            op.pos[1] = s.pos[1] + 3000.0 * std::cos(h);
            op.pos[2] = s.pos[2];
            op.vel[0] = static_cast<float>(200.0 * std::sin(h));
            op.vel[1] = static_cast<float>(200.0 * std::cos(h));
            op.ang[1] = s.ang[1];
            quantise(op, &ss.pose);
            ss.pose.kind = 1;
            ss.fuel = fuel_to_wire(2000.0f);
            ss.n = 1;
            ss.e[0].station = 1;
            ss.e[0].weapon = 0xffff;
            ss.e[0].hash = weapon_name_hash("AIM-9J");
            ss.e[0].count = 1;
            uint8_t sb[sizeof(ss)];
            const size_t sn = encode(ss, sb, sizeof(sb));
            if (sn && core.send_world(c.slot, c.gen, sb, sn, true)) ++res.seat_states_sent;
            say("bot serve: client %u: its seat's state sent (airborne 3 km ahead)", static_cast<unsigned>(c.slot + 1));
        }
        if (!c.got_state) {
            c.got_state = true;
            c.first_state_wall = wall;
            say("bot serve: client %u first State at (%.0f, %.0f, %.0f) heading %.1f deg", static_cast<unsigned>(c.slot + 1),
                s.pos[0], s.pos[1], s.pos[2], static_cast<double>(s.ang[1]) * 180.0 / kPi);
            if (!res.jet_started) {
                const double h = s.ang[1];
                const double p[3] = {s.pos[0] + kStartAhead * std::sin(h), s.pos[1] + kStartAhead * std::cos(h), s.pos[2]};
                start_jet(p, h);
            }
        }
    }

    /// <summary>One game-thread step at host time host_t (not called while paused).</summary>
    void step(double wall) {
        if (res.jet_started) {
            flight.advance_to(host_t);
            const Flight::Sample s = flight.sample();
            homing_step(s);
            StateMsg m{};
            m.client_id = 0;
            m.game_time = flight.time();
            for (int i = 0; i < 3; ++i) {
                m.pos[i] = s.pos[i];
                m.vel[i] = s.vel[i];
                m.ang[i] = s.ang[i];
                m.rates[i] = s.rates[i];
            }
            if (rec.is_open()) {
                StateMsg r = m;
                r.seq = ++rec_seq;
                record(StreamKind::HostState, r);
            }
            if (c.on && peers.count() > 0 && tick.due(host_t)) {
                m.seq = ++seq;
                Out o{};
                o.at = wall + lag;
                o.len = static_cast<uint8_t>(encode(frame_pack(m, JetAnimMsg{}), o.data, sizeof(o.data)));
                if (lag > 0.0) {
                    if (out_q.size() < kMaxQueued) out_q.push_back(o);
                } else if (o.len) {
                    send_host_frame(o.data, o.len);
                }
                if (o.len) record(StreamKind::LocalState, m);  // at the step, before any --lag
                ++res.jet_states;
            }
        }
        if (c.on) look_say(c.look.poll(wall));
        if (c.on && res.jet_started && c.join_pending && c.first_state_wall >= 0) join_step(wall);
        if (c.on && c.got_state) {
            RemoteJet::Kin k{};
            const RemoteJet::Out o = c.jet.shown(host_t, &k);
            if (o == RemoteJet::Out::Coast) {
                if (!c.coasting)
                    say("bot serve: client %u: no State for over %.0f s; coasting", static_cast<unsigned>(c.slot + 1),
                        c.jet.params().coast_after);
                c.coasting = true;
            } else if (o != RemoteJet::Out::None) {
                if (c.coasting) say("bot serve: client %u: States again", static_cast<unsigned>(c.slot + 1));
                c.coasting = false;
                for (int i = 0; i < 3; ++i) {
                    c.shown[i] = k.p[i];
                    c.shown_a[i] = k.a[i];
                }
                c.have_shown = true;
            }
            if (o != RemoteJet::Out::None && c.have_shown && rec.is_open() &&
                (host_t >= c.next_shown || o == RemoteJet::Out::Snap)) {
                c.next_shown = host_t + kShownEvery;
                RemoteShownPayload p{};
                p.id = static_cast<uint16_t>(c.slot + 1);
                for (int i = 0; i < 3; ++i) {
                    p.pos[i] = c.shown[i];
                    p.ang[i] = static_cast<float>(c.shown_a[i]);
                }
                p.age = static_cast<float>(host_t - c.last_game_time);
                p.out = static_cast<uint8_t>(o);  // Coast: the last shown position and angles
                rec.record(StreamKind::RemoteShown, host_t, &p, sizeof(p));
            }
        }
    }

    void report(double elapsed, uint32_t sent_last_second, bool paused) {
        say("bot serve: t=%.0f host time %.3f, jet %u State(s) sent in the last second%s", elapsed, host_t, sent_last_second,
            paused ? " PAUSED" : (res.jet_started ? "" : " (jet not started)"));
        if (!c.on) return;
        const JetStats st = c.jet.take_stats();
        double dist = 0;
        if (res.jet_started && c.have_shown) {
            const Flight::Sample s = flight.sample();
            dist = dist3(s.pos, c.shown);
        }
        // The same fields as the mod host's per-client line; "dist" is the client's shown jet from the bot's own.
        say("bot serve: client %u \"%s\" rate %.1f Hz delay %.0f ms rtt %.0f ms err %.2f m (dist %.0f m) "
            "age %.0f/%.0f ms horizon %.0f ms snaps %u coast %u accel %.1f g",
            static_cast<unsigned>(c.slot + 1), c.callsign, st.rate_hz, st.delay * 1000.0,
            static_cast<double>(core.rtt_ms(c.slot)), st.offset_max, dist, std::fmax(0.0, st.age_p50) * 1000.0,
            std::fmax(0.0, st.age_p90) * 1000.0, st.horizon_max * 1000.0, st.snaps + st.resync_snaps, st.coasting_steps,
            st.accel_g_max);
    }
};

bool finite3(const double v[3]) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

}  // namespace

ServeResult run_serve(const ServeConfig& cfg) {
    ServeResult res;
    g_log.store(&cfg.log, std::memory_order_release);
    struct ClearLog {
        ~ClearLog() { g_log.store(nullptr, std::memory_order_release); }
    } clear_log;
    char addr[48] = {};
    uint16_t dummy = 0;
    const std::string spec = cfg.bind + ":1";
    const bool bind_ok = parse_host_spec(spec.c_str(), addr, sizeof(addr), &dummy);
    if (cfg.script == Script::Formation || !std::isfinite(cfg.lag_ms) || cfg.lag_ms < 0 || cfg.lag_ms > 2000 ||
        !std::isfinite(cfg.pause_at) || !std::isfinite(cfg.pause_for) || cfg.pause_at < 0 || cfg.pause_for < 0 ||
        !std::isfinite(cfg.duration) || cfg.duration < 0 || !finite3(cfg.start) || !std::isfinite(cfg.start_heading) ||
        !bind_ok) {
        core_log("bot serve: bad arguments (script not formation, lag 0..2000 ms, pause and duration >= 0, a numeric "
                 "IPv4 bind address)");
        res.code = 1;
        return res;
    }
    auto s = std::make_unique<Serve>(cfg);  // large (rings): not on the stack
    Serve& sv = *s;
    sv.peers.set_host(cfg.callsign.c_str(), cfg.aircraft.c_str());
    sv.core.set_host_time(sv.host_t);
    if (cfg.lobby && cfg.mission.empty()) {
        sv.say("bot serve: a lobby needs --mission");
        res.code = 1;
        return res;
    }
    if (cfg.lobby) {
        sv.core.enable_lobby(cfg.content);
        sv.core.lobby_host(cfg.callsign.c_str(), -1);
    } else if (!cfg.mission.empty()) {
        sv.core.set_mission(cfg.mission, cfg.mission_id, cfg.mission_raw, SeatPlan{cfg.seat_members, cfg.host_member});
        sv.say("bot serve: serving mission 0x%08x (%zu bytes packed)", static_cast<unsigned>(cfg.mission_id),
               cfg.mission.size());
    }
    AuthKey key;
    if (!make_host_key(cfg.password, &key)) {
        sv.say("bot serve: a session password is required");
        res.code = 1;
        return res;
    }
    if (!sv.core.start(addr, cfg.port, core_log, key)) {
        res.code = 2;
        return res;
    }
    for (int i = 0; i < 3000 && sv.core.state() == HostCore::State::Starting; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (sv.core.state() != HostCore::State::Running) {
        sv.say("bot serve: cannot listen on %s:%u", addr, static_cast<unsigned>(cfg.port));
        sv.core.stop();
        res.code = 2;
        return res;
    }
    if (cfg.lobby) {
        // The host takes the last seat of the last friendly flight, so the first seats are the pilots'.
        SeatPlan plan{};
        if (!cfg.seat_flights.empty()) {
            const SeatFlight& f = cfg.seat_flights.back();
            plan.flight = f.index;
            plan.members = f.members < kSeatMembers ? f.members : kSeatMembers;
            plan.host_member = plan.members - 1;
        }
        sv.core.set_mission(cfg.mission, cfg.mission_id, cfg.mission_raw, plan, &cfg.seat_flights);
        char l1[40], l2[40], l3[40];
        std::snprintf(l1, sizeof(l1), "Bot lobby");
        std::snprintf(l2, sizeof(l2), "%.39s", cfg.mission_name.c_str());
        static const char* const kSim[] = {"Easy", "Normal", "Hard", "Custom"};
        std::snprintf(l3, sizeof(l3), "Difficulty S=%s", kSim[cfg.difficulty[0] & 3]);
        const char* const lines[3] = {l1, l2, l3};
        sv.core.set_lobby_info(lines);
        sv.core.set_lobby_difficulty(cfg.pilots_use, cfg.difficulty);
        sv.say("bot serve: lobby for mission 0x%08x (%s), content 0x%08x, host seat #%d, %zu friendly flight(s); "
               "difficulty %s, pilots %s",
               static_cast<unsigned>(cfg.mission_id), cfg.mission_name.c_str(), static_cast<unsigned>(cfg.content),
               sv.core.host_seat() + 1, cfg.seat_flights.size(), kSim[cfg.difficulty[0] & 3],
               cfg.pilots_use ? "use it" : "use their own");
    }
    if (cfg.port_out) cfg.port_out->store(sv.core.port(), std::memory_order_release);
    if (!cfg.record_dir.empty()) {
        const SessionInfoPayload si =
            make_session_info(SessionRole::BotServe, 0, cfg.callsign.c_str(), cfg.aircraft.c_str());
        sv.rec.open(cfg.record_dir.c_str(), sv.host_t, nullptr, core_log, kStreamMaxFileBytes, L"botserve", &si);
    }
    if (cfg.has_start) sv.start_jet(cfg.start, cfg.start_heading);
    sv.say("bot serve: serving '%s' as \"%s\" (%s) on %s:%u%s%s", script_name(cfg.script), cfg.callsign.c_str(),
           cfg.aircraft.c_str(), addr, static_cast<unsigned>(sv.core.port()),
           cfg.has_start ? "" : "; the jet starts 2 km ahead of the client's first State",
           cfg.lag_ms > 0 ? "; --lag delays handling and the jet's States, not the Pongs" : "");

    const double t0 = wall_now();
    double last = t0, next_step = t0, next_report = t0 + 1.0, jet_wall0 = -1;
    bool paused = false;
    uint32_t sent_reported = 0;
    for (;;) {
        const double wall = wall_now();
        if (cfg.cancel && cfg.cancel->load(std::memory_order_relaxed)) break;
        if (cfg.lobby && !sv.launched) {
            if (wall - t0 >= 600.0) {
                sv.say("bot serve: lobby: no launch in 10 minutes; giving up");
                res.code = 2;
                break;
            }
        } else if (cfg.duration > 0 && wall - (cfg.lobby ? sv.launched_wall : t0) >= cfg.duration) {
            break;
        }
        if (sv.res.jet_started && jet_wall0 < 0) jet_wall0 = wall;
        const bool pause_now = cfg.pause_for > 0 && jet_wall0 >= 0 && wall - jet_wall0 >= cfg.pause_at &&
                               wall - jet_wall0 < cfg.pause_at + cfg.pause_for;
        if (pause_now != paused) {
            paused = pause_now;
            sv.say(paused ? "bot serve: paused: host time frozen at %.3f" : "bot serve: resumed at host time %.3f", sv.host_t);
        }
        if (!paused) sv.host_t += wall - last;
        last = wall;
        sv.core.set_host_time(sv.host_t);

        HostEvent ev[32];
        for (int round = 0; round < 8; ++round) {
            const size_t n = sv.core.poll(ev, 32);
            if (n == 0) break;
            for (size_t i = 0; i < n; ++i) {
                if (sv.lag > 0.0) {
                    if (sv.in_q.size() < kMaxQueued) sv.in_q.push_back({wall + sv.lag, ev[i]});
                } else {
                    sv.handle(ev[i], wall);
                }
            }
        }
        while (!sv.in_q.empty() && sv.in_q.front().at <= wall) {
            const HostEvent e = sv.in_q.front().e;
            sv.in_q.pop_front();
            sv.handle(e, wall);
        }
        while (!sv.out_q.empty() && sv.out_q.front().at <= wall) {
            const Serve::Out& o = sv.out_q.front();
            if (o.len && sv.c.on) sv.send_host_frame(o.data, o.len);
            sv.out_q.pop_front();
        }
        sv.flush_missiles(wall);

        if (cfg.lobby) sv.lobby_tick(wall);
        if (!cfg.world.empty() || !cfg.world_events.empty() || !cfg.placed.empty() || !cfg.kill_log.empty())
            sv.world_tick();
        if (cfg.jet != JetScript::None || cfg.jet_lock) sv.jet_tick();
        if (cfg.hit) sv.hit_tick();
        if (cfg.launch.on) sv.launch_tick();
        if (!cfg.radar.empty()) sv.radar_tick();
        if (!cfg.gun_fire.empty()) sv.gun_tick();
        if (cfg.flak.on) sv.flak_tick();
        if (cfg.stores) sv.stores_tick();
        if (cfg.damage) sv.damage_tick();
        if (cfg.clock) sv.clock_tick();
        if (wall >= next_step) {
            next_step += kServeStep;
            if (next_step < wall - 0.25) next_step = wall + kServeStep;  // fell far behind: do not burst
            if (paused) {
                ++sv.res.paused_steps;
            } else {
                sv.step(wall);
            }
        }
        if (wall >= next_report) {
            next_report += 1.0;
            if (next_report < wall) next_report = wall + 1.0;
            sv.report(wall - t0, sv.res.jet_states - sent_reported, paused);
            sent_reported = sv.res.jet_states;
            const unsigned fail = sv.peers.take_send_fail();
            if (fail) sv.say("bot serve: %u message(s) not queued (out queue full)", fail);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (sv.c.on) {  // as the mod host ends a session: Bye 3, then the disconnect
        ByeMsg b{};
        b.reason = kByeSessionEnded;
        uint8_t buf[16];
        sv.core.send(sv.c.slot, sv.c.gen, buf, encode(b, buf, sizeof(buf)), kChannelReliable, true);
        sv.core.disconnect(sv.c.slot, sv.c.gen);
        sv.leave("the bot stopped serving", kPeerLeftRemoved);
        for (const double until = wall_now() + 0.5; wall_now() < until;) {
            HostEvent ev[32];
            sv.core.set_host_time(sv.host_t);
            sv.core.poll(ev, 32);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    sv.res.missions_sent = sv.core.missions_sent();
    sv.core.stop();
    // Waits at most 1 s for the writer, then detaches it (StreamWriter has no joining close): a final flush slower than
    // that would outlive the Serve that owns its ring. Accepted for a developer tool.
    sv.rec.close(true);
    sv.res.host_time_end = sv.host_t;
    sv.res.code = res.code;
    sv.say("bot serve: done: %u client(s), %u Welcome(s), %u refused, %u jet States sent, %u client States, %u paused steps, "
           "%u missile ends and %u missile states from the client",
           sv.res.clients, sv.res.welcomes, sv.res.refused, sv.res.jet_states, sv.res.client_states, sv.res.paused_steps,
           sv.res.ends_rx, sv.res.paths_rx);
    return sv.res;
}

std::vector<net::WorldKeySlot> world_key_slots(const std::vector<KeyMember>& members) {
    std::map<uint16_t, std::map<uint8_t, const std::string*>> by_slot;
    bool typed = false;
    for (const KeyMember& m : members) {
        by_slot[m.slot][m.member] = &m.type;
        typed = typed || !m.type.empty();
    }
    std::vector<net::WorldKeySlot> out;
    for (const auto& [slot, types] : by_slot) {
        net::WorldKeySlot k{slot, static_cast<uint8_t>((std::min)(types.rbegin()->first + 1, 255)), 0};
        for (int m = 0; typed && m < k.members; ++m) {
            const auto it = types.find(static_cast<uint8_t>(m));
            k.hash = net::world_type_hash(k.hash, it == types.end() ? "?" : it->second->c_str());
        }
        out.push_back(k);
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::bot
