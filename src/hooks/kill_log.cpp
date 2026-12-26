// The joined pilots' debrief. The game logs every kill through one function, and the debrief counts the entries whose
// shooter is in the player's flight. A joined PC logs no kill of the host's objects itself, so the host sends its entries
// and the joined PC makes the same call with its own ids. Fixed RVAs, July 2013 build only. See lazy-sf2-recon:
// network-recon section 9.5.
#include <windows.h>

#include <atomic>
#include <cstring>

#include "hooks/building_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/kill_log_logic.h"
#include "hooks/mp_hooks.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

MissionLog_t o_MissionLog = nullptr;

namespace {

constexpr DWORD kSmStamp = 0x51d220e5, kSmSize = 0xc1000;
constexpr DWORD kRvaMsn = 0xa67c0, kRvaLog = 0x2e140;
constexpr size_t kQueue = 256;
constexpr uint32_t kNoId = 0xffffffffu;

struct Queued {
    int event;
    uint32_t shooter, victim, weapon;
};

// The log function runs on any thread, under the mission's lock: the detour only copies. The game is never called with
// g_lock held.
SRWLOCK g_lock = SRWLOCK_INIT;
Queued g_queue[kQueue];  // guarded by g_lock
size_t g_queued = 0;     // guarded by g_lock
std::atomic<uint64_t> g_overflow{0};

// The game thread's.
LoggedKills g_done;  // host: sent; joined PC: logged
uint64_t g_sent = 0, g_unsent = 0, g_keyless = 0, g_applied = 0, g_unfound = 0, g_overflow_logged = 0;

bool read_entry(const int32_t* entry, Queued* q) {
    __try {
        q->event = static_cast<int16_t>(entry[0]);
        q->shooter = static_cast<uint32_t>(entry[2]);
        q->victim = static_cast<uint32_t>(entry[3]);
        q->weapon = static_cast<uint32_t>(entry[4]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void queue_entry(const int32_t* entry) {
    Queued q;
    if (!read_entry(entry, &q) || log_send(q.event, true) == LogSend::None) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_queued < kQueue)
        g_queue[g_queued++] = q;
    else
        ++g_overflow;
    ReleaseSRWLockExclusive(&g_lock);
}

size_t take_queue(Queued out[kQueue]) {
    AcquireSRWLockExclusive(&g_lock);
    const size_t n = g_queued;
    std::memcpy(out, g_queue, n * sizeof(Queued));
    g_queued = 0;
    ReleaseSRWLockExclusive(&g_lock);
    return n;
}

void send_entry(const Queued& q) {
    net::LogEntryMsg m{};
    m.event = static_cast<uint8_t>(q.event);
    bool keyed;
    if (q.event == kLogObjectDestroyed) {
        keyed = world_key_of_dead(q.victim, &m.victim_kind, &m.victim_a, &m.victim_b);
    } else {
        keyed = placed_id_split(q.victim, &m.victim_a, &m.victim_b);
        m.victim_kind = static_cast<uint8_t>(net::KeyKind::Placed);
    }
    if (!keyed) {
        if (log_milestone(++g_keyless))
            LOG("kills: event %d on 0x%08lx has no key; not sent (%llu so far)", q.event,
                static_cast<unsigned long>(q.victim), static_cast<unsigned long long>(g_keyless));
        return;
    }
    if (!g_done.first(m.event, {m.victim_kind, m.victim_a, m.victim_b})) return;
    int shooter_slot = -1, victim_slot = -1;
    for (int s = 0; s < net::kMaxClients; ++s) {
        const uint32_t jet = host_client_jet_id(s);
        if (jet == kNoId) continue;
        if (jet == q.shooter) shooter_slot = s;
        if (jet == q.victim) victim_slot = s;
    }
    const LogSend to = log_send(q.event, shooter_slot >= 0);
    if (to == LogSend::None) return;
    if (!world_key_of_dead(q.shooter, &m.shooter_kind, &m.shooter_a, &m.shooter_b)) m.shooter_kind = 0;
    char name[64];
    const bool named = q.weapon != kNoId && !net::weapon_is_gun(q.weapon) && weapon_name_of(q.weapon, name, sizeof(name));
    log_weapon_to_wire(q.weapon, named ? name : nullptr, &m);
    uint8_t buf[sizeof(m)];
    const size_t n = net::encode(m, buf, sizeof(buf));
    for (int s = 0; s < net::kMaxClients; ++s) {
        if (!host_client_active(s) || !log_send_to(to, s, shooter_slot, victim_slot)) continue;
        // A client whose reliable queue is full is dropped by the host's world tick, so the entry is not retried.
        if (!host_world_send_to(s, buf, n, true))
            LOG("kills: event %u could NOT be sent to client %d (%llu so far)", static_cast<unsigned>(m.event), s + 1,
                static_cast<unsigned long long>(++g_unsent));
        else if (log_milestone(++g_sent))
            LOG("kills: event %u on %c %u.%u sent to client %d (%llu so far)", static_cast<unsigned>(m.event),
                net::key_letter(m.victim_kind), static_cast<unsigned>(m.victim_a), static_cast<unsigned>(m.victim_b), s + 1,
                static_cast<unsigned long long>(g_sent));
    }
}

/// <summary>SingleMission.dll if its log function can be called: the expected build, and stock or hooked by us.</summary>
HMODULE log_module() {
    static HMODULE checked = nullptr;
    static bool ok = false;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return nullptr;
    if (sm != checked) {
        checked = sm;
        ok = is_expected_build(sm, kSmStamp, kSmSize, "SingleMission.dll (kill log)");
        static constexpr unsigned char kPrologue[9] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08, 0x53, 0x56, 0x57};
        const BYTE* f = static_cast<const BYTE*>(at_rva(sm, kRvaLog));
        if (ok && *f != 0xE9 && std::memcmp(f, kPrologue, sizeof(kPrologue)) != 0) {
            LOG("kills: the log function is not as expected; the host's kills are not in our debrief");
            ok = false;
        }
    }
    return ok ? sm : nullptr;
}

bool call_log(HMODULE sm, const int32_t* entry) {
    __try {
        reinterpret_cast<MissionLog_t>(at_rva(sm, kRvaLog))(at_rva(sm, kRvaMsn), nullptr, entry);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

int __fastcall h_MissionLog(void* msn, void* edx, const int32_t* entry) {
    DetourGuard guard;
    if (guard.closing()) return o_MissionLog(msn, edx, entry);
    const int result = o_MissionLog(msn, edx, entry);
    if (host_world_active()) queue_entry(entry);
    return result;
}

void kill_log_host_tick() {
    static Queued taken[kQueue];  // the game thread's
    const size_t n = take_queue(taken);
    const uint64_t lost = g_overflow.load();
    if (lost != g_overflow_logged) {
        g_overflow_logged = lost;
        LOG("kills: %llu log entries lost: the queue was full", static_cast<unsigned long long>(lost));
    }
    for (size_t i = 0; i < n; ++i) send_entry(taken[i]);
}

void kill_log_client_apply(const uint8_t* data, size_t len) {
    net::LogEntryMsg m;
    if (net::decode(data, len, m) != net::Status::Ok || !client_world_active()) return;
    HMODULE sm = log_module();
    if (!sm) return;
    double pos[3] = {};
    uint32_t victim = kNoId;
    if (m.event == kLogObjectDestroyed)
        victim = world_id_of_key(m.victim_kind, m.victim_a, m.victim_b, pos);
    else if (m.victim_kind == static_cast<uint8_t>(net::KeyKind::Placed) &&
             world_has_structure(m.victim_a, m.victim_b, pos))
        victim = placed_id(m.victim_a, m.victim_b);
    if (victim == kNoId) {
        if (log_milestone(++g_unfound))
            LOG("kills: the host's event %u names %c %u.%u, which is not here; dropped (%llu so far)",
                static_cast<unsigned>(m.event), net::key_letter(m.victim_kind), static_cast<unsigned>(m.victim_a),
                static_cast<unsigned>(m.victim_b), static_cast<unsigned long long>(g_unfound));
        return;
    }
    if (!g_done.first(m.event, {m.victim_kind, m.victim_a, m.victim_b})) return;
    double at[3];
    const uint32_t shooter = m.shooter_kind ? world_id_of_key(m.shooter_kind, m.shooter_a, m.shooter_b, at) : kNoId;
    int weapon = -1;
    if (m.weapon_kind == 1)
        weapon = weapon_id_by_name(m.weapon);
    else if (m.weapon_kind == 2)
        weapon = static_cast<int>(net::kGunWeaponBase + m.gun_id);
    int32_t entry[14];
    build_log_entry(m.event, static_cast<int32_t>(shooter), static_cast<int32_t>(victim), weapon, pos[0], pos[1], entry);
    if (!call_log(sm, entry))
        LOG("kills: the host's event %u NOT logged: the call faulted", static_cast<unsigned>(m.event));
    else if (log_milestone(++g_applied))
        LOG("kills: the host's event %u on %c %u.%u logged: shooter 0x%08lx, weapon %d (%llu so far)",
            static_cast<unsigned>(m.event), net::key_letter(m.victim_kind), static_cast<unsigned>(m.victim_a),
            static_cast<unsigned>(m.victim_b), static_cast<unsigned long>(shooter), weapon,
            static_cast<unsigned long long>(g_applied));
}

void kill_log_reset() {
    AcquireSRWLockExclusive(&g_lock);
    g_queued = 0;
    ReleaseSRWLockExclusive(&g_lock);
    g_overflow = 0;
    g_done.reset();
    g_sent = g_unsent = g_keyless = g_applied = g_unfound = g_overflow_logged = 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
