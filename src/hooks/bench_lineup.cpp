// Bench line-up (developer tool, part of the probe): Ctrl+Shift+B places up to 8 AI aircraft ahead of the player at
// fixed distances, flying in step with it and held in the game's REMOTEOBJECT coast; a second press gives them back to
// the AI. For screenshots of the smart scaling spike. Game thread only; the hotkey thread just sets a request.
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "hooks/bench_lineup_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/session_probe.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kAircraftTimestamp = 0x51d220bd, kAircraftImageSize = 0xc2000;
constexpr DWORD kRemoteMaskRva = 0xb7b28;  // AircraftObject.dll global: the REMOTEOBJECT flag mask
// Aircraft object offsets (network-recon §4.1, §4.2).
constexpr size_t kOffActive = 0x04, kOffFlags = 0xc, kOffPos = 0x38, kOffVel = 0x50, kOffRates = 0xd0,
                 kOffMatrix = 0xdc, kOffAngles = 0x100, kOffHeading2 = 0x150;
constexpr double kDistancesKm[] = {2, 7, 13, 18, 24, 28, 33, 38};
constexpr size_t kMax = sizeof(kDistancesKm) / sizeof(kDistancesKm[0]);
constexpr double kPi = 3.14159265358979323846;

std::atomic<bool> g_request{false};
HMODULE g_ac = nullptr;
uint32_t g_mask = 0;

struct Placed {
    void* obj;
    unsigned long long seq;
    uint32_t orig_flags;
};
Placed g_placed[kMax];  // game thread only
size_t g_count = 0;

struct PlayerHold {
    char* obj = nullptr;
    uint32_t orig_flags = 0;
    float vel[3], m[9], ang[3], h2;
};
PlayerHold g_pl;  // game thread only

struct Ctx {
    const void* player = nullptr;
    size_t n = 0;
    struct Item {
        void* obj;
        unsigned long long seq;
    } items[kMax];
    // release: how many of g_placed are still live and were handed back
    size_t released = 0;
};

void place_cb(const LiveAircraft* list, size_t n, void* vctx) {
    auto& c = *static_cast<Ctx*>(vctx);
    for (size_t i = 0; i < n && c.n < kMax; ++i) {
        if (list[i].is_player || list[i].obj == c.player) continue;
        if (*reinterpret_cast<const volatile int*>(static_cast<const char*>(list[i].obj) + kOffActive) == 0) continue;
        c.items[c.n++] = {list[i].obj, list[i].seq};
    }
}

void release_cb(const LiveAircraft* list, size_t n, void* vctx) {
    auto& c = *static_cast<Ctx*>(vctx);
    for (size_t k = 0; k < g_count; ++k) {
        for (size_t i = 0; i < n; ++i) {
            if (list[i].obj != g_placed[k].obj || list[i].seq != g_placed[k].seq) continue;
            char* o = static_cast<char*>(g_placed[k].obj);
            uint32_t flags;
            std::memcpy(&flags, o + kOffFlags, sizeof(flags));
            flags &= ~(g_mask & ~g_placed[k].orig_flags);  // clear only what we set
            std::memcpy(o + kOffFlags, &flags, sizeof(flags));
            ++c.released;
            break;
        }
    }
}

// Puts placed aircraft i (index into kDistancesKm) at its slot relative to the player's current state.
void put_at_slot(char* o, size_t i, const char* po) {
    double pos[3];
    std::memcpy(pos, po + kOffPos, sizeof(pos));
    const float(&vel)[3] = g_pl.vel;
    const float(&m)[9] = g_pl.m;
    const float(&ang)[3] = g_pl.ang;
    const float h2 = g_pl.h2;
    const double h = static_cast<double>(ang[1]);
    const double fx = std::sin(h), fy = std::cos(h);  // forward on the ground
    const double rx = fy, ry = -fx;                   // right
    const double d = kDistancesKm[i] * 1000.0;
    // Each on its own bearing (10.5 deg left to 10.5 right in 3 deg steps), so no near one hides a far one.
    const double side = d * std::tan((-10.5 + 3.0 * static_cast<double>(i)) * kPi / 180.0);
    const double p[3] = {pos[0] + d * fx + side * rx, pos[1] + d * fy + side * ry, pos[2]};
    const float zero[3] = {};
    std::memcpy(o + kOffRates, zero, sizeof(zero));
    std::memcpy(o + kOffPos, p, sizeof(p));
    std::memcpy(o + kOffVel, vel, sizeof(vel));
    // Turned 90 degrees to the right (flying sideways in step), so the viewer sees each side-on, not tail-on. For a level
    // attitude a yaw about the vertical commutes, so rotating the rows or the columns gives the same matrix.
    float m2[9];
    for (int c = 0; c < 3; ++c) {
        m2[0 * 3 + c] = -m[1 * 3 + c];
        m2[1 * 3 + c] = m[0 * 3 + c];
        m2[2 * 3 + c] = m[2 * 3 + c];
    }
    float ang2[3] = {ang[0], static_cast<float>(h + kPi / 2), ang[2]};
    std::memcpy(o + kOffMatrix, m2, sizeof(m2));
    std::memcpy(o + kOffAngles, ang2, sizeof(ang2));
    std::memcpy(o + kOffHeading2, &h2, sizeof(h2));
}

