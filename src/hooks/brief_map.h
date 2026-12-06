#pragma once
// Pure map maths for the lobby brief (unit tested, no game calls): world to screen, route segments clipped to the map
// rectangle, waypoint hit-testing, fit/zoom/pan and the flight colours.
// See lazy-sf2-recon: recon-notes §40.1 (px = x*scale, py = H - y*scale, levels are image sides, stock pan clamp).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "map_units.h"
#include "route_check.h"
#include "route_plan.h"

namespace LazyWorks::SF2Patch::briefmap {

/// <summary>[Map] Width/Height in metres and the image side in pixels of each level, smallest first.</summary>
struct Theatre {
    float width_m = 0, height_m = 0;
    std::vector<int> level_px;
};

/// <summary>The window onto one level: the world point at its centre, and its rectangle in menu space.</summary>
struct View {
    int level = 0;
    float cx_m = 0, cy_m = 0;
    int rect_x = 0, rect_y = 0, rect_w = 0, rect_h = 0;
};

struct Px {
    int x = 0, y = 0;
};

struct Segment {
    int x1, y1, x2, y2, width;
    uint32_t colour;  // 0x00RRGGBB
    bool top = false;  // the selected flight: drawn on its own line node, in front
    int flight = -1;   // the plan flight index the segment belongs to (v2 only)
};

struct Hit {
    int flight;
    size_t wp;
};

namespace detail {

struct Pt {
    double x, y;
};

inline double side(const Theatre& t, const View& v) { return t.level_px.empty() ? 0.0 : t.level_px[static_cast<size_t>(std::clamp(v.level, 0, static_cast<int>(t.level_px.size()) - 1))]; }
inline double scale_x(const Theatre& t, const View& v) { return t.width_m > 0 ? side(t, v) / t.width_m : 0.0; }
inline double scale_y(const Theatre& t, const View& v) { return t.height_m > 0 ? side(t, v) / t.height_m : 0.0; }

/// <summary>Image pixel of a world point at the view's level (y down).</summary>
inline Pt image_px(const Theatre& t, const View& v, double x_m, double y_m) { return {x_m * scale_x(t, v), side(t, v) - y_m * scale_y(t, v)}; }

/// <summary>Top-left of the view's window in image pixels.</summary>
inline Pt top_left(const Theatre& t, const View& v) {
    const Pt c = image_px(t, v, v.cx_m, v.cy_m);
    return {c.x - v.rect_w / 2.0, c.y - v.rect_h / 2.0};
}

inline Pt to_screen_f(const Theatre& t, const View& v, double x_m, double y_m) {
    const Pt p = image_px(t, v, x_m, y_m), tl = top_left(t, v);
    return {v.rect_x + (p.x - tl.x), v.rect_y + (p.y - tl.y)};
}

/// <summary>Sets the view so image pixel top-left is the window's top-left, clamped to the image (centred when the image is smaller).</summary>
inline View with_top_left(const Theatre& t, View v, double tlx, double tly) {
    const double s = side(t, v);
    auto clamp_axis = [&](double tl, double win) { return s <= win ? (s - win) / 2.0 : std::clamp(tl, 0.0, s - win); };
    tlx = clamp_axis(tlx, v.rect_w);
    tly = clamp_axis(tly, v.rect_h);
    const double sx = scale_x(t, v), sy = scale_y(t, v);
    if (sx > 0) v.cx_m = static_cast<float>((tlx + v.rect_w / 2.0) / sx);
    if (sy > 0) v.cy_m = static_cast<float>((s - (tly + v.rect_h / 2.0)) / sy);
    return v;
}

/// <summary>Liang-Barsky against [x0,x1]x[y0,y1]; false when nothing is inside.</summary>
inline bool clip(Pt& a, Pt& b, double x0, double y0, double x1, double y1) {
    const double dx = b.x - a.x, dy = b.y - a.y;
    double t0 = 0, t1 = 1;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {a.x - x0, x1 - a.x, a.y - y0, y1 - a.y};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0) return false;
        } else {
            const double r = q[i] / p[i];
            if (p[i] < 0) {
                if (r > t1) return false;
                t0 = (std::max)(t0, r);
            } else {
                if (r < t0) return false;
                t1 = (std::min)(t1, r);
            }
        }
    }
    const Pt a0 = a;
    a = {a0.x + t0 * dx, a0.y + t0 * dy};
    b = {a0.x + t1 * dx, a0.y + t1 * dy};
    return true;
}

}  // namespace detail

