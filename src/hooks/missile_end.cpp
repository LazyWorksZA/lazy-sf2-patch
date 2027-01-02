// The path and the end of a guided missile across PCs. The PC that flies the real one (weapon_net.cpp says which) sends
// where it is, 10 times a second, and where it ended. Every other PC moves its copy along that path (as a REMOTEOBJECT,
// which the game does not steer or end), and without a state for 1 s lets it fly by itself again. A copy does not pass
// the point closest to the launch's target: it waits there for the end, up to 0.5 s without a state. The host sends each pilot the paths
// of the 32 missiles nearest to their jet. A PC keeps its copy from ending by itself, and ends it at the real one's place
// through the game's own remote interface, which shows the explosion and does no damage.
// Game thread only. Fixed RVAs, July 2013 build only. See lazy-sf2-recon: kb/missile-flight.md.
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/host_session.h"
#include "net/missile_path.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kMoStamp = 0x51d220d1, kMoSize = 0x46000;
// MissileObject: the visual end (one event argument), the update of one missile (dt), the remote interface's vtable and
// its slot 1 (an event from the network), the REMOTEOBJECT mask.
constexpr DWORD kRvaVisualEnd = 0x3c90, kRvaUpdate = 0x9180, kRvaRemoteVtable = 0x2f5c4, kRvaRemoteEvent = 0xafa0,
                kRvaRemoteMask = 0x40800;
constexpr size_t kObjActive = 0x04, kObjId = 0x08, kMisFlags = 0x0c, kMisPos = 0x20, kMisWvel = 0x38,
                 kMisRemote = 0x144, kMisWeaponId = 0x160, kMisTarget = 0x198, kMisNoDamage = 0x1ac;
constexpr size_t kMisBvel = 0xa0, kMisRates = 0xb8, kMisMatrix = 0xc4, kMisAng = 0xe8;  // float[3], [3], [9], [3]
constexpr size_t kEvKind = 0x00, kEvPos = 0x08, kEvVel = 0x20, kEvObject = 0x2c, kEventSize = 0x30;
constexpr int kEventVisualEnd = 0xb;
constexpr size_t kCruiseMissile = 0x24;  // CruiseMissileObject: the missile it stands for, null once it has ended that
constexpr uint32_t kNoObject = 0xffffffffu;

using VisualEnd_t = void(__fastcall*)(void* missile, void* edx, uint32_t* event);
using Update_t = void(__fastcall*)(void* missile, void* edx, float dt);
VisualEnd_t o_VisualEnd = nullptr;
Update_t o_Update = nullptr;

uintptr_t g_base = 0;  // MissileObject.dll while both hooks are on it; 0: no copies are taken

net::LaunchFlyers g_flyers;  // the host's
net::FlownMissiles g_flown;
net::MissileCopies g_copies;
uint32_t g_epoch = 0;
const void* g_in_update = nullptr;  // the missile whose update runs
bool g_revive = false;              // that missile's own end was held back
bool g_showing = false;             // our own showing of an end
uint64_t g_held = 0, g_gone = 0, g_refused = 0, g_early = 0, g_hits = 0;

net::SendTicker g_path_tick{net::kPathHz};
net::PathRelay g_relay;    // the host's
double g_step_now = 0;     // host time at the latest step's end: the copies' next update shows one step later
uint64_t g_path_refused = 0, g_followed = 0, g_silent = 0, g_waits = 0, g_waited_out = 0, g_crowded = 0;

void check_epoch() {
    if (g_epoch == sim_player_change_epoch()) return;
    missile_end_reset();
}

