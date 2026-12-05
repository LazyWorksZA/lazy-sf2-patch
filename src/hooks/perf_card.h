#pragma once
// The lobby performance card's math (pure: no game or Windows calls, unit tested). The data reader is perf_data.cpp.
// See lazy-sf2-recon: recon-notes §39.3, §39.5.
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace LazyWorks::SF2Patch::perf {

inline constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
inline constexpr float kGravity = 9.80665f;

/// <summary>An ini table (StartX, DeltaX, Data): linear between points, clamped at the ends. An empty table is 1.</summary>
struct Table {
    float x0 = 0, dx = 1;
    std::vector<float> y;
    float at(float x) const {
        if (y.empty()) return 1.0f;
        if (y.size() == 1 || !(dx > 0)) return y.front();
        const float f = (x - x0) / dx;
        if (!(f > 0)) return y.front();
        const float last = static_cast<float>(y.size() - 1);
        if (f >= last) return y.back();
        const size_t i = static_cast<size_t>(f);
        const float t = f - static_cast<float>(i);
        return y[i] + (y[i + 1] - y[i]) * t;
    }
};

/// <summary>One aero component; the coefficients are already multiplied by the reference area (m^2).</summary>
struct Component {
    float cd0_a = 0, cdl_a = 0, cl0_a = 0, cla_a = 0;
    Table cd0_mach, cl0_mach, cla_mach, cdl_alpha;  // cdl_alpha: x in degrees
};

/// <summary>The engines of the aircraft as one: sl_thrust_dry is the sum, the tables are the first engine's.</summary>
struct Engine {
    float sl_thrust_dry = 0, mil_share = 0;  // mil_share = MilThrottle / MaxThrottle
    Table dry_mach, altitude;
    float mach_limit_dry = 0;  // dry thrust fades to 0 over 0.02 Mach below it; 0 = no limit
};

struct Aircraft {
    float stall = kNaN, cruise = kNaN, climb = kNaN, max_sl = kNaN, mach_limit = kNaN;  // m/s, [FlightControl]
    float empty_kg = kNaN, fuel_kg = kNaN;
    float ceiling_m = kNaN;  // [MissionData] Ceiling, metres
    std::vector<Component> parts;
    Engine engine;
    bool power_ok = false;  // the drag and thrust data are complete
};

/// <summary>A carried store: mass, and drag area (pi/4 D^2 x SubsonicDragCoeff, plus PylonDragArea).</summary>
struct Store {
    float mass_kg = 0, cda_m2 = 0;
};

/// <summary>One station's store: quantity weapons on an optional rack, plus the pylon (once per used station).
/// Mass and drag area add; rack and pylon are zero where the station has none.</summary>
inline Store station_store(const Store& weapon, int quantity, const Store& rack, const Store& pylon) {
    const float n = static_cast<float>(quantity < 0 ? 0 : quantity);
    return {pylon.mass_kg + rack.mass_kg + n * weapon.mass_kg, pylon.cda_m2 + rack.cda_m2 + n * weapon.cda_m2};
}

/// <summary>Speeds are indicated, m/s; any value that cannot be computed is NaN (the card shows a dash).</summary>
struct Card {
    float takeoff = kNaN, climb = kNaN, cruise = kNaN, approach = kNaN, stall = kNaN;
    float cruise_power = kNaN;  // drag at cruise speed over mil thrust, 0..n
    bool over = false;          // cruise_power >= 1
};

struct Atmosphere {
    float rho, sound;
};

/// <summary>ISA density (kg/m^3) and speed of sound (m/s) at altitude metres.</summary>
inline Atmosphere isa(float alt) {
    const float h = (std::max)(alt, 0.0f);
    float t, rho;
    if (h <= 11000.0f) {
        t = 288.15f - 0.0065f * h;
        rho = 1.225f * std::pow(t / 288.15f, 4.2559f);
    } else {
        t = 216.65f;
        rho = 0.36392f * std::exp(-(h - 11000.0f) / 6341.6f);
    }
    return {rho, std::sqrt(1.4f * 287.05f * t)};
}

inline float total_mass(const Aircraft& a, const std::vector<Store>& load) {
    float m = a.empty_kg + a.fuel_kg;
    for (const Store& s : load) m += s.mass_kg;
    return m;
}

/// <summary>Drag in newtons in level 1 g flight at true airspeed tas (m/s) and altitude (m), with the angle of attack
/// solved so lift equals weight; NaN if the data cannot give it.</summary>
inline float drag_n(const Aircraft& a, const std::vector<Store>& load, float tas, float alt) {
    const Atmosphere air = isa(alt);
    const float q = 0.5f * air.rho * tas * tas;
    const float mach = tas / air.sound;
    const float weight = total_mass(a, load) * kGravity;
    if (!(q > 0) || a.parts.empty() || !std::isfinite(weight)) return kNaN;
    float cl0 = 0, cla = 0;
    for (const Component& c : a.parts) {
        cl0 += c.cl0_a * c.cl0_mach.at(mach);
        cla += c.cla_a * c.cla_mach.at(mach);
    }
    if (!(cla > 0)) return kNaN;
    const float alpha_deg = (weight / q - cl0) / cla * (180.0f / 3.14159265f);
    float area = 0;
    for (const Component& c : a.parts) area += c.cd0_a * c.cd0_mach.at(mach) + c.cdl_a * c.cdl_alpha.at(alpha_deg);
    for (const Store& s : load) area += s.cda_m2;
    return q * area;
}

/// <summary>Military dry thrust (N) at Mach and altitude (m); NaN if the engine data is missing.</summary>
inline float mil_thrust_n(const Engine& e, float mach, float alt) {
    if (!(e.sl_thrust_dry > 0) || !(e.mil_share > 0)) return kNaN;
    float fade = 1.0f;
    if (e.mach_limit_dry > 0) fade = std::clamp((e.mach_limit_dry - mach) / 0.02f, 0.0f, 1.0f);
    return e.sl_thrust_dry * e.mil_share * e.dry_mach.at(mach) * e.altitude.at(alt) * fade;
}

/// <summary>Steady climb rate at mil power, m/s: (mil thrust - drag) x TAS / weight. NaN unless power_ok; may be negative.</summary>
inline float climb_rate(const Aircraft& a, const std::vector<Store>& load, float tas, float alt) {
    if (!a.power_ok) return kNaN;
    const float thrust = mil_thrust_n(a.engine, tas / isa(alt).sound, alt);
    const float drag = drag_n(a, load, tas, alt);
    const float weight = total_mass(a, load) * kGravity;
    if (!std::isfinite(thrust) || !std::isfinite(drag) || !(weight > 0)) return kNaN;
    return (thrust - drag) * tas / weight;
}

/// <summary>The card at sea level, 1 g, ISA, with the weight of the empty aircraft, full internal fuel and the load.
/// </summary>
inline Card card(const Aircraft& a, const std::vector<Store>& load) {
    Card c;
    c.stall = a.stall;
    c.takeoff = 1.2f * a.stall;
    c.approach = 1.8f * a.stall;
    c.climb = a.climb;
    c.cruise = a.cruise;
    if (a.power_ok && std::isfinite(a.cruise)) {
        const float drag = drag_n(a, load, a.cruise, 0.0f);
        const float thrust = mil_thrust_n(a.engine, a.cruise / isa(0.0f).sound, 0.0f);
        if (std::isfinite(drag) && std::isfinite(thrust) && thrust > 0) {
            c.cruise_power = drag / thrust;
            c.over = c.cruise_power >= 1.0f;
        }
    }
    return c;
}

}  // namespace LazyWorks::SF2Patch::perf