inline Px to_screen(const Theatre& t, const View& v, float x_m, float y_m) {
    const detail::Pt p = detail::to_screen_f(t, v, x_m, y_m);
    return {static_cast<int>(std::lround(p.x)), static_cast<int>(std::lround(p.y))};
}

inline std::pair<float, float> to_world(const Theatre& t, const View& v, Px p) {
    const detail::Pt tl = detail::top_left(t, v);
    const double ix = tl.x + (p.x - v.rect_x), iy = tl.y + (p.y - v.rect_y);
    const double sx = detail::scale_x(t, v), sy = detail::scale_y(t, v);
    if (sx <= 0 || sy <= 0) return {0.0f, 0.0f};
    return {static_cast<float>(ix / sx), static_cast<float>((detail::side(t, v) - iy) / sy)};
}

/// <summary>Waypoint, Marshal and Initial, never an Objective-flagged waypoint.</summary>
inline bool movable(const route::Waypoint& w) {
    if (w.objective) return false;
    return w.cmd == route::Cmd::Waypoint || w.cmd == route::Cmd::Marshal || w.cmd == route::Cmd::Initial;
}

/// <summary>Route colours (0x00RRGGBB), never blue (blue not above both red and green): cyan, orchid (the violet, kept off blue), green, orange, then grey. Blue is the selection, green the selected leg, red a problem.</summary>
inline uint32_t flight_colour(size_t index_in_package) {
    static constexpr uint32_t kColours[] = {0x003FD0D0, 0x00DC80D8, 0x007BC86C, 0x00FFB347};
    static constexpr uint32_t kOther = 0x00909090;
    return index_in_package < std::size(kColours) ? kColours[index_in_package] : kOther;
}

inline constexpr uint32_t kLegGreen = 0x005EE07A, kLegRed = 0x00E05A4F;

/// <summary>A colour pulled two thirds of the way to the map's grey, for the flights that are not selected.</summary>
inline uint32_t dimmed(uint32_t rgb) {
    constexpr uint32_t kMap = 0x33404a;
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8) out |= ((((rgb >> shift) & 0xff) + 2 * ((kMap >> shift) & 0xff)) / 3) << shift;
    return out;
}

/// <summary>One segment per leg of each listed flight, coloured by its place in the list, selected flight width 2, clipped to the rect.
/// With `dim_others` and a selected flight, the other flights are drawn dimmed.</summary>
inline std::vector<Segment> route_segments(const route::Plan& plan, const std::vector<int>& flights, const Theatre& t, const View& v, int selected,
                                           bool dim_others = false) {
    std::vector<Segment> out;
    const double x0 = v.rect_x, y0 = v.rect_y, x1 = v.rect_x + v.rect_w, y1 = v.rect_y + v.rect_h;
    for (size_t k = 0; k < flights.size(); ++k) {
        const int fi = flights[k];
        if (fi < 0 || static_cast<size_t>(fi) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(fi)];
        for (size_t i = 1; i < f.wps.size(); ++i) {
            detail::Pt a = detail::to_screen_f(t, v, f.wps[i - 1].x, f.wps[i - 1].z);
            detail::Pt b = detail::to_screen_f(t, v, f.wps[i].x, f.wps[i].z);
            if (!detail::clip(a, b, x0, y0, x1, y1)) continue;
            Segment s{static_cast<int>(std::lround(a.x)), static_cast<int>(std::lround(a.y)), static_cast<int>(std::lround(b.x)),
                      static_cast<int>(std::lround(b.y)), fi == selected ? 2 : 1,
                      dim_others && selected >= 0 && fi != selected ? dimmed(flight_colour(k)) : flight_colour(k)};
            if (s.x1 == s.x2 && s.y1 == s.y2) continue;
            out.push_back(s);
        }
    }
    return out;
}