struct HoldCtx {
    const char* player;
};

void hold_player() {
    const float zero[3] = {};
    char* o = g_pl.obj;
    std::memcpy(o + kOffRates, zero, sizeof(zero));
    std::memcpy(o + kOffVel, g_pl.vel, sizeof(g_pl.vel));
    std::memcpy(o + kOffMatrix, g_pl.m, sizeof(g_pl.m));
    std::memcpy(o + kOffAngles, g_pl.ang, sizeof(g_pl.ang));
    std::memcpy(o + kOffHeading2, &g_pl.h2, sizeof(g_pl.h2));
}

void hold_cb(const LiveAircraft* list, size_t n, void* vctx) {
    const auto& c = *static_cast<HoldCtx*>(vctx);
    for (size_t k = 0; k < g_count; ++k)
        for (size_t i = 0; i < n; ++i)
            if (list[i].obj == g_placed[k].obj && list[i].seq == g_placed[k].seq) {
                put_at_slot(static_cast<char*>(g_placed[k].obj), k, c.player);
                break;
            }
}

void do_place(void* player) {
    Ctx c;
    c.player = player;
    probe_with_aircraft(place_cb, &c);
    if (c.n == 0) {
        LOG("bench line-up: no other aircraft is live");
        return;
    }
    const char* po = static_cast<const char*>(player);
    g_count = 0;
    g_pl.obj = static_cast<char*>(player);
    std::memcpy(&g_pl.orig_flags, g_pl.obj + kOffFlags, sizeof(g_pl.orig_flags));
    std::memcpy(g_pl.vel, po + kOffVel, sizeof(g_pl.vel));
    std::memcpy(g_pl.m, po + kOffMatrix, sizeof(g_pl.m));
    std::memcpy(g_pl.ang, po + kOffAngles, sizeof(g_pl.ang));
    std::memcpy(&g_pl.h2, po + kOffHeading2, sizeof(g_pl.h2));
    const uint32_t pflags = g_pl.orig_flags | g_mask;
    std::memcpy(g_pl.obj + kOffFlags, &pflags, sizeof(pflags));
    for (size_t i = 0; i < c.n; ++i) {
        char* o = static_cast<char*>(c.items[i].obj);
        uint32_t orig;
        std::memcpy(&orig, o + kOffFlags, sizeof(orig));
        const uint32_t flags = orig | g_mask;
        std::memcpy(o + kOffFlags, &flags, sizeof(flags));
        put_at_slot(o, i, po);
        g_placed[g_count++] = {c.items[i].obj, c.items[i].seq, orig};
    }
    LOG("bench line-up: %zu aircraft at 2..38 km", g_count);
}

void do_release() {
    Ctx c;
    probe_with_aircraft(release_cb, &c);
    LOG("bench line-up: released %zu", c.released);
    if (g_pl.obj) {
        uint32_t flags;
        std::memcpy(&flags, g_pl.obj + kOffFlags, sizeof(flags));
        flags &= ~(g_mask & ~g_pl.orig_flags);
        std::memcpy(g_pl.obj + kOffFlags, &flags, sizeof(flags));
        g_pl.obj = nullptr;
    }
    g_count = 0;
}

void on_step(void* aircraft, float, bool is_player) {
    if (!is_player) return;
    if (bench::state_is_stale(g_pl.obj, aircraft)) {  // a new flight: the old objects are freed, so touch nothing
        g_count = 0;
        g_pl.obj = nullptr;
        LOG("bench line-up: dropped, the flight changed");
    }
    if (!g_request.exchange(false)) {
        if (g_count > 0) {  // hold the line-up rigidly ahead of the player, whatever it does
            if (g_pl.obj) hold_player();
            HoldCtx h{static_cast<const char*>(aircraft)};
            probe_with_aircraft(hold_cb, &h);
        }
        return;
    }
    if (session_live() || replay_active()) {
        LOG("bench line-up: ignored while a network session or replay runs");
        return;
    }
    if (!g_mask) std::memcpy(&g_mask, reinterpret_cast<const char*>(g_ac) + kRemoteMaskRva, sizeof(g_mask));
    if (!g_mask) {
        LOG("bench line-up: REMOTEOBJECT mask not set yet");
        return;
    }
    if (g_count > 0)
        do_release();
    else
        do_place(aircraft);
}

}  // namespace

void bench_lineup_request() { g_request.store(true); }

void bench_lineup_on_modules_loaded() {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return;
    g_ac = GetModuleHandleW(L"AircraftObject.dll");
    if (!is_expected_build(g_ac, kAircraftTimestamp, kAircraftImageSize, "AircraftObject.dll")) {
        LOG("bench line-up: off (AircraftObject.dll is not the expected build)");
        return;
    }
    if (sim_register_step_callback(on_step))
        LOG("bench line-up: on (Ctrl+Shift+B places up to 8 AI aircraft ahead of the player and holds them there; again releases them)");
    else
        LOG("bench line-up: no free step callback slot");
}

}  // namespace LazyWorks::SF2Patch::hooks
