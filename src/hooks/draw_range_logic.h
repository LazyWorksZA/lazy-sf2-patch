#pragma once
// Pure rules of the Draw Range pre-check (Hook B). No game includes. Unit tested in tests/net_tests.cpp.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#include "config.h"

namespace LazyWorks::SF2Patch::draw_range {

/// <summary>Far mode: objects beyond the foreground far plane must cover at least this many pixels.</summary>
constexpr float kFarMinPixels = 1.5f;

/// <summary>True for the main or mirror foreground pass camera (near 0.05..1000, far beyond 1000); not the cockpit (near below 0.05) or background (near 1000 and up) camera.</summary>
inline bool is_foreground_camera(float cam_near, float cam_far) {
    if (!std::isfinite(cam_near) || !std::isfinite(cam_far)) return false;
    return cam_near >= 0.05f && cam_near < 1000.0f && cam_far > 1000.0f;
}

/// <summary>
/// A camera viewport coordinate from its stored 32 bits, read as an int when small and as a float otherwise (the decompile does not
/// settle which; see lazy-sf2-recon).
/// </summary>
inline int viewport_coord(uint32_t bits) {
    if (bits <= 65536u) return static_cast<int>(bits);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return std::isfinite(f) && f > -65536.0f && f < 65536.0f ? static_cast<int>(f) : 0;
}

/// <summary>
/// False for a square viewport (the cockpit mirror's 1024x1024 render target); true for a screen-shaped one and for an unusable
/// rectangle. The pool follows the main view only.
/// </summary>
inline bool is_main_view(int left, int top, int right, int bottom) {
    const int w = right - left + 1, h = bottom - top + 1;
    if (w <= 0 || h <= 0) return true;
    return w != h;
}

/// <summary>True when the model's near edge (d - r) is at or past the foreground far plane. False for non-finite input or fg_far &lt;= 0.</summary>
inline bool beyond_foreground(float d, float r, float fg_far) {
    if (!std::isfinite(d) || !std::isfinite(r) || !std::isfinite(fg_far) || fg_far <= 0.0f) return false;
    return d - r >= fg_far;
}

/// <summary>True when a sphere of radius r at distance d spans at least min_px pixels (r * focal_px / d). False for d, r or focal_px &lt;= 0 or non-finite.</summary>
inline bool pixel_rule(float d, float r, float focal_px, float min_px) {
    if (!std::isfinite(d) || !std::isfinite(r) || !std::isfinite(focal_px) || !std::isfinite(min_px)) return false;
    if (d <= 0.0f || r <= 0.0f || focal_px <= 0.0f) return false;
    return r * focal_px / d >= min_px;
}

/// <summary>
/// The model pre-check result. Stock: the stock result. Far and Max: the stock result, or inside the size cull cap
/// (and, for Far beyond the foreground far plane, the pixel rule). Never narrower than stock.
/// </summary>
inline bool precheck(config::DrawRange mode, bool stock_pass, float d2, float size_cap2, float r, float focal_px, float fg_far) {
    if (mode == config::DrawRange::Stock || stock_pass) return stock_pass;
    if (!std::isfinite(d2) || d2 < 0.0f || !std::isfinite(fg_far) || fg_far <= 0.0f) return stock_pass;
    if (!(d2 < size_cap2)) return false;
    if (mode == config::DrawRange::Far) {
        const float d = std::sqrt(d2);
        if (beyond_foreground(d, r, fg_far)) return pixel_rule(d, r, focal_px, kFarMinPixels);
    }
    return true;
}

/// <summary>The target-area gate (area+0xe4) raised so the area passes out to the far plane: max(gate, far2 / zoom2).</summary>
inline float area_gate_floor(float gate, float far2, float zoom2) {
    if (!std::isfinite(gate) || !std::isfinite(far2) || !std::isfinite(zoom2) || far2 <= 0.0f || zoom2 <= 0.0f) return gate;
    return std::fmax(gate, far2 / zoom2);
}

/// <summary>
/// The original gate of each target area, saved the first time it is raised so Stock can write it back. Bound to one mission
/// object, area array and area count: a change of any of them forgets everything.
/// </summary>
struct AreaGateStore {
    static constexpr int kCapacity = 1024;

