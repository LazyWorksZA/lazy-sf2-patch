#pragma once
// Borderless: decides whether the game's swap chain can use the flip model (see dxgi_hooks.cpp).
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The fields of the game's swap chain description that decide flip-model eligibility.</summary>
struct FlipCandidate {
    uint32_t format = 0;         ///< DXGI_FORMAT value
    uint32_t sample_count = 1;
    uint32_t buffer_count = 0;
    uint32_t flags = 0;          ///< DXGI_SWAP_CHAIN_FLAG bits
    uint32_t swap_effect = 0;    ///< DXGI_SWAP_EFFECT value (0 = DISCARD, 1 = SEQUENTIAL)
};

/// <summary>True when the swap chain may be created with FLIP_DISCARD or FLIP_SEQUENTIAL: one sample, a non-sRGB
/// format flip accepts (R8G8B8A8_UNORM 28, B8G8R8A8_UNORM 87, R16G16B16A16_FLOAT 10), at least two buffers, no
/// GDI_COMPATIBLE (0x4) and a blt-model effect today. The back buffer size does not matter: CreateSwapChain implies DXGI_SCALING_STRETCH, which flip supports.</summary>
constexpr bool can_use_flip(const FlipCandidate& c) {
    const bool format_ok = c.format == 28 || c.format == 87 || c.format == 10;
    return format_ok && c.sample_count == 1 && c.buffer_count >= 2 && (c.flags & 0x4u) == 0 &&
           c.swap_effect <= 1;
}

/// <summary>What Borderless does with the game's swap chain.</summary>
enum class FlipPlan {
    None,           ///< keep the blt model
    Flip,           ///< flip model as asked
    FlipMsaaProxy,  ///< flip model with one sample; the game renders to an MSAA proxy that is resolved at Present
};

/// <summary>A multisampled chain that would qualify with one sample gets the flip model plus an MSAA proxy: after a
/// flip Present on a window, a later blt chain on it shows nothing.</summary>
constexpr FlipPlan flip_plan(const FlipCandidate& c) {
    if (can_use_flip(c)) return FlipPlan::Flip;
    FlipCandidate single = c;
    single.sample_count = 1;
    return c.sample_count > 1 && can_use_flip(single) ? FlipPlan::FlipMsaaProxy : FlipPlan::None;
}

}  // namespace LazyWorks::SF2Patch::hooks
