#pragma once
// Plan checks for the lobby briefing (no game calls, unit tested): which legs and flights fail, and the reason sentence.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "hooks/lobby_brief.h"
#include "hooks/route_absorb.h"
#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::route {

enum class Problem : uint8_t { Late, Early, BelowStall, OverMax, OverMach, OverPower, NegativeHold, OutsidePackage, OverCeiling, TooSteep };

/// <summary>wp = destination waypoint of the leg, -1 for a flight-row issue. value = seconds late/early, IAS m/s, Mach, power share,
/// hold seconds, the TOT offset from the strike in seconds, the altitude in metres (OverCeiling) or the needed climb rate in m/s (TooSteep).
/// limit = the ceiling in metres (OverCeiling) or the best climb rate in m/s (TooSteep); NaN otherwise.</summary>
struct Issue { int flight; int wp; Problem what; float value; float limit = std::numeric_limits<float>::quiet_NaN(); };

struct CheckInput {
    std::function<std::optional<Limits>(int flight)> limits;       // nullopt: no speed checks for that flight
    std::function<float(int flight, float tas, float alt)> power;  // drag / mil thrust; NaN = unknown
    std::function<float(int flight)> ceiling;                      // metres; NaN = unknown, no check
    std::function<float(int flight, float tas, float alt)> climb;  // best climb rate at mil power, m/s; NaN = unknown, no check
    std::vector<std::vector<int>> packages;                        // from the agreed plan; [k][0] = the strike
};

inline constexpr float kTotTolerance = 5.0f, kPackageWindow = 70.0f;

namespace detail {

/// <summary>The flight's TOT for the package check: the target when set, else the derived one.</summary>
inline std::optional<float> package_tot(const Flight& f) {
    if (!std::isnan(f.tot_target)) return f.tot_target;
    return tot(f);
}

inline bool valid(const Plan& plan, int i) { return i >= 0 && static_cast<size_t>(i) < plan.flights.size(); }

}  // namespace detail

/// <summary>The failing legs and flight rows of the listed flights (indexes into plan.flights), in flight then leg order.</summary>
inline std::vector<Issue> check_plan(const Plan& plan, const std::vector<int>& flights, const CheckInput& in) {
    std::vector<Issue> out;
    for (int fi : flights) {
        if (!detail::valid(plan, fi)) continue;
        const Flight& f = plan.flights[static_cast<size_t>(fi)];
        const std::optional<Limits> lm = in.limits ? in.limits(fi) : std::nullopt;
        for (size_t i = 0; i < f.wps.size(); ++i) {
            const Waypoint& w = f.wps[i];
            const int wi = static_cast<int>(i);
            if (w.loiter < 0) out.push_back({fi, wi, Problem::NegativeHold, w.loiter});
            if (i == 0) continue;
            if (in.ceiling) {
                const float c = in.ceiling(fi);
                if (std::isfinite(c) && w.alt > c) out.push_back({fi, wi, Problem::OverCeiling, w.alt, c});
            }
            if (!(w.speed_tas > 0)) continue;
            const Waypoint& prev = f.wps[i - 1];
            if (in.climb && w.alt > prev.alt && !(prev.cmd == Cmd::Takeoff && w.cmd == Cmd::Depart)) {
                const float secs = leg_time(f, i);
                if (secs > 0) {
                    const float need = (w.alt - prev.alt) / secs;
                    const float have = in.climb(fi, w.speed_tas, 0.5f * (prev.alt + w.alt));
                    if (std::isfinite(have) && (have <= 0 || need > have)) out.push_back({fi, wi, Problem::TooSteep, need, have});
                }
            }
            if (lm) {
                const float ias = ias_from_tas(w.speed_tas, w.alt);
                const float mach = w.speed_tas / detail::speed_of_sound(w.alt);
                if (ias > lm->max_ias_sl) out.push_back({fi, wi, Problem::OverMax, ias});
                else if (ias < lm->stall_ias) out.push_back({fi, wi, Problem::BelowStall, ias});
                else if (mach >= lm->mach_limit) out.push_back({fi, wi, Problem::OverMach, mach});
            }
            if (in.power) {
                const float p = in.power(fi, w.speed_tas, w.alt);
                if (std::isfinite(p) && p > 1.0f) out.push_back({fi, wi, Problem::OverPower, p});
            }
        }
        bool has_tot = false;
        const int tw = detail::target_wp(f, &has_tot);
        if (has_tot && tw >= 0 && !std::isnan(f.tot_target)) {
            const float late = arrival(f, static_cast<size_t>(tw)) - f.tot_target;
            if (late > kTotTolerance) out.push_back({fi, tw, Problem::Late, late});
            else if (-late > kTotTolerance) out.push_back({fi, tw, Problem::Early, -late});
        }
        for (const auto& pkg : in.packages) {
            if (pkg.size() < 2 || !detail::valid(plan, pkg[0])) continue;
            bool member = false;
            for (size_t k = 1; k < pkg.size(); ++k) member = member || pkg[k] == fi;
            if (!member) continue;
            const std::optional<float> t0 = detail::package_tot(plan.flights[static_cast<size_t>(pkg[0])]);
            const std::optional<float> t = detail::package_tot(f);
            if (t0 && t && std::fabs(*t - *t0) > kPackageWindow) out.push_back({fi, -1, Problem::OutsidePackage, *t - *t0});
        }
    }
    return out;
}

