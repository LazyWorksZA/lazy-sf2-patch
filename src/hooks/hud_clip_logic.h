#pragma once
// Pure per-frame decision for HUD Clip (clipping the HUD to the HUD glass). No game or D3D includes.
// Unit tested in tests/net_tests.cpp.
#include <cstddef>
#include <string>
#include <vector>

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

enum class GlassRule { None, IniExact, IniLoose, NameSearch };
struct GlassPick {
    int index;
    GlassRule rule;
};

/// Lower-case, without spaces, '_' and '-'.
inline std::wstring hud_name_key(const std::wstring& name) {
    std::wstring k;
    for (wchar_t c : name) {
        if (c == L' ' || c == L'_' || c == L'-') continue;
        k += (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A')) : c;
    }
    return k;
}

/// Picks the HUD glass node. ini_name may be empty (no [HUD] instrument). names: the model's node names, in node order.
/// Rules: the game's own lookup (equal ignoring case), then equal keys, then the shortest hud+glass name that is not a part.
inline GlassPick hud_glass_pick(const std::vector<std::wstring>& names, const std::wstring& ini_name) {
    const auto lower = [](const std::wstring& n) {
        std::wstring k = n;
        for (wchar_t& c : k)
            if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + (L'a' - L'A'));
        return k;
    };
    if (!ini_name.empty()) {
        const std::wstring want = lower(ini_name);
        for (size_t i = 0; i < names.size(); ++i)
            if (lower(names[i]) == want) return {static_cast<int>(i), GlassRule::IniExact};
        const std::wstring key = hud_name_key(ini_name);
        if (!key.empty())
            for (size_t i = 0; i < names.size(); ++i)
                if (hud_name_key(names[i]) == key) return {static_cast<int>(i), GlassRule::IniLoose};
    }
    static const wchar_t* const kSkip[] = {L"brace", L"pin", L"top", L"back", L"side", L"frame", L"base", L"holder"};
    int best = -1;
    size_t best_len = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        const std::wstring k = hud_name_key(names[i]);
        if (k.find(L"hud") == std::wstring::npos || k.find(L"glass") == std::wstring::npos) continue;
        bool skip = false;
        for (const wchar_t* w : kSkip)
            if (k.find(w) != std::wstring::npos) skip = true;
        if (skip) continue;
        if (best < 0 || k.size() < best_len) {
            best = static_cast<int>(i);
            best_len = k.size();
        }
    }
    if (best >= 0) return {best, GlassRule::NameSearch};
    return {-1, GlassRule::None};
}

}  // namespace LazyWorks::SF2Patch::hooks