/// <summary>A segment cut into dash pieces `dash_px` long every `dash_px + gap_px`, the first at the start; a point gives none.</summary>
inline std::vector<Segment> dashed(const Segment& s, int dash_px = 8, int gap_px = 6) {
    std::vector<Segment> out;
    const double dx = s.x2 - s.x1, dy = s.y2 - s.y1, len = std::hypot(dx, dy);
    if (len <= 0 || dash_px <= 0) return out;
    const int period = dash_px + (std::max)(gap_px, 0);
    for (double t = 0; t < len; t += period) {
        const double e = (std::min)(t + dash_px, len);
        Segment p = s;
        p.x1 = static_cast<int>(std::lround(s.x1 + dx * t / len));
        p.y1 = static_cast<int>(std::lround(s.y1 + dy * t / len));
        p.x2 = static_cast<int>(std::lround(s.x1 + dx * e / len));
        p.y2 = static_cast<int>(std::lround(s.y1 + dy * e / len));
        out.push_back(p);
    }
    return out;
}

/// <summary>The v2 map: every listed flight, coloured by its place in the list, the other flights dashed (width 1) and the selected one
/// solid (width 2) and last, so it lies on top. A leg with an issue (its destination waypoint) is red, on any flight; otherwise the leg
/// leaving `selected_wp` of the selected flight (the one drawn into the next point) is green. Flight-row issues (wp < 0) draw nothing.</summary>
inline std::vector<Segment> route_segments_v2(const route::Plan& plan, const std::vector<int>& flights, const Theatre& t, const View& v, int selected_flight,
                                              int selected_wp, const std::vector<route::Issue>& issues) {
    std::vector<Segment> out;
    const double x0 = v.rect_x, y0 = v.rect_y, x1 = v.rect_x + v.rect_w, y1 = v.rect_y + v.rect_h;
    auto red = [&](int fi, size_t wp) {
        for (const route::Issue& i : issues)
            if (i.flight == fi && i.wp >= 0 && static_cast<size_t>(i.wp) == wp) return true;
        return false;
    };
    for (int pass = 0; pass < 2; ++pass) {  // the other flights first, then the selected one
        for (size_t k = 0; k < flights.size(); ++k) {
            const int fi = flights[k];
            if (fi < 0 || static_cast<size_t>(fi) >= plan.flights.size() || (fi == selected_flight) != (pass == 1)) continue;
            const route::Flight& f = plan.flights[static_cast<size_t>(fi)];
            for (size_t i = 1; i < f.wps.size(); ++i) {
                detail::Pt a = detail::to_screen_f(t, v, f.wps[i - 1].x, f.wps[i - 1].z);
                detail::Pt b = detail::to_screen_f(t, v, f.wps[i].x, f.wps[i].z);
                if (!detail::clip(a, b, x0, y0, x1, y1)) continue;
                uint32_t colour = flight_colour(k);
                if (red(fi, i)) colour = kLegRed;
                else if (pass == 1 && selected_wp >= 0 && i == static_cast<size_t>(selected_wp) + 1) colour = kLegGreen;
                const Segment s{static_cast<int>(std::lround(a.x)), static_cast<int>(std::lround(a.y)), static_cast<int>(std::lround(b.x)),
                                static_cast<int>(std::lround(b.y)), pass == 1 ? 2 : 1, colour, pass == 1, fi};
                if (s.x1 == s.x2 && s.y1 == s.y2) continue;
                if (pass == 1) out.push_back(s);
                else for (const Segment& d : dashed(s)) out.push_back(d);
            }
        }
    }
    return out;
}