struct Now {
    int active = 0;
    uint32_t id = kNoObject, target = kNoObject, weapon = kNoObject;
    double pos[3] = {};
    float vel[3] = {};
};
bool read_now(const void* missile, Now* n) {
    __try {
        const BYTE* m = static_cast<const BYTE*>(missile);
        std::memcpy(&n->active, m + kObjActive, 4);
        std::memcpy(&n->id, m + kObjId, 4);
        std::memcpy(&n->target, m + kMisTarget, 4);
        std::memcpy(&n->weapon, m + kMisWeaponId, 4);
        std::memcpy(n->pos, m + kMisPos, sizeof(n->pos));
        std::memcpy(n->vel, m + kMisWvel, sizeof(n->vel));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Event {
    uint32_t kind = 0, object = kNoObject;
    double pos[3] = {};
    float vel[3] = {};
};
bool read_event(const uint32_t* event, Event* e) {
    __try {
        const BYTE* p = reinterpret_cast<const BYTE*>(event);
        std::memcpy(&e->kind, p + kEvKind, 4);
        std::memcpy(&e->object, p + kEvObject, 4);
        std::memcpy(e->pos, p + kEvPos, sizeof(e->pos));
        std::memcpy(e->vel, p + kEvVel, sizeof(e->vel));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool set_active(void* missile, int active) {
    __try {
        std::memcpy(static_cast<BYTE*>(missile) + kObjActive, &active, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// REMOTEOBJECT on or off. On: the game only moves the missile straight on and never ends it. SEH only.
void set_remote(BYTE* missile, bool on) {
    uint32_t mask = 0, flags = 0;
    std::memcpy(&mask, reinterpret_cast<const void*>(g_base + kRvaRemoteMask), 4);
    std::memcpy(&flags, missile + kMisFlags, 4);
    flags = on ? flags | mask : flags & ~mask;
    std::memcpy(missile + kMisFlags, &flags, 4);
}

// Active and REMOTEOBJECT.
bool revive(void* missile) {
    if (!g_base) return false;
    __try {
        BYTE* m = static_cast<BYTE*>(missile);
        const int one = 1;
        set_remote(m, true);
        std::memcpy(m + kObjActive, &one, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct PathText {
    char s[96] = "; it had no path";
};
PathText path_text(const net::MissilePath& p) {
    PathText t;
    if (p.states())
        std::snprintf(t.s, sizeof(t.s), "; its path: %d states, off by %.1f m on average, %.1f m at most", p.states(),
                      p.off_mean(), p.off_max());
    return t;
}

// A copy that followed a path gets its own guidance, motor and fuze back; it still does no damage.
bool let_go(void* missile, uint32_t object) {
    if (!g_base) return false;
    __try {
        BYTE* m = static_cast<BYTE*>(missile);
        uint32_t id = kNoObject;
        std::memcpy(&id, m + kObjId, 4);
        if (id != object) return false;
        const int32_t one = 1;
        std::memcpy(m + kMisNoDamage, &one, 4);
        set_remote(m, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Puts a following copy at a place, flying and pointing along vel; a null attitude keeps its own.
bool put_on_path(void* missile, const double pos[3], const double vel[3], const net::PathAttitude* a) {
    if (!g_base) return false;
    __try {
        BYTE* m = static_cast<BYTE*>(missile);
        const float v[3] = {static_cast<float>(vel[0]), static_cast<float>(vel[1]), static_cast<float>(vel[2])};
        const float none[3] = {};
        set_remote(m, true);
        std::memcpy(m + kMisPos, pos, 3 * sizeof(double));
        std::memcpy(m + kMisWvel, v, sizeof(v));
        std::memcpy(m + kMisRates, none, sizeof(none));
        if (a) {
            std::memcpy(m + kMisBvel, a->body, sizeof(a->body));
            std::memcpy(m + kMisMatrix, a->mat, sizeof(a->mat));
            std::memcpy(m + kMisAng, a->ang, sizeof(a->ang));
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Ends a copy at a place through the remote interface. 0 done, 1 refused (not this missile, or an unexpected
// interface), 2 faulted.
int show_at(void* missile, uint32_t object, uint8_t kind, const double pos[3], const float vel[3]) {
    if (!g_base) return 1;
    int result = 2;
    __try {
        BYTE* m = static_cast<BYTE*>(missile);
        uint32_t id = kNoObject;
        std::memcpy(&id, m + kObjId, 4);
        BYTE* iface = m + kMisRemote;
        void** vt = *reinterpret_cast<void***>(iface);
        int active = 0;
        std::memcpy(&active, m + kObjActive, 4);
        // Inactive: the game cleared it without a visual end, and shows nothing for it any more.
        if (!active || id != object || reinterpret_cast<uintptr_t>(vt) != g_base + kRvaRemoteVtable ||
            reinterpret_cast<uintptr_t>(vt[1]) != g_base + kRvaRemoteEvent)
            return 1;
        std::memcpy(m + kMisPos, pos, 3 * sizeof(double));
        std::memcpy(m + kMisWvel, vel, 3 * sizeof(float));
        if (!revive(missile)) return 2;
        alignas(8) unsigned char event[kEventSize] = {};
        const uint32_t k = kind, none = kNoObject;
        std::memcpy(event + kEvKind, &k, 4);
        std::memcpy(event + kEvPos, pos, 3 * sizeof(double));
        std::memcpy(event + kEvVel, vel, 3 * sizeof(float));
        std::memcpy(event + kEvObject, &none, 4);
        g_showing = true;
        reinterpret_cast<void(__fastcall*)(void*, void*, int, void*)>(vt[1])(iface, nullptr, kEventVisualEnd, event);
        result = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = 2;
    }
    g_showing = false;
    return result;
}

const char* kind_name(uint32_t kind) {
    static constexpr const char* kNames[] = {"no explosion", "on land", "in water", "hit", "self-destruct"};
    return kind <= net::kEndSelfDestruct ? kNames[kind] : "?";
}

struct Text {
    char s[64];
};
Text near_text(const net::MissileEndMsg& m) {
    Text t{};
    if (m.near_kind)
        std::snprintf(t.s, sizeof(t.s), "near %c %03u.%02u", net::key_letter(m.near_kind), static_cast<unsigned>(m.near_a),
                      static_cast<unsigned>(m.near_b));
    else
        std::snprintf(t.s, sizeof(t.s), "at %.0f, %.0f, %.0f", m.pos[0] / 100.0, m.pos[1] / 100.0, m.pos[2] / 100.0);
    return t;
}

struct Name {
    char s[32] = "?";
};
Name weapon_text(uint32_t weapon) {
    Name n;
    if (!weapon_name_of(weapon, n.s, sizeof(n.s))) std::snprintf(n.s, sizeof(n.s), "?");
    return n;
}

net::ObjKey key_of_id(uint32_t id) {
    net::ObjKey k;
    if (id == kNoObject || !world_key_of_object(id, &k.kind, &k.a, &k.b)) k = {};
    return k;
}

// Where this PC has the object with this key, also one just destroyed.
bool position_of(const net::ObjKey& key, double pos[3]) {
    if (!key.kind) return false;
    const void* obj = world_object_of_key(key.kind, key.a, key.b, nullptr);
    uint32_t id = 0;
    bool alive = false;
    return obj && world_object_state(obj, pos, &id, &alive);
}

net::MissileEndMsg end_message(net::LaunchId id, uint32_t kind, const float vel[3]) {
    net::MissileEndMsg m{};
    m.peer = id.peer;
    m.seq = id.seq;
    m.host_ms = static_cast<uint32_t>(net_host_now() * 1000.0);
    m.kind = static_cast<uint8_t>(kind <= net::kEndSelfDestruct ? kind : net::kEndNothing);
    net::set_end_vel(m, vel);
    return m;
}

bool send_end(const net::MissileEndMsg& m) {
    uint8_t buf[sizeof(m)];
    const size_t n = net::encode(m, buf, sizeof(buf));
    if (!n) return false;
    if (host_world_active()) return host_world_send_all(buf, n);
    return client_world_active() && client_world_send(buf, n);
}

void log_flown(const net::FlownMissile& f, const net::MissileEndMsg& m, const char* how, bool sent) {
    LOG("missile end: launch %u/%u (%s) flown here %s: %s, %s, %s", static_cast<unsigned>(f.id.peer),
        static_cast<unsigned>(f.id.seq), weapon_text(f.weapon).s, how, kind_name(m.kind), sent ? "sent" : "NOT sent",
        near_text(m).s);
}

// A missile we fly ends: the original shows it (and says if there is no explosion at all), then the others hear it.
void end_flown(void* self, void* edx, uint32_t* event, const net::FlownMissile& f) {
    net::host_own_end(f.id, g_flyers, g_relay);
    Event e;
    const bool have = read_event(event, &e);
    net::EndNear near_objects[3];
    size_t n = 0;
    if (have)
        for (const net::ObjKey& k : {key_of_id(e.object), f.target, f.launch_target})
            if (position_of(k, near_objects[n].pos)) near_objects[n++].key = k;
    o_VisualEnd(self, edx, event);
    Event after;
    if (read_event(event, &after)) e.kind = after.kind;
    if (!have) return;  // the poll is past it: the copies wait, then give up
    net::MissileEndMsg m = end_message(f.id, e.kind, e.vel);
    net::set_end_near(m, e.pos, near_objects, n);
    log_flown(f, m, "ended", send_end(m));
}

void __fastcall h_VisualEnd(void* self, void* edx, uint32_t* event) {
    DetourGuard guard;
    Now now;
    if (guard.closing() || g_showing || !read_now(self, &now)) {
        o_VisualEnd(self, edx, event);
        return;
    }
    check_epoch();
    net::FlownMissile f;
    if (g_flown.take(self, now.id, &f)) {
        end_flown(self, edx, event, f);
        return;
    }
    if (g_in_update == self && g_copies.hold(self, now.id, sim_game_time()) && set_active(self, 0)) {
        g_revive = true;  // inactive until the update returns, so the rest of it does nothing
        if (log_milestone(++g_held))
            LOG("missile end: a copy (%s) would end by itself; it flies on until the real one ends (%llu so far)",
                weapon_text(now.weapon).s, static_cast<unsigned long long>(g_held));
        return;
    }
    o_VisualEnd(self, edx, event);
    g_copies.drop(self, now.id);
}

// The original with this missile noted as the current one; the previous one is put back on every exit.
void update_noted(void* self, void* edx, float dt) {
    const void* const before = g_in_update;
    const bool before_revive = g_revive;
    __try {
        g_in_update = self;
        g_revive = false;
        o_Update(self, edx, dt);
        if (g_revive) revive(self);
    } __finally {
        g_in_update = before;
        g_revive = before_revive;
    }
}

// Where a copy that follows its path is at the end of this step.
struct OnPath {
    double pos[3], vel[3];
    net::PathAttitude attitude;
    bool points = false;
    const net::PathAttitude* att() const { return points ? &attitude : nullptr; }
};

// The launch's target as this PC has it now.
bool read_target(const net::ObjKey& key, net::PathTarget* t) {
    if (!key.kind) return false;
    const void* const obj = world_object_of_key(key.kind, key.a, key.b, nullptr);
    float vel[3] = {};
    if (!obj || !world_object_motion(obj, t->pos, vel)) return false;
    const bool placed = key.kind == static_cast<uint8_t>(net::KeyKind::Placed);
    for (int i = 0; i < 3; ++i) t->vel[i] = placed ? 0.0 : vel[i];
    return true;
}

// Before a missile's update. True: it is a copy that follows, now one step before its place, so that the update moves it
// there and its smoke starts there.
bool step_copy(void* missile, float dt, OnPath* at) {
    Now n;
    if (!(dt > 0) || !read_now(missile, &n) || !n.active) return false;
    net::MissileCopy* const c = g_copies.shown(missile, n.id);
    if (!c) return false;
    double own[3];
    for (int i = 0; i < 3; ++i) own[i] = n.pos[i] + static_cast<double>(n.vel[i]) * dt;
    const bool before = c->path.following(), had_waited = c->path.waited() > 0;
    net::PathTarget target;
    const bool have_target = c->path.states() && read_target(c->target, &target);
    const net::MissilePath::Step s =
        c->step(g_step_now + dt, dt, own, at->pos, at->vel, have_target ? &target : nullptr);
    if (!had_waited && c->path.waited() > 0 && log_milestone(++g_waits))
        LOG("missile path: launch %u/%u (%s): the copy waits at its target for the end (%llu so far)",
            static_cast<unsigned>(c->id.peer), static_cast<unsigned>(c->id.seq), weapon_text(n.weapon).s,
            static_cast<unsigned long long>(g_waits));
    if (s == net::MissilePath::Step::LetGo) {
        const bool freed = let_go(missile, n.id);
        if (log_milestone(++g_waited_out))
            LOG("missile path: launch %u/%u (%s): waited %.1f s at its target, no end came; the copy %s%s (%llu so far)",
                static_cast<unsigned>(c->id.peer), static_cast<unsigned>(c->id.seq), weapon_text(n.weapon).s,
                net::kPathWait, freed ? "flies by itself" : "could not be let go", path_text(c->path).s,
                static_cast<unsigned long long>(g_waited_out));
    }
    if (s == net::MissilePath::Step::Lost) {
        const bool freed = let_go(missile, n.id);
        if (log_milestone(++g_silent))
            LOG("missile path: launch %u/%u (%s): no state for %.0f s; the copy %s%s (%llu so far)",
                static_cast<unsigned>(c->id.peer), static_cast<unsigned>(c->id.seq), weapon_text(n.weapon).s,
                net::kPathSilent, freed ? "flies by itself" : "could not be let go", path_text(c->path).s,
                static_cast<unsigned long long>(g_silent));
    }
    if (s != net::MissilePath::Step::Follow) return false;
    if (!before && log_milestone(++g_followed))
        LOG("missile path: launch %u/%u (%s): the copy follows the real one, from %.0f m away (%llu so far)",
            static_cast<unsigned>(c->id.peer), static_cast<unsigned>(c->id.seq), weapon_text(n.weapon).s,
            c->path.correction(), static_cast<unsigned long long>(g_followed));
    at->points = net::path_attitude(at->vel, &at->attitude);
    double from[3];
    for (int i = 0; i < 3; ++i) from[i] = at->pos[i] - at->vel[i] * dt;
    return put_on_path(missile, from, at->vel, at->att());
}

// Every missile, every step: nothing else belongs here.
void __fastcall h_Update(void* self, void* edx, float dt) {
    DetourGuard guard;
    if (guard.closing()) {
        o_Update(self, edx, dt);
        return;
    }
    OnPath at;
    const bool follows = g_copies.any() && step_copy(self, dt, &at);
    update_noted(self, edx, dt);
    if (follows) put_on_path(self, at.pos, at.vel, at.att());
}

void show_copy(const net::MissileCopy& c, const net::MissileEndMsg& m) {
    double near_pos[3], place[3];
    const bool have_near = position_of({m.near_kind, m.near_a, m.near_b}, near_pos);
    net::end_place(m, have_near ? near_pos : nullptr, place);
    float vel[3];
    net::end_vel(m, vel);
    Now was;
    const bool read = read_now(c.missile, &was);
    const int r = read ? show_at(c.missile, c.object, m.kind, place, vel) : 2;
    if (r != 0) {
        LOG("missile end: launch %u/%u: the copy could not be ended (%s)", static_cast<unsigned>(c.id.peer),
            static_cast<unsigned>(c.id.seq), r == 1 ? "it is gone" : "FAULTED");
        return;
    }
    const double off = std::hypot(was.pos[0] - place[0], was.pos[1] - place[1], was.pos[2] - place[2]);
    char waited[64] = "", at_target[64] = "";
    if (c.held_at >= 0)
        std::snprintf(waited, sizeof(waited), ", it had ended here by itself %.1f s before", sim_game_time() - c.held_at);
    if (c.path.waited() > 0)
        std::snprintf(at_target, sizeof(at_target), ", it waited %.2f s at its target", c.path.waited());
    LOG("missile end: launch %u/%u (%s) shown: %s %s, the copy was %.0f m away%s%s%s", static_cast<unsigned>(c.id.peer),
        static_cast<unsigned>(c.id.seq), weapon_text(was.weapon).s, kind_name(m.kind), near_text(m).s, off, waited,
        at_target, path_text(c.path).s);
}

// A held copy whose end will not come goes without an explosion.
void remove_copy(const net::MissileCopy& c, const char* why) {
    Now n;
    if (!read_now(c.missile, &n)) return;
    LOG("missile end: launch %u/%u: %s; the copy is given up%s", static_cast<unsigned>(c.id.peer),
        static_cast<unsigned>(c.id.seq), why, path_text(c.path).s);
    show_at(c.missile, c.object, net::kEndNothing, n.pos, n.vel);
}

void apply_end(const net::MissileEndMsg& m) {
    net::MissileCopy c;
    switch (g_copies.end(m, &c)) {
        case net::CopyEnd::Show: show_copy(c, m); break;
        case net::CopyEnd::Gone:
            if (log_milestone(++g_gone))
                LOG("missile end: launch %u/%u: no copy left to end (%llu so far)", static_cast<unsigned>(m.peer),
                    static_cast<unsigned>(m.seq), static_cast<unsigned long long>(g_gone));
            break;
        case net::CopyEnd::Early:
            if (log_milestone(++g_early))
                LOG("missile end: launch %u/%u ended before its copy is here (%llu so far)", static_cast<unsigned>(m.peer),
                    static_cast<unsigned>(m.seq), static_cast<unsigned long long>(g_early));
            break;
    }
}

// The missiles we fly, read again; one that went without the visual end is sent as ended with nothing to see.
void poll_flown() {
    g_flown.step(
        [](net::FlownMissile& f) {
            Now n;
            if (!read_now(f.missile, &n) || n.id != f.object || !n.active) return false;
            if (n.target != f.target_object) {
                f.target_object = n.target;
                f.target = key_of_id(n.target);
            }
            std::memcpy(f.pos, n.pos, sizeof(f.pos));
            std::memcpy(f.vel, n.vel, sizeof(f.vel));
            return true;
        },
        [](const net::FlownMissile& f) {
            net::host_own_end(f.id, g_flyers, g_relay);
            net::MissileEndMsg m = end_message(f.id, net::kEndNothing, f.vel);
            net::set_end_near(m, f.pos, nullptr, 0);
            log_flown(f, m, "was gone without an end", send_end(m));
        });
}

// The missiles we fly as they are now: a joined PC tells the host, the host keeps them for the pilots.
void send_flown(double now) {
    const bool host = host_world_active();
    if (!host && !client_world_active()) return;
    net::MissilePathRec recs[net::kFlownMissiles];
    size_t n = 0;
    g_flown.each([&](const net::FlownMissile& f) {
        const net::MissilePath::State s{now, {f.pos[0], f.pos[1], f.pos[2]}, {f.vel[0], f.vel[1], f.vel[2]}};
        if (host) g_relay.put(f.id, s, 0);
        else recs[n++] = net::path_rec(f.id, s, now);
    });
    net::send_paths(recs, n, now, [](const uint8_t* data, size_t len) { client_world_send(data, len, false); });
}

void relay_paths(double now) {
    if (!host_world_active()) return;
    net::MissilePathRec recs[net::kMissilePathMax];
    uint8_t buf[sizeof(net::MissilePathHead) + sizeof(recs)];
    for (int s = 0; s < net::kMaxClients; ++s) {
        const void* const avatar = world_object_of_id(host_client_jet_id(s));  // also while it is parked
        double jet[3];
        uint32_t id = kNoObject;
        bool alive = false;
        const bool have_jet = avatar && world_object_state(avatar, jet, &id, &alive);
        size_t flying = 0;
        const size_t n = g_relay.take(static_cast<uint16_t>(s + 1), now, have_jet ? jet : nullptr, recs, &flying);
        if (have_jet && flying > net::kMissilePathMax && log_milestone(++g_crowded))
            LOG("missile path: %zu missiles in flight for client %d; it gets the %zu nearest to its jet (%llu so far)",
                flying, s + 1, net::kMissilePathMax, static_cast<unsigned long long>(g_crowded));
        if (const size_t len = n ? net::encode_missile_path(net::path_ms(now), recs, n, buf, sizeof(buf)) : 0)
            host_world_send_to(s, buf, len, false);
    }
    g_relay.sent(now);
}

}  // namespace

void missile_end_reset() {
    g_epoch = sim_player_change_epoch();
    g_flyers.reset();
    g_flown.clear();
    g_copies.clear();  // only forgotten: a new flight's objects may be at their addresses
    g_relay.reset();
    g_path_tick.reset();
}

void missile_end_install(HMODULE m) {
    if (!is_expected_build(m, kMoStamp, kMoSize, "MissileObject.dll (missile end)")) return;
    const bool ok =
        mp_hook_create(L"MissileObject.dll", m, at_rva(m, kRvaVisualEnd), reinterpret_cast<void*>(&h_VisualEnd),
                       reinterpret_cast<void**>(&o_VisualEnd), "MissileObject visual end (missile ends)") &&
        mp_hook_create(L"MissileObject.dll", m, at_rva(m, kRvaUpdate), reinterpret_cast<void*>(&h_Update),
                       reinterpret_cast<void**>(&o_Update), "MissileObject update (missile ends)");
    if (ok) {
        g_base = reinterpret_cast<uintptr_t>(m);
        return;
    }
    missile_end_remove(m);  // both or neither
    LOG("missile end: copies end by themselves (hook failed)");
}

void missile_end_remove(HMODULE m) {
    for (DWORD rva : {kRvaVisualEnd, kRvaUpdate}) mp_hook_remove(L"MissileObject.dll", m, at_rva(m, rva));
    g_base = 0;
    missile_end_reset();
}

void missile_end_note(net::MissileSide side, void* missile, net::LaunchId id, const net::ObjKey& launch_target) {
    if (side == net::MissileSide::None || !missile) return;
    check_epoch();
    Now n;
    if (!read_now(missile, &n)) return;
    if (side == net::MissileSide::Fly) {
        poll_flown();  // the game may have given this address away since the last step
        net::FlownMissile f;
        f.id = id;
        f.missile = missile;
        f.object = n.id;
        f.weapon = n.weapon;
        f.launch_target = launch_target;
        f.target_object = n.target;
        f.target = key_of_id(n.target);
        std::memcpy(f.pos, n.pos, sizeof(f.pos));
        std::memcpy(f.vel, n.vel, sizeof(f.vel));
        g_flown.add(f);
        return;
    }
    if (!g_base) return;  // without the hooks a copy ends by itself, as before
    net::MissileCopy copy{id, missile, n.id};
    copy.target = launch_target;
    net::MissileEndMsg early{};
    if (g_copies.add(copy, &early)) show_copy(copy, early);
}

void missile_end_note_flyer(net::LaunchId id, uint16_t flyer) {
    check_epoch();
    g_flyers.note(id, flyer);
}

bool missile_end_host_take(const uint8_t* data, size_t len, int slot) {
    net::MissileEndMsg m;
    if (net::decode(data, len, m) != net::Status::Ok) return false;
    check_epoch();
    const net::EndVerdict v = g_flyers.take({m.peer, m.seq}, static_cast<uint16_t>(slot + 1));
    if (v != net::EndVerdict::Ok) {
        if (log_milestone(++g_refused))
            LOG("missile end: client %d's end of launch %u/%u refused: %s (%llu so far)", slot + 1,
                static_cast<unsigned>(m.peer), static_cast<unsigned>(m.seq), net::end_verdict_name(v),
                static_cast<unsigned long long>(g_refused));
        return false;
    }
    g_relay.drop({m.peer, m.seq});
    apply_end(m);
    return true;
}

void missile_end_client_apply(const uint8_t* data, size_t len) {
    net::MissileEndMsg m;
    if (net::decode(data, len, m) != net::Status::Ok) return;
    check_epoch();
    apply_end(m);
}

void missile_path_host_take(const uint8_t* data, size_t len, int slot) {
    net::MissilePathHead h;
    const net::MissilePathRec* r = nullptr;
    if (net::decode_missile_path(data, len, h, &r) != net::Status::Ok) return;
    check_epoch();
    const double now = net_host_now();
    net::host_take_paths(
        h, r, static_cast<uint16_t>(slot + 1), now, g_flyers, g_copies, g_relay,
        [slot](net::LaunchId id, net::EndVerdict v) {
            if (v == net::EndVerdict::Repeated || !log_milestone(++g_path_refused)) return;  // a late one after the end is normal
            LOG("missile path: client %d's state of launch %u/%u refused: %s (%llu so far)", slot + 1,
                static_cast<unsigned>(id.peer), static_cast<unsigned>(id.seq), net::end_verdict_name(v),
                static_cast<unsigned long long>(g_path_refused));
        });
}

void missile_path_client_apply(const uint8_t* data, size_t len) {
    net::MissilePathHead h;
    const net::MissilePathRec* r = nullptr;
    if (net::decode_missile_path(data, len, h, &r) != net::Status::Ok) return;
    check_epoch();
    const double now = net_host_now();
    for (size_t i = 0; i < h.count; ++i)
        g_copies.path({r[i].peer, r[i].seq}, net::path_state(r[i], h.host_ms, now), now);
}

void missile_end_peer_left(int peer) {
    g_flyers.forget_flyer(static_cast<uint16_t>(peer));
    g_copies.forget_peer(static_cast<uint16_t>(peer));
}

void missile_end_destroyed(const void* missile) {
    Now n;
    if (read_now(missile, &n)) g_copies.drop(missile, n.id);
}

bool missile_end_ignores_hit(const void* cruise_object) {
    const void* missile = nullptr;
    __try {
        std::memcpy(&missile, static_cast<const BYTE*>(cruise_object) + kCruiseMissile, sizeof(missile));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    Now n;
    if (!missile || !read_now(missile, &n)) return false;
    check_epoch();
    if (!g_copies.ignores_hit(missile, n.id)) return false;
    if (log_milestone(++g_hits))
        LOG("missile end: a copy (%s) was hit here; it flies on until the real one ends (%llu so far)",
            weapon_text(n.weapon).s, static_cast<unsigned long long>(g_hits));
    return true;
}

void missile_end_tick(double now) {
    check_epoch();
    poll_flown();
    g_copies.expire(now, [](const net::MissileCopy& c) { remove_copy(c, "no end came in time"); });
    g_step_now = net_host_now();
    if (g_path_tick.due(g_step_now)) send_flown(g_step_now);
    relay_paths(g_step_now);
}

void missile_end_session_over() {
    g_copies.give_up([](const net::MissileCopy& c) { remove_copy(c, "the session is over"); },
                     [](const net::MissileCopy& c) {
                         const bool freed = let_go(c.missile, c.object);
                         LOG("missile path: launch %u/%u: the session is over; the copy %s%s", static_cast<unsigned>(c.id.peer),
                             static_cast<unsigned>(c.id.seq), freed ? "flies by itself" : "was gone", path_text(c.path).s);
                     });
}

}  // namespace LazyWorks::SF2Patch::hooks
