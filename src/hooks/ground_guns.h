#pragma once
// The guns of sites, vehicles and ships: which fire and at what, and firing them on a copy. The three classes share one
// layout; only the vtables differ. July 2013 build only. See lazy-sf2-recon: kb/ai-guns.md.
#include <cstddef>
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

namespace ground {
// The gun (a system of the object).
inline constexpr size_t kGunWorking = 0x04, kGunAimer = 0x30, kGunFiring = 0x48, kGunBurst = 0x4c, kGunRounds = 0x4e;
// Its aimer: the interface of a gunner (another system), or the object's own fire control.
inline constexpr size_t kAimTrigger = 0x04, kAimTarget = 0x38;
inline constexpr size_t kGunnerAimer = 0x2c, kGunnerWorking = 0x04;  // in the gunner
}  // namespace ground

/// <summary>The vtable RVAs that tell the parts of one class DLL: gun, a gunner's aimer interface, fire control.</summary>
struct GroundGunVtables {
    uint32_t gun, gunner_aimer, fire_control;
};

struct GroundGunRef {
    uint8_t gun;  // its place in jet_list_systems
    bool firing;
    void* target;  // the object it aims at, or null
};
struct GroundGunOrder {
    uint8_t gun;
    void* target;
};

/// <summary>The object's guns (places above 255 left out); returns how many.</summary>
int ground_read_guns_at(void* obj, uintptr_t base, const GroundGunVtables& vt, GroundGunRef* out, int max);
/// <summary>Exactly these guns fire, each at its target and with at least kGunRoundsHeld rounds; every other gun of the
/// object stops, with the rest of its burst cancelled and its aimer without a target. Call it on a copy only, each step.
/// Returns how many of them are working guns here, or -1 when the object is not readable.</summary>
int ground_fire_guns_at(void* obj, uintptr_t base, const GroundGunVtables& vt, const GroundGunOrder* orders, int n);

/// <summary>The same for an object whose class DLL is one we know; 0 and -1 otherwise.</summary>
int ground_read_guns(void* obj, GroundGunRef* out, int max);
int ground_fire_guns(void* obj, const GroundGunOrder* orders, int n);

}  // namespace LazyWorks::SF2Patch::hooks
