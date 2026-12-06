#pragma once
// The stock Planning Map's unit icon rules with no game calls (unit tested). The screen draws them in brief_map.cpp.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace LazyWorks::SF2Patch::units {

enum class Kind : uint8_t { EnemyAir = 1, EnemyNaval = 3, FriendAir = 6, FriendNaval = 8, TargetArea = 0x14 };

/// <summary>One MSN flight-list record, list order = brief flight index.</summary>
struct Flight {
    uint32_t flags = 0;        // +0x77c
    int16_t type = 0;          // +0x786 (mission type)
    int32_t f780 = 0;          // +0x780
    int16_t count = 0;         // +0x84
    uint32_t side = 0;         // +0x88
    double x = 0, y = 0;       // +0x98, +0xa0 (map plane, metres)
    int16_t first_cmd = -1;    // +0xfc (first waypoint command)
    double first_x = 0, first_y = 0;  // +0x100, +0x108
    int32_t base = -1;         // +0x790 (base table index)
    int32_t f798 = -1;         // +0x798
    int32_t target_area = -1;  // +0x78c
};

/// <summary>A record of the second (naval) list.</summary>
struct Naval {
    uint32_t flags = 0, side = 0;
    double x = 0, y = 0;
};

/// <summary>A base table entry: +0x10, +0x98, +0xa0.</summary>
struct Base {
    bool ok = false;
    uint32_t flags = 0;
    double x = 0, y = 0;
};

struct Scene {
    std::vector<Flight> flights;
    std::vector<Naval> naval;
    std::vector<Base> bases;  // empty when unreadable
    int viewer = -1;          // index into flights
    uint32_t side_mask = 0;   // FRIENDLY|ENEMY|NEUTRAL bits; 0 = unknown -> relation by equality only
    uint32_t neutral_bit = 0;
    bool have_target_pos = false;
    double target_x = 0, target_y = 0;  // viewer's target area position
};

/// <summary>flight = brief flight index, -1 for naval and the target area.</summary>
struct Icon {
    Kind kind;
    double x, y;
    int flight;
};

/// <returns>1 same side, 2 a neutral is involved, 0 opposing.</returns>
inline int relation(uint32_t a, uint32_t b, uint32_t side_mask, uint32_t neutral_bit) {
    if (side_mask != 0) {
        a &= side_mask;
        b &= side_mask;
    }
    if (a == b) return 1;
    if (neutral_bit != 0 && ((a | b) & neutral_bit) != 0) return 2;
    return 0;
}

namespace detail {

inline const Base* readable_base(const Scene& s, int32_t index) {
    if (index < 0 || static_cast<size_t>(index) >= s.bases.size()) return nullptr;
    const Base& b = s.bases[static_cast<size_t>(index)];
    return b.ok ? &b : nullptr;
}

/// <summary>Our approximation of stock's overlap nudge (+0x5b7c0): first free spot on rings 1..3 around the point.</summary>
inline void nudge(const std::vector<Icon>& placed, double d, double& x, double& y) {
    auto free_at = [&](double px, double py) {
        for (const Icon& p : placed) {
            if (p.kind == Kind::TargetArea) continue;
            if ((std::max)(std::fabs(px - p.x), std::fabs(py - p.y)) < 0.9 * d) return false;
        }
        return true;
    };
    if (free_at(x, y)) return;
    static const int dirs[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
    for (int r = 1; r <= 3; ++r) {
        for (const auto& dir : dirs) {
            const double px = x + dir[0] * r * d;
            const double py = y + dir[1] * r * d;
            if (free_at(px, py)) {
                x = px;
                y = py;
                return;
            }
        }
    }
}

}  // namespace detail

/// <summary>True when the mission's list starts with the plan's flights: at least <paramref name="plan_flights"/> records, and every record
/// after them a parked filler or the help flight (they are added after load, never saved). See lazy-sf2-recon: recon-notes §24.4.</summary>
inline bool lines_up_with_plan(const Scene& s, size_t plan_flights) {
    if (s.flights.size() < plan_flights) return false;
    for (size_t i = plan_flights; i < s.flights.size(); ++i)
        if ((s.flights[i].flags & 0x1001000) == 0) return false;
    return true;
}

/// <summary>The icons the stock map draws for the viewer's flight, in stock add order: naval, viewer, target area, other flights.</summary>
inline std::vector<Icon> unit_icons(const Scene& s, double base_offset_m = 6000.0) {
    std::vector<Icon> out;
    if (s.viewer < 0 || static_cast<size_t>(s.viewer) >= s.flights.size()) return out;
    const Flight& v = s.flights[static_cast<size_t>(s.viewer)];
    auto add = [&](Kind k, double x, double y, int fl) {
        detail::nudge(out, base_offset_m, x, y);
        out.push_back({k, x, y, fl});
    };
    auto own_pos = [](const Flight& f, double& x, double& y) {
        x = f.x;
        y = f.y;
        if (f.type == 0x1a && f.first_cmd == 0) {
            x = f.first_x;
            y = f.first_y;
        }
    };

    for (const Naval& n : s.naval) {
        if ((n.flags & 0xc0000) == 0) continue;
        const bool enemy = relation(n.side, v.side, s.side_mask, s.neutral_bit) == 0;
        add(enemy ? Kind::EnemyNaval : Kind::FriendNaval, n.x, n.y, -1);
    }

    double vx, vy;
    own_pos(v, vx, vy);
    add(Kind::FriendAir, vx, vy, s.viewer);

    if (s.have_target_pos && v.target_area >= 0 && (v.flags & 0x8000000) == 0) {
        out.push_back({Kind::TargetArea, s.target_x, s.target_y, -1});
    }

    for (size_t i = 0; i < s.flights.size(); ++i) {
        if (static_cast<int>(i) == s.viewer) continue;
        const Flight& f = s.flights[i];
        if ((f.flags & 0x1000) != 0 || (f.flags & 0x1000000) != 0) continue;
        if (f.type < 0 || f.type > 0x1a || f.f780 == -1 || f.count == 0) continue;
        const Base* base = detail::readable_base(s, f.base);
        // Stock also hides a flight whose base entry has flag 0x4, but a flight sets 0x4 (and 0x10) on the theatre's bases and a
        // mission load does not clear them, so after one launch stock hides every unit. The flag is ignored.
        const int rel = relation(f.side, v.side, s.side_mask, s.neutral_bit);
        double x, y;
        if (rel == 1) {
            own_pos(f, x, y);
        } else {
            if (f.f798 != -1 || base == nullptr) continue;
            x = base->x;
            y = base->y;
        }
        add(rel != 0 ? Kind::FriendAir : Kind::EnemyAir, x, y, static_cast<int>(i));
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::units
