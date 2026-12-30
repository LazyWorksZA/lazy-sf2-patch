// The flak bursts that the host sends to the joined PCs.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "bot_client.h"
#include "bot_serve.h"
#include "hooks/flak.h"
#include "net/client_core.h"
#include "net/flak_watch.h"
#include "net/host_core.h"
#include "net/world_proto.h"
#include "test_checks.h"

const LazyWorks::SF2Patch::net::AuthKey& test_key();  // net_tests.cpp
LazyWorks::SF2Patch::net::AuthClient test_auth();

namespace {

using namespace LazyWorks::SF2Patch::net;

void wire_tests() {
    FlakBurstRec r[kFlakBurstsMax]{};
    r[0] = {0x0102, 0x0304, {100, -200, 300}};
    for (size_t i = 1; i < kFlakBurstsMax; ++i) r[i] = {static_cast<uint16_t>(i), 5, {1, 2, 3}};
    uint8_t buf[1024] = {};
    FlakBurstsHead h{};
    const FlakBurstRec* got = nullptr;
    const size_t one = encode_flak_bursts(0x01020304, r, 1, buf, sizeof(buf));
    expect(one == 25 && peek_world_type(buf, one) == 55 && decode_flak_bursts(buf, one, h, &got) == Status::Ok &&
               h.count == 1 && h.host_ms == 0x01020304 && got[0].gun == 0x0102 && got[0].delay_ms == 0x0304 &&
               got[0].pos[0] == 100 && got[0].pos[1] == -200 && got[0].pos[2] == 300,
           "flak wire: one burst, every field");
    const size_t all = encode_flak_bursts(7, r, kFlakBurstsMax, buf, sizeof(buf));
    expect(all == 649 && decode_flak_bursts(buf, all, h, &got) == Status::Ok && h.count == 40 &&
               std::memcmp(got, r, sizeof(r)) == 0,
           "flak wire: 40 bursts");
    expect(!encode_flak_bursts(7, r, 0, buf, sizeof(buf)) && !encode_flak_bursts(7, r, 41, buf, sizeof(buf)) &&
               !encode_flak_bursts(7, r, 1, buf, 24),
           "flak wire: none, 41 bursts or a short buffer are not encoded");
}

void malformed_tests() {
    const FlakBurstRec good{5, 10, {1, 2, 3}};
    uint8_t buf[1024] = {};
    FlakBurstsHead h{};
    const FlakBurstRec* got = nullptr;
    const size_t n = encode_flak_bursts(1, &good, 1, buf, sizeof(buf));
    expect(n && decode_flak_bursts(buf, n - 1, h, &got) == Status::Truncated &&
               decode_flak_bursts(buf, n + 1, h, &got) == Status::Oversized,
           "flak wire: one byte short or long is refused");
    buf[offsetof(FlakBurstsHead, count)] = 0;
    const bool none = decode_flak_bursts(buf, n, h, &got) == Status::Oversized;
    std::vector<uint8_t> big(9 + 41 * 16);
    std::memcpy(big.data(), buf, 9);
    big[offsetof(FlakBurstsHead, count)] = 41;
    expect(none && decode_flak_bursts(big.data(), big.size(), h, &got) == Status::Oversized,
           "flak wire: a count of 0 or 41 is refused");
    FlakBurstRec bad = good;
    bad.gun = 0x8000;
    const size_t m = encode_flak_bursts(1, &bad, 1, buf, sizeof(buf));
    expect(m && decode_flak_bursts(buf, m, h, &got) == Status::BadType, "flak wire: a gun of 0x8000 is refused");
}

void quantise_tests() {
    const double pos[3] = {1.234, -2.346, 3000.0};
    FlakBurstRec r{};
    expect(quantise_flak(12, pos, 1.5, &r) && r.gun == 12 && r.delay_ms == 1500 && r.pos[0] == 123 && r.pos[1] == -235 &&
               r.pos[2] == 300000,
           "flak quantise: cm and milliseconds");
    const double far_off[3] = {1e12, -1e12, 0};
    expect(quantise_flak(12, far_off, 100.0, &r) && r.delay_ms == 65535 && r.pos[0] == std::numeric_limits<int32_t>::max() &&
               r.pos[1] == std::numeric_limits<int32_t>::min(),
           "flak quantise: out of range saturates");
    expect(quantise_flak(12, pos, -1.0, &r) && r.delay_ms == 0, "flak quantise: a delay under 0 is 0");
    const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    const double bad[3] = {0, nan, 0};
    r.gun = 7;
    expect(!quantise_flak(12, bad, 1.0, &r) && !quantise_flak(12, pos, inf, &r) && !quantise_flak(0x8000, pos, 1.0, &r) &&
               r.gun == 7,
           "flak quantise: not finite or no gun type is refused");
}

void kind_tests() {
    constexpr uint32_t gun = kGunWeaponBase + 12, bomb = 300;
    expect(is_flak_burst(gun, 5, 7) && is_flak_burst(gun, 5, -1) && is_flak_burst(gun, -1, 7),
           "flak: a gun's explosion with an effect or a sound is a flak burst");
    expect(is_flak_burst(gun, 0, -1) && !is_flak_burst(gun, -1, -1), "flak: a high explosive round's impact has neither");
    expect(is_flak_burst(gun, 5, 7) && !is_flak_burst(bomb, 5, 7) && !is_flak_burst(0xffffffffu, 5, 7),
           "flak: a store's explosion, or one without a weapon, is no flak");
}

/// A host's FlakWatch, its pilots, and what it sends at each step.
struct Watched {
    FlakWatch w;
    std::vector<std::array<double, 3>> pilots{{0, 0, 0}};
    std::vector<FlakBurstRec> got;                    // of the last step
    std::vector<std::pair<double, FlakBurstRec>> log;  // every record, with the time it was sent
    int sends = 0;
    void add(double now, double x, double delay, uint32_t gun = 1) {
        const double pos[3] = {x, 0, 0};
        w.add(now, gun, pos, delay);
    }
    const std::vector<FlakBurstRec>& step(double now) {
        double at[4][3]{};
        for (size_t i = 0; i < pilots.size(); ++i) std::copy(pilots[i].begin(), pilots[i].end(), at[i]);
        got.clear();
        w.step(now, at, pilots.size(), [&](const FlakBurstRec* r, size_t n) {
            ++sends;
            for (size_t i = 0; i < n; ++i) {
                got.push_back(r[i]);
                log.push_back({now, r[i]});
            }
        });
        return got;
    }
    /// The most records sent in any 1 s.
    size_t worst_second() const {
        size_t worst = 0;
        for (size_t i = 0; i < log.size(); ++i) {
            size_t n = 0;
            for (size_t j = i; j < log.size() && log[j].first < log[i].first + 1.0 - 1e-6; ++j) ++n;
            worst = std::max(worst, n);
        }
        return worst;
    }
};

/// The guns of records, sorted.
std::vector<int> guns_of(const std::vector<FlakBurstRec>& r) {
    std::vector<int> out;
    for (const FlakBurstRec& x : r) out.push_back(x.gun);
    std::sort(out.begin(), out.end());
    return out;
}
std::vector<int> numbers(int from, int to) {
    std::vector<int> out;
    for (int i = from; i < to; ++i) out.push_back(i);
    return out;
}

void watch_range_tests() {
    Watched s;
    s.add(1.0, 20000, 2.0, 1);
    s.add(1.0, 20001, 2.0, 2);
    const auto& r = s.step(1.0);
    expect(guns_of(r) == std::vector<int>{1} && r[0].pos[0] == 2000000 && r[0].delay_ms == 2000,
           "flak watch: a burst 20,000 m from a pilot is sent with its place and delay, one 20,001 m away is not");
    expect(s.w.counts().out_of_range == 1 && s.step(1.1).empty(), "flak watch: ... and each is dealt with once");
    s.pilots = {{0, 0, 0}, {100000, 0, 0}};
    s.add(2.0, 90000, 2.0, 3);
    expect(guns_of(s.step(2.0)) == std::vector<int>{3}, "flak watch: with two pilots the nearer one counts");
    s.pilots.clear();
    s.add(3.0, 100, 2.0, 4);
    const bool nothing = s.step(3.0).empty();
    s.pilots = {{0, 0, 0}};
    expect(nothing && s.step(3.1).empty() && s.w.counts().out_of_range == 2,
           "flak watch: without a pilot a burst is out of range, and dropped");
}

void watch_period_tests() {
    Watched s;
    s.add(1.0, 100, 3.0, 1);
    s.step(1.0);
    s.add(1.05, 100, 3.0, 2);
    const bool waits = s.step(1.05).empty();
    expect(waits && guns_of(s.step(1.1)) == std::vector<int>{2} && s.sends == 2, "flak watch: at most one send each 0.1 s");
    s.add(1.11, 100, 0.0, 3);
    const auto& r = s.step(1.2);
    expect(r.size() == 1 && r[0].delay_ms == 0, "flak watch: a burst that is due before it is sent goes with delay 0");
    s.add(1.25, 100, 1.0, 4);
    const auto& later = s.step(1.35);
    expect(later.size() == 1 && later[0].delay_ms == 900, "flak watch: the delay is what is left when it is sent");
}

void watch_limit_tests() {
    {
        Watched s;
        for (int i = 0; i < 30; ++i) s.add(1.0, 100 + i, 2.0, static_cast<uint32_t>(i));
        expect(guns_of(s.step(1.0)) == numbers(0, 30), "flak watch: 30 bursts at once all go at once");
    }
    Watched s;
    for (int i = 0; i < 100; ++i) {
        const int far_first = 99 - i;  // added farthest first
        s.add(1.0, 100.0 * far_first, far_first < 50 ? 2.5 : 0.95, static_cast<uint32_t>(far_first));
    }
    expect(guns_of(s.step(1.0)) == numbers(0, 40) && s.sends == 1, "flak watch: of 100 bursts at once the 40 nearest go");
    bool quiet = true;
    for (int i = 1; i < 10; ++i) quiet = s.step(1.0 + i * 0.1).empty() && quiet;
    expect(quiet && s.w.counts().over_limit == 0, "flak watch: ... the rest wait for room");
    const auto& r = s.step(2.0);
    expect(guns_of(r) == numbers(40, 50),
           "flak watch: ... then those go that have not burst yet");
    expect(!r.empty() && r[0].delay_ms == 1500, "flak watch: ... and a waiting burst keeps its time");
    expect(s.w.counts().over_limit == 50, "flak watch: ... and the others are counted over the limit");
    expect(s.w.counts().peak == 100, "flak watch: the peak is of the bursts that came in, before the limit");
}

void watch_nearest_again_tests() {
    Watched s{FlakWatch{FlakLimits{20000.0, 1, 0.1}}};
    s.add(1.0, 0, 5.0, 1);
    s.step(1.0);
    s.add(1.1, 500, 5.0, 2);
    s.add(1.1, 900, 5.0, 3);
    s.step(1.1);
    s.pilots = {{1000, 0, 0}};
    expect(guns_of(s.step(2.0)) == std::vector<int>{3}, "flak watch: waiting bursts compete by distance again at each step");
}

void watch_window_tests() {
    Watched s;
    for (int i = 0; i < 50; ++i) {  // 100 a second for 5 s, each due 1.5 s after it comes
        const double now = 10.0 + i * 0.1;
        for (int k = 0; k < 10; ++k) s.add(now, 10.0 * k, 1.5);
        s.step(now);
    }
    for (int i = 50; i < 80; ++i) s.step(10.0 + i * 0.1);
    expect(s.worst_second() == 40, "flak watch: over a long overload never more than 40 in any 1 s");
    expect(s.log.size() >= 200 && s.log.size() + s.w.counts().over_limit == 500,
           "flak watch: ... and every burst is sent or counted");
    expect(s.w.counts().peak == 100, "flak watch: ... with a peak of 100 a second");
}

void watch_clock_tests() {
    Watched s;
    for (int i = 0; i < 50; ++i) s.add(100.0, 100.0 * i, 10.0, static_cast<uint32_t>(i));
    s.step(100.0);
    s.add(5.0, 100, 1.0, 60);
    expect(guns_of(s.step(5.0)) == std::vector<int>{60},
           "flak watch: a clock that goes back clears the waiting bursts and the window");
    for (int i = 0; i < 50; ++i) s.add(6.0, 100.0 * i, 10.0, static_cast<uint32_t>(i));
    s.step(6.0);
    const FlakCounts before = s.w.counts();
    s.w.forget();
    s.add(6.1, 100, 1.0, 61);
    expect(guns_of(s.step(6.1)) == std::vector<int>{61} && before.peak && s.w.counts().peak == before.peak,
           "flak watch: forget() drops the tables and keeps the counts");
    s.w.reset();
    expect(before.peak && s.w.counts().peak == 0 && s.w.counts().over_limit == 0 && s.w.counts().out_of_range == 0,
           "flak watch: reset() drops the counts too");
}

void watch_bad_value_tests() {
    Watched s;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    s.add(1.0, nan, 1.0, 1);
    s.add(1.0, 100, nan, 2);
    s.add(1.0, 100, 1.0, 3);
    expect(guns_of(s.step(1.0)) == std::vector<int>{3} && s.w.counts().out_of_range == 0,
           "flak watch: a burst with a value that is not finite is never sent");
}

void queue_tests() {
    struct Played {
        int gun;
        double pos[3];
    };
    std::vector<Played> played;
    const auto play = [&](uint16_t gun, const double* p) { played.push_back({gun, {p[0], p[1], p[2]}}); };
    FlakBurstsHead h{};
    h.host_ms = 10000;  // host time 10 s
    h.count = 3;
    const FlakBurstRec r[] = {{1, 500, {100, -200, 300}}, {2, 2000, {0, 0, 0}}, {3, 100, {0, 0, 0}}};
    FlakQueue q;
    q.add(h, r, 10.3, 50.0);  // 0.3 s old
    q.take(50.0, play);
    expect(played.size() == 1 && played[0].gun == 3, "flak queue: a burst that is late with its message plays at once");
    played.clear();
    q.take(50.199, play);
    const bool early = played.empty();
    q.take(50.21, play);
    expect(early && played.size() == 1 && played[0].gun == 1 && played[0].pos[0] == 1.0 && played[0].pos[1] == -2.0 &&
               played[0].pos[2] == 3.0,
           "flak queue: the delay is shortened by the age of the message, at the burst's place");
    played.clear();
    q.take(52.0, play);
    q.take(53.0, play);
    expect(played.size() == 1 && played[0].gun == 2, "flak queue: each burst plays once");
    played.clear();
    q.add(h, r, 9.0, 60.0);  // our host clock is behind: no age
    q.take(60.4, play);
    expect(played.size() == 1 && played[0].gun == 3, "flak queue: an age under 0 is 0");
    played.clear();
    q.clear();
    q.take(70.0, play);
    q.add(h, r, 10.0, 70.0);
    q.take(70.6, play);
    expect(played.size() == 2, "flak queue: clear() forgets the waiting bursts");
    played.clear();
    q.clear();
    q.add(h, r, 10.0, 500.0);
    q.take(3.0, play);  // a new mission
    q.take(600.0, play);
    expect(played.empty(), "flak queue: when the local clock goes back, nothing stays stuck");
    const FlakBurstRec longest[] = {{4, 65535, {0, 0, 0}}};
    h.count = 1;
    q.add(h, longest, 10.0, 100.0);
    q.take(100.0, play);
    q.take(166.0, play);
    expect(played.size() == 1 && played[0].gun == 4, "flak queue: ... but the longest delay of a message still plays");
    played.clear();
    h.count = 3;
    q.add(h, r, 12.4, 200.0);  // gun 1 is 1.9 s late, gun 2 0.4 s, gun 3 2.3 s
    q.take(200.0, play);
    expect(played.size() == 2 && played[0].gun == 1 && played[1].gun == 2 && q.too_late() == 1,
           "flak queue: a burst over 2 s late is not played, and counted");
    played.clear();
    q.take(200.0, play);
    q.clear();
    expect(played.empty() && q.too_late() == 1, "flak queue: clear() keeps the count of late bursts");
    q.reset();
    expect(q.too_late() == 0, "flak queue: reset() drops the count too");
}

namespace hk = LazyWorks::SF2Patch::hooks;

/// BulletObject's image with its manager, gun table and gun records, at their offsets.
struct FakeGuns {
    std::vector<uint8_t> image = std::vector<uint8_t>(0x2d000), mgr = std::vector<uint8_t>(0x20),
                         rec = std::vector<uint8_t>(0x400), fx = std::vector<uint8_t>(0x60);
    uint32_t table[3] = {};
    static uint32_t addr(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
    static void put(std::vector<uint8_t>& v, size_t off, uint32_t x) { std::memcpy(v.data() + off, &x, 4); }
    uintptr_t base() const { return reinterpret_cast<uintptr_t>(image.data()); }
    FakeGuns() {
        put(image, 0x2c83c, addr(mgr.data()));
        put(mgr, 0, addr(image.data()) + 0x213e0);
        put(mgr, 0x08, 3);
        put(mgr, 0x14, addr(table));
        table[1] = addr(rec.data());
        put(rec, 0x3f0, addr(fx.data()));
        put(fx, 0x54, 41);
        put(fx, 0x58, 42);
    }
    bool look(uint32_t gun, hk::FlakLook* out) { return hk::flak_look_at(base(), gun, out); }
};

void look_tests() {
    FakeGuns g;
    hk::FlakLook look;
    expect(g.look(1, &look) && look.effect == 41 && look.sound == 42, "flak gun record: its burst's effect and sound");
    FakeGuns::put(g.fx, 0x54, 0xffffffff);
    expect(g.look(1, &look) && look.effect == -1 && look.sound == 42, "flak gun record: a burst with only a sound");
    FakeGuns::put(g.fx, 0x58, 0xffffffff);
    hk::FlakLook kept{1, 2};
    expect(!g.look(1, &kept) && kept.effect == 1, "flak gun record: neither effect nor sound is no burst");
    FakeGuns::put(g.fx, 0x54, 41);
    FakeGuns::put(g.rec, 0x3f0, 0);
    expect(!g.look(1, &kept), "flak gun record: a gun without a burst");
    FakeGuns::put(g.rec, 0x3f0, FakeGuns::addr(g.fx.data()));
    const bool again = g.look(1, &look);
    expect(again && !g.look(0, &kept) && !g.look(3, &kept) && !g.look(0x8000, &kept),
           "flak gun record: an empty place and a gun past the count");
    FakeGuns::put(g.mgr, 0, FakeGuns::addr(g.image.data()) + 0x213e4);
    expect(again && !g.look(1, &kept), "flak gun record: a manager with another vtable is not read");
    FakeGuns::put(g.image, 0x2c83c, 0);
    expect(again && !g.look(1, &kept), "flak gun record: no manager");
    FakeGuns::put(g.image, 0x2c83c, 1);
    expect(again && !g.look(1, &kept) && !hk::flak_look_at(0, 1, &kept), "flak gun record: unreadable memory");
}

void core_log(const char* l) { tprintf("    [core] %s\n", l); }

/// A HostCore with one welcomed ClientCore.
struct Loop {
    HostCore host;
    ClientCore client;
    uint8_t slot = 0;
    uint32_t gen = 0;
    bool welcomed = false;
    bool start() {
        host.start("127.0.0.1", 0, core_log, test_key());
        for (int i = 0; i < 2000 && host.state() == HostCore::State::Starting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (host.state() != HostCore::State::Running) return false;
        host.set_host_time(1000.0);
        HelloMsg hello{};
        std::memcpy(hello.callsign, "CLIENT1", 8);
        std::memcpy(hello.aircraft, "F-4E", 5);
        if (!client.start("127.0.0.1", host.port(), hello, core_log, test_auth())) return false;
        return until([&] {
            HostEvent ev[16];
            const size_t n = host.poll(ev, 16);
            for (size_t i = 0; i < n; ++i) {
                MsgType t{};
                if (ev[i].kind != HostEvent::Message || peek_type(ev[i].data, ev[i].len, t) != Status::Ok || t != MsgType::Hello)
                    continue;
                slot = ev[i].slot;
                gen = ev[i].gen;
                host.set_welcomed(slot, gen, true);
                WelcomeMsg w{};
                w.client_id = static_cast<uint16_t>(slot + 1);
                w.host_game_time = 1000.0;
                uint8_t b[sizeof(w)];
                host.send(slot, gen, b, encode(w, b, sizeof(b)), kChannelReliable, true);
            }
            ClientEvent ce[16];
            const size_t k = client.poll(ce, 16);
            for (size_t i = 0; i < k; ++i) welcomed |= ce[i].kind == ClientEvent::Welcome;
            return welcomed;
        });
    }
    template <class F>
    static bool until(F done) {
        for (const double end = ClientCore::wall_now() + 5.0; ClientCore::wall_now() < end;) {
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    ~Loop() {
        client.stop();
        host.stop();
    }
};

void loopback_tests() {
    Loop l;
    if (!l.start()) return expect(false, "flak loopback: a welcomed client");
    FlakWatch w;
    const double pilots[1][3] = {};
    double now = 1000.0;
    std::vector<std::vector<uint8_t>> messages;
    const auto step = [&](uint32_t gun, double x, double delay) {
        const double pos[3] = {x, -20.0, 3000.0};
        w.add(now, gun, pos, delay);
        w.step(now, pilots, 1, [&](const FlakBurstRec* r, size_t n) {
            uint8_t b[1024];
            const size_t len = encode_flak_bursts(static_cast<uint32_t>(now * 1000.0 + 0.5), r, n, b, sizeof(b));
            messages.push_back({b, b + len});
        });
        now += 0.5;
    };
    step(11, 100, 2.0);
    step(12, 200, 2.0);  // this message is lost
    step(13, 300, 1.0);
    l.host.send_world(l.slot, l.gen, messages[0].data(), messages[0].size(), false);
    l.host.send_world(l.slot, l.gen, messages[2].data(), messages[2].size(), false);
    FlakQueue q;
    int got = 0;
    Loop::until([&] {
        WorldPacket wp[8];
        const size_t n = l.client.poll_world(wp, 8);
        for (size_t i = 0; i < n; ++i) {
            FlakBurstsHead h{};
            const FlakBurstRec* r = nullptr;
            if (decode_flak_bursts(wp[i].data, wp[i].len, h, &r) != Status::Ok) continue;
            q.add(h, r, 1001.0, 50.0);  // host time now, and our own
            ++got;
        }
        return got == 2;
    });
    std::vector<std::pair<double, std::pair<int, double>>> played;  // when, gun and x
    for (double t = 50.0; t < 53.0; t += 0.05)
        q.take(t, [&](uint16_t gun, const double* p) {
            if (p[1] == -20.0 && p[2] == 3000.0) played.push_back({t, {gun, p[0]}});
        });
    const auto near_time = [](double a, double b) { return a > b - 0.01 && a < b + 0.06; };
    // The first is 1 s old: due 1 s on. The third is 0 s old: due 1 s on as well.
    expect(got == 2 && played.size() == 2 && played[0].second == std::pair{11, 100.0} && near_time(played[0].first, 51.0) &&
               played[1].second == std::pair{13, 300.0} && near_time(played[1].first, 51.0),
           "flak loopback: the host's bursts play on the joined PC with gun, place and time, and a lost message costs only "
           "its own");

    const uint32_t before = l.host.counters().dropped_format;
    FlakBurstRec r{1, 0, {0, 0, 0}};
    uint8_t b[64];
    l.client.send_world(b, encode_flak_bursts(1, &r, 1, b, sizeof(b)), false);
    Loop::until([&] { return l.host.counters().dropped_format != before; });
    HostEvent ev[16];
    bool queued = false;
    for (size_t n = l.host.poll(ev, 16), i = 0; i < n; ++i)
        queued |= ev[i].kind == HostEvent::Message && peek_world_type(ev[i].data, ev[i].len) == 55;
    expect(l.host.counters().dropped_format == before + 1 && !queued, "flak loopback: the host refuses bursts from a client");
}

namespace bot = LazyWorks::SF2Patch::bot;

constexpr char kPassword[] = "test-password";  // net_tests.cpp's kTestPassword

void bot_log(const char* l) { tprintf("    [bot] %s\n", l); }

/// The bot as a host on a thread of its own.
struct BotHost {
    bot::ServeConfig cfg;
    std::atomic<uint16_t> port{0};
    std::atomic<bool> stop{false}, done{false};
    std::thread th;
    bool start() {
        cfg.port = 0;
        cfg.password = kPassword;
        cfg.port_out = &port;
        cfg.cancel = &stop;
        cfg.log = bot_log;
        cfg.script = bot::Script::Straight;
        th = std::thread([this] {
            bot::run_serve(cfg);
            done = true;
        });
        for (int i = 0; i < 3000 && port == 0 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return port != 0;
    }
    void finish() {
        stop = true;
        if (th.joinable()) th.join();
    }
    ~BotHost() { finish(); }
};

void bot_parse_tests() {
    bot::FlakScript f;
    expect(bot::parse_flak("12,150,5", &f) && f.on && f.gun == 12 && f.off == 150.0 && f.per_s == 5 &&
               bot::parse_flak("0,0,1", &f) && f.gun == 0 && f.off == 0 && f.per_s == 1 &&
               bot::parse_flak("32767,2000,40", &f) && f.gun == 32767 && f.off == 2000 && f.per_s == 40,
           "bot --flak GUN,OFF_M,PER_S");
    for (const char* bad : {"", "1,2", "1,2,3,4", "32768,0,1", "-1,0,1", "x,0,1", "1,-1,1", "1,2001,1", "1,nan,1", "1,0,0",
                            "1,0,41", "1,0,1.5", "1,0,"}) {
        bot::FlakScript u;
        u.gun = 7;
        expect(!bot::parse_flak(bad, &u) && u.gun == 7 && !u.on, bad);
    }
    expect(!bot::flak_error(0, false) && !bot::flak_error(1, true), "bot --flak: once with --serve, nothing to say without it");
    expect(bot::flak_error(1, false) != nullptr, "bot --flak is for a host, not a client");
    expect(bot::flak_error(2, true) != nullptr, "bot --flak: a second is refused");
    expect(bot::ServeConfig{}.flak_every == 10.0 && bot::ServeConfig{}.flak_for == 5.0, "bot --flak: for 5 s every 10 s");
}

void bot_serve_tests_of_flak() {
    BotHost s;
    s.cfg.flak = {true, 12, 100.0, 20};
    s.cfg.flak_every = 1.0;
    s.cfg.flak_for = 0.5;
    if (!s.start()) return expect(false, "bot serve listening (--flak)");
    ClientCore c;
    HelloMsg hello{};
    std::memcpy(hello.callsign, "CLIENT1", 8);
    std::memcpy(hello.aircraft, "F-4E", 5);
    expect(c.start("127.0.0.1", s.port, hello, core_log, test_auth()), "client start");
    struct Burst {
        double wall;
        FlakBurstRec r;
    };
    std::vector<Burst> got;
    double next_send = 0;
    uint32_t seq = 0;
    for (const double end = ClientCore::wall_now() + 8.0; ClientCore::wall_now() < end && got.size() < 25;) {
        ClientEvent ev[16];
        while (c.poll(ev, 16) > 0) {}
        double t = 0;
        if (c.clock_now(ClientCore::wall_now(), &t) && t >= next_send) {
            next_send = t + 0.05;
            StateMsg m{};  // the jet stays put and says it flies north at 200 m/s
            m.seq = ++seq;
            m.game_time = t;
            m.pos[0] = 5000.0;
            m.pos[1] = 6000.0;
            m.pos[2] = 2500.0;
            m.vel[1] = 200.0f;
            uint8_t b[kJetFrameWire];
            c.send_world(b, encode(frame_pack(m, JetAnimMsg{}), b, sizeof(b)), false);
        }
        WorldPacket wp[8];
        const size_t n = c.poll_world(wp, 8);
        for (size_t i = 0; i < n; ++i) {
            FlakBurstsHead h{};
            const FlakBurstRec* r = nullptr;
            if (decode_flak_bursts(wp[i].data, wp[i].len, h, &r) != Status::Ok) continue;
            for (size_t j = 0; j < h.count; ++j) got.push_back({ClientCore::wall_now(), r[j]});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    c.stop();
    s.finish();
    if (got.size() < 25) return expect(false, "loopback: --flak sends bursts");
    bool place = true, alternate = true;
    size_t pauses = 0;
    for (size_t i = 0; i < got.size(); ++i) {
        const FlakBurstRec& r = got[i].r;
        place = place && r.gun == 12 && r.delay_ms == 1000 && std::abs(std::abs(r.pos[0] - 500000) - 10000) <= 2 &&
                std::abs(r.pos[1] - 620000) <= 2 && std::abs(r.pos[2] - 250000) <= 2;
        if (i) alternate = alternate && (r.pos[0] > 500000) != (got[i - 1].r.pos[0] > 500000);
        if (i && got[i].wall - got[i - 1].wall > 0.3) ++pauses;
    }
    expect(place, "loopback: --flak: bursts 1 s ahead of the client's jet, to the side, with a delay of 1 s");
    expect(alternate, "loopback: ... alternately left and right of its path");
    expect(pauses >= 1 && pauses <= 3 && got.size() < 40, "loopback: ... at the given rate, on for a while and then off");
}

void bot_client_tests_of_flak() {
    BotHost s;
    s.cfg.flak = {true, 12, 100.0, 20};
    s.cfg.flak_every = 0.6;
    s.cfg.flak_for = 0.3;
    if (!s.start()) return expect(false, "bot serve listening (--flak, a bot client)");
    bot::BotConfig bc;
    bc.password = kPassword;
    bc.host = "127.0.0.1:" + std::to_string(s.port.load());
    bc.duration = 2.5;
    bc.world_join = true;
    bc.log = bot_log;
    const bot::BotResult r = bot::run_bot(bc);
    s.finish();
    expect(r.code == 0 && r.flak_rx >= 2, "loopback: the bot client counts the flak bursts it gets");
}

}  // namespace

void flak_tests() {
    tprintf("flak bursts from the host\n");
    wire_tests();
    malformed_tests();
    quantise_tests();
    kind_tests();
    watch_range_tests();
    watch_period_tests();
    watch_limit_tests();
    watch_nearest_again_tests();
    watch_window_tests();
    watch_clock_tests();
    watch_bad_value_tests();
    queue_tests();
    look_tests();
    loopback_tests();
    bot_parse_tests();
    bot_serve_tests_of_flak();
    bot_client_tests_of_flak();
}
