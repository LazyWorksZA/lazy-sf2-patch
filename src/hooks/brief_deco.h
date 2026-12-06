#pragma once
// The brief screens' flat shapes (the backdrop, panels, row highlights, swatches, the power bar) as DSP line segments, with no
// game calls (unit tested). The game has no rectangle node, so a filled box is rows of thick horizontal segments and an
// outline is four thin ones. See brief_deco.cpp.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "hooks/brief_map.h"

namespace LazyWorks::SF2Patch::deco {

using Segment = briefmap::Segment;

/// <summary>Board palette (0x00RRGGBB).</summary>
inline constexpr uint32_t kBack = 0x1b2026, kPanel = 0x232a31, kEdge = 0x4a5563, kAmber = 0xe8b04a, kAmberFill = 0x3a2f18,
                          kBarBack = 0x14181d, kGood = 0x9ad08a, kWarn = 0xe8b04a, kTab = 0x2a3038;

/// <summary>Row text colours: the game's selected colour (48,8,220), a red for rows with an issue and the default grey.</summary>
inline constexpr uint32_t kTextSelected = 0x3008dc, kTextRed = 0xf0a8a0, kTextDefault = 0xb8c0c9;

/// <summary>Board 20: the black top bar and hint strip, and the issue row (fill and outline).</summary>
inline constexpr uint32_t kBlackBar = 0x050607, kIssueFill = 0x3a1f1f, kIssueEdge = 0xe5534b;

/// <summary>A box: filled, outlined, or both (the outline is drawn over the fill).</summary>
struct Box {
    int x = 0, y = 0, w = 0, h = 0;
    uint32_t fill = 0, edge = 0;
    bool has_fill = false, has_edge = false;
    bool operator==(const Box& o) const {
        return x == o.x && y == o.y && w == o.w && h == o.h && fill == o.fill && edge == o.edge && has_fill == o.has_fill && has_edge == o.has_edge;
    }
};

inline Box filled(int x, int y, int w, int h, uint32_t fill) { return {x, y, w, h, fill, 0, true, false}; }
inline Box outlined(int x, int y, int w, int h, uint32_t edge) { return {x, y, w, h, 0, edge, false, true}; }
inline Box framed(int x, int y, int w, int h, uint32_t fill, uint32_t edge) { return {x, y, w, h, fill, edge, true, true}; }

/// <summary>Two pixel rows at a time (width 2 at the row pair's middle), the last row 1 wide when the height is odd.</summary>
inline void fill_rows(std::vector<Segment>& out, int x, int y, int w, int h, uint32_t colour) {
    if (w <= 0 || h <= 0) return;
    for (int r = 0; r < h; r += 2) {
        const int band = (std::min)(2, h - r);
        out.push_back({x, y + r + band / 2, x + w, y + r + band / 2, band, colour});
    }
}

inline void edge_lines(std::vector<Segment>& out, int x, int y, int w, int h, uint32_t colour) {
    if (w <= 0 || h <= 0) return;
    out.push_back({x, y, x + w, y, 1, colour});
    out.push_back({x, y + h - 1, x + w, y + h - 1, 1, colour});
    out.push_back({x, y, x, y + h, 1, colour});
    out.push_back({x + w - 1, y, x + w - 1, y + h, 1, colour});
}

/// <summary>The boxes in order (later ones over earlier ones) as segments.</summary>
inline std::vector<Segment> segments(const std::vector<Box>& boxes) {
    std::vector<Segment> out;
    for (const Box& b : boxes) {
        if (b.has_fill) fill_rows(out, b.x, b.y, b.w, b.h, b.fill);
        if (b.has_edge) edge_lines(out, b.x, b.y, b.w, b.h, b.edge);
    }
    return out;
}

/// <summary>A bar: its track (colours `track` and `edge`) and the part `fraction` (0..1, clamped) of it filled.</summary>
inline void bar(std::vector<Box>& out, int x, int y, int w, int h, float fraction, uint32_t colour, uint32_t track, uint32_t edge) {
    out.push_back(framed(x, y, w, h, track, edge));
    const float f = (std::max)(0.0f, (std::min)(1.0f, fraction));
    const int inner = static_cast<int>((w - 2) * f);
    if (inner > 0) out.push_back(filled(x + 1, y + 1, inner, h - 2, colour));
}

}  // namespace LazyWorks::SF2Patch::deco