    /// <summary>Binds to the mission; false (nothing saved) when count is outside 1..kCapacity.</summary>
    bool bind(const void* owner, const void* array, int count) {
        if (count < 1 || count > kCapacity) return false;
        if (owner != owner_ || array != array_ || count != count_) {
            clear();
            owner_ = owner;
            array_ = array;
            count_ = count;
        }
        return true;
    }
    void remember(int i, float gate) {
        if (i < 0 || i >= kCapacity || saved_[i]) return;
        saved_[i] = true;
        gate_[i] = gate;
    }
    bool has(int i) const { return i >= 0 && i < kCapacity && saved_[i]; }
    float original(int i) const { return gate_[i]; }
    void clear() {
        for (bool& s : saved_) s = false;
        owner_ = nullptr;
        array_ = nullptr;
        count_ = 0;
    }
    bool any() const {
        for (bool s : saved_)
            if (s) return true;
        return false;
    }

private:
    const void* owner_ = nullptr;
    const void* array_ = nullptr;
    int count_ = 0;
    bool saved_[kCapacity] = {};
    float gate_[kCapacity] = {};
};

/// <summary>Probe: counts calls per (module, rva) caller in a small fixed table; callers beyond the capacity are dropped.</summary>
struct CallerTable {
    static constexpr int kCapacity = 16;
    struct Entry {
        const void* module = nullptr;
        unsigned rva = 0;
        int count = 0;
    };