/// <summary>The reason sentence for an issue. `unit` is the speed display unit (0 kt, else km/h); `clock_origin` as in brief::clock_text.</summary>
inline std::wstring issue_text(const Plan& plan, const Issue& i, int unit, int clock_origin) {
    if (!detail::valid(plan, i.flight)) return L"";
    const Flight& f = plan.flights[static_cast<size_t>(i.flight)];
    auto num = [](const char* fmt, float v) {
        char b[96];
        std::snprintf(b, sizeof(b), fmt, v);
        return brief::detail::wide(b);
    };
    auto speed = [&](const char* fmt, float ias) {
        char b[96];
        std::snprintf(b, sizeof(b), fmt, fmt_speed(ias, unit).c_str());
        return brief::detail::wide(b);
    };
    switch (i.what) {
    case Problem::Late:
    case Problem::Early: {
        std::wstring place = brief::detail::wide(f.target_area);
        if (place.empty() && i.wp >= 0 && static_cast<size_t>(i.wp) < f.wps.size()) place = brief::detail::wide(brief::detail::cmd_name(f.wps[static_cast<size_t>(i.wp)]));
        return L"Reaches " + place + L" " + brief::detail::wide(brief::span_text(i.value)) + (i.what == Problem::Late ? L" late" : L" early") +
               L" for TOT " + brief::clock_text(f.tot_target, clock_origin);
    }
    case Problem::BelowStall: return speed("Below the stall speed (%s)", i.value);
    case Problem::OverMax: return speed("Over the maximum speed (%s)", i.value);
    case Problem::OverMach: return num("Over the Mach limit (Mach %.2f)", i.value);
    case Problem::OverPower: {
        char b[64];
        std::snprintf(b, sizeof(b), "Needs %d%% mil power with this loadout", static_cast<int>(std::lround(i.value * 100.0f)));
        return brief::detail::wide(b);
    }
    case Problem::OverCeiling: {
        char b[96];
        std::snprintf(b, sizeof(b), "Above the ceiling (%s)", fmt_alt(i.limit, unit).c_str());
        return brief::detail::wide(b);
    }
    case Problem::TooSteep: {
        auto rate = [unit](float mps) {
            char b[32];
            if (unit == 0) std::snprintf(b, sizeof(b), "%ld ft/min", std::lround(mps * 196.85f / 100.0f) * 100);
            else std::snprintf(b, sizeof(b), "%ld m/min", std::lround(mps * 6.0f) * 10);
            return std::string(b);
        };
        return brief::detail::wide("Climb too steep: needs " + rate(i.value) + ", best " + rate(i.limit));
    }
    case Problem::NegativeHold: return L"Hold below 0:00";
    case Problem::OutsidePackage: {
        const std::optional<float> t = detail::package_tot(f);
        const std::string span = std::string(i.value < 0 ? "-" : "+") + brief::span_text(i.value);
        return L"TOT " + (t ? brief::clock_text(*t, clock_origin) : std::wstring(L"-")) + L" outside the package (" + brief::detail::wide(span) + L")";
    }
    }
    return L"";
}

}  // namespace LazyWorks::SF2Patch::route
