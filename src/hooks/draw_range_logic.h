#pragma once
// Pure rules of the Draw Range pre-check (Hook B). No game includes. Unit tested in tests/net_tests.cpp.

#include <cmath>

#include "config.h"

namespace LazyWorks::SF2Patch::draw_range {

/// <summary>Far mode: objects beyond the foreground far plane must cover at least this many pixels.</summary>
constexpr float kFarMinPixels = 1.5f;

/// <summary>True for the main or mirror foreground pass camera (near 0.05..1000, far beyond 1000); not the cockpit (near below 0.05) or background (near 1000 and up) camera.</summary>
inline bool is_foreground_camera(float cam_near, float cam_far) {
    if (!std::isfinite(cam_near) || !std::isfinite(cam_far)) return false;
    return cam_near >= 0.05f && cam_near < 1000.0f && cam_far > 1000.0f;
}

/// <summary>True when the model's near edge (d - r) is at or past the foreground far plane. False for non-finite input or fg_far &lt;= 0.</summary>
inline bool beyond_foreground(float d, float r, float fg_far) {
    if (!std::isfinite(d) || !std::isfinite(r) || !std::isfinite(fg_far) || fg_far <= 0.0f) return false;
    return d - r >= fg_far;
}

/// <summary>False for a model drawn immediately (0x40) or shadow only (0x80): the background pass must not draw it again.</summary>
inline bool far_drawable(unsigned model_flags) {
    return (model_flags & 0xC0u) == 0;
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

}  // namespace LazyWorks::SF2Patch::draw_range
