// The ground guns' memory access (see ground_guns.h), with the class DLL's base given. SEH-guarded, no logging, so the
// tests can run it on a fake object.
#include <windows.h>

#include <cstring>

#include "hooks/ground_guns.h"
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
Aimer aimer_of(const BYTE* gun, uintptr_t base, const GroundGunVtables& vt) {
    BYTE* a = reinterpret_cast<BYTE*>(static_cast<uintptr_t>(u32(gun + ground::kGunAimer)));
    if (!a) return {};
    const uintptr_t v = u32(a);
    if (v == base + vt.fire_control) return {a, true};
    if (v == base + vt.gunner_aimer) return {a, u32(a - ground::kGunnerAimer + ground::kGunnerWorking) != 0};
    return {};
}

void set_aimer(BYTE* a, bool fire, void* target) {
    put16(a + ground::kAimTrigger, fire ? 1 : 0);
    std::memcpy(a + ground::kAimTarget, &target, sizeof(target));
}

}  // namespace

int ground_read_guns_at(void* obj, uintptr_t base, const GroundGunVtables& vt, GroundGunRef* out, int max) {
    SysRef sys[kGunPlaces];
    const int n = jet_list_systems(obj, base, sys, kGunPlaces);
    int k = 0;
    for (int i = 0; i < n && k < max; ++i) {
        if (sys[i].vt != vt.gun) continue;
        __try {
            const BYTE* gun = sys[i].sys;
            GroundGunRef r{static_cast<uint8_t>(i), u32(gun + ground::kGunWorking) && i16(gun + ground::kGunFiring), nullptr};
            if (const Aimer a = aimer_of(gun, base, vt); a.at) std::memcpy(&r.target, a.at + ground::kAimTarget, sizeof(r.target));
            out[k++] = r;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return k;
}

int ground_fire_guns_at(void* obj, uintptr_t base, const GroundGunVtables& vt, const GroundGunOrder* orders, int n) {
    if (!obj || !base) return -1;
    SysRef sys[kGunPlaces];
    const int places = jet_list_systems(obj, base, sys, kGunPlaces);
    const GroundGunOrder* order[kGunPlaces] = {};
    for (int i = 0; i < n; ++i)
        if (orders[i].target) order[orders[i].gun] = &orders[i];
    int found = 0;
    __try {
        // All off first: guns can share a gunner, so one that stops must not come after one that fires.
        for (int i = 0; i < places; ++i) {
            if (sys[i].vt != vt.gun || order[i]) continue;
            if (const Aimer a = aimer_of(sys[i].sys, base, vt); a.at) set_aimer(a.at, false, nullptr);
            put16(sys[i].sys + ground::kGunBurst, 0);
        }
        for (int i = 0; i < places; ++i) {
            if (sys[i].vt != vt.gun || !order[i]) continue;
            BYTE* gun = sys[i].sys;
            const Aimer a = aimer_of(gun, base, vt);
            if (!a.at || !a.works || !u32(gun + ground::kGunWorking)) continue;
            ++found;
            set_aimer(a.at, true, order[i]->target);
            if (i16(gun + ground::kGunRounds) < kGunRoundsHeld) put16(gun + ground::kGunRounds, kGunRoundsHeld);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return found;
}

}  // namespace LazyWorks::SF2Patch::hooks
