// The live missiles of players on this PC that need their shooter's radar, and the log of how they guide. Game thread
// only. No vtable calls: the callers checked that MissileObject is the build we know. See lazy-sf2-recon.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "hooks/hooks.h"
#include "log.h"
#include "net/radar_follow.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr size_t kObjActive = 0x04, kObjId = 0x08;
constexpr size_t kMisPos = 0x20, kMisWvel = 0x38, kMisShooter = 0x100, kMisGuideFlags = 0x178, kMisTarget = 0x198;
constexpr uint32_t kSteering = 0x8, kNoTarget = 0xffffffffu;
constexpr int kTracedPerFlight = 8;  // missiles with a line a second ...
constexpr double kTracedFor = 15.0;  // ... for this long

struct MissileNow {
    int active = 0;
    uint32_t id = 0, target = kNoTarget, flags = 0;
    const void* shooter = nullptr;
    double pos[3] = {};
    float vel[3] = {};
};
bool read_missile_now(const void* missile, MissileNow* m) {
    __try {
        const BYTE* o = static_cast<const BYTE*>(missile);
        std::memcpy(&m->active, o + kObjActive, 4);
        std::memcpy(&m->id, o + kObjId, 4);
        std::memcpy(&m->shooter, o + kMisShooter, 4);
        std::memcpy(&m->target, o + kMisTarget, 4);
        std::memcpy(&m->flags, o + kMisGuideFlags, 4);
        std::memcpy(m->pos, o + kMisPos, sizeof(m->pos));
        std::memcpy(m->vel, o + kMisWvel, sizeof(m->vel));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

net::RadarMissiles g_missiles;
uint32_t g_epoch = 0;
int g_noted = 0;  // this flight

void check_epoch() {
    if (g_epoch == sim_player_change_epoch()) return;
    g_epoch = sim_player_change_epoch();
    g_missiles.clear();
    g_noted = 0;
}

/// <summary>The range to the launch target and how far off it the missile flies; unchanged while it is not here.</summary>
void measure(net::RadarMissile& e, const MissileNow& m) {
    if (e.launch_target == kNoTarget) return;
    const void* target = world_object_of_id(e.launch_target);
    double pos[3];
    uint32_t id = 0;
    bool alive = false;
    if (!target || !world_object_state(target, pos, &id, &alive) || id != e.launch_target) return;
    double d[3], dot = 0, v2 = 0, d2 = 0;
    for (int i = 0; i < 3; ++i) {
        d[i] = pos[i] - m.pos[i];
        dot += d[i] * m.vel[i];
        v2 += static_cast<double>(m.vel[i]) * m.vel[i];
        d2 += d[i] * d[i];
    }
    e.range = std::sqrt(d2);
    const double len = std::sqrt(v2 * d2);
    e.off_deg = len > 0 ? std::acos(std::clamp(dot / len, -1.0, 1.0)) * 180.0 / 3.14159265358979323846 : 0;
}

struct Text {
    char s[96];
};
Text range_text(const net::RadarMissile& e) {
    Text t{};
    if (e.range < 0)
        std::snprintf(t.s, sizeof(t.s), "range unknown");
    else
        std::snprintf(t.s, sizeof(t.s), "%.0f m, %.0f deg off", e.range, e.off_deg);
    return t;
}

void log_change(const net::RadarMissile& e, const char* what, double now) {
    int stage = 0;
    uint32_t on = kNoTarget;
    char radar[48] = "not readable";
    if (world_object_radar(e.shooter, &stage, &on))
        std::snprintf(radar, sizeof(radar), "stage %d, %s", stage,
                      e.launch_target != kNoTarget && on == e.launch_target ? "on its target" : "not on its target");
    LOG("radar missile: %s of avatar %p: %s after %.1f s: %s; the shooter's radar: %s", e.weapon, e.shooter, what,
        now - e.start, range_text(e).s, radar);
}

}  // namespace

void radar_missile_note(void* missile, const char* weapon) {
    check_epoch();
    MissileNow m;
    if (!missile || !read_missile_now(missile, &m)) return;
    net::RadarMissile e;
    e.missile = missile;
    e.id = m.id;
    e.shooter = m.shooter;
    e.target = e.launch_target = m.target;
    std::snprintf(e.weapon, sizeof(e.weapon), "%s", weapon);
    e.start = sim_game_time();
    e.next_line = e.start + 1.0;
    e.traced = g_noted++ < kTracedPerFlight;
    measure(e, m);
    g_missiles.add(e);
    log_change(e, m.target == kNoTarget ? "noted without a target" : "noted", e.start);
}

void radar_missiles_tick(double now) {
    check_epoch();
    g_missiles.step([now](net::RadarMissile& e) {
        MissileNow m;
        if (!read_missile_now(e.missile, &m) || m.id != e.id || m.shooter != e.shooter || !m.active) {
            log_change(e, "ended", now);
            return false;
        }
        e.target = m.target;
        measure(e, m);
        const bool steering = (m.flags & kSteering) != 0;
        if (steering && !e.was_guiding) {
            e.was_guiding = true;
            log_change(e, "guiding", now);
        }
        if (m.target == kNoTarget && e.launch_target != kNoTarget && !e.lost) {
            e.lost = true;
            log_change(e, "lost its target", now);
        }
        if (e.traced && now >= e.next_line && now - e.start < kTracedFor + 0.5) {
            e.next_line += 1.0;
            LOG("radar missile: %s of avatar %p: %.0f s: %s, steering %s", e.weapon, e.shooter, now - e.start,
                range_text(e).s, steering ? "yes" : "no");
        }
        return true;
    });
}

bool radar_missile_guides(const void* avatar, uint32_t target) {
    check_epoch();
    return g_missiles.guides(avatar, target);
}

}  // namespace LazyWorks::SF2Patch::hooks
