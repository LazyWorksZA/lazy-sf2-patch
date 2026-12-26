// The host wakes a base (AAA, SAM, radar) and keeps it awake for any joined pilot's jet; the game does so only for the
// host's own. Fixed RVAs, July 2013 build only. See lazy-sf2-recon.
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>

#include "hooks/base_wake_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/world_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kRvaMsn = 0xa67c0;
constexpr DWORD kRvaStructureWake = 0x357d0, kRvaAirfieldWake = 0x65e00;
constexpr size_t kMsnWake = 0x8c, kMsnSleep = 0x90;  // metres
constexpr size_t kAreaFlags = 0x10, kAreaPos = 0x98, kAreaRadius = 0xa8, kAreaTimer = 0xe0, kAreaCursor = 0xe8,
                 kAreaCount = 0xec, kAreaArray = 0xf8, kAreaAirfield = 0xfc, kAircraftPos = 0x38;
constexpr uint32_t kAwakeBit = 8;
constexpr int kMaxStructures = 4096, kMaxAreas = 8192;

using Wake_t = void(__fastcall*)(void* self, void* edx, int on);

SRWLOCK g_lock = SRWLOCK_INIT;
WakeJet g_jets[net::kMaxClients];  // guarded by g_lock
int g_njets = 0;                   // guarded by g_lock
std::atomic<bool> g_woke[kMaxAreas];
std::atomic<uint32_t> g_woke_count{0};
std::atomic<uint32_t> g_fault_count{0};
std::atomic<HMODULE> g_sm{nullptr};  // SingleMission.dll, set before its area hook is made

/// <summary>What one update of an area needs to decide.</summary>
struct Area {
    bool awake;
    double x, y;
    float radius, wake, sleep;
};

bool read_area_state(const BYTE* area, const BYTE* msn, Area* a) {
    __try {
        uint32_t flags;
        std::memcpy(&flags, area + kAreaFlags, sizeof(flags));
        a->awake = (flags & kAwakeBit) != 0;
        std::memcpy(&a->x, area + kAreaPos, sizeof(a->x));
        std::memcpy(&a->y, area + kAreaPos + sizeof(double), sizeof(a->y));
        std::memcpy(&a->radius, area + kAreaRadius, sizeof(a->radius));
        std::memcpy(&a->wake, msn + kMsnWake, sizeof(a->wake));
        std::memcpy(&a->sleep, msn + kMsnSleep, sizeof(a->sleep));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game's own wake step (the structures, the awake bit, the sleep timer, the airfield), with its cursor over the
// structures. On false the original gets the call unchanged; a fault after the awake bit is set (in the airfield's wake)
// leaves the area awake, an earlier one leaves it asleep.
bool wake_area(BYTE* area, Wake_t structure_wake, Wake_t airfield_wake) {
    __try {
        const int& count = *reinterpret_cast<const int*>(area + kAreaCount);
        int& cursor = *reinterpret_cast<int*>(area + kAreaCursor);
        short* const* const array = *reinterpret_cast<short* const* const*>(area + kAreaArray);
        if (count < 0 || count > kMaxStructures || (count > 0 && !array)) return false;
        cursor = count > 0 ? 0 : -1;
        while (cursor >= 0 && cursor < count) {
            short* const structure = array[cursor];
            if (*structure != 0) structure_wake(structure, nullptr, 1);
            if (cursor < count) ++cursor;
        }
        *reinterpret_cast<uint32_t*>(area + kAreaFlags) |= kAwakeBit;
        *reinterpret_cast<float*>(area + kAreaTimer) = 0.0f;
        void* const airfield = *reinterpret_cast<void* const*>(area + kAreaAirfield);
        if (airfield) airfield_wake(airfield, nullptr, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void clear_timer(BYTE* area) {
    __try {
        *reinterpret_cast<float*>(area + kAreaTimer) = 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool read_pos(const void* aircraft, WakeJet* jet) {
    __try {
        std::memcpy(&jet->x, static_cast<const BYTE*>(aircraft) + kAircraftPos, sizeof(jet->x));
        std::memcpy(&jet->y, static_cast<const BYTE*>(aircraft) + kAircraftPos + sizeof(double), sizeof(jet->y));
        return std::isfinite(jet->x) && std::isfinite(jet->y);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void note_wake(const void* msn, const void* area) {
    const int index = world_area_index(msn, area);
    if (index < 0 || index >= kMaxAreas || g_woke[index].exchange(true)) return;
    const uint32_t n = g_woke_count.fetch_add(1) + 1;
    if (log_milestone(n)) LOG("bases: area %d woke for a joined pilot (%u so far)", index, n);
}

void note_wake_failed(const void* msn, const void* area) {
    const uint32_t n = g_fault_count.fetch_add(1) + 1;
    if (log_milestone(n))
        LOG("bases: the wake step of area %d failed: unexpected data or a fault (%u so far)", world_area_index(msn, area), n);
}

}  // namespace

AreaUpdate_t o_AreaUpdate = nullptr;

// On the game's worker threads, one call per area and update: the jets are copied out, and no lock is held in game code.
void __fastcall h_AreaUpdate(void* area, void* edx, float dt, int moving) {
    DetourGuard guard;
    if (guard.closing() || !host_world_active()) return o_AreaUpdate(area, edx, dt, moving);
    WakeJet jets[net::kMaxClients];
    AcquireSRWLockShared(&g_lock);
    const int n = g_njets;
    std::memcpy(jets, g_jets, sizeof(jets));
    ReleaseSRWLockShared(&g_lock);
    HMODULE sm = n > 0 ? g_sm.load(std::memory_order_acquire) : nullptr;
    BYTE* const a = static_cast<BYTE*>(area);
    const BYTE* const msn = sm ? static_cast<const BYTE*>(at_rva(sm, kRvaMsn)) : nullptr;
    Area s{};
    if (!msn || !read_area_state(a, msn, &s)) return o_AreaUpdate(area, edx, dt, moving);
    const AreaStep step = area_step(moving != 0, s.awake, s.x, s.y, s.radius, jets, n, s.wake, s.sleep);
    if (step == AreaStep::Stock) return o_AreaUpdate(area, edx, dt, moving);
    if (step == AreaStep::Wake) {
        if (!wake_area(a, reinterpret_cast<Wake_t>(at_rva(sm, kRvaStructureWake)),
                       reinterpret_cast<Wake_t>(at_rva(sm, kRvaAirfieldWake)))) {
            note_wake_failed(msn, area);
            return o_AreaUpdate(area, edx, dt, moving);
        }
        note_wake(msn, area);
    }
    o_AreaUpdate(area, edx, dt, 0);  // not moving: the game neither wakes nor puts the area to sleep
    clear_timer(a);                  // as the game does while a jet keeps the area awake
}

void base_wake_module(HMODULE sm) { g_sm.store(sm, std::memory_order_release); }

void base_wake_tick() {
    WakeJet jets[net::kMaxClients] = {};
    int n = 0;
    for (int s = 0; s < net::kMaxClients; ++s) {
        const void* const obj = host_avatar_object(s);
        if (obj && read_pos(obj, &jets[n])) ++n;
    }
    AcquireSRWLockExclusive(&g_lock);
    std::memcpy(g_jets, jets, sizeof(g_jets));
    g_njets = n;
    ReleaseSRWLockExclusive(&g_lock);
}

void base_wake_reset() {
    AcquireSRWLockExclusive(&g_lock);
    g_njets = 0;
    ReleaseSRWLockExclusive(&g_lock);
    for (auto& w : g_woke) w = false;
    g_woke_count = 0;
    g_fault_count = 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
