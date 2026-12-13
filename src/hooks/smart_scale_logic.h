#pragma once
// Pure logic of smart scaling (distant aircraft drawn larger): the curve, the draw-range split, the aircraft set and the far list.
// Research: G. Serfoss, PhD dissertation, Arizona State University 2003 (DTIC ADA414893); why485, "Smart Scaling Demonstration" (itch.io).
// No game includes. Unit tested in tests/net_tests.cpp. The curve is Sanpat's v2 fit; see MANUAL.md for the credits.

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace LazyWorks::SF2Patch::hooks::smart {

enum class Mode : int { Off = 0, On = 1, NotUpClose = 2 };

enum class Range { Stock, Foreground, Far, Out };

constexpr float kMaxRange = 40000.0f;

/// <summary>Scale factor for an aircraft at d_m metres, seen with a camera of fov_deg across width_px. 1 for Off and for bad input.</summary>
inline float scale_for(Mode mode, float d_m, float fov_deg, float width_px) {
    if (mode == Mode::Off || !std::isfinite(d_m) || !std::isfinite(fov_deg) || !std::isfinite(width_px)) return 1.0f;
    if (fov_deg <= 0.0f || width_px <= 0.0f || d_m < 0.0f) return 1.0f;
    const float r = d_m * 3.28084f / 1000.0f;  // kft
    const float rc = (std::min)(r, 31.2f);
    const float curve = 1.0f + 0.09226f * rc - 0.00148f * rc * rc;
    const float u = (std::max)(1.0f, curve * fov_deg * 60.0f / (2.0f * width_px));
    float s;
    if (mode == Mode::On)
        s = 1.0f + (u - 1.0f) * (std::min)(1.0f, r / 6.0f);
    else
        s = 1.0f + (u - 1.0f) * (std::clamp)((d_m - 1000.0f) / 828.8f, 0.0f, 1.0f);
    return (std::min)(s, 10.0f);
}

/// <summary>Which draw pass an object at squared distance d2 belongs to; fg_far is the foreground far distance, 0 when unknown.</summary>
inline Range range_for(bool extended, float d2, float fg_far) {
    if (!extended) return Range::Stock;
    if (d2 >= kMaxRange * kMaxRange) return Range::Out;
    if (fg_far > 0.0f && d2 > fg_far * fg_far) return Range::Far;
    return Range::Foreground;
}

/// <summary>The probe hotkey order: Off, On, NotUpClose, Off.</summary>
inline Mode next_mode(Mode m) { return m == Mode::Off ? Mode::On : m == Mode::On ? Mode::NotUpClose : Mode::Off; }

inline bool is_mirror_viewport(int left, int top, int right, int bottom) { return right - left == bottom - top; }

/// <summary>out = origin + s * (pos - origin).</summary>
inline void scale_about(const float origin[3], const float pos[3], float s, float out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = origin[i] + s * (pos[i] - origin[i]);
}

/// <summary>out = s * rot (3x3).</summary>
inline void scale_rotation(const float rot[9], float s, float out[9]) {
    for (int i = 0; i < 9; ++i) out[i] = s * rot[i];
}

/// <summary>The probe override: a forced factor above 1 applies past 1500 m, whatever the mode; otherwise the curve.</summary>
inline float scale_or_forced(float forced, Mode mode, float d_m, float fov_deg, float width_px) {
    if (forced > 1.0f && d_m > 1500.0f) return forced;
    return scale_for(mode, d_m, fov_deg, width_px);
}

/// <summary>Models seen as aircraft this frame or the last. Linear scan; a full set drops new notes.</summary>
class AircraftSet {
public:
    void note(const void* model, unsigned frame) {
        Entry* free_slot = nullptr;
        for (Entry& e : e_) {
            if (e.model == model) {
                e.frame = frame;
                return;
            }
            if (!free_slot && (!e.model || !fresh(e.frame, frame))) free_slot = &e;
        }
        if (free_slot) *free_slot = {model, frame};
    }
    void clear() {
        for (Entry& e : e_) e = {};
    }
    bool contains(const void* model, unsigned frame) const {
        for (const Entry& e : e_)
            if (e.model == model) return fresh(e.frame, frame);
        return false;
    }

private:
    struct Entry {
        const void* model = nullptr;
        unsigned frame = 0;
    };
    static bool fresh(unsigned noted, unsigned now) { return noted == now || noted + 1 == now; }
    Entry e_[256];
};

/// <summary>Models queued for the far draw pass, at most 64, no duplicates; each entry carries the frame it was queued in.</summary>
class FarList {
public:
    bool add(const void* model, unsigned frame) {
        for (size_t i = 0; i < n_; ++i)
            if (m_[i] == model) {
                f_[i] = frame;
                return false;
            }
        if (n_ >= 64) return false;
        f_[n_] = frame;
        m_[n_++] = model;
        return true;
    }
    size_t size() const { return n_; }
    const void* at(size_t i) const { return m_[i]; }
    /// <summary>True when entry i was queued this frame or the last.</summary>
    bool fresh(size_t i, unsigned frame) const { return f_[i] == frame || f_[i] + 1 == frame; }
    void clear() { n_ = 0; }

private:
    const void* m_[64] = {};
    unsigned f_[64] = {};
    size_t n_ = 0;
};

}  // namespace LazyWorks::SF2Patch::hooks::smart
