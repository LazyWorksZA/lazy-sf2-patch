// The flak of the AI: the host sends each burst's gun type, place and time, and a joined PC plays its effect and sound.
// No explosion is queued there, so it does no damage. See lazy-sf2-recon: kb/ai-guns.md.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <unordered_set>

#include "hooks/flak.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/flak_watch.h"
#include "net/missile_path.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

// ---- host ----

struct Noted {
    uint32_t gun;
    double pos[3];
    float delay;
};
constexpr size_t kInbox = 256;  // bursts of one simulation step
SRWLOCK g_inbox_lock = SRWLOCK_INIT;
Noted g_inbox[kInbox];  // guarded by g_inbox_lock: the game queues explosions on worker threads too
size_t g_inbox_n = 0;
uint64_t g_inbox_full = 0;
std::atomic<bool> g_hosting = false;

net::FlakWatch g_watch;
uint64_t g_sent = 0;

size_t drain(Noted (&out)[kInbox]) {
    AcquireSRWLockExclusive(&g_inbox_lock);
    const size_t n = g_inbox_n;
    std::memcpy(out, g_inbox, n * sizeof(Noted));
    g_inbox_n = 0;
    ReleaseSRWLockExclusive(&g_inbox_lock);
    return n;
}

void send_bursts(double now, const net::FlakBurstRec* r, size_t n) {
    uint8_t buf[sizeof(net::FlakBurstsHead) + net::kFlakBurstsMax * sizeof(net::FlakBurstRec)];
    const size_t len = net::encode_flak_bursts(net::path_ms(now), r, n, buf, sizeof(buf));
    if (!len || !host_world_send_all(buf, len, false)) return;
    for (size_t i = 0; i < n; ++i)
        if (log_milestone(++g_sent))
            LOG("flak: host sends gun type %u (%llu so far)", static_cast<unsigned>(r[i].gun),
                static_cast<unsigned long long>(g_sent));
}

// ---- joined PC ----

net::FlakQueue g_queue;
uint64_t g_played = 0, g_left_out = 0, g_refused = 0;
std::unordered_set<uint32_t> g_no_burst;  // gun types that were logged

// The base of an image that is the build we know, else 0. The stamp is checked once per loaded image. Game thread.
struct Image {
    const wchar_t* module;
    const char* label;
    DWORD stamp, size;
    HMODULE seen = nullptr;
    uintptr_t checked = 0;
    uintptr_t base() {
        HMODULE m = GetModuleHandleW(module);
        if (m != seen) {
            seen = m;
            checked = m && is_expected_build(m, stamp, size, label) ? reinterpret_cast<uintptr_t>(m) : 0;
        }
        return checked;
    }
};
Image g_bullets{L"BulletObject.dll", "BulletObject.dll (flak)", 0x51d22099, 0x32000};
Image g_world{L"WorldManager.dll", "WorldManager.dll (flak)", 0x51d21f8f, 0x1e000};

constexpr uintptr_t kParticles = 0x192b0, kSounds = 0x192b4;  // WorldManager's service pointers
constexpr size_t kPlayEffect = 0x3c, kPlaySound = 0x5c;        // vtable slots, thiscall

using PlayEffect_t = int(__fastcall*)(void* self, void* edx, int* handle, int effect, const double* pos);
using PlaySound_t = void(__fastcall*)(void* self, void* edx, int* handle, int sound, const double* pos, int, int);

void* slot_of(void* service, size_t slot) {
    return *reinterpret_cast<void**>(*static_cast<uintptr_t*>(service) + slot);
}

enum class Outcome { Failed, LeftOut, Played };

// The game's services lock and cull by distance themselves. LeftOut: the particle service did not take the effect.
Outcome play_services(uintptr_t world, const FlakLook& look, const double* pos) {
    __try {
        void* const particles = *reinterpret_cast<void**>(world + kParticles);
        void* const sounds = *reinterpret_cast<void**>(world + kSounds);
        if (!particles || !sounds) return Outcome::Failed;
        const bool taken = look.effect == -1 || reinterpret_cast<PlayEffect_t>(slot_of(particles, kPlayEffect))(
                                                    particles, nullptr, nullptr, look.effect, pos) != 0;
        if (look.sound != -1)
            reinterpret_cast<PlaySound_t>(slot_of(sounds, kPlaySound))(sounds, nullptr, nullptr, look.sound, pos, 0, 0);
        return taken ? Outcome::Played : Outcome::LeftOut;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return Outcome::Failed;
    }
}

