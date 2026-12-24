// Parked remote copies stay on the ground (handover task 2). The aircraft's ground-contact step (+0x48dd0, slot 20)
// marks every REMOTEOBJECT aircraft airborne each frame; after it, a remote copy that sits on the ground gets the bit
// cleared again, so a parked or taxiing copy is not "in the air" when its AI takes over. Game thread (the aircraft's
// update). The hook also zeroes the wheel contact count of a remote jet before the step, as the game does for a local
// jet on the ground; the wheel wrap adds to it each step and the game chirps whenever it grows. See lazy-sf2-recon:
// network-recon §12.1.3.
#include <windows.h>

#include <cmath>
#include <cstring>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/remote_wheels_logic.h"
#include "hooks/world_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

void* g_o_ground_contact = nullptr;

namespace {

constexpr uint32_t kRvaAoRemoteMask = 0xb7b28, kStateAirborne = 0x800000u;
constexpr size_t kObjRemoteFlags = 0x0c, kObjVel = 0x50, kObjGearHeight = 0x2fc, kObjHeight = 0x620, kObjData = 0x380,
                 kDataMinGear = 0x7c8;
uint64_t g_kept = 0;

// The build check runs once per flight (the DLL can only be reloaded between flights); the mask is read again while
// it is 0, because the game fills it in after the DLL loads.
uint32_t remote_mask() {
    static uint32_t epoch = 0xffffffffu, mask = 0;
    static bool build_ok = false;
    static HMODULE mod = nullptr;
    if (epoch != sim_player_epoch()) {
        epoch = sim_player_epoch();
        mask = 0;
        mod = GetModuleHandleW(L"AircraftObject.dll");
        build_ok = mod && is_expected_build(mod, jet::kAoStamp, jet::kAoSize, "AircraftObject.dll (ground contact)");
    }
    if (mask == 0 && build_ok) std::memcpy(&mask, at_rva(mod, kRvaAoRemoteMask), 4);
    return mask;
}

// 1 reset, 0 not a remote copy, -1 faulted.
int reset_remote_contacts(BYTE* o, uint32_t mask) {
    __try {
        uint32_t flags = 0;
        std::memcpy(&flags, o + kObjRemoteFlags, 4);
        if (!remote_wheels::ground_state_needed(flags, mask)) return 0;
        remote_wheels::reset_contacts(o);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// 1 cleared, 0 not a grounded remote copy, -1 faulted.
int keep_on_ground(BYTE* o, uint32_t mask) {
    __try {
        uint32_t flags = 0, state = 0;
        std::memcpy(&flags, o + kObjRemoteFlags, 4);
        if (!mask || !(flags & mask)) return 0;
        std::memcpy(&state, o + jet::kStateWord, 4);
        if (!(state & kStateAirborne)) return 0;
        float height = 0, gear = 0, min_gear = 0, v[3] = {};
        std::memcpy(&height, o + kObjHeight, 4);
        std::memcpy(&gear, o + kObjGearHeight, 4);
        const BYTE* data = *reinterpret_cast<const BYTE* const*>(o + kObjData);
        if (data) std::memcpy(&min_gear, data + kDataMinGear, 4);
        std::memcpy(v, o + kObjVel, sizeof(v));
        const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!copy_on_ground(height, gear > min_gear ? gear : min_gear, speed)) return 0;
        state &= ~kStateAirborne;
        std::memcpy(o + jet::kStateWord, &state, 4);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

}  // namespace

void __fastcall h_ground_contact(void* obj) {
    DetourGuard guard;
    static bool logged_reset = false;
    if (!guard.closing() && obj && reset_remote_contacts(static_cast<BYTE*>(obj), remote_mask()) == 1 && !logged_reset) {
        logged_reset = true;
        LOG("world: a remote jet's wheel contact count is reset each step");
    }
    reinterpret_cast<void(__fastcall*)(void*)>(g_o_ground_contact)(obj);
    if (guard.closing()) return;
    if (!world_remote_on() && !net_session_active()) return;  // inert outside sessions
    if (keep_on_ground(static_cast<BYTE*>(obj), remote_mask()) == 1 && log_milestone(++g_kept))
        LOG("world: a remote copy on the ground kept its on-ground state (%llu frames so far)",
            static_cast<unsigned long long>(g_kept));
}

}  // namespace LazyWorks::SF2Patch::hooks
