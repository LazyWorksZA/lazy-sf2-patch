// The flak's memory reads (see flak.h), with BulletObject's base given. SEH-guarded, no logging, so the tests can run it
// on fake memory.
#include <windows.h>

#include <cstring>

#include "hooks/flak.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

uint32_t u32(uintptr_t at) {
    uint32_t x = 0;
    std::memcpy(&x, reinterpret_cast<const void*>(at), 4);
    return x;
}

}  // namespace

bool flak_look_at(uintptr_t base, uint32_t gun, FlakLook* out) {
    if (!base) return false;
    __try {
        const uintptr_t mgr = u32(base + flak::kManager);
        if (!mgr || u32(mgr) != base + flak::kManagerVtable) return false;
        const uintptr_t table = u32(mgr + flak::kGunTable);
        if (!table || gun >= u32(mgr + flak::kGunCount)) return false;
        const uintptr_t rec = u32(table + gun * 4);
        const uintptr_t fx = rec ? u32(rec + flak::kGunBurst) : 0;
        if (!fx) return false;
        const FlakLook look{static_cast<int32_t>(u32(fx + flak::kBurstEffect)), static_cast<int32_t>(u32(fx + flak::kBurstSound))};
        if (look.effect == -1 && look.sound == -1) return false;
        *out = look;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