    void add(const void* module, unsigned rva) {
        for (int i = 0; i < used_; ++i)
            if (e_[i].module == module && e_[i].rva == rva) {
                ++e_[i].count;
                return;
            }
        if (used_ < kCapacity) e_[used_++] = {module, rva, 1};
    }
    /// <summary>Copies up to n entries, highest count first, into out (may be null to only count). Returns how many.</summary>
    int top(int n, Entry* out) const {
        Entry s[kCapacity];
        for (int i = 0; i < used_; ++i) s[i] = e_[i];
        for (int i = 1; i < used_; ++i)
            for (int j = i; j > 0 && s[j].count > s[j - 1].count; --j) std::swap(s[j], s[j - 1]);
        const int k = n < used_ ? n : used_;
        if (out)
            for (int i = 0; i < k; ++i) out[i] = s[i];
        return k;
    }
    void clear() { used_ = 0; }

private:
    Entry e_[kCapacity];
    int used_ = 0;
};

/// <summary>Probe: lets one sample through per window id (not thread safe; a lost race gives one extra sample at most).</summary>
struct SampleGate {
    bool take(unsigned window) {
        if (valid_ && window == last_) return false;
        valid_ = true;
        last_ = window;
        return true;
    }

private:
    bool valid_ = false;
    unsigned last_ = 0;
};

/// <summary>Probe: LAZYSF2_PROBE_RINGS text to a ring count 2..16; 0 when unset or invalid.</summary>
inline int parse_probe_rings(const char* text) {
    if (!text || !*text) return 0;
    int v = 0;
    for (const char* p = text; *p; ++p) {
        if (*p < '0' || *p > '9' || v > 100) return 0;
        v = v * 10 + (*p - '0');
    }
    return v >= 2 && v <= 16 ? v : 0;
}

/// <summary>Probe: the terrain horizon (m) for a ring override of rings: at least (rings + 2) x 2000 m (tile size), so the ring clamp does not cut it.</summary>
inline float ring_override_horizon(float horizon, int rings) {
    const float need = static_cast<float>(rings + 2) * 2000.0f;
    return horizon > need ? horizon : need;
}

/// <summary>Terrain ring counts raised at flight start for Far and Max (the engine default is 4).</summary>
constexpr int kFarRings = 6, kMaxRings = 8;

/// <summary>The terrain ring count to set for a mode; 0 leaves the game's own value.</summary>
inline int rings_for_mode(config::DrawRange mode) {
    return mode == config::DrawRange::Far ? kFarRings : mode == config::DrawRange::Max ? kMaxRings : 0;
}

/// <summary>
/// The ring count to write into the terrain block: the probe override when set (greater than 0); 0 (leave the block) for Stock
/// (mode_rings 0); else the larger of the block's own count and the mode's, so a mode is never narrower than stock.
/// </summary>
inline int rings_to_apply(int block_rings, int mode_rings, int probe_rings) {
    if (probe_rings > 0) return probe_rings;
    if (mode_rings <= 0) return 0;
    return block_rings > mode_rings ? block_rings : mode_rings;
}

/// <summary>Pixel rule of the terrain objects per mode: Stock 0 (no rule), Far 1.5, Max 0.75.</summary>
inline float min_pixels(config::DrawRange mode) {
    return mode == config::DrawRange::Far ? 1.5f : mode == config::DrawRange::Max ? 0.75f : 0.0f;
}

/// <summary>Focal lengths (px) below this are taken as invalid.</summary>
constexpr float kMinValidFocal = 100.0f;

/// <summary>Object size s (m) in the terrain pixel rule: the fade ends where s spans min_pixels on screen.</summary>
constexpr float kObjectRadius = 12.0f;

/// <summary>The distance at which a 12 m object spans the mode's pixel rule: Stock or an invalid focal length 0.</summary>
inline float pixel_edge(config::DrawRange mode, float focal_px) {
    if (mode == config::DrawRange::Stock || !std::isfinite(focal_px) || focal_px < kMinValidFocal) return 0.0f;
    return kObjectRadius * focal_px / min_pixels(mode);
}

/// <summary>
/// The terrain object fade end in metres. Stock or an invalid focal length: the stock (rings - 1) x tile. Otherwise the distance
/// at which a 12 m object spans min_pixels, capped at the ring edge (or pool_reach when larger; 0 = no pool) and never below the stock 4-ring end (3 x tile). 0 when rings &lt; 2 or tile &lt;= 0 (nothing to write).
/// </summary>
inline float fade_target(config::DrawRange mode, float focal_px, int rings, float tile, float pool_reach) {
    if (rings < 2 || !(tile > 0.0f) || !std::isfinite(tile)) return 0.0f;
    const float stock = static_cast<float>(rings - 1) * tile;
    const float cap = pool_reach > stock ? pool_reach : stock;  // the pool builds tiles past the ring edge
    if (mode == config::DrawRange::Stock || !std::isfinite(focal_px) || focal_px < kMinValidFocal) return stock;
    const float px = kObjectRadius * focal_px / min_pixels(mode);
    const float floor_end = 3.0f * tile < stock ? 3.0f * tile : stock;  // never closer than the stock 4-ring end
    const float e = px < cap ? px : cap;
    return e < floor_end ? floor_end : e;
}

/// <summary>True when the last written fade end is unset (&lt;= 0) or the new one differs by more than 1 %.</summary>
inline bool fade_changed(float old_end, float new_end) {
    return old_end <= 0.0f || std::fabs(new_end - old_end) > 0.01f * old_end;
}

/// <summary>
/// Distance from the camera to the nearest point of a tile square: corner (rel_a, rel_b) relative to the camera on the two
/// horizontal axes, size tile x tile. Horizontal only: the height offset is the altitude above sea level, not above the terrain.
/// </summary>
inline float tile_nearest_distance(float rel_a, float rel_b, float tile) {
    auto axis = [tile](float c) { return c > 0.0f ? c : (c + tile < 0.0f ? -(c + tile) : 0.0f); };
    const float a = axis(rel_a), b = axis(rel_b);
    return std::sqrt(a * a + b * b);
}

/// <summary>True when a tile is wholly past the published fade end (Far, Max only). False for fade_end &lt;= 0 or non-finite input.</summary>
inline bool tile_skip(config::DrawRange mode, float nearest, float fade_end) {
    if (mode == config::DrawRange::Stock) return false;
    if (!std::isfinite(nearest) || !std::isfinite(fade_end) || fade_end <= 0.0f) return false;
    return nearest > fade_end;
}

/// <summary>True when a far building's background draw can be skipped: Far or Max, probe switch not off, model bounds ready, camera read, frustum test said outside (0).</summary>
inline bool skip_off_screen(config::DrawRange mode, bool switch_off, bool model_ready, bool camera_ok, int frustum_result) {
    return mode != config::DrawRange::Stock && !switch_off && model_ready && camera_ok && frustum_result == 0;
}

/// <summary>Probe vantage points (Ctrl+Shift+U): distances from a target area, and the altitude, in metres.</summary>
constexpr double kVantageDistances[3] = {15000.0, 25000.0, 40000.0};
constexpr double kVantageAltitude = 3000.0;
/// <summary>The jet faces this many radians (20 degrees) left of the area.</summary>
constexpr double kVantageLeftOffset = 0.35;

/// <summary>
/// The point dist metres from the area centre (ax, ay) along heading_from_area (radians; x += d sin h, y += d cos h),
/// and the heading from that point back to the area, in (-pi, pi].
/// </summary>
inline void vantage_point(double ax, double ay, double dist, double heading_from_area, double out_xy[2], double* heading_to_area) {
    out_xy[0] = ax + dist * std::sin(heading_from_area);
    out_xy[1] = ay + dist * std::cos(heading_from_area);
    *heading_to_area = std::atan2(ax - out_xy[0], ay - out_xy[1]);
}

}  // namespace LazyWorks::SF2Patch::draw_range
