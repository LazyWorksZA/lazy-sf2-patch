#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

#include "net/world_proto.h"

// The game's damage call as a HitMsg and back. No game access: see hit_claims.cpp. See lazy-sf2-recon:
// network-recon §9.5. The arguments of a call, by slot (energy and radius squared are floats, as their 32 bits):
//   4 kinetic:  from, to (double[3]), energy, shooter, weapon
//   5 directed: position (double[3]), energy, radius squared, shooter, weapon, warhead, velocity (float[3]), flag
//   6 blast:    position (double[3]), energy, radius squared, shooter, weapon, warhead

namespace LazyWorks::SF2Patch::hooks {

inline float float_of_bits(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
inline uint32_t bits_of_float(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}
/// <summary>A radius squared in m^2 as the wire's cm^2 (rounded and clamped; negative or not a number gives 0).</summary>
inline uint32_t hit_radius2_to_wire(double m2) {
    if (!(m2 > 0)) return 0;
    const double x = m2 * 1.0e4 + 0.5;
    return x >= 4294967295.0 ? 0xffffffffu : static_cast<uint32_t>(x);
}

/// <summary>A damage call's arguments as a message without its keys, positions relative to the target at tpos. The
/// shooter (an argument) is not in it either.</summary>
/// <param name="mem">bool read_d3(uint32_t p, double out[3]), read_f3(uint32_t p, float out[3]): false if unreadable.</param>
/// <returns>False if a read fails or the weapon id does not fit the wire.</returns>
template <class Memory>
bool hit_from_call(int slot, const uint32_t* args, const double tpos[3], Memory&& mem, net::HitMsg* m) {
    *m = net::HitMsg{};
    m->slot = static_cast<uint8_t>(slot);
    if (!net::hit_weapon_to_wire(args[4], &m->weapon)) return false;
    double p0[3] = {}, p1[3] = {};
    if (!mem.read_d3(args[0], p0)) return false;
    if (slot == 4) {
        if (!mem.read_d3(args[1], p1)) return false;
        m->energy_100j = net::hit_energy_to_wire(float_of_bits(args[2]));
        for (int i = 0; i < 3; ++i) m->p1[i] = net::hit_rel_to_wire(p1[i] - tpos[i]);
    } else {
        m->energy_100j = net::hit_energy_to_wire(float_of_bits(args[1]));
        m->radius2 = hit_radius2_to_wire(float_of_bits(args[2]));
        m->warhead = static_cast<uint8_t>(args[5]);
        if (slot == 5) {
            float v[3] = {};
            if (!mem.read_f3(args[6], v)) return false;
            for (int i = 0; i < 3; ++i) {
                const double q = std::round(static_cast<double>(v[i]) * 20.0);
                m->p1[i] = static_cast<int16_t>(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
            }
            m->flag = static_cast<uint8_t>(args[7]);
        }
    }
    for (int i = 0; i < 3; ++i) m->p0[i] = net::hit_rel_to_wire(p0[i] - tpos[i]);
    return true;
}

/// <summary>Makes the damage call of a message on the target at tpos, with shooter as the attacker.</summary>
/// <param name="call">int(int slot, const uint32_t* args). What the arguments point to lives until it returns.</param>
/// <returns>What call returned.</returns>
template <class Call>
int hit_to_call(const net::HitMsg& m, const double tpos[3], uint32_t shooter, Call&& call) {
    double p0[3], p1[3];
    float v[3];
    for (int i = 0; i < 3; ++i) {
        p0[i] = tpos[i] + net::hit_rel_from_wire(m.p0[i]);
        p1[i] = tpos[i] + net::hit_rel_from_wire(m.p1[i]);
        v[i] = static_cast<float>(m.p1[i] / 20.0);
    }
    const uint32_t ap0 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p0));
    const uint32_t weapon = net::hit_weapon_from_wire(m.weapon);
    const uint32_t energy = bits_of_float(static_cast<float>(net::hit_energy_from_wire(m.energy_100j)));
    const uint32_t r2 = bits_of_float(static_cast<float>(m.radius2 / 1.0e4));
    uint32_t args[8] = {};
    if (m.slot == 4) {
        const uint32_t a[5] = {ap0, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p1)), energy, shooter, weapon};
        std::memcpy(args, a, sizeof(a));
    } else {
        const uint32_t a[8] = {ap0, energy, r2, shooter, weapon, m.warhead,
                               static_cast<uint32_t>(reinterpret_cast<uintptr_t>(v)), m.flag};
        std::memcpy(args, a, sizeof(a));
    }
    return call(static_cast<int>(m.slot), static_cast<const uint32_t*>(args));
}

}  // namespace LazyWorks::SF2Patch::hooks
