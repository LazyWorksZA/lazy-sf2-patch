// Lends a remote jet its laser weapon's target for each guidance update, so that the game does not drop the weapon.
// Fixed RVAs, July 2013 build only. See lazy-sf2-recon: kb/multiplayer-issues.
#include <windows.h>

#include <cstdint>
#include <cstring>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/laser_target_logic.h"
#include "hooks/mp_hooks.h"
#include "hooks/world_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kMoStamp = 0x51d220d1, kMoSize = 0x46000;
constexpr DWORD kRvaLaserUpdate = 0x8720;  // MissileObject laser guidance update
constexpr unsigned char kPrologue[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c, 0x56};
constexpr DWORD kRvaAircraftVtable = 0x9454c, kRvaAircraftAiVtable = 0x93ecc;  // AircraftObject
constexpr DWORD kRvaAoRemoteMaskGlobal = 0xb7b28;  // AircraftObject: the REMOTEOBJECT flag mask
constexpr size_t kMisAlive = 0x04;  // 0 once the weapon has ended
constexpr size_t kMisShooter = 0x100, kMisTarget = 0x194, kMisTargetId = 0x198;
constexpr size_t kObjId = 0x08, kObjFlags = 0x0c, kObjAi = 0x130, kAiTargetId = 0x2c;
constexpr uint32_t kNoTarget = 0xffffffffu;

using LaserUpdate_t = void(__fastcall*)(BYTE* m, void* edx, float dt);
LaserUpdate_t o_LaserUpdate = nullptr;

// Game thread only, set again each flight.
struct Flight {
    uint32_t epoch = kNoTarget;
    const BYTE* ao = nullptr;  // AircraftObject.dll, or null if it is not the expected build
    uint32_t mask = 0;         // read again while 0: the game fills it in after the DLL loads
    bool kept_logged = false;
    bool hit_logged = false;
    uint64_t drops = 0;
} g_flight;