/// <summary>Which stock icon a waypoint of the selected flight gets (recon 41): the highlight for the selected one, the IP and target
/// icons, else the plain waypoint icon.</summary>
enum class Icon : uint8_t { Plain, Ip, Target, Highlight };
inline Icon icon_for(const route::Waypoint& w, bool selected) {
    if (selected) return Icon::Highlight;
    if (w.objective || w.cmd == route::Cmd::Objective) return Icon::Target;
    if (w.cmd == route::Cmd::Initial) return Icon::Ip;
    return Icon::Plain;
}

/// <summary>The nearest movable waypoint of the listed flights within radius_px of the cursor.</summary>
inline std::optional<Hit> hit_test(const route::Plan& plan, const std::vector<int>& movable_flights, const Theatre& t, const View& v, Px cursor,
                                   int radius_px = 8) {
    std::optional<Hit> best;
    double best_d2 = static_cast<double>(radius_px) * radius_px;
    for (int fi : movable_flights) {
        if (fi < 0 || static_cast<size_t>(fi) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(fi)];
        for (size_t i = 0; i < f.wps.size(); ++i) {
            if (!movable(f.wps[i])) continue;
            const detail::Pt p = detail::to_screen_f(t, v, f.wps[i].x, f.wps[i].z);
            const double d2 = (p.x - cursor.x) * (p.x - cursor.x) + (p.y - cursor.y) * (p.y - cursor.y);
            if (d2 <= best_d2) {
                best_d2 = d2;
                best = Hit{fi, i};
            }
        }
    }
    return best;
}

/// <summary>Distance in pixels from p to the segment a-b.</summary>
inline double segment_distance(detail::Pt p, detail::Pt a, detail::Pt b) {
    const double dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    const double u = len2 > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0, 1.0) : 0.0;
    return std::hypot(p.x - (a.x + u * dx), p.y - (a.y + u * dy));
}

/// <summary>The nearest waypoint of any kind of the listed flights within radius_px of the cursor.</summary>
inline std::optional<Hit> pick_waypoint(const route::Plan& plan, const std::vector<int>& flights, const Theatre& t, const View& v, Px cursor, int radius_px = 10) {
    std::optional<Hit> best;
    double best_d = radius_px;
    for (int fi : flights) {
        if (fi < 0 || static_cast<size_t>(fi) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(fi)];
        for (size_t i = 0; i < f.wps.size(); ++i) {
            const detail::Pt p = detail::to_screen_f(t, v, f.wps[i].x, f.wps[i].z);
            const double d = std::hypot(p.x - cursor.x, p.y - cursor.y);
            if (d <= best_d) {
                best_d = d;
                best = Hit{fi, i};
            }
        }
    }
    return best;
}

/// <summary>The listed flight whose route passes nearest the cursor, within radius_px; -1 for none.</summary>
inline int pick_route(const route::Plan& plan, const std::vector<int>& flights, const Theatre& t, const View& v, Px cursor, int radius_px = 6) {
    int best = -1;
    double best_d = radius_px;
    for (int fi : flights) {
        if (fi < 0 || static_cast<size_t>(fi) >= plan.flights.size()) continue;
        const route::Flight& f = plan.flights[static_cast<size_t>(fi)];
        for (size_t i = 1; i < f.wps.size(); ++i) {
            const double d = segment_distance({static_cast<double>(cursor.x), static_cast<double>(cursor.y)}, detail::to_screen_f(t, v, f.wps[i - 1].x, f.wps[i - 1].z),
                                              detail::to_screen_f(t, v, f.wps[i].x, f.wps[i].z));
            if (d <= best_d) {
                best_d = d;
                best = fi;
            }
        }
    }
    return best;
}