void play(uint16_t gun, const double* pos) {
    FlakLook look;
    const uintptr_t bullets = g_bullets.base(), world = g_world.base();
    const Outcome outcome =
        bullets && world && flak_look_at(bullets, gun, &look) ? play_services(world, look, pos) : Outcome::Failed;
    if (outcome == Outcome::LeftOut) {
        ++g_left_out;
        return;
    }
    if (outcome == Outcome::Played) {
        if (log_milestone(++g_played))
            LOG("flak: plays a burst of gun type %u (%llu so far)", static_cast<unsigned>(gun),
                static_cast<unsigned long long>(g_played));
        return;
    }
    ++g_refused;
    if (g_no_burst.insert(gun).second) LOG("flak: gun type %u has no burst here: REFUSED", static_cast<unsigned>(gun));
}

}  // namespace

void flak_note(const void* rec) {
    if (!g_hosting.load(std::memory_order_relaxed)) return;
    const auto* r = static_cast<const uint8_t*>(rec);
    uint32_t weapon = 0;
    int32_t effect = -1, sound = -1;
    std::memcpy(&weapon, r + 0x34, 4);
    std::memcpy(&effect, r + 0x40, 4);
    std::memcpy(&sound, r + 0x44, 4);
    if (!net::is_flak_burst(weapon, effect, sound)) return;
    Noted n{weapon - net::kGunWeaponBase, {}, 0};
    std::memcpy(n.pos, r, sizeof(n.pos));
    std::memcpy(&n.delay, r + 0x30, 4);
    AcquireSRWLockExclusive(&g_inbox_lock);
    if (g_inbox_n < kInbox)
        g_inbox[g_inbox_n++] = n;
    else
        ++g_inbox_full;
    ReleaseSRWLockExclusive(&g_inbox_lock);
}

void flak_host_tick(double now) {
    const bool active = host_world_active();
    g_hosting.store(active, std::memory_order_relaxed);
    Noted noted[kInbox];
    const size_t n = drain(noted);
    if (!active) {  // nobody to tell: the next joiner starts from nothing
        g_watch.forget();
        return;
    }
    for (size_t i = 0; i < n; ++i) g_watch.add(now, noted[i].gun, noted[i].pos, noted[i].delay);
    double pilots[net::kMaxClients][3];
    const size_t n_pilots = host_pilot_places(pilots);
    g_watch.step(now, pilots, n_pilots, [now](const net::FlakBurstRec* r, size_t count) { send_bursts(now, r, count); });
}

void flak_apply(const uint8_t* data, size_t len, double host_now) {
    net::FlakBurstsHead head;
    const net::FlakBurstRec* recs = nullptr;
    if (!world_remote_on() || net::decode_flak_bursts(data, len, head, &recs) != net::Status::Ok) return;
    g_queue.add(head, recs, host_now, sim_game_time());
}

void flak_client_tick(double now) {
    if (world_remote_on()) g_queue.take(now, play);
}

void flak_hand_back() { g_queue.clear(); }

void flak_reset() {
    const net::FlakCounts c = g_watch.counts();
    AcquireSRWLockExclusive(&g_inbox_lock);
    const uint64_t full = g_inbox_full;
    g_inbox_n = 0;
    g_inbox_full = 0;
    ReleaseSRWLockExclusive(&g_inbox_lock);
    if (c.peak || c.out_of_range || full)
        LOG("flak: at most %zu bursts a second near a joined pilot; %llu left out over the limit of %zu a second, %llu too "
            "far from every pilot",
            c.peak, static_cast<unsigned long long>(c.over_limit + full), net::FlakLimits{}.per_second,
            static_cast<unsigned long long>(c.out_of_range));
    if (g_played || g_left_out || g_refused || g_queue.too_late())
        LOG("flak: %llu bursts played, %llu left out by the game, %llu refused, %llu came too late to play",
            static_cast<unsigned long long>(g_played), static_cast<unsigned long long>(g_left_out),
            static_cast<unsigned long long>(g_refused), static_cast<unsigned long long>(g_queue.too_late()));
    g_hosting.store(false, std::memory_order_relaxed);
    g_watch.reset();
    g_queue.reset();
    g_no_burst.clear();
    g_sent = g_played = g_left_out = g_refused = 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
