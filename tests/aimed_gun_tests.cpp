// The guns of sites, vehicles and ships, and the turret guns of aircraft, on a fake object. See src/hooks/aimed_guns.h.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "hooks/aimed_guns.h"
#include "hooks/jet_layout.h"
#include "hooks/jet_mirror.h"
#include "net/gun_watch.h"
#include "test_checks.h"

namespace {

using namespace LazyWorks::SF2Patch::hooks;

constexpr uintptr_t kBase = 0x10000000;
constexpr AimedGunClass kVt{0x3f994, 0x3f7ac, 0x3f484};
constexpr uint32_t kGunnerVt = 0x3f7fc, kFireControl = 0x38c;

uint32_t addr(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

/// An object with one component, its own fire control, and systems added in order.
struct Site {
    const AimedGunClass cls;
    std::vector<uint8_t> obj = std::vector<uint8_t>(0x9a8), comp = std::vector<uint8_t>(0xe0);
    std::vector<uint8_t> sys[8];
    uint32_t systems[8] = {}, comps[1] = {};
    int n = 0;
    explicit Site(const AimedGunClass& k = kVt) : cls(k) {
        comps[0] = addr(comp.data());
        put(obj, jet::kComponents + jet::kListCount, 1);
        put(obj, jet::kComponents + jet::kListArray, addr(comps));
        put(comp, jet::kCompSystems + jet::kListArray, addr(systems));
        if (cls.fire_control) put(obj, kFireControl, kBase + cls.fire_control);
    }
    static void put(std::vector<uint8_t>& v, size_t off, uint32_t x) { std::memcpy(v.data() + off, &x, 4); }
    static void put16(std::vector<uint8_t>& v, size_t off, int16_t x) { std::memcpy(v.data() + off, &x, 2); }
    static uint32_t get(const uint8_t* p) {
        uint32_t x = 0;
        std::memcpy(&x, p, 4);
        return x;
    }
    static int16_t get16(const uint8_t* p) {
        int16_t x = 0;
        std::memcpy(&x, p, 2);
        return x;
    }
    int add(uint32_t vt) {
        sys[n].assign(0xc0, 0);
        put(sys[n], 0, kBase + vt);
        put(sys[n], aimed::kGunWorking, 1);
        systems[n] = addr(sys[n].data());
        put(comp, jet::kCompSystems + jet::kListCount, static_cast<uint32_t>(n + 1));
        return n++;
    }
    int gunner() {
        const int g = add(kGunnerVt);
        put(sys[g], cls.aimer.gunner, kBase + cls.gunner_aimer);
        return g;
    }
    /// gunner -1: the object's own fire control.
    int gun(int gunner, int16_t rounds = 500) {
        const int g = add(cls.gun);
        put(sys[g], aimed::kGunAimer, addr(aimer(gunner)));
        put16(sys[g], aimed::kGunRounds, rounds);
        return g;
    }
    uint8_t* aimer(int gunner) { return gunner < 0 ? obj.data() + kFireControl : sys[gunner].data() + cls.aimer.gunner; }
    /// The word the trigger is in, and the trigger alone.
    uint32_t word(int gunner) { return get(aimer(gunner) + cls.aimer.trigger); }
    uint32_t trigger(int gunner) { return word(gunner) & cls.aimer.trigger_mask; }
    void set_word(int gunner, uint32_t w) { std::memcpy(aimer(gunner) + cls.aimer.trigger, &w, 4); }
    uint32_t target(int gunner) { return get(aimer(gunner) + cls.aimer.target); }
    void aim(int gunner, const void* target) {
        const uint32_t t = addr(target);
        std::memcpy(aimer(gunner) + cls.aimer.target, &t, 4);
    }
    int16_t rounds(int g) { return get16(sys[g].data() + aimed::kGunRounds); }
    int16_t burst(int g) { return get16(sys[g].data() + aimed::kGunBurst); }
    int read(AimedGunRef* out, int max) { return aimed_read_guns_at(obj.data(), kBase, cls, out, max); }
    int fire(const AimedGunOrder* o, int k) { return aimed_fire_guns_at(obj.data(), kBase, cls, o, k); }
};

int jet_a, jet_b;  // targets: only their addresses matter

void read_tests() {
    Site s;
    const int g1 = s.gunner(), a = s.gun(g1);
    s.add(0x12345);
    const int b = s.gun(-1), broken = s.gun(g1);
    Site::put16(s.sys[a], aimed::kGunFiring, 1);
    Site::put16(s.sys[broken], aimed::kGunFiring, 1);
    Site::put(s.sys[broken], aimed::kGunWorking, 0);
    s.aim(g1, &jet_a);
    s.aim(-1, &jet_b);
    AimedGunRef r[8];
    const int n = s.read(r, 8);
    expect(n == 3 && r[0].gun == a && r[1].gun == b && r[2].gun == broken,
           "ground guns read: the guns by their place; gunners and other systems left out");
    expect(n == 3 && r[0].firing && r[0].target == &jet_a, "ground guns read: a firing gun with its gunner's target");
    expect(n == 3 && !r[1].firing && r[1].target == &jet_b, "ground guns read: a gun without a gunner has the fire control's");
    expect(n == 3 && !r[2].firing, "ground guns read: a gun that does not work does not fire, whatever its field says");
    expect(s.read(r, 2) == 2, "ground guns read: at most max");
    Site::put(s.sys[a], aimed::kGunAimer, addr(s.obj.data()));
    expect(s.read(r, 8) == 3 && r[0].firing && !r[0].target, "ground guns read: an aimer of a class we did not read gives no target");
}

void fire_tests() {
    Site s;
    const int g1 = s.gunner(), a = s.gun(g1, 3), g2 = s.gunner(), b = s.gun(g2), c = s.gun(-1);
    const AimedGunOrder one[] = {{static_cast<uint8_t>(a), &jet_a}};
    expect(s.fire(one, 1) == 1 && s.trigger(g1) == 1 && s.target(g1) == addr(&jet_a),
           "ground guns fire: trigger and target of the gun's gunner");
    expect(s.trigger(g2) == 0 && s.target(g2) == 0 && s.trigger(-1) == 0, "ground guns fire: another gun of the object stays silent");
    expect(s.rounds(a) == kGunRoundsHeld && s.rounds(b) == 500, "ground guns fire: the gun does not run dry");
    const AimedGunOrder two[] = {{static_cast<uint8_t>(b), &jet_b}, {static_cast<uint8_t>(c), &jet_a}};
    Site::put16(s.sys[a], aimed::kGunBurst, 7);
    Site::put16(s.sys[b], aimed::kGunBurst, 5);
    expect(s.fire(two, 2) == 2 && s.trigger(g2) == 1 && s.target(g2) == addr(&jet_b) && s.trigger(-1) == 1 &&
               s.target(-1) == addr(&jet_a),
           "ground guns fire: two guns each at their own target, one of them by the object's fire control");
    expect(s.trigger(g1) == 0 && s.target(g1) == 0 && s.burst(a) == 0,
           "ground guns fire: a gun that is no longer named stops, and the rest of its burst is cancelled");
    expect(s.burst(b) == 5, "ground guns fire: the burst of a gun that fires goes on");
    const AimedGunOrder turned[] = {{static_cast<uint8_t>(b), &jet_a}};
    expect(s.fire(turned, 1) == 1 && s.target(g2) == addr(&jet_a), "ground guns fire: a new target replaces the old one");
    expect(s.fire(nullptr, 0) == 0 && s.trigger(g2) == 0 && s.trigger(-1) == 0 && s.burst(b) == 0,
           "ground guns fire: none named stops all");
    const AimedGunOrder none[] = {{static_cast<uint8_t>(g1), &jet_a}, {200, &jet_a}, {static_cast<uint8_t>(a), nullptr}};
    expect(s.fire(none, 3) == 0 && s.trigger(g1) == 0, "ground guns fire: not a gun, past the end, or no target: nothing fires");

    Site shared;
    const int g = shared.gunner(), x = shared.gun(g);
    shared.gun(g);
    const AimedGunOrder first[] = {{static_cast<uint8_t>(x), &jet_a}};
    expect(shared.fire(first, 1) == 1 && shared.trigger(g) == 1 && shared.target(g) == addr(&jet_a),
           "ground guns fire: a second gun of the same gunner does not switch it off");

    Site hurt;
    const int dead = hurt.gunner(), h = hurt.gun(dead), alive = hurt.gunner(), wreck = hurt.gun(alive), odd = hurt.gun(-1);
    Site::put(hurt.sys[dead], aimed::kGunnerWorking, 0);
    Site::put(hurt.sys[wreck], aimed::kGunWorking, 0);
    Site::put(hurt.sys[odd], aimed::kGunAimer, addr(hurt.sys[odd].data()));
    const AimedGunOrder all[] = {{static_cast<uint8_t>(h), &jet_a}, {static_cast<uint8_t>(wreck), &jet_a},
                                  {static_cast<uint8_t>(odd), &jet_a}};
    expect(hurt.fire(all, 3) == 0 && hurt.trigger(dead) == 0 && hurt.trigger(alive) == 0 &&
               Site::get(hurt.sys[odd].data() + kGroundAimer.target) == 0,
           "ground guns fire: not with a dead gunner, a broken gun or an aimer of a class we did not read");
    expect(aimed_fire_guns_at(nullptr, kBase, kVt, nullptr, 0) == -1, "ground guns fire: no object is refused");
}

constexpr uint32_t kFixedGunVt = 0x94bec;

void ground_trigger_tests() {
    Site s;
    const int g = s.gunner(), a = s.gun(g);
    s.set_word(g, 0x5a5a0000);
    const AimedGunOrder one[] = {{static_cast<uint8_t>(a), &jet_a}};
    const bool on = s.fire(one, 1) == 1 && s.word(g) == 0x5a5a0001;
    expect(on && s.fire(nullptr, 0) == 0 && s.word(g) == 0x5a5a0000,
           "ground guns fire: the trigger write leaves the two bytes after it alone");
}

void turret_read_tests() {
    Site s(kTurretGuns);
    const int g1 = s.gunner(), a = s.gun(g1);
    s.add(kFixedGunVt);
    const int g2 = s.gunner(), b = s.gun(g2);
    Site::put16(s.sys[a], aimed::kGunFiring, 1);
    s.aim(g1, &jet_a);
    s.aim(g2, &jet_b);
    AimedGunRef r[8];
    const int n = s.read(r, 8);
    expect(n == 2 && r[0].gun == a && r[1].gun == b && r[0].firing && r[0].target == &jet_a && !r[1].firing &&
               r[1].target == &jet_b,
           "turret guns read: by their place, with their gunner's target; a fixed gun and the gunners left out");
}

void turret_fire_tests() {
    Site s(kTurretGuns);
    const int g1 = s.gunner(), a = s.gun(g1, 3), g2 = s.gunner(), b = s.gun(g2);
    s.set_word(g1, 0x41);
    s.set_word(g2, 0x41);
    const AimedGunOrder one[] = {{static_cast<uint8_t>(a), &jet_a}};
    expect(s.fire(one, 1) == 1 && s.word(g1) == 0x61 && s.target(g1) == addr(&jet_a),
           "turret guns fire: the trigger bit and target of the gun's gunner, the other bits of the word kept");
    expect(s.word(g2) == 0x41 && s.target(g2) == 0 && s.rounds(a) == kGunRoundsHeld && s.rounds(b) == 500,
           "turret guns fire: another gunner's turret stays silent, and the firing gun does not run dry");
    Site::put16(s.sys[a], aimed::kGunBurst, 7);
    expect(s.fire(nullptr, 0) == 0 && s.word(g1) == 0x41 && s.target(g1) == 0 && s.burst(a) == 0,
           "turret guns stop: the trigger bit off and the other bits kept, no target, the rest of the burst cancelled");

    Site hurt(kTurretGuns);
    const int dead = hurt.gunner(), h = hurt.gun(dead), alive = hurt.gunner(), fixed = hurt.add(kFixedGunVt);
    const int odd = hurt.gun(alive);
    hurt.set_word(dead, 0x41);
    hurt.set_word(alive, 0x41);
    Site::put(hurt.sys[dead], aimed::kGunnerWorking, 0);
    // An aircraft has no fire control: an aimer whose vtable is at RVA 0 is not one.
    Site::put(hurt.obj, kFireControl, kBase);
    Site::put(hurt.sys[odd], aimed::kGunAimer, addr(hurt.aimer(-1)));
    const AimedGunOrder none[] = {{static_cast<uint8_t>(h), &jet_a}, {static_cast<uint8_t>(fixed), &jet_a},
                                  {static_cast<uint8_t>(odd), &jet_a}};
    expect(hurt.fire(none, 3) == 0 && hurt.word(dead) == 0x41 && hurt.word(alive) == 0x41 && hurt.target(dead) == 0 &&
               hurt.word(-1) == 0 && hurt.target(-1) == 0,
           "turret guns fire: not a fixed gun's place, not with a dead gunner, and an aircraft has no fire control");
}

void turret_takeover_tests() {
    Site s(kTurretGuns);
    float in[jet::kInputCount] = {};
    Site::put(s.obj, jet::kInputs, addr(in));
    const int g = s.gunner(), a = s.gun(g);
    const AimedGunOrder one[] = {{static_cast<uint8_t>(a), &jet_a}};
    const bool on = s.fire(one, 1) == 1 && s.trigger(g) != 0;
    Site::put16(s.sys[a], aimed::kGunBurst, 7);
    JetControls taken;
    expect(on && jet_takeover_at(s.obj.data(), kBase, &taken) && s.trigger(g) == 0 && s.target(g) == 0 && s.burst(a) == 0,
           "takeover: a turret the AI left firing stops");
}

using namespace LazyWorks::SF2Patch::net;

void target_tests() {
    {  // the gunner drops its target while the gun fires the rest of its burst
        GunWatch w;
        const double pilot[1][3] = {};
        GunSample g{{2, 4, 0}, 1, true, {100, 0, 0}, {1, 3, 0}, {0, 0, 0}};
        std::vector<GunStateRec> sent;
        const auto step = [&](double now) {
            sent.clear();
            w.step(now, pilot, 1, [&](auto visit) { visit(g); }, [&](const GunStateRec* r, size_t n, uint8_t) {
                sent.insert(sent.end(), r, r + n);
                return true;
            });
        };
        step(1.0);
        g.target = {};
        step(2.0);
        expect(sent.empty(), "gun watch: a gun that fires on without its target keeps the last one");
    }
    HeldGuns h;
    const auto nobody = [](const ObjKey&) { return false; };
    const ObjKey site{3, 1, 2};
    GunStateRec r[] = {{3, 1, 2, 0, 1, 1, 9, 9}, {3, 1, 2, 4, 1, 1, 9, 9}};
    h.apply(0, r, 2, nobody);
    expect(h.note_no_target(site, 0) && !h.note_no_target(site, 0) && h.note_no_target(site, 4),
           "held guns: a gun whose target is unknown here counts once, each gun for itself");
    r[0].target_b = 8;
    h.apply(0, r, 1, nobody);
    expect(h.note_no_target(site, 0) && !h.note_no_target(site, 4), "held guns: ... and once more for its next target");
    expect(!h.note_no_target({3, 1, 3}, 0) && !h.note_no_target(site, 9) && h.no_target() == 3,
           "held guns: ... but not for a gun that is not held");
}

void blast_tests() {
    constexpr uint32_t own = 0x01000005, other = 0x02000011, gun = kGunWeaponBase + 12, bomb = 300;
    expect(drop_copy_blast(gun, other, own), "copies' blasts: a gun's explosion from another shooter is dropped");
    expect(!drop_copy_blast(gun, own, own), "copies' blasts: our own gun's stays");
    expect(!drop_copy_blast(bomb, other, own) && !drop_copy_blast(0xffffffffu, other, own),
           "copies' blasts: a store's, or one without a weapon, stays");
}

}  // namespace

void aimed_gun_tests() {
    tprintf("aimed guns: read and fired on a fake object\n");
    read_tests();
    fire_tests();
    ground_trigger_tests();
    turret_read_tests();
    turret_fire_tests();
    turret_takeover_tests();
    target_tests();
    blast_tests();
}
