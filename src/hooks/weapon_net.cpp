// Weapon launches across PCs (Phase 5 T4). The player's own releases (MissileObject Release, through the weapon
// tracker's hook) go out as WeaponLaunch; every other PC replays them on the shooter's avatar. A guided missile does
// damage only on the PC that owns its target: our own jet (the avatar's own fire path launches it live), or on the
// host an object the host owns (spawned here and made live, the avatar credited; also an anti-radiation missile without a
// target, which finds one of the host's ground objects by itself); everywhere else the copy is
// visual-only. Bombs and rockets are visual-only copies; their hits come from the shooter's claims (hit_claims.cpp).
// An unguided store starts from the launch message stepped by its age (launch_state_logic.h). The host also sends its
// AI's launches. A guided AI missile aimed at a joined pilot's jet is live on that pilot's PC, and the host's own then
// does no damage; every other AI copy is visual-only. A guided missile at the jet of a parked pilot (paused) stays with
// the host, and that pilot does not get the launch (net/launch_decision.h).
// A guided missile has one real one, on one PC, which says where it ended; every other PC's copy ends there
// (missile_end.cpp). A joined pilot's own missile that another PC flies does no damage here.
// Game thread only. Fixed RVAs, July 2013 build only. See lazy-sf2-recon: network-recon §9.2, §9.4 and §11.7.
#include <windows.h>
#include <cwctype>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>

#include "hooks/blast_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/launch_queue_logic.h"
#include "hooks/launch_state_logic.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/ai_launch_logic.h"
#include "net/launch_decision.h"
#include "net/radar_follow.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kMoStamp = 0x51d220d1, kMoSize = 0x46000;
// MissileObject: the weapon data manager (count +0x08, records +0x14; a record starts with its UTF-16 name, the
// seeker's GuidanceType short at +0x398), the REMOTEOBJECT mask, the link interface (+0x14: slot 2 Release, slot 3
// SetShooter) and the guidance interface (+0x148: slot 0 SetTarget).
constexpr DWORD kRvaWeaponDb = 0x3e16c, kRvaMoRemoteMask = 0x40800, kRvaLinkVtable = 0x2f624;
constexpr DWORD kRvaWeaponEffectiveness = 0x40574;  // int, read from [GameplayOptions] when the DLL loads
constexpr DWORD kRvaRelease = 0x50e0, kRvaSetShooter = 0xa220, kRvaSetTarget = 0x53e0;
constexpr size_t kDbCount = 0x08, kDbRecords = 0x14, kRecDataType = 0x298, kRecGuidance = 0x398;
constexpr size_t kRecWarheadType = 0x380, kRecBomblets = 0x390;  // the warhead record's +0x00 and +0x10
constexpr size_t kMisFlags = 0x0c, kMisLink = 0x14, kMisPos = 0x20, kMisWvel = 0x38, kMisBvel = 0xa0, kMisAng = 0xe8;
constexpr size_t kMisMatrix = 0xc4;  // float[9], the orientation the angles stand for
constexpr size_t kMisShooter = 0x100, kMisData = 0x14c, kMisSeeker = 0x154, kMisGuidance = 0x148,
                 kMisGuideFlags = 0x178, kMisTarget = 0x198, kMisNoDamage = 0x1ac;
// AircraftObject: the OBJ service and the MissileObject class and group ids (globals), the remote interface (+0x28,
// vtable +0x94344, slot 1 = receive an event: 2 fires one store from a station), the station class.
constexpr DWORD kRvaObjService = 0xb7b88, kRvaMissileClass = 0xa7700, kRvaMissileGroup = 0xa7704;
constexpr DWORD kRvaRemoteVtable = 0x94344, kRvaRemoteEvent = 0x4cdb0, kRvaStationVtable = 0x94cdc;
constexpr size_t kObjId = 0x08, kObjRemote = 0x28;
constexpr size_t kCreateSlot = 0x30 / 4, kByIdSlot = 0x3c / 4;
constexpr size_t kDescSize = 0xc8;
constexpr double kPendingSeconds = 3.0;  // a native fire's release is expected within this (game time)

uintptr_t checked_base(const wchar_t* name, DWORD stamp, DWORD size, HMODULE* seen, uintptr_t* base) {
    HMODULE m = GetModuleHandleW(name);
    if (m != *seen) {
        *seen = m;
        *base = m && is_expected_build(m, stamp, size, "weapon launches") ? reinterpret_cast<uintptr_t>(m) : 0;
    }
    return *base;
}
uintptr_t mo_base() {
    static HMODULE seen = nullptr;
    static uintptr_t base = 0;
    return checked_base(L"MissileObject.dll", kMoStamp, kMoSize, &seen, &base);
}
uintptr_t ao_base() {
    static HMODULE seen = nullptr;
    static uintptr_t base = 0;
    return checked_base(L"AircraftObject.dll", jet::kAoStamp, jet::kAoSize, &seen, &base);
}

// The weapon data record of an id, or null. SEH only.
const BYTE* weapon_record(uintptr_t mo, uint32_t id) {
    const BYTE* db = reinterpret_cast<const BYTE*>(mo + kRvaWeaponDb);
    int32_t n = 0;
    std::memcpy(&n, db + kDbCount, 4);
    const BYTE* const* recs = *reinterpret_cast<const BYTE* const* const*>(db + kDbRecords);
    if (!recs || n <= 0 || id >= static_cast<uint32_t>(n) || n > 4096) return nullptr;
    return recs[id];
}

