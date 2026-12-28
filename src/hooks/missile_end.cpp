// The end of a guided missile across PCs. The PC that flies the real one (weapon_net.cpp says which) sends where it
// ended. Every other PC keeps its copy from ending by itself and ends it there through the game's own remote interface,
// which shows the explosion and does no damage.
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
#include "net/missile_path.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kMoStamp = 0x51d220d1, kMoSize = 0x46000;
// MissileObject: the visual end (one event argument), the update of one missile (dt), the remote interface's vtable and
// its slot 1 (an event from the network), the REMOTEOBJECT mask.
constexpr DWORD kRvaVisualEnd = 0x3c90, kRvaUpdate = 0x9180, kRvaRemoteVtable = 0x2f5c4, kRvaRemoteEvent = 0xafa0,
                kRvaRemoteMask = 0x40800;
constexpr size_t kObjActive = 0x04, kObjId = 0x08, kMisFlags = 0x0c, kMisPos = 0x20, kMisWvel = 0x38,
                 kMisRemote = 0x144, kMisWeaponId = 0x160, kMisTarget = 0x198;
constexpr size_t kEvKind = 0x00, kEvPos = 0x08, kEvVel = 0x20, kEvObject = 0x2c, kEventSize = 0x30;
constexpr int kEventVisualEnd = 0xb;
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
uint64_t g_held = 0, g_gone = 0, g_refused = 0, g_early = 0;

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

// Active and REMOTEOBJECT: from then on the game only moves the missile straight on and never ends it.
bool revive(void* missile) {
    if (!g_base) return false;
    __try {
        BYTE* m = static_cast<BYTE*>(missile);
        const int one = 1;
        uint32_t mask = 0, flags = 0;
        std::memcpy(&mask, reinterpret_cast<const void*>(g_base + kRvaRemoteMask), 4);
        std::memcpy(&flags, m + kMisFlags, 4);
        flags |= mask;
        std::memcpy(m + kMisFlags, &flags, 4);
        std::memcpy(m + kObjActive, &one, 4);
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

// Every missile, every step: nothing else belongs here.
void __fastcall h_Update(void* self, void* edx, float dt) {
    DetourGuard guard;
    if (guard.closing())
        o_Update(self, edx, dt);
    else
        update_noted(self, edx, dt);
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
    char waited[64] = "";
    if (c.held_at >= 0)
        std::snprintf(waited, sizeof(waited), ", it had ended here by itself %.1f s before", sim_game_time() - c.held_at);
    LOG("missile end: launch %u/%u (%s) shown: %s %s, the copy was %.0f m away%s", static_cast<unsigned>(c.id.peer),
        static_cast<unsigned>(c.id.seq), weapon_text(was.weapon).s, kind_name(m.kind), near_text(m).s, off, waited);
}

// A held copy whose end will not come goes without an explosion.
void remove_copy(const net::MissileCopy& c, const char* why) {
    Now n;
    if (!read_now(c.missile, &n)) return;
    LOG("missile end: launch %u/%u: %s; the copy is given up", static_cast<unsigned>(c.id.peer),
        static_cast<unsigned>(c.id.seq), why);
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
            net::MissileEndMsg m = end_message(f.id, net::kEndNothing, f.vel);
            net::set_end_near(m, f.pos, nullptr, 0);
            log_flown(f, m, "was gone without an end", send_end(m));
        });
}

}  // namespace

void missile_end_reset() {
    g_epoch = sim_player_change_epoch();
    g_flyers.reset();
    g_flown.clear();
    g_copies.clear();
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

void missile_end_note(net::MissileSide side, void* missile, uint16_t peer, uint16_t seq,
                      const net::ObjKey& launch_target) {
    if (side == net::MissileSide::None || !missile) return;
    check_epoch();
    Now n;
    if (!read_now(missile, &n)) return;
    const net::LaunchId id{peer, seq};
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
    const net::MissileCopy copy{id, missile, n.id};
    net::MissileEndMsg early{};
    if (g_copies.add(copy, &early)) show_copy(copy, early);
}

void missile_end_note_flyer(uint16_t peer, uint16_t seq, uint16_t flyer) {
    check_epoch();
    g_flyers.note({peer, seq}, flyer);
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
    apply_end(m);
    return true;
}

void missile_end_client_apply(const uint8_t* data, size_t len) {
    net::MissileEndMsg m;
    if (net::decode(data, len, m) != net::Status::Ok) return;
    check_epoch();
    apply_end(m);
}

void missile_end_peer_left(int peer) {
    g_flyers.forget_flyer(static_cast<uint16_t>(peer));
    g_copies.forget_peer(static_cast<uint16_t>(peer));
}

void missile_end_destroyed(const void* missile) {
    Now n;
    if (read_now(missile, &n)) g_copies.drop(missile, n.id);
}

void missile_end_tick(double now) {
    check_epoch();
    poll_flown();
    g_copies.expire(now, [](const net::MissileCopy& c) { remove_copy(c, "no end came for over 30 s"); });
}

void missile_end_session_over() {
    g_copies.give_up([](const net::MissileCopy& c) { remove_copy(c, "the session is over"); });
}

}  // namespace LazyWorks::SF2Patch::hooks
