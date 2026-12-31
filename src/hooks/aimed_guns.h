#pragma once
// The guns of sites, vehicles and ships and the turret guns of aircraft: which fire and at what, and firing them on a copy.
// The classes share one gun layout; the vtables and where a gunner keeps its orders differ. July 2013 build only. See lazy-sf2-recon: kb/ai-guns.md.
#include <cstddef>
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

namespace aimed {
// The gun (a system of the object).
inline constexpr size_t kGunWorking = 0x04, kGunAimer = 0x30, kGunFiring = 0x48, kGunBurst = 0x4c, kGunRounds = 0x4e;
// Its aimer: a gunner (another system) or its interface, or the object's own fire control; see AimerLayout.
inline constexpr size_t kGunnerWorking = 0x04;  // in the gunner
}  // namespace aimed

/// <summary>Where a gunner keeps its trigger and target, seen from what the gun points to.</summary>
struct AimerLayout {
    size_t gunner;  // the gunner's start lies this far before it
    size_t trigger;
    uint32_t trigger_mask, trigger_on;
    size_t target;
};
inline constexpr AimerLayout kGroundAimer{0x2c, 0x04, 0xffff, 1, 0x38};
inline constexpr AimerLayout kTurretAimer{0, 0x30, 0x20, 0x20, 0x50};

/// <summary>The vtable RVAs that tell the parts of one class DLL: gun, a gunner's aimer interface, fire control.</summary>
struct AimedGunClass {
    uint32_t gun, gunner_aimer, fire_control;
    AimerLayout aimer = kGroundAimer;
};
/// <summary>The turret guns of an aircraft (AircraftObject.dll); it has no fire control of its own for them.</summary>
inline constexpr AimedGunClass kTurretGuns{0x94c4c, 0x94b6c, 0, kTurretAimer};

struct AimedGunRef {
    uint8_t gun;  // its place in jet_list_systems
    bool firing;
    void* target;  // the object it aims at, or null
};
struct AimedGunOrder {
    uint8_t gun;
    void* target;
};

/// <summary>The object's guns (places above 255 left out); returns how many.</summary>
int aimed_read_guns_at(void* obj, uintptr_t base, const AimedGunClass& vt, AimedGunRef* out, int max);
/// <summary>Exactly these guns fire, each at its target and with at least kGunRoundsHeld rounds; every other gun of the
/// object stops, with the rest of its burst cancelled and its aimer without a target. Call it on a copy only, each step.
/// Returns how many of them are working guns here, or -1 when the object is not readable.</summary>
int aimed_fire_guns_at(void* obj, uintptr_t base, const AimedGunClass& vt, const AimedGunOrder* orders, int n);

/// <summary>The same for an object whose class DLL is one we know; 0 and -1 otherwise.</summary>
int aimed_read_guns(void* obj, AimedGunRef* out, int max);
int aimed_fire_guns(void* obj, const AimedGunOrder* orders, int n);

}  // namespace LazyWorks::SF2Patch::hooks
