#pragma once
// Pure cockpit FOV maths for head tracking: screen/game degree conversion, settings validation, the view definition
// values and the dead-zone remap. No game includes. Unit tested in tests/net_tests.cpp.
#include <algorithm>
#include <cmath>

namespace LazyWorks::SF2Patch::hooks::head_fov {

/// Screen degrees (horizontal FOV as the player sees it), deg/s (0 = instant) and percent.
struct Settings {
    int min_deg, default_deg, max_deg, speed, dead_zone;
};

/// Game values written to the cockpit view definition.
struct Definition {
    float fov, min, max, rate;
};

constexpr float kInstantRate = 10000.0f;
constexpr double kPi = 3.14159265358979323846;
constexpr double kWideAspect = 1.46;

inline double aspect_factor(double aspect) { return aspect > kWideAspect ? aspect * 0.75 : 1.0; }

inline double screen_to_game(double screen_deg, double aspect) {
    const double f = aspect_factor(aspect);
    if (f == 1.0) return screen_deg;
    return 2.0 * std::atan(std::tan(screen_deg * kPi / 360.0) / f) * 180.0 / kPi;
}

inline double game_to_screen(double game_deg, double aspect) {
    const double f = aspect_factor(aspect);
    if (f == 1.0) return game_deg;
    return 2.0 * std::atan(f * std::tan(game_deg * kPi / 360.0)) * 180.0 / kPi;
}

inline bool valid(const Settings& s) {
    const auto in_fov = [](int v) { return v >= 10 && v <= 150; };
    return in_fov(s.min_deg) && in_fov(s.default_deg) && in_fov(s.max_deg) && s.min_deg <= s.default_deg &&
           s.default_deg <= s.max_deg && s.speed >= 0 && s.speed <= 600 && s.dead_zone >= 0 && s.dead_zone <= 20;
}

/// The wide-screen cap in the game limits the max to 0.75 * aspect of the written value, so the max is scaled up to cancel it.
inline Definition definition(const Settings& s, double aspect) {
    Definition d;
    d.fov = static_cast<float>(screen_to_game(s.default_deg, aspect));
    d.min = static_cast<float>(screen_to_game(s.min_deg, aspect));
    const double max_game = screen_to_game(s.max_deg, aspect);
    d.max = static_cast<float>(aspect > kWideAspect ? max_game * aspect * 0.75 : max_game);
    d.rate = s.speed > 0 ? static_cast<float>(s.speed) : kInstantRate;
    return d;
}

/// Inverts the stock linear map of the head-tracker range to z in [-1, 1], applies the dead zone, and maps z onto
/// [d.min, d.fov, user_max_game].
inline float remap_target(float stock_target, const Definition& d, float user_max_game, int dead_zone_pct) {
    double z = 0.0;
    if (stock_target >= d.fov) {
        const double span = static_cast<double>(d.max) - d.fov;
        if (span <= 0.0) return d.fov;
        z = (static_cast<double>(stock_target) - d.fov) / span;
    } else {
        const double span = static_cast<double>(d.fov) - d.min;
        if (span <= 0.0) return d.fov;
        z = -(static_cast<double>(d.fov) - stock_target) / span;
    }
    z = std::clamp(z, -1.0, 1.0);
    const double dz = std::clamp(dead_zone_pct, 0, 99) / 100.0;
    const double a = std::fabs(z);
    const double r = a <= dz ? 0.0 : (a - dz) / (1.0 - dz);
    if (z >= 0.0) return static_cast<float>(d.fov + r * (static_cast<double>(user_max_game) - d.fov));
    return static_cast<float>(d.fov - r * (static_cast<double>(d.fov) - d.min));
}

inline Settings stock_settings(double aspect) {
    return {static_cast<int>(std::lround(game_to_screen(15.0, aspect))), static_cast<int>(std::lround(game_to_screen(60.0, aspect))),
            static_cast<int>(std::lround(game_to_screen(aspect > kWideAspect ? 90.0 : 120.0, aspect))), 60, 0};
}

}  // namespace LazyWorks::SF2Patch::hooks::head_fov
