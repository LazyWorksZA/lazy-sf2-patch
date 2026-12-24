// Remote jets' wheels sit on the ground. The game keeps an avatar's state word at "airborne" every step, so its wheel
// step never looks for the ground and the struts stay extended. The wheel step runs with the word set to "on
// ground" and the word is put back after. Game thread. See lazy-sf2-recon: recon-notes (remote wheels).
#include <windows.h>

#include <MinHook.h>

#include <cstdint>
#include <cstring>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/remote_wheels_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kRemoteMaskRva = 0xb7b28, kWheelStepRva = 0x3eba0;
constexpr size_t kWheelContext = 0x1c;  // wheel -> its context block X (X+0 = the aircraft)
constexpr size_t kCtxStatePtr = 0x14;  // X -> pointer to the state word the contact test reads
constexpr size_t kObjRemoteFlags = 0xc;  // aircraft object flags (REMOTEOBJECT bit)

using WheelStepFn = void(__fastcall*)(void*);
WheelStepFn o_wheel_step = nullptr;
BYTE* volatile g_base = nullptr;  // the hooked AircraftObject.dll image; the detour reads the mask from it
HMODULE g_hooked = nullptr, g_bad = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;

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
    DetourGuard guard;
    if (guard.closing()) {
        o_wheel_step(w);
        return;
    }
    BYTE* x = nullptr;
    BYTE* a = nullptr;
    uint32_t* p = nullptr;
    BYTE* const base = g_base;
    uint32_t flags = 0, mask = 0, saved = 0;
    if (!w || !base || !rd(base + kRemoteMaskRva, &mask) || !rd(static_cast<BYTE*>(w) + kWheelContext, &x) || !x ||
        !rd(x, &a) || !a || !rd(a + kObjRemoteFlags, &flags) || !remote_wheels::ground_state_needed(flags, mask) ||
        !rd(x + kCtxStatePtr, &p) || !p || !rd(p, &saved)) {
        o_wheel_step(w);
        return;
    }
    // A failed first write just runs the original unchanged; saved lives in this frame, so nested calls cannot mix words.
    wr(p, remote_wheels::ground_state(saved));
    o_wheel_step(w);
    wr(p, saved);
}

}  // namespace

void remote_wheels_on_modules_loaded() {
    const HMODULE m = GetModuleHandleW(L"AircraftObject.dll");
    if (!m || m == g_bad) return;
    void* const target = at_rva(m, kWheelStepRva);
    if (m == g_hooked && *static_cast<const BYTE*>(target) == 0xE9) return;
    AcquireSRWLockExclusive(&g_lock);
    if (m != g_bad && !(m == g_hooked && *static_cast<const BYTE*>(target) == 0xE9)) {
        if (!is_expected_build(m, jet::kAoStamp, jet::kAoSize, "remote wheels: AircraftObject.dll (not hooked)")) {
            g_bad = m;
        } else {
            mp_hook_remove(L"AircraftObject.dll", m, target);  // an earlier image at this base left an entry: same build, same bytes
            const HookResult s = mp_hook_create_quiet(L"AircraftObject.dll", m, target, reinterpret_cast<void*>(&h_wheel_step),
                                                      reinterpret_cast<void**>(&o_wheel_step));
            if (s.ok) {
                g_base = reinterpret_cast<BYTE*>(m);
                LOG("remote wheels: hooked the wheel step (AircraftObject+0x3eba0)");
            } else {
                g_bad = m;
                LOG("remote wheels: not hooked (%s)", s.status);
            }
            g_hooked = m;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