// Guarded: the DLL could go while the mask is still 0.
void read_mask() {
    __try {
        std::memcpy(&g_flight.mask, g_flight.ao + kRvaAoRemoteMaskGlobal, 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void refresh_flight() {
    if (g_flight.epoch != sim_player_epoch()) {
        g_flight = Flight{};
        g_flight.epoch = sim_player_epoch();
        const HMODULE ao = GetModuleHandleW(L"AircraftObject.dll");
        if (ao && is_expected_build(ao, jet::kAoStamp, jet::kAoSize, "AircraftObject.dll (laser target)"))
            g_flight.ao = reinterpret_cast<const BYTE*>(ao);
    }
    if (!g_flight.mask && g_flight.ao) read_mask();
}

struct Loan {
    uint32_t* field = nullptr;  // the remote jet AI's current target
    uint32_t target = kNoTarget;
    uint32_t shooter = kNoTarget;
    uint32_t held = kNoTarget;  // what the field held before
};

// Lends the target if this update is one of a remote jet's; false, writing nothing, otherwise. SEH only.
bool lend(const BYTE* m, Loan* loan) {
    __try {
        LaserFacts f{};
        BYTE *target = nullptr, *shooter = nullptr, *ai = nullptr;
        std::memcpy(&target, m + kMisTarget, 4);
        std::memcpy(&f.target_id, m + kMisTargetId, 4);
        std::memcpy(&shooter, m + kMisShooter, 4);
        f.target_object = target != nullptr;
        f.shooter = shooter != nullptr;
        f.remote_mask = g_flight.mask;
        if (shooter) {
            const BYTE* vtable = nullptr;
            std::memcpy(&vtable, shooter, 4);
            f.shooter_aircraft = g_flight.ao && vtable == g_flight.ao + kRvaAircraftVtable;
        }
        if (f.shooter_aircraft) {  // the offsets below are an aircraft's
            std::memcpy(&f.shooter_flags, shooter + kObjFlags, 4);
            std::memcpy(&ai, shooter + kObjAi, 4);
            f.ai = ai != nullptr;
            if (ai) {
                const BYTE* vtable = nullptr;
                std::memcpy(&vtable, ai, 4);
                f.ai_aircraft = vtable == g_flight.ao + kRvaAircraftAiVtable;
            }
        }
        if (!laser_lend(f)) return false;
        std::memcpy(&loan->shooter, shooter + kObjId, 4);
        loan->target = f.target_id;
        loan->field = reinterpret_cast<uint32_t*>(ai + kAiTargetId);
        loan->held = laser_lend_field(*loan->field, loan->target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void give_back(const Loan& loan) {
    __try {
        laser_restore_field(*loan.field, loan.target, loan.held);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The original with the target lent; given back on every exit, and an exception goes on to the game.
void update_lent(BYTE* m, void* edx, float dt, const Loan& loan) {
    __try {
        o_LaserUpdate(m, edx, dt);
    } __finally {
        give_back(loan);
    }
}

bool read_outcome(const BYTE* m, LaserOutcome* outcome) {
    __try {
        uint32_t alive = 0, id = kNoTarget;
        std::memcpy(&alive, m + kMisAlive, 4);
        std::memcpy(&id, m + kMisTargetId, 4);
        *outcome = laser_outcome(alive != 0, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A weapon is dropped or ends only once (no more updates of this kind follow), so no table is needed.
void note(const BYTE* m, const Loan& loan) {
    LaserOutcome outcome{};
    if (!read_outcome(m, &outcome)) return;
    const auto shooter = static_cast<unsigned long>(loan.shooter), target = static_cast<unsigned long>(loan.target);
    if (outcome == LaserOutcome::Dropped) {
        const uint64_t n = ++g_flight.drops;
        if (log_milestone(n))
            LOG("weapons: laser weapon of remote jet 0x%08lx at target 0x%08lx: the game dropped its target (%llu this "
                "flight)",
                shooter, target, static_cast<unsigned long long>(n));
    } else if (outcome == LaserOutcome::Hit) {
        if (g_flight.hit_logged) return;
        g_flight.hit_logged = true;
        LOG("weapons: laser weapon of remote jet 0x%08lx hit at target 0x%08lx", shooter, target);
    } else if (!g_flight.kept_logged && loan.held != loan.target) {
        g_flight.kept_logged = true;
        LOG("weapons: laser weapon of remote jet 0x%08lx keeps its target 0x%08lx (the jet's AI had 0x%08lx)", shooter,
            target, static_cast<unsigned long>(loan.held));
    }
}

void __fastcall h_LaserUpdate(BYTE* m, void* edx, float dt) {
    DetourGuard guard;
    Loan loan;
    if (!guard.closing()) refresh_flight();
    if (guard.closing() || !lend(m, &loan)) {
        o_LaserUpdate(m, edx, dt);
        return;
    }
    update_lent(m, edx, dt, loan);
    note(m, loan);
}

}  // namespace

void laser_target_install(HMODULE m) {
    const HMODULE ao = GetModuleHandleW(L"AircraftObject.dll");  // not loaded yet: checked at the first update
    const bool expected =
        is_expected_build(m, kMoStamp, kMoSize, "MissileObject.dll (laser target)") &&
        std::memcmp(at_rva(m, kRvaLaserUpdate), kPrologue, sizeof(kPrologue)) == 0 &&
        (!ao || is_expected_build(ao, jet::kAoStamp, jet::kAoSize, "AircraftObject.dll (laser target)"));
    g_flight = Flight{};
    if (!expected || !mp_hook_create(L"MissileObject.dll", m, at_rva(m, kRvaLaserUpdate),
                                     reinterpret_cast<void*>(&h_LaserUpdate),
                                     reinterpret_cast<void**>(&o_LaserUpdate), "MissileObject laser update"))
        LOG("weapons: joined pilots' laser weapons fall straight (laser update not hooked)");
}

void laser_target_remove(HMODULE m) { mp_hook_remove(L"MissileObject.dll", m, at_rva(m, kRvaLaserUpdate)); }

}  // namespace LazyWorks::SF2Patch::hooks
