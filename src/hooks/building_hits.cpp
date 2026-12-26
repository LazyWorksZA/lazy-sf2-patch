// Joined pilots' hits on buildings. The game applies every explosion to the buildings near it in one call, and a gun
// round's direct hit on a building in another. A joined PC runs neither: it sends the inputs of its own player's hits to
// the host, which checks them and makes the same call. The host's damage comes back with the world stream. Fixed RVAs,
// July 2013 build only. See lazy-sf2-recon: network-recon section 9.5.
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>

#include "hooks/building_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/launch_book.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

BuildingBlast_t o_BuildingBlast = nullptr;
BuildingRound_t o_BuildingRound = nullptr;

namespace {

constexpr DWORD kSmStamp = 0x51d220e5, kSmSize = 0xc1000;
constexpr DWORD kRvaMsn = 0xa67c0, kRvaBlast = 0x22aa0, kRvaRound = 0x22a60;
// The mission's target areas, an area's fields, and a structure's record and type record.
constexpr size_t kOffTargets = 0x2e30, kOffAreaCount = 0x690, kOffAreaArray = 0x694, kAreaBytes = 0x118;
constexpr size_t kAreaPos = 0x98, kAreaRadius = 0xa8, kAreaCount = 0xec, kAreaArray = 0xf8, kAreaAirfield = 0xfc;
constexpr size_t kDamage = 0x04, kType = 0x28, kOffset = 0x2c, kHeight = 0x38, kBoxMax = 0x3c, kBoxMin = 0x48,
                 kIndex = 0x54, kTypeFlags = 0x548;
constexpr uint32_t kTypeDamageable = 1, kTypeNeverDamaged = 8, kAllAreas = 0xffffffffu;
constexpr int kMaxAreas = 8192, kMaxStructures = 4096;
constexpr uint64_t kLoggedStructures = 5;  // claims that also name a structure, to compare the two PCs

double wall_s() { return static_cast<double>(GetTickCount64()) / 1000.0; }
// The wire's units of 100 J, and megajoules for the log.
double joules(const net::BuildingHitMsg& m) { return m.energy_100j * net::kBuildingEnergyUnit; }
double megajoules(const net::BuildingHitMsg& m) { return joules(m) / 1.0e6; }

struct Area {
    bool enabled = false;
    double x = 0, y = 0;
    float radius = 0;
    int n = 0;
    const BYTE* const* structures = nullptr;
    bool airfield = false;
};

struct Structure {
    bool damageable = false;
    int index = 0;
    double centre[3] = {}, half[3] = {};
    char type[64] = {};
};

/// <summary>A structure's key (area, index) and where it is, for the log.</summary>
struct Named {
    int area = -1;
    Structure s;
};

int area_count(const void* msn) {
    __try {
        int n = 0;
        std::memcpy(&n, static_cast<const BYTE*>(msn) + kOffTargets + kOffAreaCount, sizeof(n));
        return n >= 0 && n <= kMaxAreas ? n : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool read_area(const void* msn, int i, Area* a) {
    __try {
        const BYTE* arr = nullptr;
        std::memcpy(&arr, static_cast<const BYTE*>(msn) + kOffTargets + kOffAreaArray, sizeof(arr));
        if (!arr) return false;
        const BYTE* rec = arr + static_cast<size_t>(i) * kAreaBytes;
        int16_t first = 0;
        std::memcpy(&first, rec, sizeof(first));
        a->enabled = first != 0;
        std::memcpy(&a->x, rec + kAreaPos, sizeof(a->x));
        std::memcpy(&a->y, rec + kAreaPos + sizeof(double), sizeof(a->y));
        std::memcpy(&a->radius, rec + kAreaRadius, sizeof(a->radius));
        std::memcpy(&a->n, rec + kAreaCount, sizeof(a->n));
        std::memcpy(&a->structures, rec + kAreaArray, sizeof(a->structures));
        const void* airfield = nullptr;
        std::memcpy(&airfield, rec + kAreaAirfield, sizeof(airfield));
        a->airfield = airfield != nullptr;
        return a->n >= 0 && a->n <= kMaxStructures && (a->n == 0 || a->structures);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The structure at a place in the area's list; false if there is none. SEH only.
bool read_structure(const Area& a, int place, Structure* s) {
    __try {
        const BYTE* rec = a.structures[place];
        if (!rec) return false;
        int16_t present = 0, damage = 0;
        std::memcpy(&present, rec, sizeof(present));
        if (!present) return false;
        std::memcpy(&damage, rec + kDamage, sizeof(damage));
        const BYTE* type = nullptr;
        std::memcpy(&type, rec + kType, sizeof(type));
        uint32_t flags = 0;
        if (type) std::memcpy(&flags, type + kTypeFlags, sizeof(flags));
        s->damageable = type && damage < 100 && (flags & kTypeDamageable) && !(flags & kTypeNeverDamaged);
        std::memcpy(&s->index, rec + kIndex, sizeof(s->index));
        float off[2], height, hi[3], lo[3];
        std::memcpy(off, rec + kOffset, sizeof(off));
        std::memcpy(&height, rec + kHeight, sizeof(height));
        std::memcpy(hi, rec + kBoxMax, sizeof(hi));
        std::memcpy(lo, rec + kBoxMin, sizeof(lo));
        s->centre[0] = a.x + off[0];
        s->centre[1] = a.y + off[1];
        s->centre[2] = height;
        s->half[0] = (hi[0] - lo[0]) * 0.5;
        s->half[1] = (hi[1] - lo[1]) * 0.5;
        s->half[2] = hi[2] - lo[2];  // the game does not halve this one
        const wchar_t* name = reinterpret_cast<const wchar_t*>(type);
        size_t k = 0;
        for (; name && k + 1 < sizeof(s->type) && name[k]; ++k)
            s->type[k] = name[k] >= 0x20 && name[k] < 0x7f ? static_cast<char>(name[k]) : '?';
        s->type[k] = '\0';
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>True if the blast reaches an area that has an airfield, or a structure that can still be damaged.</summary>
bool building_in_reach(const void* msn, const double pos[3], double blast2) {
    const int areas = area_count(msn);
    for (int i = 0; i < areas; ++i) {
        Area a;
        if (!read_area(msn, i, &a) || !a.enabled || !blast_reaches_area(pos[0] - a.x, pos[1] - a.y, a.radius, blast2))
            continue;
        if (a.airfield) return true;
        for (int j = 0; j < a.n; ++j) {
            Structure s;
            if (!read_structure(a, j, &s) || !s.damageable) continue;
            const double rel[3] = {pos[0] - s.centre[0], pos[1] - s.centre[1], pos[2] - s.centre[2]};
            if (blast_reaches_box(rel, s.half, blast2)) return true;
        }
    }
    return false;
}

Named nearest_structure(const void* msn, const double pos[3]) {
    Named best;
    double best_d2 = 0;
    const int areas = area_count(msn);
    for (int i = 0; i < areas; ++i) {
        Area a;
        if (!read_area(msn, i, &a) || !a.enabled) continue;
        for (int j = 0; j < a.n; ++j) {
            Structure s;
            if (!read_structure(a, j, &s)) continue;
            const double x = pos[0] - s.centre[0], y = pos[1] - s.centre[1], d2 = x * x + y * y;
            if (best.area >= 0 && !(d2 < best_d2)) continue;
            best = {i, s};
            best_d2 = d2;
        }
    }
    return best;
}

/// <summary>The structure at a place in an area's list, if this mission has one there.</summary>
bool structure_at(const void* msn, int area, int place, Structure* s) {
    Area a;
    return area >= 0 && area < area_count(msn) && read_area(msn, area, &a) && a.enabled && place >= 0 && place < a.n &&
           read_structure(a, place, s);
}

void log_structure(const char* what, unsigned claim, const Named& n) {
    if (n.area < 0) {
        LOG("buildings: %s claim %u: no structure to name", what, claim);
        return;
    }
    LOG("buildings: %s claim %u: nearest structure P %03u.%02u %s at (%.0f, %.0f, %.0f)", what, claim,
        static_cast<unsigned>(n.area), static_cast<unsigned>(n.s.index), n.s.type, n.s.centre[0], n.s.centre[1],
        n.s.centre[2]);
}

// ---- the joined PC ----

SRWLOCK g_send_lock = SRWLOCK_INIT;
uint16_t g_seq = 0;  // guarded by g_send_lock
std::atomic<uint64_t> g_claims{0}, g_claim_fail{0}, g_unmatched{0};

// The sequence number and the send together: the host refuses a claim that arrives after a later one.
void send_claim(net::BuildingHitMsg& m, const void* msn, const double pos[3]) {
    AcquireSRWLockExclusive(&g_send_lock);
    m.seq = ++g_seq;
    uint8_t buf[sizeof(m)];
    const size_t n = net::encode(m, buf, sizeof(buf));
    const bool ok = n && client_world_send(buf, n);
    ReleaseSRWLockExclusive(&g_send_lock);
    const uint64_t c = ok ? ++g_claims : ++g_claim_fail;
    if (ok && c <= kLoggedStructures) log_structure("our", m.seq, nearest_structure(msn, pos));
    if (log_milestone(c))
        LOG("buildings: %s %s %llu, %.2f MJ%s", ok ? "claimed" : "could NOT claim", m.kind == 1 ? "gun round" : "blast",
            static_cast<unsigned long long>(c), megajoules(m), ok ? "" : " (the send queue is full)");
}

bool read_d3(const double* p, double out[3]) {
    __try {
        std::memcpy(out, p, 3 * sizeof(double));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t to_u32(double v) {
    if (!(v > 0)) return 0;
    return v >= 4294967295.0 ? 0xffffffffu : static_cast<uint32_t>(v + 0.5);
}

// Only the player's own weapon; false also for an id that the wire cannot carry.
bool own_claim(uint32_t shooter, uint32_t weapon, net::BuildingHitMsg* m) {
    return client_world_active() && shooter == world_player_id() && net::hit_weapon_to_wire(weapon, &m->weapon);
}

void claim_blast(const void* msn, const double* at, float energy, float radius2, uint32_t shooter, uint32_t weapon,
                 uint32_t warhead) {
    net::BuildingHitMsg m{};
    double pos[3];
    if (!own_claim(shooter, weapon, &m) || !read_d3(at, pos)) return;
    const double world = BuildingLimits{}.world_max;
    for (int i = 0; i < 3; ++i) {
        if (!(std::fabs(pos[i]) <= world)) return;
        m.pos[i] = static_cast<int32_t>(std::llround(pos[i] * 100.0));
    }
    if (!building_in_reach(msn, pos, radius2)) return;  // open country
    if (!net::weapon_is_gun(weapon) && weapon_guided(weapon)) {
        m.launch_seq = missile_blast_own_launch(weapon, pos);
        if (m.launch_seq == 0) {  // another PC flies the live copy of this missile, and does its damage
            if (log_milestone(++g_unmatched))
                LOG("buildings: a guided blast near a building is not ours to claim (%llu so far)",
                    static_cast<unsigned long long>(g_unmatched.load()));
            return;
        }
    }
    m.energy_100j = to_u32(energy / net::kBuildingEnergyUnit);
    m.radius2 = to_u32(static_cast<double>(radius2) * 1.0e4);
    m.warhead = static_cast<uint8_t>(warhead < 0x100 ? warhead : 0);
    m.area = m.index = 0xffff;
    send_claim(m, msn, pos);
}

void claim_round(const void* msn, uint32_t id, float energy, uint32_t shooter, uint32_t weapon) {
    net::BuildingHitMsg m{};
    if (id == kAllAreas || !own_claim(shooter, weapon, &m)) return;
    // As the game reads the id.
    m.area = static_cast<uint16_t>(id);
    m.index = static_cast<uint16_t>(id >> 16 & 0x3fff);
    Structure s;
    if (!structure_at(msn, m.area, m.index, &s) || !s.damageable) return;
    m.kind = 1;
    m.energy_100j = to_u32(energy / net::kBuildingEnergyUnit);
    send_claim(m, msn, s.centre);
}

// ---- the host ----

net::LaunchBook g_books[net::kMaxClients];  // per claimer slot; the game thread's
net::HitRate g_rate[net::kMaxClients];
uint64_t g_applied = 0, g_received = 0, g_refused_total = 0;
uint64_t g_refused[static_cast<size_t>(net::HitVerdict::Count)] = {};

/// <summary>SingleMission.dll if the two calls can be made: the expected build, each function stock or hooked by us.
/// Game thread.</summary>
HMODULE damage_calls_module() {
    static HMODULE checked = nullptr;
    static bool ok = false;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return nullptr;
    if (sm != checked) {
        checked = sm;
        ok = is_expected_build(sm, kSmStamp, kSmSize, "SingleMission.dll (building hits)");
        static constexpr unsigned char kPrologue[9] = {0x55, 0x8b, 0xec, 0x56, 0x57, 0x8b, 0xf1, 0x8d, 0xbe};
        for (const DWORD rva : {kRvaBlast, kRvaRound}) {
            const BYTE* f = static_cast<const BYTE*>(at_rva(sm, rva));
            if (ok && *f != 0xE9 && std::memcmp(f, kPrologue, sizeof(kPrologue)) != 0) {
                LOG("buildings: the function at +0x%lx is not as expected; joined pilots' hits are not applied",
                    static_cast<unsigned long>(rva));
                ok = false;
            }
        }
    }
    return ok ? sm : nullptr;
}

bool call_blast(HMODULE sm, const double* pos, float energy, float radius2, uint32_t shooter, uint32_t weapon,
                uint32_t warhead) {
    __try {
        reinterpret_cast<BuildingBlast_t>(at_rva(sm, kRvaBlast))(at_rva(sm, kRvaMsn), nullptr, kAllAreas, pos, energy,
                                                                 radius2, shooter, weapon, warhead);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool call_round(HMODULE sm, uint32_t id, float energy, uint32_t shooter, uint32_t weapon) {
    __try {
        reinterpret_cast<BuildingRound_t>(at_rva(sm, kRvaRound))(at_rva(sm, kRvaMsn), nullptr, id, energy, shooter,
                                                                 weapon);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const char* claim_kind(const net::BuildingHitMsg& m) {
    if (m.kind == 1) return "gun round";
    if (!(m.weapon & net::kHitStoreBit)) return "cannon shell";
    return m.launch_seq != 0 ? "guided weapon" : "bomb or rocket";
}

void refused(int slot, const net::BuildingHitMsg& m, net::HitVerdict v) {
    ++g_refused_total;
    if (log_milestone(++g_refused[static_cast<size_t>(v)]))
        LOG("buildings: client %d's %s refused: %s (%llu refused so far)", slot + 1, claim_kind(m),
            net::hit_verdict_name(v), static_cast<unsigned long long>(g_refused_total));
}

}  // namespace

// The original never runs while the world is remote, for any shooter: this PC's building damage is the host's.
void __fastcall h_BuildingBlast(void* msn, void* edx, uint32_t id, const double* pos, float energy, float radius2,
                                uint32_t shooter, uint32_t weapon, uint32_t warhead) {
    DetourGuard guard;
    if (guard.closing() || !world_remote_on())
        return o_BuildingBlast(msn, edx, id, pos, energy, radius2, shooter, weapon, warhead);
    if (id == kAllAreas) claim_blast(msn, pos, energy, radius2, shooter, weapon, warhead);  // the game acts on no other
}

void __fastcall h_BuildingRound(void* msn, void* edx, uint32_t id, float energy, uint32_t shooter, uint32_t weapon) {
    DetourGuard guard;
    if (guard.closing() || !world_remote_on()) return o_BuildingRound(msn, edx, id, energy, shooter, weapon);
    claim_round(msn, id, energy, shooter, weapon);
}

void building_host_claim(int slot, const uint8_t* data, size_t len) {
    net::BuildingHitMsg m;
    if (slot < 0 || slot >= net::kMaxClients || net::decode(data, len, m) != net::Status::Ok || !host_world_active())
        return;
    HMODULE sm = damage_calls_module();
    if (!sm) return;
    void* const msn = at_rva(sm, kRvaMsn);
    const bool gun = !(m.weapon & net::kHitStoreBit);
    double pos[3];
    for (int i = 0; i < 3; ++i) pos[i] = m.pos[i] / 100.0;
    Structure structure;
    const bool have_structure = m.kind == 1 && structure_at(msn, m.area, m.index, &structure);
    if (have_structure) std::memcpy(pos, structure.centre, sizeof(pos));
    if (++g_received <= kLoggedStructures && (m.kind == 0 || have_structure))
        log_structure("a client's", m.seq, nearest_structure(msn, pos));

    net::LaunchBook& book = g_books[slot];
    if (!book.fresh(m.seq)) return refused(slot, m, net::HitVerdict::Replayed);
    const void* avatar = host_avatar_object(slot);
    double spos[3] = {};
    uint32_t shooter = kAllAreas;
    bool alive = false;
    if (!avatar || !world_object_state(avatar, spos, &shooter, &alive))
        return refused(slot, m, net::HitVerdict::NoShooter);
    uint16_t local = 0;
    if (gun) {
        if (!hits_allow_gun(slot)) return refused(slot, m, net::HitVerdict::NoShot);
    } else {
        const net::HitVerdict v = book.take_blast(
            m.launch_seq, static_cast<uint16_t>(m.weapon & ~net::kHitStoreBit), wall_s(), &local);
        if (v != net::HitVerdict::Ok) return refused(slot, m, v);
    }
    if (m.kind == 1 && !have_structure) return refused(slot, m, net::HitVerdict::TargetGone);
    const double x = pos[0] - spos[0], y = pos[1] - spos[1], z = pos[2] - spos[2];
    const net::HitVerdict v = check_building_hit(m, std::sqrt(x * x + y * y + z * z), g_rate[slot], wall_s());
    if (v != net::HitVerdict::Ok) return refused(slot, m, v);

    const uint32_t weapon = gun ? net::hit_weapon_from_wire(m.weapon) : local;
    const float energy = static_cast<float>(joules(m));
    const bool done = m.kind == 1
                          ? call_round(sm, placed_id(m.area, m.index), energy, shooter, weapon)
                          : call_blast(sm, pos, energy, static_cast<float>(m.radius2 / 1.0e4), shooter, weapon, m.warhead);
    if (!done)
        LOG("buildings: client %d's %s NOT applied: the call faulted", slot + 1, claim_kind(m));
    else if (log_milestone(++g_applied))
        LOG("buildings: client %d's %s applied at (%.0f, %.0f), %.2f MJ", slot + 1, claim_kind(m), pos[0], pos[1],
            megajoules(m));
}

void building_note_launch(int slot, const net::WeaponLaunchMsg& m) {
    if (slot < 0 || slot >= net::kMaxClients) return;
    const int local = weapon_id_by_name(m.weapon);
    if (local < 0 || local >= net::kHitGuidedBit) return;
    const net::HostLaunchKind kind = net::host_launch_kind(m, weapon_guidance_type(static_cast<uint32_t>(local)));
    g_books[slot].note(m.seq, m.weapon_id, static_cast<uint16_t>(local), kind.guided, kind.pilot_decides, wall_s(),
                       weapon_dispenses(static_cast<uint32_t>(local)));
}

net::LaunchBook* building_book(int slot) {
    return slot >= 0 && slot < net::kMaxClients ? &g_books[slot] : nullptr;
}

void building_forget(int slot) {
    if (slot < 0 || slot >= net::kMaxClients) return;
    g_books[slot].reset();
    g_rate[slot].reset();
}

void building_session_reset() {
    for (int s = 0; s < net::kMaxClients; ++s) building_forget(s);
    g_applied = g_received = g_refused_total = 0;
    for (uint64_t& n : g_refused) n = 0;
    g_claims = 0;
    g_claim_fail = 0;
    g_unmatched = 0;
    missile_blast_own_reset();
}

}  // namespace LazyWorks::SF2Patch::hooks
