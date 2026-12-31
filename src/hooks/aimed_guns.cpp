// The class DLLs of sites, vehicles, ships and aircraft, for aimed_guns_core.cpp. Fixed RVAs, July 2013 build only.
#include <windows.h>

#include <iterator>

#include "hooks/aimed_guns.h"
#include "hooks/hook_util.h"
#include "hooks/jet_layout.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

struct GunClass {
    const wchar_t* module;
    const char* label;
    DWORD stamp, size;
    AimedGunClass vt;
};
constexpr GunClass kClasses[] = {
    {L"GroundObject.dll", "GroundObject.dll (guns)", 0x51d220a7, 0x54000, {0x3f994, 0x3f7ac, 0x3f484}},
    {L"GroundMobileObject.dll", "GroundMobileObject.dll (guns)", 0x51d220a2, 0x47000, {0x36724, 0x364dc, 0x361bc}},
    {L"NavalObject.dll", "NavalObject.dll (guns)", 0x51d220cd, 0x4a000, {0x3983c, 0x392c4, 0x393a4}},
    {L"AircraftObject.dll", "AircraftObject.dll (turret guns)", jet::kAoStamp, jet::kAoSize, kTurretGuns},
};

// The base of a class DLL that is the build we know, else 0. The stamp is checked once per loaded image. Game thread.
uintptr_t base_of(size_t i) {
    static HMODULE seen[std::size(kClasses)] = {};
    static uintptr_t checked[std::size(kClasses)] = {};
    const GunClass& c = kClasses[i];
    HMODULE m = GetModuleHandleW(c.module);
    if (m != seen[i]) {
        seen[i] = m;
        checked[i] = m && is_expected_build(m, c.stamp, c.size, c.label) ? reinterpret_cast<uintptr_t>(m) : 0;
    }
    return checked[i];
}

uintptr_t vtable_of(const void* obj) {
    __try {
        return *static_cast<const uintptr_t*>(obj);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

const GunClass* class_of(const void* obj, uintptr_t* base) {
    const uintptr_t vt = obj ? vtable_of(obj) : 0;
    for (size_t i = 0; vt && i < std::size(kClasses); ++i)
        if (const uintptr_t b = base_of(i); b && vt >= b && vt < b + kClasses[i].size) {
            *base = b;
            return &kClasses[i];
        }
    return nullptr;
}

}  // namespace

int aimed_read_guns(void* obj, AimedGunRef* out, int max) {
    uintptr_t base = 0;
    const GunClass* c = class_of(obj, &base);
    return c ? aimed_read_guns_at(obj, base, c->vt, out, max) : 0;
}

int aimed_fire_guns(void* obj, const AimedGunOrder* orders, int n) {
    uintptr_t base = 0;
    const GunClass* c = class_of(obj, &base);
    return c ? aimed_fire_guns_at(obj, base, c->vt, orders, n) : -1;
}

}  // namespace LazyWorks::SF2Patch::hooks
