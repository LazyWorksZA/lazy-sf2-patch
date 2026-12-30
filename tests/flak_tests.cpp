// The flak bursts that the host sends to the joined PCs.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "net/world_proto.h"
#include "test_checks.h"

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

}  // namespace

void flak_tests() {
    tprintf("flak bursts from the host\n");
    wire_tests();
    malformed_tests();
    quantise_tests();
}