/// <summary>Moves the icons that block apart, in vector order: the first free of the spot itself, then rings 1..3 of the 8 directions at r*d
/// (diagonals not normalised; the screen version of units::detail::nudge, y down). An entry with blocks[i] == false is never moved and never
/// blocks. If no spot is free the icon stays.</summary>
inline void spread_px(std::vector<Px>& at, const std::vector<bool>& blocks, int d) {
    static const int dirs[8][2] = {{1, 0}, {1, -1}, {0, -1}, {-1, -1}, {-1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    const double limit = 0.9 * d;
    auto free_at = [&](size_t upto, int x, int y) {
        for (size_t j = 0; j < upto; ++j) {
            if (j >= blocks.size() || !blocks[j]) continue;
            if ((std::max)(std::abs(x - at[j].x), std::abs(y - at[j].y)) < limit) return false;
        }
        return true;
    };
    for (size_t i = 0; i < at.size(); ++i) {
        if (i >= blocks.size() || !blocks[i]) continue;
        if (free_at(i, at[i].x, at[i].y)) continue;
        const Px home = at[i];
        bool done = false;
        for (int r = 1; r <= 3 && !done; ++r) {
            for (const auto& dir : dirs) {
                const int x = home.x + dir[0] * r * d, y = home.y + dir[1] * r * d;
                if (free_at(i, x, y)) {
                    at[i] = {x, y};
                    done = true;
                    break;
                }
            }
        }
    }
}

/// <summary>Draw bands of the unit icons, bottom to top.</summary>
enum class Band { Target, Background, Listed, Selected, Hovered };

/// <summary>One icon in draw order; slot is the flight's position in the list for Listed, else -1.</summary>
struct Layer {
    size_t icon;
    Band band;
    int slot;
};

/// <summary>The icons bottom to top: target areas, the background icons (icons order), the listed flights' icons by list position, the
/// selected flight's icon, then the hovered one (any kind but a target area; the selected flight's icon stays Selected).</summary>
inline std::vector<Layer> layer_order(const std::vector<units::Icon>& icons, const std::vector<int>& listed, int selected, int hovered_icon) {
    std::vector<Layer> target, background, list, top;
    for (size_t i = 0; i < icons.size(); ++i) {
        const units::Icon& ic = icons[i];
        if (ic.kind == units::Kind::TargetArea) {
            target.push_back({i, Band::Target, -1});
            continue;
        }
        const auto it = ic.kind == units::Kind::FriendAir ? std::find(listed.begin(), listed.end(), ic.flight) : listed.end();
        const bool is_listed = it != listed.end();
        if (is_listed && ic.flight == selected) {
            top.push_back({i, Band::Selected, -1});
        } else if (static_cast<int>(i) == hovered_icon) {
            top.push_back({i, Band::Hovered, -1});
        } else if (is_listed) {
            list.push_back({i, Band::Listed, static_cast<int>(it - listed.begin())});
        } else {
            background.push_back({i, Band::Background, -1});
        }
    }
    std::stable_sort(list.begin(), list.end(), [](const Layer& a, const Layer& b) { return a.slot < b.slot; });
    std::stable_sort(top.begin(), top.end(), [](const Layer& a, const Layer& b) { return a.band < b.band; });
    std::vector<Layer> out = std::move(target);
    for (auto* part : {&background, &list, &top}) out.insert(out.end(), part->begin(), part->end());
    return out;
}

/// <summary>The topmost (last in `order`) non-target icon whose square (|dx|, |dy| <= half) around its screen position contains p; the icon
/// index, or -1.</summary>
inline int hit_icon(const std::vector<Layer>& order, const std::vector<Px>& at, Px p, int half) {
    for (size_t k = order.size(); k-- > 0;) {
        const Layer& l = order[k];
        if (l.band == Band::Target || l.icon >= at.size()) continue;
        if (std::abs(at[l.icon].x - p.x) <= half && std::abs(at[l.icon].y - p.y) <= half) return static_cast<int>(l.icon);
    }
    return -1;
}

/// <summary>The plan with one waypoint of one flight put at (x, z) metres; the altitude and everything else stay.</summary>
inline route::Plan moved(const route::Plan& plan, int flight, size_t wp, float x, float z) {
    route::Plan out = plan;
    if (flight >= 0 && static_cast<size_t>(flight) < out.flights.size() && wp < out.flights[static_cast<size_t>(flight)].wps.size()) {
        out.flights[static_cast<size_t>(flight)].wps[wp].x = x;
        out.flights[static_cast<size_t>(flight)].wps[wp].z = z;
    }
    return out;
}

/// <summary>Moves the window by (dx, dy) screen pixels, clamped to the image as the stock map does.</summary>
inline View pan(const Theatre& t, View v, int dx, int dy) {
    const detail::Pt tl = detail::top_left(t, v);
    return detail::with_top_left(t, v, tl.x + dx, tl.y + dy);
}

/// <summary>One level step (delta +1 or -1, clamped to the levels) keeping the world point under `about` there.</summary>
inline View zoom(const Theatre& t, View v, int delta, Px about) {
    if (t.level_px.empty()) return v;
    const int level = std::clamp(v.level + (delta > 0 ? 1 : delta < 0 ? -1 : 0), 0, static_cast<int>(t.level_px.size()) - 1);
    if (level == v.level) return v;
    const auto w = to_world(t, v, about);
    v.level = level;
    const detail::Pt p = detail::image_px(t, v, w.first, w.second);
    return detail::with_top_left(t, v, p.x - (about.x - v.rect_x), p.y - (about.y - v.rect_y));
}

/// <summary>The most zoomed-in level (largest image) at which every waypoint of the flights is inside the rect with a 16 px margin, centred on the routes; the smallest level if none fits.</summary>
inline View fit(const Theatre& t, const route::Plan& plan, const std::vector<int>& flights, int rect_x, int rect_y, int rect_w, int rect_h) {
    constexpr double kMargin = 16;
    View v;
    v.rect_x = rect_x;
    v.rect_y = rect_y;
    v.rect_w = rect_w;
    v.rect_h = rect_h;
    double lo_x = 0, hi_x = 0, lo_y = 0, hi_y = 0;
    bool any = false;
    for (int fi : flights) {
        if (fi < 0 || static_cast<size_t>(fi) >= plan.flights.size()) continue;
        for (const route::Waypoint& w : plan.flights[static_cast<size_t>(fi)].wps) {
            if (!any) { lo_x = hi_x = w.x; lo_y = hi_y = w.z; any = true; }
            lo_x = (std::min<double>)(lo_x, w.x); hi_x = (std::max<double>)(hi_x, w.x);
            lo_y = (std::min<double>)(lo_y, w.z); hi_y = (std::max<double>)(hi_y, w.z);
        }
    }
    if (!any) {
        lo_x = hi_x = t.width_m / 2.0;
        lo_y = hi_y = t.height_m / 2.0;
    }
    const float cx = static_cast<float>((lo_x + hi_x) / 2.0), cy = static_cast<float>((lo_y + hi_y) / 2.0);
    const int levels = static_cast<int>(t.level_px.size());
    auto centred = [&](int level) {
        View c = v;
        c.level = level;
        c.cx_m = cx;
        c.cy_m = cy;
        const detail::Pt tl = detail::top_left(t, c);
        return detail::with_top_left(t, c, tl.x, tl.y);
    };
    for (int level = levels - 1; level >= 1; --level) {
        const View c = centred(level);
        const detail::Pt a = detail::to_screen_f(t, c, lo_x, hi_y), b = detail::to_screen_f(t, c, hi_x, lo_y);
        if (a.x >= rect_x + kMargin && b.x <= rect_x + rect_w - kMargin && a.y >= rect_y + kMargin && b.y <= rect_y + rect_h - kMargin) return c;
    }
    return levels == 0 ? v : centred(0);
}

}  // namespace LazyWorks::SF2Patch::briefmap
