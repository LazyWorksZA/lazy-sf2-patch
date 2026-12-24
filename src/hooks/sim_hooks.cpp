// Simulation step hook and game clock: hooks the aircraft's Update(dt) (once per sim step, game thread, not while
// paused), advances the clock for the player's aircraft and calls the registered "after Update" callbacks.
// Installed and removed by the aircraft tracker; state is game-thread only except the callback slots.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/player_epoch.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kUpdateRva = 0x466c0;  // AircraftObject::Update
// ObjectManager.dll: the Update pass, one call per simulation step (thiscall(mgr, float dt)); see lazy-sf2-recon
// recon-notes section 18.3 and section 20.1.4.
constexpr DWORD kPassTimestamp = 0x51d21fa8;
constexpr DWORD kPassImageSize = 0x28000;
constexpr DWORD kPassRva = 0x2ab0;
constexpr BYTE kPassPrologue[9] = {0x55, 0x8b, 0xec, 0x51, 0xd9, 0x45, 0x08, 0x56, 0x57};
constexpr int kMaxCallbacks = 12;
constexpr int kMaxClockCallbacks = 12;
constexpr uint64_t kLiveSteps = 2;  // the player's last Update is at most this many clock steps old
constexpr unsigned kDtStatSteps = 300;
constexpr ULONGLONG kRevalidateMs = 1000;  // re-check the cached player under the lock this often
constexpr ULONGLONG kStaleMs = 250;        // no player step for this long while others update: cache suspect
constexpr ULONGLONG kRetryMs = 50;         // minimum gap between lock-taking refresh attempts

using Update_t = void(__fastcall*)(void* self, void* edx, float dt);
Update_t o_Update = nullptr;
using Pass_t = void(__fastcall*)(void* self, void* edx, float dt);
Pass_t o_Pass = nullptr;
HMODULE g_pass_module = nullptr;
std::atomic<bool> g_clock_on_pass{false};

std::atomic<SimStepCallback> g_callbacks[kMaxCallbacks];
std::atomic<int> g_callback_count{0};
std::atomic<SimClockCallback> g_clock_callbacks[kMaxClockCallbacks];
std::atomic<int> g_clock_callback_count{0};
std::atomic<bool> g_run_active{false};

// Game thread only.
double g_game_time = 0;
uint64_t g_steps = 0;
void* g_player = nullptr;  // cached player aircraft, or null
PlayerEpoch g_pe;  // cur_seq = construction seq of the cached player; lost = it has been destroyed
uint64_t g_player_step = 0;  // g_steps + 1 at the player's last Update; 0 = not since it was found
JetLatch g_jet;  // the cached player was live and no longer is (lost, or a wreck that stopped stepping)
ULONGLONG g_last_player_tick = 0;  // tick of the last player step
ULONGLONG g_last_validate = 0;     // tick of the last refresh or validation
uint32_t g_player_gen = 0;         // g_aircraft_generation when the cache was last refreshed or validated
double g_next_log = 1.0;

// dt statistics over the first kDtStatSteps player steps.
unsigned g_dt_n = 0;
double g_dt_min = 0, g_dt_max = 0, g_dt_sum = 0;

struct PlayerCtx {
    void* obj = nullptr;  // out when refreshing; in when validating
    uint64_t seq = 0;
    bool validate = false;  // in: only check that obj and seq are still listed and still the player
    bool found = false;
};

// Runs under the table's shared lock: reads only, no logging.
void player_cb(const LiveAircraft* list, size_t n, void* vctx) {
    auto& c = *static_cast<PlayerCtx*>(vctx);
    if (c.validate) {
        for (size_t i = 0; i < n; ++i) {
            if (list[i].obj == c.obj && list[i].seq == c.seq && list[i].is_player) c.found = true;
        }
        return;
    }
    for (size_t i = 0; i < n; ++i) {
        if (list[i].is_player) {
            c.obj = list[i].obj;
            c.seq = list[i].seq;
            c.found = true;
            return;
        }
    }
}

// Applies the result of a table lookup to the cache. Outside the lock, so it may log.
void apply_player(const PlayerCtx& c) {
    if (c.found) {
        if (g_pe.cur_seq != 0 && c.seq != g_pe.cur_seq) {
            // The table emptied and refilled while no step noticed (mission end, then a new load): a loss, then a
            // new player.
            LOG("sim: player lost (destroyed); a new player was chosen");
        }
        if (c.seq != g_pe.cur_seq) {
            g_player_step = 0;
            g_jet.reset();  // the last jet's end is not this one's
        }
        g_player = c.obj;
        g_pe.on_found(c.seq);  // the tracker logs "player chosen"
        return;
    }
    g_player = nullptr;
    if (g_pe.on_lost()) {
        LOG("sim: player lost (destroyed); unknown until the aircraft table empties and a new one is constructed");
    }
}

