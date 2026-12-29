// The guns of the AI: the host reads which fixed guns fire, a joined PC sets the trigger inputs of its copies, so that
// the game's own gun code draws and sounds them. See lazy-sf2-recon: kb/ai-guns.md.
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "hooks/hooks.h"
#include "hooks/jet_mirror.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/gun_watch.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr int kGunsRead = 32;  // fixed guns of one aircraft

// ---- host ----

net::GunWatch g_watch;
uint64_t g_starts_sent = 0;

bool send_gun_states(int slot, const net::GunStateRec* r, size_t n, uint8_t flags) {
    uint8_t buf[sizeof(net::GunStatesHead) + net::kGunStatesMax * sizeof(net::GunStateRec)];
    const size_t len = net::encode_gun_states(r, n, flags, buf, sizeof(buf));
    if (!len || !(slot < 0 ? host_world_send_all(buf, len) : host_world_send_to(slot, buf, len, true))) return false;
    for (size_t i = 0; slot < 0 && i < n; ++i)
        if (r[i].firing && log_milestone(++g_starts_sent))
            LOG("gun states: host sends %c %03u.%02u gun %u firing (%llu so far)", net::key_letter(r[i].shooter_kind),
                static_cast<unsigned>(r[i].shooter_a), static_cast<unsigned>(r[i].shooter_b), static_cast<unsigned>(r[i].gun),
                static_cast<unsigned long long>(g_starts_sent));
    return true;
}

struct HostWalk {
    WorldAwake awake;
    void (*visit)(void* ctx, const net::GunSample&);
    void* ctx;
};

void host_object(uint8_t kind, uint16_t a, uint16_t b, void* obj, void* ctx) {
    const HostWalk& w = *static_cast<const HostWalk*>(ctx);
    net::GunSample g{};
    uint32_t id = 0;
    bool alive = false;
    if (kind != 1 || !world_object_state(obj, g.pos, &id, &alive) || !alive || !world_object_awake(w.awake, obj, true)) return;
    g.shooter = {kind, a, b};
    GunRef guns[kGunsRead];
    const int n = jet_read_guns(obj, guns, kGunsRead);
    for (int i = 0; i < n; ++i) {
        g.gun = guns[i].gun;
        g.firing = guns[i].firing;
        w.visit(w.ctx, g);
    }
}

// ---- joined PC ----

net::HeldGuns g_held;
std::unordered_map<uint64_t, net::ObjKey> g_applied;  // the shooters whose triggers we set
bool g_all_off = false;  // a full list: the guns of every AI aircraft go off before the held ones are set
std::unordered_set<uint64_t> g_logged;                // shooter and result
uint64_t g_shooters_set = 0;

enum class SetGuns { Set, Players, NoGun };

// True the first time for this shooter and result.
bool first(const net::ObjKey& shooter, SetGuns result) {
    return g_logged.insert(net::key_id(shooter) << 2 | static_cast<uint64_t>(result)).second;
}

void log_guns(const net::ObjKey& shooter, size_t n, const char* result) {
    LOG("gun states: %c %03u.%02u fires %zu guns: %s", net::key_letter(shooter.kind), static_cast<unsigned>(shooter.a),
        static_cast<unsigned>(shooter.b), n, result);
}

// Our own jet or another player's: theirs come with their own state, and ours is ours.
bool players_jet(const void* obj) {
    return obj && (obj == sim_player_object() || obj == world_player_object() || client_drives_object(obj));
}

void log_no_gun(const net::ObjKey& shooter, void* obj, size_t n) {
    GunRef guns[kGunsRead];
    const int have = jet_read_guns(obj, guns, kGunsRead);
    std::string result = "REFUSED (no fixed gun there; this jet";
    result += have ? "'s are " : " has none";
    for (int i = 0; i < have; ++i) result += (i ? ", " : "") + std::to_string(guns[i].gun);
    result += ")";
    log_guns(shooter, n, result.c_str());
}

// The walk leaves out the players' jets.
void switch_off(uint8_t kind, uint16_t, uint16_t, void* obj, void*) {
    if (kind == 1) jet_fire_guns(obj, nullptr, 0);
}

