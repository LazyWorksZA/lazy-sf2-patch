#pragma once
// What a gun's flak burst looks and sounds like, read from BulletObject's gun table. July 2013 build only.
// See lazy-sf2-recon: kb/ai-guns.md.
#include <cstddef>
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

namespace flak {
// BulletObject.dll: the manager and its vtable (RVAs), its gun table, and the burst of one gun's record.
inline constexpr uint32_t kManager = 0x2c83c, kManagerVtable = 0x213e0;
inline constexpr size_t kGunCount = 0x08, kGunTable = 0x14, kGunBurst = 0x3f0;
inline constexpr size_t kBurstEffect = 0x54, kBurstSound = 0x58;
}  // namespace flak

/// <summary>The effect and sound ids of an explosion; -1 is none.</summary>
struct FlakLook {
    int32_t effect = -1, sound = -1;
};

/// <summary>The burst of a gun type, from BulletObject's image at base. False when the gun has none or the memory is not
/// as expected.</summary>
bool flak_look_at(uintptr_t base, uint32_t gun, FlakLook* out);

}  // namespace LazyWorks::SF2Patch::hooks
