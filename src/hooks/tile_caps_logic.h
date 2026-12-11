#pragma once
// Pure arithmetic of the Draw Range tile pool: what a theatre's terrain object tiles need. No game includes. Unit tested in tests/net_tests.cpp.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace LazyWorks::SF2Patch::draw_range {

/// <summary>Vertex and index counts of the solid and the alpha list of a terrain object tile.</summary>
struct TileCaps {
    int solid_v = 0, solid_i = 0, alpha_v = 0, alpha_i = 0;
};

/// <summary>
/// The sums of vertex and index counts over the solid and the alpha templates of one theatre .TOD file. False when a count is
/// negative, a read passes the end, or the parse does not end exactly at size. See lazy-sf2-recon: tod_stats.py for the layout.
/// </summary>
inline bool tod_need(const uint8_t* data, size_t size, TileCaps& out) {
    size_t p = 0;
    auto i32 = [&](int32_t& v) {
        if (size - p < 4) return false;
        std::memcpy(&v, data + p, 4);
        p += 4;
        return true;
    };
    auto skip = [&](long long n) {
        if (n < 0 || static_cast<unsigned long long>(n) > size - p) return false;
        p += static_cast<size_t>(n);
        return true;
    };
    auto list = [&](int32_t count, long long& vsum, long long& isum) {
        for (int32_t k = 0; k < count; ++k) {
            int32_t chance, nv, ni, reserved, flags;
            if (!i32(chance) || !i32(nv) || !i32(ni) || !i32(reserved) || nv < 0 || ni < 0) return false;
            vsum += nv;
            isum += ni;
            if (!skip(static_cast<long long>(nv) * 32 + static_cast<long long>(ni) * 2) || !i32(flags)) return false;
            if ((flags & 0xffff) != 0 && !skip(4 + 0x120)) return false;
            if (!skip(7 * 4 + 8)) return false;
        }
        return true;
    };
    int32_t ns, na;
    if (!i32(ns) || !i32(na) || ns < 0 || na < 0) return false;
    long long sv = 0, si = 0, av = 0, ai = 0;
    if (!list(ns, sv, si) || !list(na, av, ai) || p != size) return false;
    if (sv > INT32_MAX || si > INT32_MAX || av > INT32_MAX || ai > INT32_MAX) return false;
    out = {static_cast<int>(sv), static_cast<int>(si), static_cast<int>(av), static_cast<int>(ai)};
    return true;
}

/// <summary>Raises each field of acc to at least the one in one.</summary>
inline void need_max(TileCaps& acc, const TileCaps& one) {
    if (one.solid_v > acc.solid_v) acc.solid_v = one.solid_v;
    if (one.solid_i > acc.solid_i) acc.solid_i = one.solid_i;
    if (one.alpha_v > acc.alpha_v) acc.alpha_v = one.alpha_v;
    if (one.alpha_i > acc.alpha_i) acc.alpha_i = one.alpha_i;
}

/// <summary>The buffer cap for a need: need plus a tenth (rounded up) plus one, at least 64, at most the stock capacity.</summary>
inline int tile_cap(int need, int stock) {
    long long c = (static_cast<long long>(need < 0 ? 0 : need) * 11 + 9) / 10 + 1;
    if (c < 64) c = 64;
    if (c > stock) c = stock;
    return static_cast<int>(c);
}

/// <summary>The four caps for a theatre's need, each limited by the stock capacities.</summary>
inline TileCaps caps_for_need(const TileCaps& need, const TileCaps& stock) {
    return {tile_cap(need.solid_v, stock.solid_v), tile_cap(need.solid_i, stock.solid_i), tile_cap(need.alpha_v, stock.alpha_v),
            tile_cap(need.alpha_i, stock.alpha_i)};
}

/// <summary>Bytes of one tile's buffers: 32 per vertex, 2 per index.</summary>
inline long long tile_bytes(const TileCaps& c) {
    return (static_cast<long long>(c.solid_v) + c.alpha_v) * 32 + (static_cast<long long>(c.solid_i) + c.alpha_i) * 2;
}

/// <summary>The tiles in the object disc of a ring count: grid cells with x * x + y * y &lt;= rings * rings + 1.</summary>
inline int object_tiles(int rings) {
    if (rings < 0) return 0;
    const long long r2 = static_cast<long long>(rings) * rings + 1;
    int n = 0;
    for (int x = -rings - 1; x <= rings + 1; ++x)
        for (int y = -rings - 1; y <= rings + 1; ++y)
            if (static_cast<long long>(x) * x + static_cast<long long>(y) * y <= r2) ++n;
    return n;
}

/// <summary>The memory the tile pool may use: 256 MiB.</summary>
constexpr long long kPoolBudgetBytes = 256LL * 1024 * 1024;
constexpr int kMaxPoolSlots = 512;

/// <summary>Pool slots beyond the disc's own tiles: budget / tile bytes, minus the disc, at most kMaxPoolSlots. 0 for tile bytes &lt;= 0.</summary>
inline int pool_slots(long long budget, int disc_rings, long long tile_bytes) {
    if (tile_bytes <= 0 || budget <= 0) return 0;
    const long long n = budget / tile_bytes - object_tiles(disc_rings);
    return n < 0 ? 0 : n > kMaxPoolSlots ? kMaxPoolSlots : static_cast<int>(n);
}

}  // namespace LazyWorks::SF2Patch::draw_range
