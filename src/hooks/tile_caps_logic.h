#pragma once
// Pure arithmetic of the Draw Range tile pool: what a theatre's terrain object tiles need. No game includes. Unit tested in tests/net_tests.cpp.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "hooks/draw_range_logic.h"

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
/// <summary>Pool tiles built per frame at most.</summary>
constexpr int kBuildBudget = 4;

/// <summary>Vertices the pool may upload per frame; 0 = no budget.</summary>
constexpr long long kPoolVertexBudget = 0;

/// <summary>The largest k whose first k entries sum to at most budget. budget &lt;= 0 gives n, n &lt;= 0 gives 0; negative entries count as 0.</summary>
inline int budget_cut(const int* vertices, int n, long long budget) {
    if (n <= 0 || !vertices) return 0;
    if (budget <= 0) return n;
    long long sum = 0;
    for (int k = 0; k < n; ++k) {
        sum += vertices[k] > 0 ? vertices[k] : 0;
        if (sum > budget) return k;
    }
    return n;
}

/// <summary>Pool slots beyond the disc's own tiles: budget / tile bytes, minus the disc, at most kMaxPoolSlots. 0 for tile bytes &lt;= 0.</summary>
inline int pool_slots(long long budget, int disc_rings, long long tile_bytes) {
    if (tile_bytes <= 0 || budget <= 0) return 0;
    const long long n = budget / tile_bytes - object_tiles(disc_rings);
    return n < 0 ? 0 : n > kMaxPoolSlots ? kMaxPoolSlots : static_cast<int>(n);
}

/// <summary>A terrain object tile (grid cell) and the distance from the camera to its nearest point.</summary>
struct TileRef {
    int tx, ty;
    float nearest;
};

/// <summary>
/// The tiles to build into the pool: inside the field, outside the object disc around the camera tile, within reach of the camera
/// and visible, nearest first, at most max_tiles (out must hold that many). reach_used is the farthest kept tile's distance when
/// the list was cut, else reach. Returns the count.
/// </summary>
template <class Visible>
int select_tiles(double cam_x, double cam_y, float tile, int width, int height, int disc_rings, float reach, int max_tiles, Visible&& visible,
                 TileRef* out, float* reach_used) {
    *reach_used = reach;
    if (max_tiles <= 0 || !(tile > 0.0f) || width <= 0 || height <= 0) return 0;
    const double t = tile;
    const int cx = static_cast<int>(std::floor(cam_x / t)), cy = static_cast<int>(std::floor(cam_y / t));
    const long long r2 = static_cast<long long>(disc_rings) * disc_rings + 1;
    const int x0 = (std::max)(0, static_cast<int>(std::floor((cam_x - reach) / t)));
    const int x1 = (std::min)(width - 1, static_cast<int>(std::floor((cam_x + reach) / t)));
    const int y0 = (std::max)(0, static_cast<int>(std::floor((cam_y - reach) / t)));
    const int y1 = (std::min)(height - 1, static_cast<int>(std::floor((cam_y + reach) / t)));
    auto farther = [](const TileRef& a, const TileRef& b) {
        if (a.nearest != b.nearest) return a.nearest < b.nearest;
        return a.ty != b.ty ? a.ty < b.ty : a.tx < b.tx;
    };
    int n = 0;
    bool cut = false;
    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx) {
            const long long dx = tx - cx, dy = ty - cy;
            if (dx * dx + dy * dy <= r2) continue;
            const float nearest = tile_nearest_distance(static_cast<float>(tx * t - cam_x), static_cast<float>(ty * t - cam_y), tile);
            if (!(nearest <= reach) || !visible(tx, ty)) continue;
            const TileRef r{tx, ty, nearest};
            if (n < max_tiles) {
                out[n++] = r;
                std::push_heap(out, out + n, farther);
            } else {
                cut = true;
                if (!farther(r, out[0])) continue;
                std::pop_heap(out, out + n, farther);
                out[n - 1] = r;
                std::push_heap(out, out + n, farther);
            }
        }
    std::sort_heap(out, out + n, farther);
    if (cut && n > 0) *reach_used = out[n - 1].nearest;
    return n;
}

