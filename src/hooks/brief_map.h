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

/// <summary>Board 12 palette (0x00RRGGBB): blue, orange, green, violet, then grey.</summary>
inline uint32_t flight_colour(size_t index_in_package) {
    static constexpr uint32_t kColours[] = {0x003C8CDC, 0x00E68A2E, 0x0040A040, 0x008A4FC8};
    static constexpr uint32_t kOther = 0x00909090;
    return index_in_package < std::size(kColours) ? kColours[index_in_package] : kOther;
}

/// <summary>One segment per leg of each listed flight, coloured by its place in the list, selected flight width 2, clipped to the rect.</summary>
inline std::vector<Segment> route_segments(const route::Plan& plan, const std::vector<int>& flights, const Theatre& t, const View& v, int selected) {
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
                      static_cast<int>(std::lround(b.y)), fi == selected ? 2 : 1, flight_colour(k)};
            if (s.x1 == s.x2 && s.y1 == s.y2) continue;
            out.push_back(s);
        }
    }
    return out;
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

/// <summary>The smallest level at which every waypoint of the flights is inside the rect with a 16 px margin (the largest if none), centred on the routes.</summary>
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
    for (int level = 0; level < levels; ++level) {
        View c = v;
        c.level = level;
        c.cx_m = cx;
        c.cy_m = cy;
        const detail::Pt tl = detail::top_left(t, c);
        c = detail::with_top_left(t, c, tl.x, tl.y);
        if (!any) return c;
        const detail::Pt a = detail::to_screen_f(t, c, lo_x, hi_y), b = detail::to_screen_f(t, c, hi_x, lo_y);
        if (a.x >= rect_x + kMargin && b.x <= rect_x + rect_w - kMargin && a.y >= rect_y + kMargin && b.y <= rect_y + rect_h - kMargin) return c;
    }
    if (levels == 0) return v;
    View c = v;
    c.level = levels - 1;
    c.cx_m = cx;
    c.cy_m = cy;
    const detail::Pt tl = detail::top_left(t, c);
    return detail::with_top_left(t, c, tl.x, tl.y);
}

}  // namespace LazyWorks::SF2Patch::briefmap
