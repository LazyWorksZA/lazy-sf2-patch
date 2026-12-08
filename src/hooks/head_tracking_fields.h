#pragma once
// Pure parsing and formatting of the Head Tracking popup's fields. No game includes. Unit tested in tests/net_tests.cpp.
#include <string>

#include "hooks/head_fov_logic.h"

namespace LazyWorks::SF2Patch::hooks::head_tracking {

/// The popup's seven edit fields as typed.
struct Fields {
    std::wstring min, def, max, speed, dead_zone, angle, lean;
};

struct Parsed {
    head_fov::Settings fov;
    int angle, lean;
};

namespace detail {

/// Trims spaces and accepts only digits (a sign is a failure), at most 6 of them.
inline bool whole(const std::wstring& s, int& out) {
    const size_t a = s.find_first_not_of(L' ');
    if (a == std::wstring::npos) return false;
    const std::wstring t = s.substr(a, s.find_last_not_of(L' ') + 1 - a);
    if (t.empty() || t.size() > 6) return false;
    int v = 0;
    for (wchar_t c : t) {
        if (c < L'0' || c > L'9') return false;
        v = v * 10 + (c - L'0');
    }
    out = v;
    return true;
}

inline bool ranged(const std::wstring& s, int lo, int hi, int& out) {
    return whole(s, out) && out >= lo && out <= hi;
}

}  // namespace detail

/// Parses and validates; on failure returns false and sets `why` (shown in the popup).
inline bool parse(const Fields& f, Parsed& out, std::wstring& why) {
    using detail::ranged;
    Parsed p{};
    if (!ranged(f.min, 10, 150, p.fov.min_deg)) { why = L"Min FOV must be a whole number from 10 to 150."; return false; }
    if (!ranged(f.def, 10, 150, p.fov.default_deg)) { why = L"Default FOV must be a whole number from 10 to 150."; return false; }
    if (!ranged(f.max, 10, 150, p.fov.max_deg)) { why = L"Max FOV must be a whole number from 10 to 150."; return false; }
    if (!ranged(f.speed, 0, 600, p.fov.speed)) { why = L"FOV follow speed must be from 0 to 600."; return false; }
    if (!ranged(f.dead_zone, 0, 20, p.fov.dead_zone)) { why = L"Dead zone must be from 0 to 20."; return false; }
    if (!ranged(f.angle, 0, 45, p.angle)) { why = L"Pilot Twist angle must be from 0 to 45."; return false; }
    if (!ranged(f.lean, 0, 6, p.lean)) { why = L"Pilot Twist lean must be from 0 to 6."; return false; }
    if (p.fov.min_deg > p.fov.default_deg) { why = L"Min FOV must not be above Default FOV."; return false; }
    if (p.fov.default_deg > p.fov.max_deg) { why = L"Default FOV must not be above Max FOV."; return false; }
    out = p;
    why.clear();
    return true;
}

inline Fields format(const head_fov::Settings& s, int angle, int lean) {
    return {std::to_wstring(s.min_deg), std::to_wstring(s.default_deg), std::to_wstring(s.max_deg),
            std::to_wstring(s.speed),   std::to_wstring(s.dead_zone),   std::to_wstring(angle),
            std::to_wstring(lean)};
}

}  // namespace LazyWorks::SF2Patch::hooks::head_tracking