void set_copies() {
    if (g_all_off) {  // also triggers that our own AI left on before the world was remote
        g_all_off = false;
        world_for_each_object(switch_off, nullptr);
    }
    if (g_held.empty() && g_applied.empty()) return;
    std::unordered_set<uint64_t> held;
    std::vector<net::ObjKey> destroyed;
    g_held.each([&](const net::ObjKey& shooter, const uint8_t* guns, size_t n) {
        const uint64_t id = net::key_id(shooter);
        held.insert(id);
        if (shooter.kind != 1) return;
        void* const obj = world_object_of_key(shooter.kind, shooter.a, shooter.b, nullptr);
        if (!obj) return;  // not here yet
        if (players_jet(obj)) {
            g_applied.erase(id);
            if (first(shooter, SetGuns::Players)) log_guns(shooter, n, "REFUSED (it is a player's jet)");
            return;
        }
        double pos[3];
        uint32_t oid = 0;
        bool alive = true;
        if (world_object_state(obj, pos, &oid, &alive) && !alive) {
            jet_fire_guns(obj, nullptr, 0);
            g_applied.erase(id);
            destroyed.push_back(shooter);
            return;
        }
        const int found = jet_fire_guns(obj, guns, static_cast<int>(n));
        if (found < 0) return;
        g_applied[id] = shooter;
        if (found == 0) {
            if (first(shooter, SetGuns::NoGun)) log_no_gun(shooter, obj, n);
        } else if (first(shooter, SetGuns::Set) && log_milestone(++g_shooters_set)) {
            log_guns(shooter, static_cast<size_t>(found), "set");
        }
    });
    for (const net::ObjKey& shooter : destroyed) g_held.stop(shooter);  // HeldGuns must not change inside each
    std::erase_if(g_applied, [&](const auto& a) {
        if (held.contains(a.first)) return false;
        void* const obj = world_object_of_key(a.second.kind, a.second.a, a.second.b, nullptr);
        if (obj && !players_jet(obj)) jet_fire_guns(obj, nullptr, 0);
        return true;
    });
}

}  // namespace

void gun_states_host_tick(double now) {
    if (!host_world_active()) {  // nobody to tell: the next joiner starts from nothing
        g_watch.forget();
        return;
    }
    double pilots[net::kMaxClients][3];
    size_t n_pilots = 0;
    for (int s = 0; s < net::kMaxClients; ++s) {
        void* const jet = world_object_of_id(host_client_jet_id(s));
        uint32_t id = 0;
        bool alive = false;
        if (jet && world_object_state(jet, pilots[n_pilots], &id, &alive)) ++n_pilots;
    }
    g_watch.step(
        now, pilots, n_pilots,
        [](auto visit) {
            HostWalk w{{}, nullptr, &visit};
            if (!world_read_awake(&w.awake)) return;
            w.visit = [](void* ctx, const net::GunSample& g) { (*static_cast<decltype(visit)*>(ctx))(g); };
            world_for_each_object(host_object, &w);
        },
        [](const net::GunStateRec* r, size_t n, uint8_t flags) { return send_gun_states(-1, r, n, flags); });
}

void gun_states_send_to(int slot) {
    g_watch.full_list([slot](const net::GunStateRec* r, size_t n, uint8_t flags) { return send_gun_states(slot, r, n, flags); });
}

void gun_states_apply(const uint8_t* data, size_t len) {
    net::GunStatesHead head;
    const net::GunStateRec* recs = nullptr;
    if (net::decode_gun_states(data, len, head, &recs) != net::Status::Ok) return;
    g_held.apply(head.flags, recs, head.count, [&](const net::ObjKey& shooter) {
        if (!players_jet(world_object_of_key(shooter.kind, shooter.a, shooter.b, nullptr))) return false;
        size_t firing = 0;
        for (size_t i = 0; i < head.count; ++i)
            if (recs[i].firing && net::ObjKey{recs[i].shooter_kind, recs[i].shooter_a, recs[i].shooter_b} == shooter) ++firing;
        if (firing && first(shooter, SetGuns::Players)) log_guns(shooter, firing, "REFUSED (it is a player's jet)");
        return true;
    });
    if (head.flags & net::kGunFullList) g_all_off = true;
    if (world_remote_on()) set_copies();  // else the local AI still runs them: held until it does not
}

void gun_states_client_tick(double) {
    if (world_remote_on()) set_copies();
}

void gun_states_hand_back() {
    if (world_remote_on())
        for (const auto& [id, shooter] : g_applied) {
            void* const obj = world_object_of_key(shooter.kind, shooter.a, shooter.b, nullptr);
            if (obj && !players_jet(obj)) jet_fire_guns(obj, nullptr, 0);
        }
    g_held.clear();
    g_applied.clear();
    g_all_off = false;
}

void gun_states_reset() {
    const net::GunCounts c = g_watch.counts();
    if (c.peak || c.out_of_range)
        LOG("gun states: at most %zu AI guns fired at once near a joined pilot; %llu bursts left out over the limit of %zu, "
            "%llu too far from every pilot",
            c.peak, static_cast<unsigned long long>(c.over_limit), net::GunLimits{}.guns,
            static_cast<unsigned long long>(c.out_of_range));
    g_watch.reset();
    g_held.clear();
    g_applied.clear();
    g_all_off = false;
    g_logged.clear();
    g_starts_sent = g_shooters_set = 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
