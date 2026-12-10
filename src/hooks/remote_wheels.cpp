// Remote jets' wheels sit on the ground. The game keeps an avatar's state word at "airborne" every step, so its wheel
// step never looks for the ground and the struts stay extended. The wheel step runs with the word set to "on
// ground" and the word is put back after. Game thread. See lazy-sf2-recon: recon-notes (remote wheels).
#include <windows.h>

#include <MinHook.h>

#include <cstdint>
#include <cstring>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/remote_wheels_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kRemoteMaskRva = 0xb7b28, kWheelStepRva = 0x3eba0;
constexpr size_t kWheelAircraft = 0x1c;  // wheel -> its aircraft

using WheelStepFn = void(__fastcall*)(void*);
WheelStepFn o_wheel_step = nullptr;
uint32_t g_mask = 0;
bool g_done = false;

template <typename T>
bool rd(const void* p, T* v) {
    __try {
        std::memcpy(v, p, sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <typename T>
bool wr(void* p, const T& v) {
    __try {
        std::memcpy(p, &v, sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall h_wheel_step(void* w) {
    BYTE* a = nullptr;
    uint32_t flags = 0, saved = 0;
    if (!w || !rd(static_cast<BYTE*>(w) + kWheelAircraft, &a) || !a || !rd(a + 0xc, &flags) ||
        !remote_wheels::ground_state_needed(flags, g_mask) || !rd(a + jet::kStateWord, &saved)) {
        o_wheel_step(w);
        return;
    }
    wr(a + jet::kStateWord, remote_wheels::ground_state(saved));
    o_wheel_step(w);
    wr(a + jet::kStateWord, saved);  // saved lives in this frame: nested or repeated calls cannot mix words
}

}  // namespace

void remote_wheels_on_modules_loaded() {
    if (g_done) return;
    const HMODULE m = GetModuleHandleW(L"AircraftObject.dll");
    if (!m) return;
    g_done = true;
    if (!is_expected_build(m, jet::kAoStamp, jet::kAoSize, "remote wheels: AircraftObject.dll")) {
        LOG("remote wheels: not hooked (unexpected AircraftObject.dll build)");
        return;
    }
    std::memcpy(&g_mask, at_rva(m, kRemoteMaskRva), sizeof(g_mask));
    if (!g_mask) {
        LOG("remote wheels: not hooked (REMOTEOBJECT mask not set)");
        return;
    }
    MH_STATUS s = MH_CreateHook(at_rva(m, kWheelStepRva), reinterpret_cast<void*>(&h_wheel_step),
                                reinterpret_cast<void**>(&o_wheel_step));
    if (s == MH_OK) s = MH_EnableHook(at_rva(m, kWheelStepRva));
    if (s == MH_OK)
        LOG("remote wheels: hooked the wheel step (AircraftObject+0x3eba0)");
    else
        LOG("remote wheels: not hooked (%s)", MH_StatusToString(s));
}

}  // namespace LazyWorks::SF2Patch::hooks
