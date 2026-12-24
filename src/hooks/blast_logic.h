#pragma once
// A client's live guided missile on the host gets the blast of the host's own missile. Free of game state so the
// tests can run it. See lazy-sf2-recon: network-recon section 9.4.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "hooks/weapon_class.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>What the game does to the blast of the local player's own missile.</summary>
struct Blast {
    bool apply = false;
    float energy = 1, radius = 1;
    float direct_radius2 = 1;  // the direct-hit call only, not the queued area blast
};
/// <summary>Who gets it and with what factors at this Weapon Effectiveness.</summary>
inline Blast client_blast(net::LaunchRole role, bool guided, int data_type, int guidance_type, int weapon_effectiveness) {
    Blast b;
    if (role != net::LaunchRole::LiveSpawn || !guided || classify_weapon(data_type, guidance_type) != WeaponClass::Missile)
        return b;
    b.apply = true;
    b.energy = weapon_effectiveness == 1 ? 1.5f : weapon_effectiveness < 1 ? 4.0f : 1.0f;
    b.radius = weapon_effectiveness == 1 ? 1.5f : weapon_effectiveness < 1 ? 2.0f : 1.0f;
    b.direct_radius2 = 2.0f;
    return b;
}
/// <summary>The bytes of a warhead record the blast is built from: type at +0, explosive mass at +4, radius at +0xc,
/// submunition count and spread at +0x10 and +0x14.</summary>
inline constexpr size_t kWarheadBytes = 0x18;
inline void scale_warhead(unsigned char* w, const Blast& b) {
    float mass = 0, radius = 0;
    std::memcpy(&mass, w + 4, 4);
    std::memcpy(&radius, w + 0xc, 4);
    mass *= b.energy;  // the game's energy is the explosive mass times a constant
    radius *= b.radius;
    std::memcpy(w + 4, &mass, 4);
    std::memcpy(w + 0xc, &radius, 4);
}

/// <summary>One of our live copies of a client's missile: what client_blast needs, and what tells it apart.</summary>
struct LiveCopy {
    const void* missile = nullptr;
    uint32_t object_id = 0, flight = 0;
    int data_type = 0, guidance_type = 0;
};
/// <summary>The live copies in flight. A missile's address and object id can both be reused, so a lookup needs both
/// and the flight it was spawned in.</summary>
class LiveCopies {
public:
    /// <returns>False if the table is full.</returns>
    bool add(const LiveCopy& copy) {
        LiveCopy* slot = nullptr;
        for (LiveCopy& e : copies_) {
            if (e.missile == copy.missile) {
                slot = &e;
                break;
            }
            if (!e.missile && !slot) slot = &e;
        }
        if (!slot) return false;
        *slot = copy;
        return true;
    }
    const LiveCopy* find(const void* missile, uint32_t object_id, uint32_t flight) const {
        for (const LiveCopy& e : copies_)
            if (missile && e.missile == missile && e.object_id == object_id && e.flight == flight) return &e;
        return nullptr;
    }
    void forget(const void* missile) {
        for (LiveCopy& e : copies_)
            if (e.missile == missile) e = LiveCopy{};
    }

private:
    LiveCopy copies_[128];
};

/// <summary>The one direct-hit damage call of one of our copies, armed only around the game's own call: the first damage
/// call with this target, shooter and weapon gets the radius squared factor.</summary>
class DirectHit {
public:
    DirectHit() = default;
    DirectHit(uint32_t target, uint32_t shooter, uint32_t weapon, float factor)
        : target_(target), shooter_(shooter), weapon_(weapon), factor_(factor) {}
    /// <returns>The factor for this damage call: the armed one once for an exact match, else 1.</returns>
    float take(uint32_t target, uint32_t shooter, uint32_t weapon) {
        if (taken_ || factor_ == 1 || target != target_ || shooter != shooter_ || weapon != weapon_) return 1;
        taken_ = true;
        return factor_;
    }
    bool taken() const { return taken_; }

private:
    uint32_t target_ = 0, shooter_ = 0, weapon_ = 0;
    float factor_ = 1;
    bool taken_ = false;
};

}  // namespace LazyWorks::SF2Patch::hooks