bool weapon_record_exists(uint32_t id) {
    const uintptr_t mo = mo_base();
    if (!mo) return false;
    __try {
        return weapon_record(mo, id) != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A field of the weapon's data record; 0 if there is no such weapon.
template <class Field>
Field record_field(uint32_t id, size_t offset) {
    const uintptr_t mo = mo_base();
    if (!mo) return 0;
    __try {
        const BYTE* r = weapon_record(mo, id);
        if (!r) return 0;
        Field v = 0;
        std::memcpy(&v, r + offset, sizeof(v));
        return v;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The weapon's GuidanceType; 0 = none.
int guidance_type(uint32_t id) { return record_field<int16_t>(id, kRecGuidance); }

// The weapon's WeaponDataType; 0 is a bomb's.
int data_type_of(uint32_t id) { return record_field<int32_t>(id, kRecDataType); }

}  // namespace

int weapon_id_by_name(const char* name) {
    const uintptr_t mo = mo_base();
    if (!mo || !name || !name[0]) return -1;
    __try {
        const BYTE* db = reinterpret_cast<const BYTE*>(mo + kRvaWeaponDb);
        int32_t n = 0;
        std::memcpy(&n, db + kDbCount, 4);
        const BYTE* const* recs = *reinterpret_cast<const BYTE* const* const*>(db + kDbRecords);
        if (!recs || n <= 0 || n > 4096) return -1;
        for (int32_t i = 0; i < n; ++i) {
            const wchar_t* w = reinterpret_cast<const wchar_t*>(recs[i]);
            if (!w) continue;
            size_t k = 0;
            // Without regard to case: PCs spell one weapon with other capitals (MK82, Mk82).
            while (name[k] && towupper(w[k]) == towupper(static_cast<wchar_t>(static_cast<unsigned char>(name[k])))) ++k;
            if (!name[k] && !w[k]) return i;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return -1;
}

namespace {

int16_t ang_to_wire(float a) {
    if (!std::isfinite(a)) return 0;
    const double turns = std::remainder(static_cast<double>(a), 2.0 * 3.14159265358979323846) / (2.0 * 3.14159265358979323846);
    long v = std::lround(turns * 65536.0);
    if (v > 32767) v -= 65536;
    if (v < -32768) v += 65536;
    return static_cast<int16_t>(v);
}
int16_t vel_to_wire(float v) {
    if (!std::isfinite(v)) return 0;
    const double q = std::round(static_cast<double>(v) * 20.0);
    return static_cast<int16_t>(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
}
int32_t pos_to_wire(double p) {
    if (!std::isfinite(p)) return 0;
    const double q = std::round(p * 100.0);
    return static_cast<int32_t>(q > 2147483647.0 ? 2147483647.0 : q < -2147483648.0 ? -2147483648.0 : q);
}

struct Released {
    uint32_t shooter_id = 0xffffffffu, target_id = 0xffffffffu, weapon_id = 0xffffffffu;
    bool guided = false;
    double pos[3] = {};
    float ang[3] = {}, bvel[3] = {}, wvel[3] = {};
    char name[24] = {};
};
bool read_released(const BYTE* m, Released* r) {
    __try {
        const BYTE* shooter = *reinterpret_cast<const BYTE* const*>(m + kMisShooter);
        const BYTE* data = *reinterpret_cast<const BYTE* const*>(m + kMisData);
        if (!shooter || !data) return false;
        std::memcpy(&r->shooter_id, shooter + kObjId, 4);
        std::memcpy(&r->target_id, m + kMisTarget, 4);
        const int16_t* seeker = *reinterpret_cast<const int16_t* const*>(m + kMisSeeker);
        r->guided = seeker && *seeker != 0;
        std::memcpy(r->pos, m + kMisPos, sizeof(r->pos));
        std::memcpy(r->ang, m + kMisAng, sizeof(r->ang));
        std::memcpy(r->bvel, m + kMisBvel, sizeof(r->bvel));
        std::memcpy(r->wvel, m + kMisWvel, sizeof(r->wvel));
        const wchar_t* w = reinterpret_cast<const wchar_t*>(data);
        size_t k = 0;
        for (; k + 1 < sizeof(r->name) && w[k]; ++k) r->name[k] = (w[k] >= 0x20 && w[k] < 0x7f) ? static_cast<char>(w[k]) : '?';
        r->name[k] = '\0';
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool set_int(BYTE* p, int32_t v) {
    __try {
        std::memcpy(p, &v, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The missile's interface slot, if it is the function we read. SEH only.
void* missile_fn(BYTE* iface, size_t slot, uintptr_t mo, DWORD rva) {
    void** vt = *reinterpret_cast<void***>(iface);
    if (!vt) return nullptr;
    return reinterpret_cast<uintptr_t>(vt[slot]) == mo + rva ? vt[slot] : nullptr;
}

// Guidance slot 0 on a missile. 0 done, 1 refused, 2 faulted.
int set_target(BYTE* m, uint32_t target, uintptr_t mo) {
    __try {
        BYTE* g = m + kMisGuidance;
        void* f = missile_fn(g, 0, mo, kRvaSetTarget);
        if (!f) return 1;
        reinterpret_cast<void(__fastcall*)(void*, void*, uint32_t)>(f)(g, nullptr, target);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

// Launches the avatar's own fire path is about to make (native fire). At the release an unguided store gets the state
// from its message; a guided one our target again, since the game's reliability roll may have dropped it.
PendingLaunches g_pending;
uint64_t g_corrected = 0;
bool g_in_spawn = false;  // our own spawn's Release: not a native fire, not ours to send
uint16_t g_launch_seq = 0;
uint64_t g_sent = 0, g_send_fail = 0, g_replayed = 0, g_unknown = 0, g_pending_full = 0, g_queue_full = 0;
LaunchQueue g_queue;
uint32_t g_queue_epoch = 0;

// A new flight: nothing queued belongs to it.
void queue_check_epoch() {
    if (g_queue_epoch == sim_player_epoch()) return;
    g_queue_epoch = sim_player_epoch();
    g_queue.clear();
    g_pending.clear();
}

// The avatar's remote fire request is still waiting for its station update; a fault counts as clear.
bool fire_requested(const void* avatar) {
    __try {
        uint32_t v = 0;
        std::memcpy(&v, static_cast<const BYTE*>(avatar) + jet::kRemoteFire, 4);
        return (v & 1) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The avatar's station system for a station id, or null. SEH only.
BYTE* station_of(BYTE* obj, int station, uintptr_t ao) {
    int32_t ncomp = 0;
    std::memcpy(&ncomp, obj + jet::kComponents + jet::kListCount, 4);
    BYTE* const* comps = *reinterpret_cast<BYTE* const* const*>(obj + jet::kComponents + jet::kListArray);
    for (int i = 0; comps && i < ncomp && i < 64; ++i) {
        BYTE* c = comps[i];
        if (!c) continue;
        int32_t nsys = 0;
        std::memcpy(&nsys, c + jet::kCompSystems + jet::kListCount, 4);
        BYTE* const* sys = *reinterpret_cast<BYTE* const* const*>(c + jet::kCompSystems + jet::kListArray);
        for (int j = 0; sys && j < nsys && j < 64; ++j) {
            BYTE* s = sys[j];
            if (!s || *reinterpret_cast<uintptr_t*>(s) != ao + kRvaStationVtable) continue;
            const BYTE* data = *reinterpret_cast<const BYTE* const*>(s + jet::kStaData);
            if (jet::station_id(data) == station) return s;
        }
    }
    return nullptr;
}

// The avatar fires one store from a station through its own remote event 2, with the station's target set first.
// 0 done, 1 refused (no such station, empty, another weapon, an unexpected interface), 2 faulted.
int native_fire(BYTE* avatar, int station, uint32_t weapon, uint32_t target, uintptr_t ao) {
    if (station < 0 || station >= static_cast<int>(jet::kLoadoutStations)) return 1;
    __try {
        const BYTE* e = avatar + jet::kLoadout + jet::kLoadoutEntry * static_cast<size_t>(station);
        int32_t id = -1;
        int16_t count = 0;
        std::memcpy(&id, e, 4);
        std::memcpy(&count, e + 8, 2);
        if (id < 0 || static_cast<uint32_t>(id) != weapon || count <= 0) return 1;
        BYTE* sta = station_of(avatar, station, ao);
        BYTE* iface = avatar + kObjRemote;
        void** vt = *reinterpret_cast<void***>(iface);
        if (!sta || reinterpret_cast<uintptr_t>(vt) != ao + kRvaRemoteVtable ||
            reinterpret_cast<uintptr_t>(vt[1]) != ao + kRvaRemoteEvent)
            return 1;
        std::memcpy(sta + jet::kStaTarget, &target, 4);
        int16_t payload[2] = {static_cast<int16_t>(station), 0};
        reinterpret_cast<void(__fastcall*)(void*, void*, int, void*)>(vt[1])(iface, nullptr, 2, payload);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

// Gives a released store its state; moved = how far it was put from where the game released it. SEH only.
bool write_start(BYTE* m, const LaunchStart& s, double* moved) {
    __try {
        double from[3];
        std::memcpy(from, m + kMisPos, sizeof(from));
        double d2 = 0;
        for (int i = 0; i < 3; ++i) d2 += (s.pos[i] - from[i]) * (s.pos[i] - from[i]);
        *moved = std::sqrt(d2);
        std::memcpy(m + kMisPos, s.pos, sizeof(s.pos));
        std::memcpy(m + kMisAng, s.ang, sizeof(s.ang));
        std::memcpy(m + kMisMatrix, s.mat, sizeof(s.mat));
        std::memcpy(m + kMisBvel, s.bvel, sizeof(s.bvel));
        std::memcpy(m + kMisWvel, s.wvel, sizeof(s.wvel));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void note_correction(const net::WeaponLaunchMsg& m, const char* what, double age, double moved) {
    if (!log_milestone(++g_corrected)) return;
    LOG("weapons: launch %u of peer %u (%s): the %s starts from its message, age %.0f ms, moved %.1f m (%llu so far)",
        static_cast<unsigned>(m.seq), static_cast<unsigned>(m.peer), m.weapon, what, age * 1000.0, moved,
        static_cast<unsigned long long>(g_corrected));
}

struct Spawn {
    uint32_t weapon;
    double pos[3];
    float ang[3], bvel[3];
    uint32_t target;
    void* shooter;
    bool live, guided;
    net::LaunchRole role;
    uint32_t behaviour;  // net::missile_behaviour
    int data_type, guidance_type;
    int effectiveness;  // net::launch_effectiveness: the blast of a live copy
    bool no_damage;     // else live at our own jet. See lazy-sf2-recon: network-recon §9.5.
};

// The §9.2 recipe: CreateObject, SetTarget before the release, SetShooter, Release(0), then the guidance behaviour (the
// first update reads it); for a live copy the no-damage flag and REMOTEOBJECT are cleared too. 0 done, 1 refused, 2 faulted.
// made: the missile, when done.
int spawn_missile(const Spawn& s, uintptr_t ao, uintptr_t mo, void** made = nullptr) {
    __try {
        void* service = *reinterpret_cast<void* const*>(ao + kRvaObjService);
        int32_t cls = -1, grp = -1;
        std::memcpy(&cls, reinterpret_cast<const void*>(ao + kRvaMissileClass), 4);
        std::memcpy(&grp, reinterpret_cast<const void*>(ao + kRvaMissileGroup), 4);
        if (!service || cls < 0 || grp < 0) return 1;
        void** svt = *static_cast<void***>(service);
        alignas(8) unsigned char desc[kDescSize] = {};
        const int16_t one = 1, boost = 0;  // a release: the motor starts its boost
        const int32_t minus1 = -1;
        std::memcpy(desc + 0x00, &s.weapon, 4);
        std::memcpy(desc + 0x04, &one, 2);
        std::memcpy(desc + 0x06, &boost, 2);
        std::memcpy(desc + 0x08, &minus1, 4);
        std::memcpy(desc + 0x0c, &minus1, 4);
        std::memcpy(desc + 0x10, s.pos, sizeof(s.pos));
        std::memcpy(desc + 0x28, s.ang, sizeof(s.ang));
        std::memcpy(desc + 0x34, s.bvel, sizeof(s.bvel));
        const uint32_t id = reinterpret_cast<uint32_t(__fastcall*)(void*, void*, int, int, void*)>(svt[kCreateSlot])(
            service, nullptr, cls, grp, desc);
        if (id == 0xffffffffu) return 1;
        BYTE* m = static_cast<BYTE*>(
            reinterpret_cast<void*(__fastcall*)(void*, void*, uint32_t)>(svt[kByIdSlot])(service, nullptr, id));
        if (!m) return 1;
        BYTE* link = m + kMisLink;
        if (*reinterpret_cast<uintptr_t*>(link) != mo + kRvaLinkVtable) return 1;
        void* set_shooter = missile_fn(link, 3, mo, kRvaSetShooter);
        void* release = missile_fn(link, 2, mo, kRvaRelease);
        if (!set_shooter || !release) return 1;
        if (s.target != 0xffffffffu) set_target(m, s.target, mo);
        reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(set_shooter)(link, nullptr, s.shooter);
        g_in_spawn = true;
        reinterpret_cast<void(__fastcall*)(void*, void*, int*)>(release)(link, nullptr, nullptr);
        g_in_spawn = false;
        if (s.no_damage) {
            const int32_t set = 1;
            std::memcpy(m + kMisNoDamage, &set, 4);
        }
        uint32_t guide = 0;
        std::memcpy(&guide, m + kMisGuideFlags, 4);
        guide = net::with_missile_behaviour(guide, s.behaviour);
        std::memcpy(m + kMisGuideFlags, &guide, 4);
        if (s.live) {
            uint32_t mask = 0, flags = 0;
            std::memcpy(&mask, reinterpret_cast<const void*>(mo + kRvaMoRemoteMask), 4);
            std::memcpy(&flags, m + kMisFlags, 4);
            flags &= ~mask;
            std::memcpy(m + kMisFlags, &flags, 4);
            const int32_t zero = 0;
            std::memcpy(m + kMisNoDamage, &zero, 4);
            missile_blast_track(m, s.role, s.guided, s.data_type, s.guidance_type, s.effectiveness);
        }
        if (made) *made = m;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_in_spawn = false;
        return 2;
    }
}

// The Weapon Effectiveness in effect on this PC; an unreadable one counts as the usual behaviour.
int weapon_effectiveness(uintptr_t mo) {
    int32_t v = 2;
    __try {
        std::memcpy(&v, reinterpret_cast<const void*>(mo + kRvaWeaponEffectiveness), 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        v = 2;
    }
    return v;
}

// Whose setting a launch from another PC carries.
const char* setting_owner() {
    const bool hosts = host_world_active() ? host_difficulty_host_flag() : host_difficulty_pilots_flag();
    return hosts ? "the host's" : "the shooter's";
}

// The shooter's selected station (it moves on only after Release returns), or -1.
int16_t selected_station(const void* obj) {
    int16_t s = -1;
    if (!obj) return s;
    __try {
        std::memcpy(&s, static_cast<const BYTE*>(obj) + jet::kSelectedStation, 2);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s = -1;
    }
    return s;
}

struct TargetText {
    char text[8];
};
// What stands before a launch's target numbers in the log.
TargetText target_text(const net::WeaponLaunchMsg& m) {
    if (m.target_kind) return {{net::key_letter(m.target_kind), ' '}};
    return (m.flags & net::kLaunchPlacedTarget) ? TargetText{"placed "} : TargetText{"none "};
}

// A launch's message but for its number; o->m has the shooter's key.
struct Outgoing {
    net::WeaponLaunchMsg m{};
    void* target = nullptr;  // the object a keyed target names here
    bool no_key = false;     // there is a target, without a mission key
};
void fill_launch(const Released& r, int effectiveness, uint8_t station, Outgoing* o) {
    net::WeaponLaunchMsg& m = o->m;
    if (r.target_id != 0xffffffffu && (r.target_id & 0x40000000u)) {
        m.flags |= net::kLaunchPlacedTarget;
    } else if (r.target_id != 0xffffffffu && world_key_of_object(r.target_id, &m.target_kind, &m.target_a, &m.target_b)) {
        o->target = world_object_of_key(m.target_kind, m.target_a, m.target_b, nullptr);
    } else {
        o->no_key = r.target_id != 0xffffffffu;
    }
    if (r.guided) m.flags |= net::kLaunchGuided;
    net::set_launch_effectiveness(m, effectiveness);
    m.station = station;
    m.host_ms = static_cast<uint32_t>(net_host_now() * 1000.0);
    for (int i = 0; i < 3; ++i) {
        m.pos[i] = pos_to_wire(r.pos[i]);
        m.ang[i] = ang_to_wire(r.ang[i]);
        m.bvel[i] = vel_to_wire(r.bvel[i]);
        m.wvel[i] = vel_to_wire(r.wvel[i]);
    }
    std::memcpy(m.weapon, r.name, sizeof(m.weapon));
    const int wid = weapon_id_by_name(r.name);  // our own id: the host matches our store-hit claims to it
    m.weapon_id = wid >= 0 ? static_cast<uint16_t>(wid) : 0xffff;
    m.weapon[sizeof(m.weapon) - 1] = '\0';
}

// From a release to the nearest joined pilot's jet, in m; infinity if there is none.
double nearest_pilot(const double pos[3]) {
    double best = std::numeric_limits<double>::infinity();
    for (int s = 0; s < net::kMaxClients; ++s) {
        const void* avatar = host_avatar_object(s);
        double p[3];
        uint32_t id = 0;
        bool alive = false;
        if (!avatar || !world_object_state(avatar, p, &id, &alive)) continue;
        const double d = std::hypot(p[0] - pos[0], p[1] - pos[1], p[2] - pos[2]);
        if (d < best) best = d;
    }
    return best;
}

// Whose jet an object is, for the host's decision about a launch at it.
net::LaunchTarget launch_target(const void* target, uint32_t id) {
    net::LaunchTarget t;
    if (!target) return t;
    t.avatar = host_avatar_slot(target);
    for (int s = 0; s < net::kMaxClients && t.jet_of < 0; ++s)
        if (host_client_jet_id(s) == id) t.jet_of = s;
    return t;
}

std::optional<int> known_guidance(int weapon) {
    if (weapon < 0) return std::nullopt;
    return guidance_type(static_cast<uint32_t>(weapon));
}

void log_held_back(const net::WeaponLaunchMsg& m, const net::LaunchDecision& d) {
    if (d.held_back < 0) return;
    char flyer[24] = "the host flies it";
    if (d.flyer != 0) std::snprintf(flyer, sizeof(flyer), "client %u flies it", static_cast<unsigned>(d.flyer));
    LOG("weapons: launch %u of peer %u (%s) held back from client %d: it is aimed at that pilot's jet and the pilot is "
        "away; %s",
        static_cast<unsigned>(m.seq), static_cast<unsigned>(m.peer), m.weapon, d.held_back + 1, flyer);
}

net::AiLaunchGate g_ai_gate;
uint64_t g_ai_sent = 0, g_ai_send_fail = 0, g_ai_of_avatar = 0;

// The host: a release that is neither ours nor one of the fires we asked an avatar for. The missile does no damage once
// the pilot it is aimed at has been sent its launch.
void send_ai_launch(const Released& r, void* missile) {
    Outgoing o;
    const bool has_key = world_key_of_object(r.shooter_id, &o.m.shooter_kind, &o.m.shooter_a, &o.m.shooter_b);
    if (has_key) {
        const void* shooter = world_object_of_key(o.m.shooter_kind, o.m.shooter_a, o.m.shooter_b, nullptr);
        const int slot = shooter ? host_avatar_slot(shooter) : -1;
        if (slot >= 0) {  // also a guided native fire of replay_launch, which is not in g_pending
            if (log_milestone(++g_ai_of_avatar))
                LOG("weapons: a release by client %d's jet is not sent as an AI launch (%llu so far)", slot + 1,
                    static_cast<unsigned long long>(g_ai_of_avatar));
            return;
        }
    }
    const int wid = weapon_id_by_name(r.name);
    const net::AiLaunchIn in{r.guided, wid >= 0 ? data_type_of(static_cast<uint32_t>(wid)) : 0, has_key, nearest_pilot(r.pos)};
    const net::AiLaunch verdict = g_ai_gate.check(in, sim_game_time());
    if (verdict != net::AiLaunch::Send) {
        const net::AiLaunchCounts& c = g_ai_gate.counts();
        uint32_t n = c.no_key;
        const char* why = "its shooter has no mission key";
        if (verdict == net::AiLaunch::Cruise) n = c.cruise, why = "a cruise missile";
        else if (verdict == net::AiLaunch::TooFar) n = c.too_far, why = "no joined pilot within 40 km";
        else if (verdict == net::AiLaunch::TooMany) n = c.too_many, why = "over the limit of unguided launches a second";
        if (log_milestone(n)) LOG("weapons: AI launch of %s not sent: %s (%u so far)", r.name, why, n);
        return;
    }
    fill_launch(r, 2, 0xff, &o);  // no station; Weapon Effectiveness is the player's setting
    net::WeaponLaunchMsg& m = o.m;
    m.flags |= net::kLaunchAi;
    m.seq = ++g_launch_seq;
    uint8_t buf[sizeof(m)];
    const size_t n = net::encode(m, buf, sizeof(buf));
    // The radar's state first: the pilot's live missile needs its lock from the start.
    if (wid >= 0 && net::needs_radar(guidance_type(static_cast<uint32_t>(wid))))
        radar_states_before_launch({m.shooter_kind, m.shooter_a, m.shooter_b});
    const int at = o.target ? host_avatar_slot(o.target) : -1;
    bool ok = false, at_sent = false, away = false;
    for (int s = 0; n && s < net::kMaxClients; ++s) {
        // A parked pilot has no avatar slot, but the jet is still theirs.
        const bool its_jet = r.target_id != 0xffffffffu && host_client_jet_id(s) == r.target_id;
        if (!net::launch_goes_to(r.guided, its_jet, s != at)) {
            away = true;
            continue;
        }
        if (!host_world_send_to(s, buf, n, true)) continue;  // also to a pilot without a jet: they still watch
        ok = true;
        at_sent = at_sent || s == at;
    }
    if (!ok) g_ai_gate.not_queued();
    const bool harmless = !net::ai_launch_stays_live(r.guided, at >= 0, at_sent) &&
                          set_int(static_cast<BYTE*>(missile) + kMisNoDamage, 1);
    if (harmless) hits_note_ai_missile(at, m);
    const net::MissileSide side =
        net::launch_side(net::LaunchSource::Ai, {.guided = r.guided, .data_type = in.data_type, .harmless = harmless});
    if (side != net::MissileSide::None)
        missile_end_note_flyer({0, m.seq}, static_cast<uint16_t>(harmless ? at + 1 : 0));
    missile_end_note(side, missile, {0, m.seq}, {m.target_kind, m.target_a, m.target_b});
    const bool missed = r.guided && at >= 0 && !at_sent;
    if (!(ok ? log_milestone(++g_ai_sent) || r.guided : away || log_milestone(++g_ai_send_fail) || missed)) return;
    const char from = net::key_letter(m.shooter_kind);
    LOG("weapons: AI launch %u (%s%s) from %c %03u.%02u at %s%03u.%02u: %s%s%s", static_cast<unsigned>(m.seq), m.weapon,
        r.guided ? ", guided" : "", from, static_cast<unsigned>(m.shooter_a), static_cast<unsigned>(m.shooter_b),
        target_text(m).text, static_cast<unsigned>(m.target_a), static_cast<unsigned>(m.target_b),
        ok ? "sent" : away ? "not sent" : "NOT sent (queue full)",
        o.no_key ? "; its target has no mission key, so the others get none" : "",
        harmless ? "; ours is visual-only, the target's PC flies the live one"
        : away   ? "; its target's pilot is away and does not get it, so ours stays live"
        : missed ? "; NOT queued to its target, so ours stays live"
                 : "");
}

}  // namespace

bool weapon_name_of(uint32_t id, char* out, size_t cap) {
    const uintptr_t mo = mo_base();
    if (!mo || !out || cap == 0) return false;
    out[0] = '\0';
    __try {
        const wchar_t* w = reinterpret_cast<const wchar_t*>(weapon_record(mo, id));
        if (!w) return false;
        size_t k = 0;
        for (; k + 1 < cap && w[k]; ++k) out[k] = (w[k] >= 0x20 && w[k] < 0x7f) ? static_cast<char>(w[k]) : '?';
        out[k] = '\0';
        return k > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        return false;
    }
}

int weapon_id_by_hash(uint16_t hash) {
    char name[64];
    for (uint32_t id = 0; id < 4096; ++id) {
        if (!weapon_name_of(id, name, sizeof(name))) {
            if (!weapon_record_exists(id)) break;
            continue;
        }
        if (net::weapon_name_hash(name) == hash) return static_cast<int>(id);
    }
    return -1;
}

int aircraft_remote_event(void* obj, int type, void* payload) {
    const uintptr_t ao = ao_base();
    if (!ao || !obj) return 1;
    __try {
        BYTE* iface = static_cast<BYTE*>(obj) + kObjRemote;
        void** vt = *reinterpret_cast<void***>(iface);
        if (reinterpret_cast<uintptr_t>(vt) != ao + kRvaRemoteVtable ||
            reinterpret_cast<uintptr_t>(vt[1]) != ao + kRvaRemoteEvent)
            return 1;
        reinterpret_cast<void(__fastcall*)(void*, void*, int, void*)>(vt[1])(iface, nullptr, type, payload);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

void weapons_stamp_host_launch(net::WeaponLaunchMsg& m) {
    const uintptr_t mo = mo_base();
    net::stamp_host_effectiveness(m, host_difficulty_host_flag(), mo ? weapon_effectiveness(mo) : 2);
}

void weapons_forget_avatar(const void* avatar) {
    g_queue.forget(avatar);
    g_pending.forget(avatar);
}

bool weapon_guided(uint32_t id) { return guidance_type(id) != 0; }

int weapon_guidance_type(uint32_t id) { return guidance_type(id); }
bool weapon_dispenses(uint32_t id) {
    return warhead_dispenses(record_field<int32_t>(id, kRecWarheadType), record_field<int32_t>(id, kRecBomblets));
}

void weapons_on_release(void* missile) {
    if (g_in_spawn || !missile) return;
    const bool host = host_world_active(), client = client_world_active();
    if (!host && !client) return;
    const uintptr_t mo = mo_base();
    Released r;
    if (!mo || !read_released(static_cast<const BYTE*>(missile), &r)) return;
    queue_check_epoch();
    if (r.shooter_id != world_player_id()) {
        // A native fire we asked an avatar for.
        const auto is_shooter = [&r](const void* avatar) {
            uint32_t aid = 0;
            double ap[3];
            bool alive = false;
            return world_object_state(avatar, ap, &aid, &alive) && aid == r.shooter_id;
        };
        PendingLaunch p;
        if (!g_pending.take(is_shooter, weapon_id_by_name(r.name), sim_game_time(), &p)) {
            if (host) send_ai_launch(r, missile);
            return;
        }
        if (p.unguided) {
            const double age = clamp_launch_age(net_host_now() - p.msg.host_ms / 1000.0);
            double moved = 0;
            if (write_start(static_cast<BYTE*>(missile), launch_start(p.msg, age), &moved))
                note_correction(p.msg, "avatar's store", age, moved);
        } else if (r.guided && p.target != 0xffffffffu && r.target_id != p.target) {
            set_target(static_cast<BYTE*>(missile), p.target, mo);
        }
        if (!p.unguided && net::needs_radar(guidance_type(static_cast<uint32_t>(p.weapon))))
            radar_missile_note(missile, r.name);
        if (!p.unguided)
            missile_end_note(net::launch_side(net::LaunchSource::ReleasedForUs,
                                              {.guided = r.guided,
                                               .data_type = data_type_of(static_cast<uint32_t>(p.weapon))}),
                             missile, {p.msg.peer, p.msg.seq}, {p.msg.target_kind, p.msg.target_a, p.msg.target_b});
        return;
    }
    Outgoing o;
    net::WeaponLaunchMsg& m = o.m;
    if (!world_key_of_object(r.shooter_id, &m.shooter_kind, &m.shooter_a, &m.shooter_b)) return;
    const int we = weapon_effectiveness(mo);
    const int16_t station = selected_station(world_object_of_key(m.shooter_kind, m.shooter_a, m.shooter_b, nullptr));
    fill_launch(r, we, station >= 0 && station < 32 ? static_cast<uint8_t>(station) : 0xff, &o);
    void* const target = o.target;
    const bool no_key = o.no_key;
    const int wid = weapon_id_by_name(r.name);
    m.seq = ++g_launch_seq;
    if (host) hits_note_missile(-1, m);
    // Which of our explosions is this missile's, and whether it is ours to claim a building with.
    if (client && r.guided)
        missile_blast_note_own(missile, m.seq,
                               net::launch_pilot_decides(m, guidance_type(wid >= 0 ? static_cast<uint32_t>(wid) : 0xffffffffu)));
    const net::LaunchDecision decision =
        host ? net::decide_launch(m, known_guidance(wid), launch_target(target, r.target_id)) : net::LaunchDecision{};
    const int at = decision.target_client;
    uint8_t buf[sizeof(m)];
    const size_t n = net::encode(m, buf, sizeof(buf));
    int sent = 0, failed = 0;
    for (int s = 0; host && n && s < net::kMaxClients; ++s)
        if (host_client_active(s) && decision.goes_to(s)) ++(host_world_send_to(s, buf, n, true) ? sent : failed);
    const bool ok = n && (host ? net::launch_went_out(sent, failed) : client_world_send(buf, n));
    log_held_back(m, decision);
    const uint32_t uwid = wid >= 0 ? static_cast<uint32_t>(wid) : 0xffffffffu;
    const bool decides = net::launch_pilot_decides(m, guidance_type(uwid));
    const net::MissileSide side = net::launch_side(
        host ? net::LaunchSource::OwnHost : net::LaunchSource::OwnClient,
        {.guided = r.guided,
         .data_type = data_type_of(uwid),
         .sent = ok,
         .target_is_client_jet = at >= 0,
         .pilot_decides = decides});
    const bool stays_live = net::own_launch_stays_live(r.guided, ok, host, at >= 0, decides);
    if (!stays_live) set_int(static_cast<BYTE*>(missile) + kMisNoDamage, 1);
    const uint16_t peer = host ? 0 : client_peer_id();  // the number the others get: the host sets it from the connection
    if (host && side != net::MissileSide::None)
        missile_end_note_flyer({peer, m.seq}, decision.flyer);
    missile_end_note(side, missile, {peer, m.seq}, {m.target_kind, m.target_a, m.target_b});
    const uint64_t c = ok ? ++g_sent : ++g_send_fail;
    if (log_milestone(c) || r.guided)
        LOG("weapons: launch %u %s: %s%s at %s%03u.%02u from station %d%s%s; Weapon Effectiveness %d, %s",
            static_cast<unsigned>(m.seq),
            !ok ? "NOT sent (queue full)" : host && !sent ? "not sent (no one else to send it to)" : "sent",
            r.name, r.guided ? " (guided)" : "",
            target_text(m).text, static_cast<unsigned>(m.target_a), static_cast<unsigned>(m.target_b),
            static_cast<int>(station),
            no_key ? "; its target has no mission key, so the others get none" : "",
            !stays_live ? "; ours is visual-only, another PC flies the live one" : "",
            net::launch_effectiveness(m),
            host                             ? "the host's (ours)"
            : host_difficulty_pilots_flag() ? "ours (the host replaces it with its own)"
                                             : "the shooter's (ours)");
}

namespace {

struct Aged {
    double age, moved;  // s; m, an unguided store's distance from where the message has it
};

// Where a spawned copy starts: the message's state stepped by its age.
Aged age_start(const net::WeaponLaunchMsg& m, bool ballistic, double host_now, Spawn* s) {
    double age = host_now - m.host_ms / 1000.0;
    if (!(age > 0)) age = 0;
    if (age > 1.0) age = 1.0;
    for (int i = 0; i < 3; ++i) {
        s->pos[i] = m.pos[i] / 100.0 + m.wvel[i] / 20.0 * age;
        s->ang[i] = ang_from_wire(m.ang[i]);
        s->bvel[i] = static_cast<float>(m.bvel[i] / 20.0);
    }
    double moved = 0;
    if (ballistic) {
        const LaunchStart start = launch_start(m, age);
        double d2 = 0;
        for (int i = 0; i < 3; ++i) {
            d2 += (start.pos[i] - m.pos[i] / 100.0) * (start.pos[i] - m.pos[i] / 100.0);
            s->pos[i] = start.pos[i];
            s->bvel[i] = start.bvel[i];
        }
        moved = std::sqrt(d2);
    }
    return {age, moved};
}

uint64_t g_ai_shown = 0, g_ai_not_shown = 0;

// A launch by the host's AI, on a joined PC: a copy that does no damage, except a guided one aimed at our jet, which is
// live here. It takes no part in the avatars' fire queue.
void show_ai_launch(const net::WeaponLaunchMsg& m, double host_now) {
    const uintptr_t ao = ao_base(), mo = mo_base();
    if (!ao || !mo) return;
    uint32_t sid = 0;
    void* const shooter = world_object_of_key(m.shooter_kind, m.shooter_a, m.shooter_b, &sid);
    const bool ours = shooter && sid == world_player_id();
    const int weapon = weapon_id_by_name(m.weapon);
    const char from = net::key_letter(m.shooter_kind);
    if (!shooter || ours || weapon < 0) {
        if (log_milestone(++g_ai_not_shown))
            LOG("weapons: AI launch %u (%s) from %c %03u.%02u: not shown, %s (%llu so far)", static_cast<unsigned>(m.seq),
                m.weapon, from, static_cast<unsigned>(m.shooter_a), static_cast<unsigned>(m.shooter_b),
                !shooter ? "its shooter is not here" : ours ? "its shooter is our own jet" : "no such weapon here",
                static_cast<unsigned long long>(g_ai_not_shown));
        return;
    }
    uint32_t tid = 0xffffffffu;
    if (m.target_kind && !world_object_of_key(m.target_kind, m.target_a, m.target_b, &tid)) tid = 0xffffffffu;
    const bool guided = (m.flags & net::kLaunchGuided) != 0;
    const net::AiCopy copy = net::ai_copy(guided, guided && tid != 0xffffffffu && tid == world_player_id());
    Spawn s{};
    s.weapon = static_cast<uint32_t>(weapon);
    s.guidance_type = guidance_type(s.weapon);
    const bool ballistic = starts_from_message(m.flags, s.guidance_type);
    const Aged aged = age_start(m, ballistic, host_now, &s);
    s.target = guided ? tid : 0xffffffffu;
    s.shooter = shooter;
    s.live = copy.plan.live;
    s.guided = guided;
    s.role = copy.role;
    s.behaviour = copy.behaviour;
    s.no_damage = !s.live;
    if (s.live) {
        s.effectiveness = net::launch_effectiveness(m);
        s.data_type = data_type_of(s.weapon);
    }
    void* made = nullptr;
    const int sp = spawn_missile(s, ao, mo, &made);
    if (sp == 0)
        missile_end_note(net::launch_side(net::LaunchSource::AiShown,
                                          {.guided = guided, .data_type = data_type_of(s.weapon), .live = s.live}),
                         made, {m.peer, m.seq}, {m.target_kind, m.target_a, m.target_b});
    if (sp == 0 && s.live) {
        hits_note_ai_missile(-1, m);
        if (net::needs_radar(s.guidance_type)) radar_missile_note(made, m.weapon);
    }
    if (sp == 0 && ballistic) note_correction(m, "spawned copy", aged.age, aged.moved);
    if (log_milestone(++g_ai_shown) || guided || sp > 0)
        LOG("weapons: AI launch %u (%s) from %c %03u.%02u at %s%03u.%02u: %s", static_cast<unsigned>(m.seq), m.weapon, from,
            static_cast<unsigned>(m.shooter_a), static_cast<unsigned>(m.shooter_b),
            target_text(m).text, static_cast<unsigned>(m.target_a), static_cast<unsigned>(m.target_b),
            sp == 0 ? s.live ? "live here (it is aimed at us)" : "shown" : sp == 1 ? "spawn refused" : "spawn FAULTED");
}

// Replays one launch now: the avatar's own fire and, where the plan says so, a spawned copy. On the host, decision
// says who flies it; a client has none.
void replay_launch(const net::WeaponLaunchMsg& m, double host_now, const net::LaunchDecision& decision) {
    const uintptr_t ao = ao_base(), mo = mo_base();
    if (!ao || !mo) return;
    uint32_t sid = 0;
    BYTE* shooter = static_cast<BYTE*>(world_object_of_key(m.shooter_kind, m.shooter_a, m.shooter_b, &sid));
    const uint32_t player = world_player_id();
    if (!shooter || sid == player) return;
    const int weapon = weapon_id_by_name(m.weapon);
    if (weapon < 0) {
        if (log_milestone(++g_unknown))
            LOG("weapons: launch of \"%s\" from peer %u: no such weapon here; not shown", m.weapon,
                static_cast<unsigned>(m.peer));
        return;
    }
    uint32_t tid = 0xffffffffu;
    void* target = m.target_kind ? world_object_of_key(m.target_kind, m.target_a, m.target_b, &tid) : nullptr;
    if (!target) tid = 0xffffffffu;
    const bool host = host_world_active();
    const bool guided = host ? decision.guided : (m.flags & net::kLaunchGuided) != 0;
    const bool at_jet = target && (host ? decision.target_client >= 0 : client_drives_object(target));
    const bool searches = net::launch_searches(m, guidance_type(static_cast<uint32_t>(weapon)));
    const bool at_us = tid != 0xffffffffu && tid == player;
    const net::LaunchRole role = host ? net::host_launch_role(decision, at_us, target != nullptr, searches)
                                      : net::launch_role(guided, at_us, false, false, searches);
    const bool ballistic = starts_from_message(m.flags, guidance_type(static_cast<uint32_t>(weapon)));
    // Also for a live spawn: a guided store from a REMOTEOBJECT shooter only leaves the rail, so the avatar shows it.
    // A fired order replaces a request still waiting, so the release that one waited for will not come; a refused
    // order leaves it waiting.
    const bool was_waiting = fire_requested(shooter);
    const int nat = native_fire(shooter, m.station, static_cast<uint32_t>(weapon), tid, ao);
    g_pending.order_given(shooter, was_waiting, nat == 0);
    if (nat == 0) g_queue.ordered(shooter, sim_game_time());
    if (nat == 0 && (role == net::LaunchRole::LiveNative || ballistic)) {
        const double now = sim_game_time();
        if (!g_pending.add({shooter, weapon, ballistic, tid, now + kPendingSeconds, m}, now) &&
            log_milestone(++g_pending_full))
            LOG("weapons: %llu launch(es) not tracked (all %zu entries in use); their stores keep the game's own release state",
                static_cast<unsigned long long>(g_pending_full), PendingLaunches::kCap);
    }
    // The avatar's own fire path launches unguided stores and guided missiles at our jet; for the others (or when it
    // could not fire: an empty or other station) the recipe makes the copy, live where the role is.
    const net::LaunchPlan plan = net::launch_plan(role, guided, nat == 0);
    int sp = -1;
    char behaviour_note[96] = "";
    if (plan.spawn) {
        Spawn s{};
        s.weapon = static_cast<uint32_t>(weapon);
        const Aged aged = age_start(m, ballistic, host_now, &s);
        s.target = guided ? tid : 0xffffffffu;
        s.shooter = shooter;
        s.live = plan.live;
        s.guided = guided;
        s.role = role;
        const int we = net::launch_effectiveness(m);
        s.effectiveness = we;
        s.data_type = data_type_of(s.weapon);
        s.guidance_type = guidance_type(s.weapon);
        s.behaviour = net::missile_behaviour(role, guided, at_jet, we, s.guidance_type, s.data_type);
        if (s.behaviour)
            std::snprintf(behaviour_note, sizeof(behaviour_note), "; behaviour 0x%08x (%s, Weapon Effectiveness %d, %s)",
                          static_cast<unsigned>(s.behaviour), at_jet ? "aimed at a player" : "by the setting", we,
                          setting_owner());
        else if (guided)
            std::snprintf(behaviour_note, sizeof(behaviour_note), "; behaviour: the game's own");
        void* made = nullptr;
        sp = spawn_missile(s, ao, mo, &made);
        if (sp == 0)
            missile_end_note(
                net::launch_side(net::LaunchSource::Replayed,
                                 {.guided = guided,
                                  .data_type = s.data_type,
                                  .live = plan.live,
                                  .host = host,
                                  .flyer = decision.flyer}),
                made, {m.peer, m.seq}, {m.target_kind, m.target_a, m.target_b});
        if (sp == 0 && plan.live && net::needs_radar(s.guidance_type)) radar_missile_note(made, m.weapon);
        if (sp == 0 && ballistic) note_correction(m, "spawned copy", aged.age, aged.moved);
    }
    ++g_replayed;
    const char at[3] = {net::key_letter(m.target_kind), ' ', '\0'};
    if (log_milestone(g_replayed) || guided || nat == 2 || sp > 0)
        LOG("weapons: launch %u of peer %u (%s%s at %s%03u.%02u): %s%s%s%s", static_cast<unsigned>(m.seq),
            static_cast<unsigned>(m.peer), m.weapon, guided ? ", guided" : "",
            m.target_kind ? at : "none ", static_cast<unsigned>(m.target_a),
            static_cast<unsigned>(m.target_b),
            role == net::LaunchRole::LiveNative  ? "live here (it is aimed at us)"
            : role == net::LaunchRole::LiveSpawn ? (searches ? "live here (it came without a target: it searches for a radar by itself)"
                                                             : "live here (the host owns the target)")
                                                 : "visual-only copy",
            nat == 0 ? "; the avatar fired its own store" : nat == 2 ? "; the avatar's fire FAULTED" : "; the avatar's store was not fired",
            sp < 0 ? "" : sp == 0 ? "; spawned" : sp == 1 ? "; spawn refused" : "; spawn FAULTED",
            sp == 0 ? behaviour_note : "");
}

}  // namespace

void weapons_ai_launches_reset() {
    const net::AiLaunchCounts c = g_ai_gate.counts();
    if (c.total > 0)
        LOG("weapons: AI launches: %u in all, %u sent, %u without a key, %u cruise, %u too far, %u over the limit, %u not "
            "queued; peak %u in a second",
            c.total, c.sent, c.no_key, c.cruise, c.too_far, c.too_many, c.not_queued, c.peak_per_second);
    g_ai_gate.reset();
}

net::LaunchDecision weapons_decide_launch(const net::WeaponLaunchMsg& m) {
    const int weapon = weapon_id_by_name(m.weapon);
    uint32_t tid = 0xffffffffu;
    const void* target = m.target_kind ? world_object_of_key(m.target_kind, m.target_a, m.target_b, &tid) : nullptr;
    const net::LaunchDecision d = net::decide_launch(m, known_guidance(weapon), launch_target(target, tid));
    if (weapon >= 0 && net::launch_end_sent(d.guided, data_type_of(static_cast<uint32_t>(weapon))))
        missile_end_note_flyer({m.peer, m.seq}, d.flyer);
    log_held_back(m, d);
    return d;
}

// Every aircraft shooter's launches take turns, also those the avatar will not fire itself (a spawned copy only).
void weapons_apply_launch(const uint8_t* data, size_t len, double host_now, const net::LaunchDecision& decision) {
    net::WeaponLaunchMsg m;
    if (net::decode(data, len, m) != net::Status::Ok) return;
    queue_check_epoch();
    if (client_world_active()) {
        // The host's AI: its launches are not the players', so they stay out of hits_note_missile (a live one goes in
        // the AI's list).
        if (net::launch_by_ai(m)) {
            show_ai_launch(m, host_now);
            return;
        }
        hits_note_missile(-1, m);
    }
    if (m.shooter_kind == static_cast<uint8_t>(net::KeyKind::Aircraft) && m.station < jet::kLoadoutStations) {
        uint32_t sid = 0;
        const void* shooter = world_object_of_key(m.shooter_kind, m.shooter_a, m.shooter_b, &sid);
        if (shooter && sid != world_player_id()) {
            const LaunchQueue::Offer o =
                g_queue.offer(shooter, fire_requested(shooter), data, len, sim_game_time(), decision);
            if (o == LaunchQueue::Offer::Queued) return;
            if (o == LaunchQueue::Offer::Full && log_milestone(++g_queue_full))
                LOG("weapons: launch queue full (%llu so far); launch %u of peer %u replayed at once",
                    static_cast<unsigned long long>(g_queue_full), static_cast<unsigned>(m.seq),
                    static_cast<unsigned>(m.peer));
        }
    }
    replay_launch(m, host_now, decision);
}

void weapons_launch_tick(double host_now) {
    queue_check_epoch();
    radar_missiles_tick(sim_game_time());
    missile_end_tick(sim_game_time());
    g_queue.tick(sim_game_time(), fire_requested, [host_now](const QueuedLaunch& q) {
        net::WeaponLaunchMsg m;
        if (net::decode(q.data, q.len, m) != net::Status::Ok) return;
        if (world_object_of_key(m.shooter_kind, m.shooter_a, m.shooter_b, nullptr) != q.avatar) return;
        replay_launch(m, host_now, q.decision);
    });
}

bool weapons_launch_busy(const void* avatar) {
    queue_check_epoch();
    return g_queue.busy(avatar, fire_requested(avatar), sim_game_time());
}

}  // namespace LazyWorks::SF2Patch::hooks
