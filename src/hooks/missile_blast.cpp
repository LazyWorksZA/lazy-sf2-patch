// A client's live guided missile on the host gets the blast of the host's own missile: the game strengthens it only
// for the local player's shooter id, so for our copy it is given a scaled copy of the warhead record, and the
// direct-hit damage call a scaled radius squared. The shared weapon data is never written. Fixed RVAs, July 2013
// build only. See lazy-sf2-recon: network-recon section 9.4.
#include <windows.h>

#include <bit>
#include <cstring>

#include "hooks/blast_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/world_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

// +0x56b0 thiscall(warhead, impact data, direct flag, hit object id or -1); +0x5c30 (submunitions) thiscall(position,
// height), which reads the warhead from the missile itself.
constexpr DWORD kMoStamp = 0x51d220d1, kMoSize = 0x46000;
constexpr DWORD kRvaExplode = 0x56b0, kRvaSubmunitions = 0x5c30, kRvaBlastEffectiveness = 0x40574;
constexpr size_t kMisId = 0x08, kMisWarhead = 0x150, kMisShooterId = 0x15c, kMisWeaponId = 0x160, kTargetId = 0x08;
constexpr int kFirstCluster = 8, kLastCluster = 13;  // warhead types that +0x5c30 spreads itself
constexpr uint32_t kNoObject = 0xffffffffu;

using Explode_t = void(__fastcall*)(void* self, void* edx, void* warhead, void* impact, int direct, uint32_t hit);
using Submunitions_t = void(__fastcall*)(void* self, void* edx, void* pos, uint32_t height);
Explode_t o_Explode = nullptr;
Submunitions_t o_Submunitions = nullptr;

uintptr_t g_base = 0;
SRWLOCK g_lock = SRWLOCK_INIT;
LiveCopies g_copies;  // guarded by g_lock
uint64_t g_blasts = 0;
thread_local DirectHit* t_direct = nullptr;  // set only around the original call of one of our copies

/// What a blast of one of our copies needs, read from the missile.
struct Copy {
    Blast blast;
    int effectiveness = 2;
    uint32_t shooter = kNoObject, weapon = kNoObject;
    const unsigned char* warhead = nullptr;
    unsigned char scaled[kWarheadBytes] = {};
};

