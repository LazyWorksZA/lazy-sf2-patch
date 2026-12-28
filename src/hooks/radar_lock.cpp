// The radars of the AI: the host reads the mode and target of each, a joined PC sets them on its copies, so that the
// game's own warning receiver shows them. Fixed RVAs, July 2013 build only. See lazy-sf2-recon.
#include <windows.h>

#include <cstdint>
#include <iterator>
#include <unordered_set>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/radar_follow.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr size_t kObjDetect = 0x24;  // the detect interface, inside every class below
constexpr size_t kGetMode = 10, kGetTarget = 11, kSetMode = 20, kSetTarget = 21;
constexpr uint32_t kNoTarget = 0xffffffffu;

struct RadarClass {
    const wchar_t* module;
    const char* label;
    DWORD stamp, size, vtable, get_mode, get_target, set_mode, set_target;
    bool aircraft;
};
constexpr DWORD kGoStamp = 0x51d220a7, kGoSize = 0x54000, kGmStamp = 0x51d220a2, kGmSize = 0x47000;
constexpr DWORD kNvStamp = 0x51d220cd, kNvSize = 0x4a000;
constexpr RadarClass kClasses[] = {
    {L"AircraftObject.dll", "AircraftObject.dll", jet::kAoStamp, jet::kAoSize, 0x94374, 0x40bd0, 0x40bf0, 0x40ca0, 0x40cd0, true},
    {L"GroundObject.dll", "GroundObject.dll", kGoStamp, kGoSize, 0x3d704, 0x18a90, 0x18ab0, 0x18b80, 0x18bb0, false},
    {L"GroundObject.dll", "GroundObject.dll", kGoStamp, kGoSize, 0x3f504, 0x18a90, 0x18ab0, 0x18b80, 0x18bb0, false},
    {L"GroundMobileObject.dll", "GroundMobileObject.dll", kGmStamp, kGmSize, 0x345cc, 0x11130, 0x11150, 0x11220, 0x11250, false},
    {L"GroundMobileObject.dll", "GroundMobileObject.dll", kGmStamp, kGmSize, 0x3623c, 0x11130, 0x11150, 0x11220, 0x11250, false},
    {L"NavalObject.dll", "NavalObject.dll", kNvStamp, kNvSize, 0x3741c, 0x1a870, 0x1a890, 0x1a960, 0x1a990, false},
    {L"NavalObject.dll", "NavalObject.dll", kNvStamp, kNvSize, 0x39424, 0x1a870, 0x1a890, 0x1a960, 0x1a990, false},
};
constexpr size_t kClassCount = std::size(kClasses);

// The bases of the class modules that are the build we know, else 0. The stamp is checked once per loaded image.
struct Bases {
    uintptr_t base[kClassCount];
};
Bases class_bases() {
    static HMODULE seen[kClassCount] = {};
    static uintptr_t checked[kClassCount] = {};
    Bases b{};
    for (size_t i = 0; i < kClassCount; ++i) {
        const RadarClass& c = kClasses[i];
        HMODULE m = GetModuleHandleW(c.module);
        if (m != seen[i]) {
            seen[i] = m;
            checked[i] = m && is_expected_build(m, c.stamp, c.size, c.label) ? reinterpret_cast<uintptr_t>(m) : 0;
        }
        b.base[i] = checked[i];
    }
    return b;
}

