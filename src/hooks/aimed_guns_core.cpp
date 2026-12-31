// The aimed guns' memory access (see aimed_guns.h), with the class DLL's base given. SEH-guarded, no logging, so the
// tests can run it on a fake object.
#include <windows.h>

#include <cstring>

#include "hooks/aimed_guns.h"
#include "hooks/jet_mirror.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr int kGunPlaces = 256;  // a gun's place goes on the wire in one byte

uint32_t u32(const BYTE* p) {
    uint32_t x = 0;
    std::memcpy(&x, p, 4);
    return x;
}
int16_t i16(const BYTE* p) {
    int16_t x = 0;
    std::memcpy(&x, p, 2);
    return x;
}
void put16(BYTE* p, int16_t x) { std::memcpy(p, &x, 2); }

/// What aims and triggers a gun, null for a class we did not read. The caller guards.
struct Aimer {
    BYTE* at = nullptr;
    bool works = false;
};
Aimer aimer_of(const BYTE* gun, uintptr_t base, const AimedGunClass& vt) {
    BYTE* a = reinterpret_cast<BYTE*>(static_cast<uintptr_t>(u32(gun + aimed::kGunAimer)));
    if (!a) return {};
    const uintptr_t v = u32(a);
    if (vt.fire_control && v == base + vt.fire_control) return {a, true};
    if (v == base + vt.gunner_aimer) return {a, u32(a - vt.aimer.gunner + aimed::kGunnerWorking) != 0};
    return {};
}

void set_aimer(BYTE* a, const AimerLayout& at, bool fire, void* target) {
    // The word can hold other state beside the trigger.
    const uint32_t w = (u32(a + at.trigger) & ~at.trigger_mask) | (fire ? at.trigger_on : 0);
    std::memcpy(a + at.trigger, &w, sizeof(w));
    std::memcpy(a + at.target, &target, sizeof(target));
}

}  // namespace

int aimed_read_guns_at(void* obj, uintptr_t base, const AimedGunClass& vt, AimedGunRef* out, int max) {
    SysRef sys[kGunPlaces];
    const int n = jet_list_systems(obj, base, sys, kGunPlaces);
    int k = 0;
    for (int i = 0; i < n && k < max; ++i) {
        if (sys[i].vt != vt.gun) continue;
        __try {
            const BYTE* gun = sys[i].sys;
            AimedGunRef r{static_cast<uint8_t>(i), u32(gun + aimed::kGunWorking) && i16(gun + aimed::kGunFiring), nullptr};
            if (const Aimer a = aimer_of(gun, base, vt); a.at) std::memcpy(&r.target, a.at + vt.aimer.target, sizeof(r.target));
            out[k++] = r;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return k;
}

int aimed_fire_guns_at(void* obj, uintptr_t base, const AimedGunClass& vt, const AimedGunOrder* orders, int n) {
    if (!obj || !base) return -1;
    SysRef sys[kGunPlaces];
    const int places = jet_list_systems(obj, base, sys, kGunPlaces);
    const AimedGunOrder* order[kGunPlaces] = {};
    for (int i = 0; i < n; ++i)
        if (orders[i].target) order[orders[i].gun] = &orders[i];
    int found = 0;
    __try {
        // All off first: guns can share a gunner, so one that stops must not come after one that fires.
        for (int i = 0; i < places; ++i) {
            if (sys[i].vt != vt.gun || order[i]) continue;
            if (const Aimer a = aimer_of(sys[i].sys, base, vt); a.at) set_aimer(a.at, vt.aimer, false, nullptr);
            put16(sys[i].sys + aimed::kGunBurst, 0);
        }
        for (int i = 0; i < places; ++i) {
            if (sys[i].vt != vt.gun || !order[i]) continue;
            BYTE* gun = sys[i].sys;
            const Aimer a = aimer_of(gun, base, vt);
            if (!a.at || !a.works || !u32(gun + aimed::kGunWorking)) continue;
            ++found;
            set_aimer(a.at, vt.aimer, true, order[i]->target);
            if (i16(gun + aimed::kGunRounds) < kGunRoundsHeld) put16(gun + aimed::kGunRounds, kGunRoundsHeld);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return found;
}

}  // namespace LazyWorks::SF2Patch::hooks
