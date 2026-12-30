// The guns of sites, vehicles and ships, on a fake object. See src/hooks/ground_guns.h.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "hooks/ground_guns.h"
#include "hooks/jet_layout.h"
#include "hooks/jet_mirror.h"
#include "net/gun_watch.h"
#include "test_checks.h"

namespace {

using namespace LazyWorks::SF2Patch::hooks;

constexpr uintptr_t kBase = 0x10000000;
constexpr GroundGunVtables kVt{0x3f994, 0x3f7ac, 0x3f484};
constexpr uint32_t kGunnerVt = 0x3f7fc, kFireControl = 0x38c;

uint32_t addr(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

/// An object with one component, its own fire control, and systems added in order.
struct Site {
    std::vector<uint8_t> obj = std::vector<uint8_t>(0x500), comp = std::vector<uint8_t>(0xe0);
    std::vector<uint8_t> sys[8];
    uint32_t systems[8] = {}, comps[1] = {};
    int n = 0;
    Site() {
        comps[0] = addr(comp.data());
        put(obj, jet::kComponents + jet::kListCount, 1);
        put(obj, jet::kComponents + jet::kListArray, addr(comps));
        put(comp, jet::kCompSystems + jet::kListArray, addr(systems));
        put(obj, kFireControl, kBase + kVt.fire_control);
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
        put(sys[n], ground::kGunWorking, 1);
        systems[n] = addr(sys[n].data());
        put(comp, jet::kCompSystems + jet::kListCount, static_cast<uint32_t>(n + 1));
        return n++;
    }
    int gunner() {
        const int g = add(kGunnerVt);
        put(sys[g], ground::kGunnerAimer, kBase + kVt.gunner_aimer);
        return g;
    }
    /// gunner -1: the object's own fire control.
    int gun(int gunner, int16_t rounds = 500) {
        const int g = add(kVt.gun);
        put(sys[g], ground::kGunAimer, addr(gunner < 0 ? obj.data() + kFireControl : sys[gunner].data() + ground::kGunnerAimer));
        put16(sys[g], ground::kGunRounds, rounds);
        return g;
    }
    uint8_t* aimer(int gunner) { return gunner < 0 ? obj.data() + kFireControl : sys[gunner].data() + ground::kGunnerAimer; }
    int16_t trigger(int gunner) { return get16(aimer(gunner) + ground::kAimTrigger); }
    uint32_t target(int gunner) { return get(aimer(gunner) + ground::kAimTarget); }
    void aim(int gunner, const void* target) {
        const uint32_t t = addr(target);
        std::memcpy(aimer(gunner) + ground::kAimTarget, &t, 4);
    }
    int16_t rounds(int g) { return get16(sys[g].data() + ground::kGunRounds); }
    int16_t burst(int g) { return get16(sys[g].data() + ground::kGunBurst); }
    int read(GroundGunRef* out, int max) { return ground_read_guns_at(obj.data(), kBase, kVt, out, max); }
    int fire(const GroundGunOrder* o, int k) { return ground_fire_guns_at(obj.data(), kBase, kVt, o, k); }
};

int jet_a, jet_b;  // targets: only their addresses matter

void read_tests() {
    Site s;
    const int g1 = s.gunner(), a = s.gun(g1);
    s.add(0x12345);
    const int b = s.gun(-1), broken = s.gun(g1);
    Site::put16(s.sys[a], ground::kGunFiring, 1);
    Site::put16(s.sys[broken], ground::kGunFiring, 1);
    Site::put(s.sys[broken], ground::kGunWorking, 0);
    s.aim(g1, &jet_a);
    s.aim(-1, &jet_b);
    GroundGunRef r[8];
    const int n = s.read(r, 8);
    expect(n == 3 && r[0].gun == a && r[1].gun == b && r[2].gun == broken,
           "ground guns read: the guns by their place; gunners and other systems left out");
    expect(n == 3 && r[0].firing && r[0].target == &jet_a, "ground guns read: a firing gun with its gunner's target");
    expect(n == 3 && !r[1].firing && r[1].target == &jet_b, "ground guns read: a gun without a gunner has the fire control's");
    expect(n == 3 && !r[2].firing, "ground guns read: a gun that does not work does not fire, whatever its field says");
    expect(s.read(r, 2) == 2, "ground guns read: at most max");
    Site::put(s.sys[a], ground::kGunAimer, addr(s.obj.data()));
    expect(s.read(r, 8) == 3 && r[0].firing && !r[0].target, "ground guns read: an aimer of a class we did not read gives no target");
}

void fire_tests() {
    Site s;
    const int g1 = s.gunner(), a = s.gun(g1, 3), g2 = s.gunner(), b = s.gun(g2), c = s.gun(-1);
    const GroundGunOrder one[] = {{static_cast<uint8_t>(a), &jet_a}};
    expect(s.fire(one, 1) == 1 && s.trigger(g1) == 1 && s.target(g1) == addr(&jet_a),
           "ground guns fire: trigger and target of the gun's gunner");
    expect(s.trigger(g2) == 0 && s.target(g2) == 0 && s.trigger(-1) == 0, "ground guns fire: another gun of the object stays silent");
    expect(s.rounds(a) == kGunRoundsHeld && s.rounds(b) == 500, "ground guns fire: the gun does not run dry");
    const GroundGunOrder two[] = {{static_cast<uint8_t>(b), &jet_b}, {static_cast<uint8_t>(c), &jet_a}};
    Site::put16(s.sys[a], ground::kGunBurst, 7);
    Site::put16(s.sys[b], ground::kGunBurst, 5);
    expect(s.fire(two, 2) == 2 && s.trigger(g2) == 1 && s.target(g2) == addr(&jet_b) && s.trigger(-1) == 1 &&
               s.target(-1) == addr(&jet_a),
           "ground guns fire: two guns each at their own target, one of them by the object's fire control");
    expect(s.trigger(g1) == 0 && s.target(g1) == 0 && s.burst(a) == 0,
           "ground guns fire: a gun that is no longer named stops, and the rest of its burst is cancelled");
    expect(s.burst(b) == 5, "ground guns fire: the burst of a gun that fires goes on");
    const GroundGunOrder turned[] = {{static_cast<uint8_t>(b), &jet_a}};
    expect(s.fire(turned, 1) == 1 && s.target(g2) == addr(&jet_a), "ground guns fire: a new target replaces the old one");
    expect(s.fire(nullptr, 0) == 0 && s.trigger(g2) == 0 && s.trigger(-1) == 0 && s.burst(b) == 0,
           "ground guns fire: none named stops all");
    const GroundGunOrder none[] = {{static_cast<uint8_t>(g1), &jet_a}, {200, &jet_a}, {static_cast<uint8_t>(a), nullptr}};
    expect(s.fire(none, 3) == 0 && s.trigger(g1) == 0, "ground guns fire: not a gun, past the end, or no target: nothing fires");

    Site shared;
    const int g = shared.gunner(), x = shared.gun(g);
    shared.gun(g);
    const GroundGunOrder first[] = {{static_cast<uint8_t>(x), &jet_a}};
    expect(shared.fire(first, 1) == 1 && shared.trigger(g) == 1 && shared.target(g) == addr(&jet_a),
           "ground guns fire: a second gun of the same gunner does not switch it off");

    Site hurt;
    const int dead = hurt.gunner(), h = hurt.gun(dead), alive = hurt.gunner(), wreck = hurt.gun(alive), odd = hurt.gun(-1);
    Site::put(hurt.sys[dead], ground::kGunnerWorking, 0);
    Site::put(hurt.sys[wreck], ground::kGunWorking, 0);
    Site::put(hurt.sys[odd], ground::kGunAimer, addr(hurt.sys[odd].data()));
    const GroundGunOrder all[] = {{static_cast<uint8_t>(h), &jet_a}, {static_cast<uint8_t>(wreck), &jet_a},
                                  {static_cast<uint8_t>(odd), &jet_a}};
    expect(hurt.fire(all, 3) == 0 && hurt.trigger(dead) == 0 && hurt.trigger(alive) == 0 &&
               Site::get(hurt.sys[odd].data() + ground::kAimTarget) == 0,
           "ground guns fire: not with a dead gunner, a broken gun or an aimer of a class we did not read");
    expect(ground_fire_guns_at(nullptr, kBase, kVt, nullptr, 0) == -1, "ground guns fire: no object is refused");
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

void ground_gun_tests() {
    tprintf("ground guns: read and fired on a fake object\n");
    read_tests();
    fire_tests();
    target_tests();
    blast_tests();
}