// The class whose detect vtable the object has, else null. SEH only.
const RadarClass* class_of(const Bases& b, const BYTE* obj, uintptr_t* base) {
    __try {
        const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(obj + kObjDetect);
        for (size_t i = 0; i < kClassCount; ++i)
            if (b.base[i] && vt == b.base[i] + kClasses[i].vtable) {
                *base = b.base[i];
                return &kClasses[i];
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

uint64_t g_skipped = 0;
void note_skipped(const char* what) {
    if (log_milestone(++g_skipped))
        LOG("radar state: a radar was left out, %s (%llu so far)", what, static_cast<unsigned long long>(g_skipped));
}

// False: not a class we know, a slot that is not the one we read, or a fault. SEH only inside.
bool read_radar_seh(const Bases& b, BYTE* obj, int* mode, uint32_t* target, bool* aircraft) {
    uintptr_t base = 0;
    const RadarClass* c = class_of(b, obj, &base);
    if (!c) return false;
    __try {
        BYTE* iface = obj + kObjDetect;
        void** vt = *reinterpret_cast<void***>(iface);
        if (reinterpret_cast<uintptr_t>(vt[kGetMode]) != base + c->get_mode ||
            reinterpret_cast<uintptr_t>(vt[kGetTarget]) != base + c->get_target)
            return false;
        *mode = reinterpret_cast<int(__fastcall*)(void*, void*)>(vt[kGetMode])(iface, nullptr);
        *target = reinterpret_cast<uint32_t(__fastcall*)(void*, void*)>(vt[kGetTarget])(iface, nullptr);
        *aircraft = c->aircraft;
        return *mode >= 0 && *mode <= 4;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The mode first: setting it can clear the target. The aircraft's target setter takes no "none" (it looks the id up),
// so without a target only its mode setter is used, which drops the old one on the way through 0.
bool set_radar_seh(const Bases& b, BYTE* obj, int mode, uint32_t target) {
    uintptr_t base = 0;
    const RadarClass* c = class_of(b, obj, &base);
    if (!c) return false;
    __try {
        BYTE* iface = obj + kObjDetect;
        void** vt = *reinterpret_cast<void***>(iface);
        if (reinterpret_cast<uintptr_t>(vt[kSetMode]) != base + c->set_mode ||
            reinterpret_cast<uintptr_t>(vt[kSetTarget]) != base + c->set_target)
            return false;
        const auto set_mode = reinterpret_cast<void(__fastcall*)(void*, void*, int)>(vt[kSetMode]);
        const bool none = c->aircraft && target == kNoTarget;
        if (none && mode >= 2) set_mode(iface, nullptr, 0);
        set_mode(iface, nullptr, mode);
        if (!none) reinterpret_cast<void(__fastcall*)(void*, void*, uint32_t)>(vt[kSetTarget])(iface, nullptr, target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- host ----

net::RadarWatch g_watch;
uint64_t g_locks_sent = 0;

/// <summary>The state to send for a radar; off when it is destroyed or asleep. False when it cannot be read.</summary>
bool host_state(const Bases& b, const WorldAwake& awake, void* obj, net::RadarState* out) {
    int mode = 0;
    uint32_t target = kNoTarget, id = 0;
    bool aircraft = false, alive = false;
    double pos[3];
    if (!read_radar_seh(b, static_cast<BYTE*>(obj), &mode, &target, &aircraft)) {
        note_skipped("its class is not one we know");
        return false;
    }
    *out = {};
    if (mode == 0 || !world_object_state(obj, pos, &id, &alive) || !alive || !world_object_awake(awake, obj, aircraft))
        return true;
    out->mode = static_cast<uint8_t>(mode);
    if (target != kNoTarget && !world_key_of_object(target, &out->target.kind, &out->target.a, &out->target.b))
        out->target = {};
    return true;
}

bool send_radar_states(int slot, const net::RadarStateRec* r, size_t n, uint8_t flags) {
    uint8_t buf[sizeof(net::RadarStatesHead) + net::kRadarStatesMax * sizeof(net::RadarStateRec)];
    const size_t len = net::encode_radar_states(r, n, flags, buf, sizeof(buf));
    if (!len || !(slot < 0 ? host_world_send_all(buf, len) : host_world_send_to(slot, buf, len, true))) return false;
    for (size_t i = 0; i < n; ++i)
        if (r[i].mode >= 2 && r[i].target_kind && log_milestone(++g_locks_sent))
            LOG("radar state: host sends %c %03u.%02u mode %u at %c %03u.%02u (%llu locks so far)",
                net::key_letter(r[i].radar_kind), static_cast<unsigned>(r[i].radar_a), static_cast<unsigned>(r[i].radar_b),
                static_cast<unsigned>(r[i].mode), net::key_letter(r[i].target_kind), static_cast<unsigned>(r[i].target_a),
                static_cast<unsigned>(r[i].target_b), static_cast<unsigned long long>(g_locks_sent));
    return true;
}

constexpr auto kBroadcast = [](const net::RadarStateRec* r, size_t n, uint8_t flags) {
    return send_radar_states(-1, r, n, flags);
};

struct HostWalk {
    Bases bases;
    WorldAwake awake;
    void (*visit)(void* ctx, const net::ObjKey&, const net::RadarState&);
    void* ctx;
};

void host_object(uint8_t kind, uint16_t a, uint16_t b, void* obj, void* ctx) {
    const HostWalk& w = *static_cast<const HostWalk*>(ctx);
    net::RadarState s;
    // A radar that is off is left out: the watch sends one that is no longer visited as off.
    if (host_state(w.bases, w.awake, obj, &s) && s.mode != 0) w.visit(w.ctx, {kind, a, b}, s);
}

// ---- joined PC ----

net::HeldRadars g_held;
bool g_all_off = false;  // a full list: every AI radar is switched off before the held ones are set
double g_next_set = 0;
std::unordered_set<uint64_t> g_logged_locks;

enum class SetRadar { Set, NotThere, Refused };

// Our own jet, read once per pass.
struct Own {
    const void* sim;
    const void* obj;
    uint32_t id;
};
Own own_jet() { return {sim_player_object(), world_player_object(), world_player_id()}; }

SetRadar set_copy(const Bases& b, const Own& own, const net::ObjKey& radar, const net::RadarState& s) {
    void* const obj = world_object_of_key(radar.kind, radar.a, radar.b, nullptr);
    uint32_t tid = kNoTarget;
    if (s.target.kind && !world_object_of_key(s.target.kind, s.target.a, s.target.b, &tid)) tid = kNoTarget;
    SetRadar result = SetRadar::NotThere;
    if (obj) {
        // Never a player's jet: theirs come with their own state, and ours is ours.
        const bool players = obj == own.sim || obj == own.obj || client_drives_object(obj);
        // Held at 4 while our live missile of this radar is on the target: the host's harmless one ends on its own,
        // and the host then sends 3.
        const int mode = net::guiding_radar_mode(s.mode, radar_missile_guides(obj, tid));
        result = !players && set_radar_seh(b, static_cast<BYTE*>(obj), mode, tid) ? SetRadar::Set : SetRadar::Refused;
        if (result == SetRadar::Refused) note_skipped(players ? "it is a player's jet" : "its class is not one we know");
    }
    // At most one line per radar and result, so that "not there yet" is followed by "set".
    if (s.mode >= 2 && tid != kNoTarget && tid == own.id &&
        g_logged_locks.insert(net::radar_id(radar) << 2 | static_cast<uint64_t>(result)).second)
        LOG("radar state: %c %03u.%02u mode %u at %c %03u.%02u: %s", net::key_letter(radar.kind),
            static_cast<unsigned>(radar.a), static_cast<unsigned>(radar.b), static_cast<unsigned>(s.mode),
            net::key_letter(s.target.kind), static_cast<unsigned>(s.target.a), static_cast<unsigned>(s.target.b),
            result == SetRadar::Set ? "set" : result == SetRadar::NotThere ? "not there yet" : "REFUSED");
    return result;
}

struct SwitchOff {
    const Bases* bases;
    unsigned were_on;
};

void switch_off(uint8_t, uint16_t, uint16_t, void* obj, void* ctx) {
    SwitchOff& w = *static_cast<SwitchOff*>(ctx);
    int mode = 0;
    uint32_t target = kNoTarget;
    bool aircraft = false;
    const bool on = read_radar_seh(*w.bases, static_cast<BYTE*>(obj), &mode, &target, &aircraft) && mode != 0;
    if (set_radar_seh(*w.bases, static_cast<BYTE*>(obj), 0, kNoTarget) && on) ++w.were_on;
}

/// <returns>How many of the radars were on.</returns>
unsigned switch_all_off(const Bases& b) {
    SwitchOff w{&b, 0};
    world_for_each_object(switch_off, &w);  // both leave out the players' jets
    world_for_each_base_object(switch_off, &w);
    return w.were_on;
}

// What a full list asked for, once the world is remote.
void switch_off_for_list(const Bases& b) {
    if (!g_all_off) return;
    g_all_off = false;
    LOG("radar state: full list from the host: %u AI radars switched off", switch_all_off(b));
}

}  // namespace

bool world_radar_state(const void* obj, int* mode, uint32_t* target) {
    bool aircraft = false;
    return obj && read_radar_seh(class_bases(), static_cast<BYTE*>(const_cast<void*>(obj)), mode, target, &aircraft);
}

void radar_states_host_tick(double now) {
    if (!host_world_active()) {  // nobody to tell: the next joiner starts from nothing
        g_watch.reset();
        return;
    }
    g_watch.step(
        now,
        [](auto visit) {
            HostWalk w{class_bases(), {}, nullptr, &visit};
            if (!world_read_awake(&w.awake)) return;
            w.visit = [](void* ctx, const net::ObjKey& k, const net::RadarState& s) {
                (*static_cast<decltype(visit)*>(ctx))(k, s);
            };
            world_for_each_object(host_object, &w);
            world_for_each_base_object(host_object, &w);
        },
        kBroadcast);
}

void radar_states_before_launch(const net::ObjKey& radar) {
    if (!host_world_active()) return;
    void* const obj = world_object_of_key(radar.kind, radar.a, radar.b, nullptr);
    WorldAwake awake;
    net::RadarState s;
    if (!obj || host_drives_object(obj) || obj == sim_player_object() || !world_read_awake(&awake) ||
        !host_state(class_bases(), awake, obj, &s))
        return;
    g_watch.before_launch(radar, s, kBroadcast);
}

void radar_states_send_to(int slot) {
    g_watch.full_list([slot](const net::RadarStateRec* r, size_t n, uint8_t flags) {
        return send_radar_states(slot, r, n, flags);
    });
}

void radar_states_apply(const uint8_t* data, size_t len) {
    net::RadarStatesHead head;
    const net::RadarStateRec* recs = nullptr;
    if (net::decode_radar_states(data, len, head, &recs) != net::Status::Ok) return;
    if (g_held.apply(head.flags, recs, head.count)) g_all_off = true;
    if (!world_remote_on()) return;  // the local AI still runs them: held until it does not
    const Bases bases = class_bases();
    switch_off_for_list(bases);
    const Own own = own_jet();
    for (size_t i = 0; i < head.count; ++i) {
        const net::KeyedRadarState k = net::radar_of(recs[i]);
        set_copy(bases, own, k.radar, k.state);
    }
}

void radar_states_client_tick(double now) {
    if (!world_remote_on()) return;
    if (now < g_next_set && g_next_set - now <= 1.0) return;
    g_next_set = now + 1.0;
    const Bases bases = class_bases();
    switch_off_for_list(bases);
    const Own own = own_jet();
    g_held.each([&](const net::ObjKey& radar, const net::RadarState& s) { set_copy(bases, own, radar, s); });
}

void radar_states_hand_back() {
    // Every AI radar, not only the held ones: the list may be gone already (a session that ended, then a retry).
    LOG("radar state: the world is ours again: %u AI radars switched off", switch_all_off(class_bases()));
    g_held.clear();
    g_all_off = false;
}

void radar_states_reset() {
    g_watch.reset();
    g_held.clear();
    g_all_off = false;
    g_next_set = 0;
    g_logged_locks.clear();
    g_locks_sent = g_skipped = 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
