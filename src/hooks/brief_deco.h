#pragma once
// The brief screens' flat shapes (the map frame, buttons' boxes, rules, row highlights, swatches) as DSP line segments, with no
// game calls (unit tested). The game has no rectangle node, so a filled box is rows of thick horizontal segments and an
// outline is four thin ones. See brief_deco.cpp.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "hooks/brief_map.h"
#include "hooks/lobby_geometry.h"

namespace LazyWorks::SF2Patch::deco {

using Segment = briefmap::Segment;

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

/// <summary>The frame around a map of x,y,w,h: four bars `frame` px thick, so the outer box is the map grown by `frame` on each side.</summary>
inline std::vector<Box> map_frame(int x, int y, int w, int h, int frame, uint32_t colour) {
    if (frame <= 0) return {};
    return {filled(x - frame, y - frame, w + 2 * frame, frame, colour), filled(x - frame, y + h, w + 2 * frame, frame, colour),
            filled(x - frame, y, frame, h, colour), filled(x + w, y, frame, h, colour)};
}

/// <summary>The briefing's fixed shapes, drawn over the stock Planning Map screen (which supplies the backdrop, bars and panes): the map
/// frame, the loadout and changes buttons' outlines (the shapes draw over the menu's text, so none that holds text is filled), the header rules of the flights and legs panels and the reason box's edge.</summary>
inline std::vector<Box> brief_static_boxes(const hooks::LobbyGeometry& g) {
    const hooks::LobbyGeometry::Brief& b = g.brief;
    const hooks::LobbyGeometry::Deco& p = g.deco;
    std::vector<Box> out = map_frame(b.kMap.x, b.kMap.y, b.kMap.w, b.kMap.h, b.kMapFrame, p.kMapFrameColour);
    out.push_back(outlined(b.kLoadoutBox.x, b.kLoadoutBox.y, b.kLoadoutBox.w, b.kLoadoutBox.h, p.kEdge));
    out.push_back(outlined(b.kChangesBox.x, b.kChangesBox.y, b.kChangesBox.w, b.kChangesBox.h, p.kEdge));
    out.push_back(filled(b.kFlights.x, b.kFlightRuleY, b.kFlights.w, 1, p.kEdge));
    out.push_back(filled(b.kLegs.x, b.kLegRuleY, b.kLegs.w, 1, p.kEdge));
    out.push_back(outlined(b.kReasonBox.x, b.kReasonBox.y, b.kReasonBox.w, b.kReasonBox.h, p.kEdge));
    return out;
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

}  // namespace LazyWorks::SF2Patch::deco