// Slow path: the cache is empty or suspect. Takes the table lock, so callers throttle it by tick.
void refresh_player(ULONGLONG now) {
    g_last_validate = now;
    const uint32_t gen = g_aircraft_generation.load(std::memory_order_acquire);  // before the table read
    PlayerCtx c;
    probe_with_aircraft(player_cb, &c);
    g_player_gen = gen;
    apply_player(c);
    g_last_player_tick = now;
}

void report_dt_stats() {
    LOG("sim: dt over the first %u player steps: min %.2f ms, max %.2f ms, mean %.2f ms", kDtStatSteps,
        g_dt_min * 1000.0, g_dt_max * 1000.0, g_dt_sum / kDtStatSteps * 1000.0);
}

// Checks the cached player under the probe lock. False if it is gone (the cache is cleared).
bool validate_player(ULONGLONG now) {
    g_last_validate = now;
    g_player_gen = g_aircraft_generation.load(std::memory_order_acquire);
    PlayerCtx c;
    c.obj = g_player;
    c.seq = g_pe.cur_seq;
    c.validate = true;
    probe_with_aircraft(player_cb, &c);
    if (!c.found) apply_player(c);  // destroyed (or its address was reused): the player is now unknown
    return c.found;
}

void advance_clock(float dt) {
    g_game_time += static_cast<double>(dt);
    ++g_steps;
    if (g_dt_n < kDtStatSteps) {
        const double d = static_cast<double>(dt);
        if (g_dt_n == 0 || d < g_dt_min) g_dt_min = d;
        if (g_dt_n == 0 || d > g_dt_max) g_dt_max = d;
        g_dt_sum += d;
        if (++g_dt_n == kDtStatSteps) report_dt_stats();
    }
    if (g_run_active.load(std::memory_order_relaxed) && g_game_time >= g_next_log) {
        LOG("sim: t=%.1fs steps=%llu", g_game_time, static_cast<unsigned long long>(g_steps));
        g_next_log = static_cast<double>(static_cast<long long>(g_game_time)) + 1.0;
    }
}

void run_clock_callbacks(float dt) {
    if (g_jet.update(sim_live_player_object() != nullptr)) LOG("sim: player jet gone; the clock and the network keep running");
    const int n = g_clock_callback_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (SimClockCallback cb = g_clock_callbacks[i].load(std::memory_order_relaxed)) cb(dt);
    }
}

// The player is cached from the tracker's is_player flag and never replaced by another aircraft. Re-check it under
// the probe lock only when needed (once per second, destroy generation changed, or it stopped stepping), throttled.
void __fastcall h_Update(void* self, void* edx, float dt) {
    DetourGuard guard;
    o_Update(self, edx, dt);
    if (guard.closing()) return;
    const bool on_pass = g_clock_on_pass.load(std::memory_order_relaxed);
    bool is_player = false;
    if (self == g_player && self) {
        is_player = true;
        const ULONGLONG now = GetTickCount64();
        g_last_player_tick = now;
        const uint32_t gen = g_aircraft_generation.load(std::memory_order_acquire);
        // An aircraft was destroyed (or an address reused) since the last check: the cached pointer may now
        // belong to a new aircraft, so check at once instead of waiting for the periodic re-check.
        if (gen != g_player_gen || now - g_last_validate >= kRevalidateMs) {
            if (!validate_player(now)) is_player = false;
        }
    } else {
        // Another aircraft: go to the lock only when no player is cached, none stepped lately, or an aircraft was
        // destroyed since the last check (the cached player may be the one that went: it never steps again).
        const ULONGLONG now = GetTickCount64();
        const bool changed = g_aircraft_generation.load(std::memory_order_acquire) != g_player_gen;
        // After a loss, look again only when the generation changed: a new player needs the table to empty and
        // refill, and both bump it.
        const bool need = g_player ? (changed || now - g_last_player_tick >= kStaleMs) : (!g_pe.lost || changed);
        if (need && now - g_last_validate >= kRetryMs) {
            refresh_player(now);
            is_player = self == g_player && self;
        }
    }
    if (is_player) {
        if (!on_pass) advance_clock(dt);  // fallback: the clock follows the player's Update
        g_player_step = g_steps + 1;
    }
    const int n = g_callback_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (SimStepCallback cb = g_callbacks[i].load(std::memory_order_relaxed)) cb(self, dt, is_player);
    }
    if (is_player && !on_pass) run_clock_callbacks(dt);
}

// The ObjectManager Update pass: once per simulation step, whether or not the player's jet still steps.
void __fastcall h_Pass(void* self, void* edx, float dt) {
    DetourGuard guard;
    o_Pass(self, edx, dt);
    if (guard.closing()) return;
    if (!g_clock_on_pass.load(std::memory_order_relaxed)) return;
    // Only in a flight: a player is cached, or one was lost or the table emptied since one was found (the clock goes on until the next is found).
    if (!g_pe.in_flight(g_player != nullptr)) return;
    const ULONGLONG now = GetTickCount64();
    if (g_player) {
        const uint32_t gen = g_aircraft_generation.load(std::memory_order_acquire);
        if (gen != g_player_gen || now - g_last_validate >= kRevalidateMs) validate_player(now);
    }
    advance_clock(dt);
    run_clock_callbacks(dt);
}

}  // namespace

