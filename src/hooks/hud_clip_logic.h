#pragma once
// Pure per-frame decision for HUD Clip (clipping the HUD to the HUD glass). No game or D3D includes.
// Unit tested in tests/net_tests.cpp.

namespace LazyWorks::SF2Patch::hooks {

struct HudClipFrame {
    bool setting_on, d3d10, glass_known, cockpit_pass_ran, cockpit_shown, mask_drawn;
};

/// True when this frame's HUD draw is clipped. mask_drawn=false with everything else true still clips (glass culled).
inline bool hud_clip_should_apply(const HudClipFrame& f) {
    return f.setting_on && f.d3d10 && f.glass_known && f.cockpit_pass_ran && f.cockpit_shown;
}

/// A render target or mask description. format is a DXGI_FORMAT value held as int.
struct TargetDesc {
    unsigned width, height, samples;
    int format;
};

/// The copy/restore can run: same nonzero width and height as the mask, and samples >= 1 (samples > 1 is allowed;
/// the restore writes a resolved copy). Format is not compared.
inline bool hud_clip_targets_compatible(const TargetDesc& rt, const TargetDesc& mask) {
    return rt.width != 0 && rt.height != 0 && rt.width == mask.width && rt.height == mask.height && rt.samples >= 1;
}

}  // namespace LazyWorks::SF2Patch::hooks