/// <summary>
/// Which pool slot holds which tile. Slots are never moved: a wanted tile keeps its slot, a new one takes a free slot or the slot
/// whose tile was wanted longest ago (never one wanted this frame). Fixed arrays, no heap.
/// </summary>
struct SlotTable {
    /// <summary>Sets the slot count (clamped to 0..kMaxPoolSlots) and empties every slot.</summary>
    void reset(int slots) {
        planned_n_ = 0;
        slots_ = slots < 0 ? 0 : slots > kMaxPoolSlots ? kMaxPoolSlots : slots;
        clear();
        evictions_ = 0;
    }
    void clear() {
        for (int i = 0; i < kMaxPoolSlots; ++i) {
            used_[i] = built_[i] = false;
            tx_[i] = ty_[i] = 0;
            last_[i] = 0;
        }
    }
    /// <summary>
    /// Places the wanted tiles (nearest first) for this frame. Writes up to max_build slots that are wanted and not built, in the order
    /// of wanted, to build and returns how many. A wanted tile gets no slot when every slot is wanted this frame.
    /// </summary>
    int assign(const TileRef* wanted, int n, unsigned frame, int* build, int max_build) {
        frame_ = frame;
        int* const slot_of = planned_;
        const int count = n < kMaxPoolSlots ? n : kMaxPoolSlots;
        for (int k = 0; k < count; ++k) {
            slot_of[k] = -1;
            for (int s = 0; s < slots_; ++s)
                if (used_[s] && tx_[s] == wanted[k].tx && ty_[s] == wanted[k].ty) {
                    slot_of[k] = s;
                    last_[s] = frame;
                    break;
                }
        }
        for (int k = 0; k < count; ++k) {
            if (slot_of[k] >= 0) continue;
            int pick = -1;
            for (int s = 0; s < slots_ && pick < 0; ++s)
                if (!used_[s]) pick = s;
            if (pick < 0)
                for (int s = 0; s < slots_; ++s)
                    if (last_[s] != frame && (pick < 0 || static_cast<int>(last_[s] - last_[pick]) < 0)) pick = s;
            if (pick < 0) continue;
            if (used_[pick]) ++evictions_;
            used_[pick] = true;
            built_[pick] = false;
            tx_[pick] = wanted[k].tx;
            ty_[pick] = wanted[k].ty;
            last_[pick] = frame;
            slot_of[k] = pick;
        }
        planned_n_ = count;
        int nb = 0;
        for (int k = 0; k < count && nb < max_build; ++k)
            if (slot_of[k] >= 0 && !built_[slot_of[k]]) build[nb++] = slot_of[k];
        return nb;
    }
    void mark_built(int slot) {
        if (slot >= 0 && slot < slots_ && used_[slot]) built_[slot] = true;
    }
    /// <summary>Built and wanted this frame.</summary>
    bool drawable(int slot) const { return slot >= 0 && slot < slots_ && used_[slot] && built_[slot] && last_[slot] == frame_; }
    /// <summary>The slot that holds the tile and is drawable (built, wanted this frame), else -1.</summary>
    int slot_of(int tx, int ty) const {
        for (int s = 0; s < slots_; ++s)
            if (drawable(s) && tx_[s] == tx && ty_[s] == ty) return s;
        return -1;
    }
    /// <summary>The drawable slot of wanted tile k from the last assign (no scan), else -1.</summary>
    int planned_slot(int k) const { return k >= 0 && k < planned_n_ && drawable(planned_[k]) ? planned_[k] : -1; }
    /// <summary>1 and the tile when the slot holds one, else 0.</summary>
    int tile_of(int slot, int& tx, int& ty) const {
        if (slot < 0 || slot >= slots_ || !used_[slot]) return 0;
        tx = tx_[slot];
        ty = ty_[slot];
        return 1;
    }
    /// <summary>Probe: how many times a slot that held a tile was given to another.</summary>
    int evictions() const { return evictions_; }

private:
    int slots_ = 0, evictions_ = 0, planned_n_ = 0;
    int planned_[kMaxPoolSlots] = {};
    unsigned frame_ = 0;
    bool used_[kMaxPoolSlots] = {}, built_[kMaxPoolSlots] = {};
    int tx_[kMaxPoolSlots] = {}, ty_[kMaxPoolSlots] = {};
    unsigned last_[kMaxPoolSlots] = {};
};

}  // namespace LazyWorks::SF2Patch::draw_range