bool sim_player_known() { return g_player != nullptr; }

void sim_player_retarget() {
    g_player = nullptr;
    g_pe.retarget();
    g_last_validate = 0;
}
void sim_player_flight_end() {
    g_player = nullptr;
    g_pe.on_flight_end();
    g_last_validate = 0;
}
uint32_t sim_player_epoch() { return g_pe.epoch; }
uint32_t sim_player_change_epoch() { return g_pe.change; }
double sim_game_time() { return g_game_time; }

bool sim_register_step_callback(SimStepCallback cb) {
    if (!cb) return false;
    for (int i = 0; i < kMaxCallbacks; ++i) {
        SimStepCallback expected = nullptr;
        if (g_callbacks[i].compare_exchange_strong(expected, cb) || expected == cb) {
            int cur = g_callback_count.load();
            while (cur < i + 1 && !g_callback_count.compare_exchange_weak(cur, i + 1, std::memory_order_release)) {
            }
            return true;
        }
    }
    return false;
}

bool sim_register_clock_callback(SimClockCallback cb) {
    if (!cb) return false;
    for (int i = 0; i < kMaxClockCallbacks; ++i) {
        SimClockCallback expected = nullptr;
        if (g_clock_callbacks[i].compare_exchange_strong(expected, cb) || expected == cb) {
            int cur = g_clock_callback_count.load();
            while (cur < i + 1 &&
                   !g_clock_callback_count.compare_exchange_weak(cur, i + 1, std::memory_order_release)) {
            }
            return true;
        }
    }
    return false;
}

void sim_set_run_active(bool active) { g_run_active.store(active, std::memory_order_relaxed); }

void sim_clear_callbacks() {
    g_run_active.store(false, std::memory_order_relaxed);
    g_callback_count.store(0, std::memory_order_release);
    g_clock_callback_count.store(0, std::memory_order_release);
    for (auto& c : g_callbacks) c.store(nullptr);
    for (auto& c : g_clock_callbacks) c.store(nullptr);
}

namespace {
void pass_remove() {
    g_clock_on_pass.store(false);
    if (g_pass_module) {
        mp_hook_remove(L"ObjectManager.dll", g_pass_module, at_rva(g_pass_module, kPassRva));  // not created is expected
        g_pass_module = nullptr;
    }
}

// Hooks the Update pass; false (the clock stays on the player's Update) if the module or build is not as expected.
bool pass_install() {
    pass_remove();
    HMODULE m = GetModuleHandleW(L"ObjectManager.dll");
    if (!m || !is_expected_build(m, kPassTimestamp, kPassImageSize, "ObjectManager.dll")) return false;
    if (std::memcmp(at_rva(m, kPassRva), kPassPrologue, sizeof(kPassPrologue)) != 0) {
        LOG("sim: ObjectManager Update pass: unexpected prologue; the pass hook is disabled");
        return false;
    }
    if (!mp_hook_create(L"ObjectManager.dll", m, at_rva(m, kPassRva), reinterpret_cast<void*>(&h_Pass),
                        reinterpret_cast<void**>(&o_Pass), "ObjectManager Update pass")) {
        return false;
    }
    g_pass_module = m;
    g_clock_on_pass.store(true);
    return true;
}
}  // namespace

bool sim_install(HMODULE aircraft_dll) {
    const bool ok = mp_hook_create(L"AircraftObject.dll", aircraft_dll, at_rva(aircraft_dll, kUpdateRva),
                                   reinterpret_cast<void*>(&h_Update), reinterpret_cast<void**>(&o_Update),
                                   "AircraftObject Update");
    if (!ok) return false;
    static bool logged = false;
    const bool on_pass = pass_install();
    if (!logged) {
        logged = true;
        LOG(on_pass ? "sim: game clock on the object update pass"
                    : "sim: the object update pass is not hooked; the game clock follows the player's aircraft Update");
    }
    LOG("sim: game clock and step callbacks on (aircraft Update hook)");
    return true;
}

void sim_remove(HMODULE aircraft_dll) {
    mp_hook_remove(L"AircraftObject.dll", aircraft_dll, at_rva(aircraft_dll, kUpdateRva));  // not created is expected
    pass_remove();
}

bool sim_player_jet_gone() { return g_jet.gone; }
bool sim_clock_on_pass() { return g_clock_on_pass.load(std::memory_order_relaxed); }

void* sim_player_object() { return g_player; }

void* sim_live_player_object() {
    return g_player && g_player_step != 0 && g_steps + 1 - g_player_step <= kLiveSteps ? g_player : nullptr;
}

}  // namespace LazyWorks::SF2Patch::hooks