bool read_u32(const void* p, uint32_t* v) {
    __try {
        std::memcpy(v, p, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool find_copy(const void* missile, LiveCopy* out) {
    uint32_t id = kNoObject;
    if (!read_u32(static_cast<const BYTE*>(missile) + kMisId, &id)) return false;
    AcquireSRWLockShared(&g_lock);
    const LiveCopy* e = g_copies.find(missile, id, sim_player_change_epoch());
    if (e) *out = *e;
    ReleaseSRWLockShared(&g_lock);
    return e != nullptr;
}

// Fills c if this missile is our copy and warhead can be read. SEH only.
bool read_blast(const void* missile, const void* warhead, const LiveCopy& e, Copy* c) {
    __try {
        const BYTE* m = static_cast<const BYTE*>(missile);
        int32_t we = 2;
        std::memcpy(&we, reinterpret_cast<const void*>(g_base + kRvaBlastEffectiveness), 4);
        c->effectiveness = we;
        c->blast = client_blast(net::LaunchRole::LiveSpawn, true, e.data_type, e.guidance_type, we);
        std::memcpy(&c->shooter, m + kMisShooterId, 4);
        std::memcpy(&c->weapon, m + kMisWeaponId, 4);
        if (!warhead || !c->blast.apply) return false;
        c->warhead = static_cast<const unsigned char*>(warhead);
        std::memcpy(c->scaled, warhead, kWarheadBytes);
        scale_warhead(c->scaled, c->blast);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void log_blast(const Copy& c, const char* how) {
    const uint64_t n = ++g_blasts;
    if (!log_milestone(n)) return;
    char name[32] = "?";
    weapon_name_of(c.weapon, name, sizeof(name));
    LOG("weapons: blast %llu of a client's %s as the host's own: energy x%.2f, radius x%.2f, direct radius squared "
        "x%.2f (Weapon Effectiveness %d here); %s",
        static_cast<unsigned long long>(n), name, c.blast.energy, c.blast.radius, c.blast.direct_radius2,
        c.effectiveness, how);
}

// The original with the direct-hit factor armed; disarmed on every exit.
void explode_armed(void* self, void* edx, void* warhead, void* impact, int direct, uint32_t hit, DirectHit* armed) {
    DirectHit* const before = t_direct;
    __try {
        t_direct = armed;
        o_Explode(self, edx, warhead, impact, direct, hit);
    } __finally {
        t_direct = before;
    }
}

// Submunitions of other warhead types come through here from +0x5c30, so the copy is forgotten only after the blast.
void __fastcall h_Explode(void* self, void* edx, void* warhead, void* impact, int direct, uint32_t hit) {
    DetourGuard guard;
    LiveCopy e;
    Copy c;
    if (guard.closing() || !find_copy(self, &e) || !read_blast(self, warhead, e, &c)) {
        o_Explode(self, edx, warhead, impact, direct, hit);
        return;
    }
    DirectHit armed = hit == kNoObject ? DirectHit{} : DirectHit{hit, c.shooter, c.weapon, c.blast.direct_radius2};
    explode_armed(self, edx, c.scaled, impact, direct, hit, &armed);
    missile_blast_forget(self);  // a missile ends once
    log_blast(c, armed.taken() ? "direct hit" : "area blast only");
}

// Sets the missile's warhead pointer; false if it could not.
bool set_warhead(void* missile, const void* warhead) {
    __try {
        std::memcpy(static_cast<BYTE*>(missile) + kMisWarhead, &warhead, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The original reading our copy of the warhead; the missile's own pointer is put back on every exit.
void submunitions_scaled(void* self, void* edx, void* pos, uint32_t height, const void* warhead) {
    __try {
        o_Submunitions(self, edx, pos, height);
    } __finally {
        set_warhead(self, warhead);
    }
}

void __fastcall h_Submunitions(void* self, void* edx, void* pos, uint32_t height) {
    DetourGuard guard;
    LiveCopy e;
    Copy c;
    uint32_t warhead = 0, type = 0;
    // Other warhead types go on to +0x56b0, which is scaled there.
    const bool ours = !guard.closing() && find_copy(self, &e) &&
                      read_u32(static_cast<BYTE*>(self) + kMisWarhead, &warhead) && warhead &&
                      read_u32(reinterpret_cast<const void*>(static_cast<uintptr_t>(warhead)), &type) &&
                      static_cast<int>(type) >= kFirstCluster && static_cast<int>(type) <= kLastCluster &&
                      read_blast(self, reinterpret_cast<const void*>(static_cast<uintptr_t>(warhead)), e, &c);
    if (!ours || !set_warhead(self, c.scaled)) {
        o_Submunitions(self, edx, pos, height);
        return;
    }
    submunitions_scaled(self, edx, pos, height, c.warhead);
    missile_blast_forget(self);
    log_blast(c, "submunitions");
}

}  // namespace

void missile_blast_install(HMODULE m) {
    if (!is_expected_build(m, kMoStamp, kMoSize, "MissileObject.dll (blast)")) return;
    g_base = reinterpret_cast<uintptr_t>(m);
    const bool ok =
        mp_hook_create(L"MissileObject.dll", m, at_rva(m, kRvaExplode), reinterpret_cast<void*>(&h_Explode),
                       reinterpret_cast<void**>(&o_Explode), "MissileObject explosion (client copies' blast)") &&
        mp_hook_create(L"MissileObject.dll", m, at_rva(m, kRvaSubmunitions), reinterpret_cast<void*>(&h_Submunitions),
                       reinterpret_cast<void**>(&o_Submunitions), "MissileObject submunitions (client copies' blast)");
    if (ok) return;
    missile_blast_remove(m);  // both or neither: one alone would scale some blasts
    LOG("weapons: a client's missiles keep the weaker blast (hook failed)");
}

void missile_blast_remove(HMODULE m) {
    for (DWORD rva : {kRvaExplode, kRvaSubmunitions}) mp_hook_remove(L"MissileObject.dll", m, at_rva(m, rva));
    AcquireSRWLockExclusive(&g_lock);
    g_copies = LiveCopies{};
    ReleaseSRWLockExclusive(&g_lock);
}

void missile_blast_track(const void* missile, int data_type, int guidance_type) {
    uint32_t id = kNoObject;
    if (!client_blast(net::LaunchRole::LiveSpawn, true, data_type, guidance_type, 0).apply ||
        !read_u32(static_cast<const BYTE*>(missile) + kMisId, &id))
        return;
    AcquireSRWLockExclusive(&g_lock);
    g_copies.add({missile, id, sim_player_change_epoch(), data_type, guidance_type});
    ReleaseSRWLockExclusive(&g_lock);
}

void missile_blast_forget(const void* missile) {
    AcquireSRWLockExclusive(&g_lock);
    g_copies.forget(missile);
    ReleaseSRWLockExclusive(&g_lock);
}

uint32_t missile_blast_radius2(const void* obj, uint32_t shooter, uint32_t weapon, uint32_t radius2) {
    uint32_t target = kNoObject;
    if (!t_direct || !read_u32(static_cast<const BYTE*>(obj) + kTargetId, &target)) return radius2;
    const float factor = t_direct->take(target, shooter, weapon);
    return factor == 1 ? radius2 : std::bit_cast<uint32_t>(std::bit_cast<float>(radius2) * factor);
}

}  // namespace LazyWorks::SF2Patch::hooks
