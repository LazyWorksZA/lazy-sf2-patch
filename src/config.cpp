#include "config.h"

#include <windows.h>

#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string>

#include "config_parse.h"
#include "exporter_key.h"
#include "log.h"

namespace LazyWorks::SF2Patch::config {
namespace {

INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
std::atomic<DisplayMode> g_display{DisplayMode::Fullscreen};
std::atomic<int> g_monitor{0};
std::atomic<MouseMode> g_mouse{MouseMode::Cursor};
std::atomic<int> g_tacview{-1};  // -1 = not loaded yet
std::atomic<int> g_hud_clip{-1};  // -1 = not loaded yet
std::atomic<DrawRange> g_draw_range{DrawRange::Stock};
std::atomic<bool> g_aircraft_range{false};
std::atomic<hooks::smart::Mode> g_smart_scaling{hooks::smart::Mode::Off};
std::atomic<int> g_pilot_twist{-1};  // -1 = not loaded yet
std::atomic<double> g_twist_angle{kPilotTwistAngleDefault};
std::atomic<double> g_twist_lean{kPilotTwistLeanDefault};
std::atomic<BackgroundMode> g_background{BackgroundMode::Pause};
// The head FOV settings packed 12 bits each (min, default, max, speed, dead zone); 0 = not set (stock).
std::atomic<uint64_t> g_head_fov{0};
std::atomic<double> g_aspect{4.0 / 3.0};
std::atomic<bool> g_head_dirty{false};

uint64_t pack(const hooks::head_fov::Settings& s) {
    return static_cast<uint64_t>(s.min_deg) | static_cast<uint64_t>(s.default_deg) << 12 | static_cast<uint64_t>(s.max_deg) << 24 |
           static_cast<uint64_t>(s.speed) << 36 | static_cast<uint64_t>(s.dead_zone) << 48;
}

hooks::head_fov::Settings unpack(uint64_t v) {
    return {static_cast<int>(v & 0xfff), static_cast<int>(v >> 12 & 0xfff), static_cast<int>(v >> 24 & 0xfff),
            static_cast<int>(v >> 36 & 0xfff), static_cast<int>(v >> 48 & 0xfff)};
}

// A whole-number key; nullopt when missing or not an integer.
std::optional<int> read_whole(const std::wstring& path, const wchar_t* key) {
    wchar_t text[64] = {};
    if (path.empty() || GetPrivateProfileStringW(L"ControlOptions", key, L"", text, static_cast<DWORD>(std::size(text)),
                                                  path.c_str()) == 0)
        return std::nullopt;
    const NumberSetting s = parse_number_setting(text, -1.0, -1.0, 100000.0);
    if (s.defaulted || s.clamped || s.value != std::floor(s.value)) return std::nullopt;
    return static_cast<int>(s.value);
}

// Saved Games\ThirdWire\<exe name>, e.g. ...\StrikeFighters2 (the game's own per-user folder), or empty.
std::wstring game_data_path() {
    PWSTR saved = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_SavedGames, 0, nullptr, &saved))) return {};
    std::wstring path = saved;
    CoTaskMemFree(saved);

    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring name = exe;
    name = name.substr(name.find_last_of(L'\\') + 1);
    if (size_t dot = name.find_last_of(L'.'); dot != std::wstring::npos) name.resize(dot);

    return path + L"\\ThirdWire\\" + name;
}

// ...\StrikeFighters2\Options.ini
std::wstring options_ini_path() {
    std::wstring dir = game_data_path();
    return dir.empty() ? dir : dir + L"\\Options.ini";
}

int read_int(const std::wstring& path, const wchar_t* section, const wchar_t* key, int def) {
    return path.empty() ? def : static_cast<int>(GetPrivateProfileIntW(section, key, def, path.c_str()));
}

// A numeric key, parsed and clamped (see parse_number_setting), logged once with the value used.
double read_number(const std::wstring& path, const wchar_t* section, const wchar_t* key, double def, double lo, double hi,
                   const char* unit) {
    wchar_t text[64] = {};
    const bool present = !path.empty() &&
                         GetPrivateProfileStringW(section, key, L"", text, static_cast<DWORD>(std::size(text)), path.c_str()) > 0;
    const NumberSetting s = parse_number_setting(present ? text : nullptr, def, lo, hi);
    if (!present)
        LOG("config: [%ls] %ls not set -> %.1f %s (default)", section, key, s.value, unit);
    else if (s.defaulted)
        LOG("config: [%ls] %ls=%ls is not a number -> %.1f %s (default)", section, key, text, s.value, unit);
    else
        LOG("config: [%ls] %ls=%ls -> %.1f %s%s", section, key, text, s.value, unit, s.clamped ? " (clamped)" : "");
    return s.value;
}

/// Points [MotionExporter] ExporterDLL at our Tacview exporter unless the player already uses it for something else.
/// The profile API keeps the file's UTF-16 encoding.
void apply_exporter_key(const std::wstring& path, bool relocated = false) {
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG("tacview: no Options.ini yet; ExporterDLL is set at the next start");
        return;
    }
    wchar_t current[MAX_PATH] = {};
    GetPrivateProfileStringW(L"MotionExporter", L"ExporterDLL", L"", current, static_cast<DWORD>(std::size(current)),
                             path.c_str());
    switch (exporter_key_action(current)) {
        case ExporterKey::SetOurs:
            if (WritePrivateProfileStringW(L"MotionExporter", L"ExporterDLL", kExporterName, path.c_str())) {
                if (relocated)
                    LOG("tacview: ExporterDLL set in %ls; takes effect at the next start", log::log_path(path).c_str());
                else
                    LOG("tacview: ExporterDLL set to %ls", kExporterName);
            } else
                LOG("tacview: could not set ExporterDLL (error %lu); recording is off", GetLastError());
            break;
        case ExporterKey::AlreadyOurs:
            LOG("tacview: ExporterDLL is ours");
            break;
        case ExporterKey::Taken:
            LOG("tacview: ExporterDLL is taken by %ls; recording is off", current);
            break;
    }
}

std::wstring g_early_path;  // set once in DllMain, read later

BOOL CALLBACK load(PINIT_ONCE, PVOID, PVOID*) {
    const std::wstring path = options_ini_path();
    if (!path.empty() && _wcsicmp(path.c_str(), g_early_path.c_str()) != 0) apply_exporter_key(path, true);

    const int v = read_int(path, L"GraphicsOptions", L"DisplayMode", -1);
    g_display = (v == static_cast<int>(DisplayMode::Borderless)) ? DisplayMode::Borderless : DisplayMode::Fullscreen;
    LOG("config: %ls [GraphicsOptions] DisplayMode=%d -> %s", log::log_path(path).c_str(), v,
        g_display.load() == DisplayMode::Borderless ? "Borderless" : "Fullscreen (stock)");

    const int m = read_int(path, L"GraphicsOptions", L"DisplayMonitor", 0);
    g_monitor = m > 0 ? m : 0;
    LOG("config: [GraphicsOptions] DisplayMonitor=%d%s", m, m > 0 ? "" : " (stock monitor choice)");

    const int mouse = read_int(path, L"ControlOptions", L"MouseMode", static_cast<int>(MouseMode::Cursor));
    g_mouse = mouse == static_cast<int>(MouseMode::Stock) ? MouseMode::Stock : MouseMode::Cursor;
    LOG("config: [ControlOptions] MouseMode=%d -> %s", mouse,
        g_mouse.load() == MouseMode::Cursor ? "match the Windows cursor" : "stock");

    {
        wchar_t dr[32] = {};
        const bool dr_present = !path.empty() && GetPrivateProfileStringW(L"GraphicsOptions", L"DrawRange", L"", dr,
                                                                          static_cast<DWORD>(std::size(dr)), path.c_str()) > 0;
        const int d = parse_choice_setting(dr_present ? dr : nullptr, 2);
        g_draw_range = d < 0 ? DrawRange::Stock : static_cast<DrawRange>(d);
        static constexpr const char* kDrNames[] = {"Stock", "Far", "Max"};
        LOG("config: [GraphicsOptions] DrawRange %ls -> %s%s", dr_present ? dr : L"(not set)",
            kDrNames[static_cast<int>(g_draw_range.load())], d < 0 && dr_present ? " (invalid; use 0, 1 or 2)" : "");
    }

    {
        wchar_t ar[32] = {};
        const bool ar_present = !path.empty() && GetPrivateProfileStringW(L"GraphicsOptions", L"AircraftDrawRange", L"", ar,
                                                                          static_cast<DWORD>(std::size(ar)), path.c_str()) > 0;
        const int a = parse_choice_setting(ar_present ? ar : nullptr, 1);
        g_aircraft_range = a == 1;
        LOG("config: [GraphicsOptions] AircraftDrawRange %ls -> %s%s", ar_present ? ar : L"(not set)",
            a == 1 ? "Extended" : "Stock", a < 0 && ar_present ? " (invalid; use 0 or 1)" : "");

        wchar_t ss[32] = {};
        const bool ss_present = !path.empty() && GetPrivateProfileStringW(L"OtherOptions", L"SmartScaling", L"", ss,
                                                                          static_cast<DWORD>(std::size(ss)), path.c_str()) > 0;
        const int m2 = parse_choice_setting(ss_present ? ss : nullptr, 2);
        g_smart_scaling = m2 < 0 ? hooks::smart::Mode::Off : static_cast<hooks::smart::Mode>(m2);
        static constexpr const char* kSsNames[] = {"Off", "On", "On, not up close"};
        LOG("config: [OtherOptions] SmartScaling %ls -> %s%s", ss_present ? ss : L"(not set)",
            kSsNames[static_cast<int>(g_smart_scaling.load())], m2 < 0 && ss_present ? " (invalid; use 0, 1 or 2)" : "");
    }

    g_tacview = read_int(path, L"OtherOptions", L"TacviewRecording", 0) == 1 ? 1 : 0;

    wchar_t clip[32] = {};
    const bool clip_present = !path.empty() && GetPrivateProfileStringW(L"OtherOptions", L"HudClip", L"", clip,
                                                                        static_cast<DWORD>(std::size(clip)), path.c_str()) > 0;
    g_hud_clip = parse_default_on_setting(clip_present ? clip : nullptr);
    if (parse_choice_setting(clip_present ? clip : nullptr, 1) < 0) LOG("config: HudClip missing or invalid, using On");

    const int twist = read_int(path, L"ControlOptions", L"PilotTwist", 0);
    g_pilot_twist = twist == 1 ? 1 : 0;
    LOG("config: [ControlOptions] PilotTwist=%d -> %s", twist, twist == 1 ? "on" : "off (stock)");
    g_twist_angle = read_number(path, L"ControlOptions", L"PilotTwistAngle", kPilotTwistAngleDefault, 0.0,
                                kPilotTwistAngleMax, "degrees");
    g_twist_lean = read_number(path, L"ControlOptions", L"PilotTwistLean", kPilotTwistLeanDefault, 0.0,
                               kPilotTwistLeanMax, "cm");

    {
        namespace hf = hooks::head_fov;
        const auto mn = read_whole(path, L"HeadFovMin"), df = read_whole(path, L"HeadFovDefault"), mx = read_whole(path, L"HeadFovMax");
        const auto sp = read_whole(path, L"HeadFovSpeed"), dz = read_whole(path, L"HeadFovDeadZone");
        if (!mn || !df || !mx) {
            g_head_fov = 0;
            LOG("config: [ControlOptions] HeadFovMin/HeadFovDefault/HeadFovMax not all set -> cockpit view stock");
        } else {
            hf::Settings s{*mn, *df, *mx, sp.value_or(60), dz.value_or(0)};
            if (!sp || s.speed < 0 || s.speed > 600) {
                LOG("config: [ControlOptions] HeadFovSpeed missing or invalid -> 60");
                s.speed = 60;
            }
            if (!dz || s.dead_zone < 0 || s.dead_zone > 20) {
                LOG("config: [ControlOptions] HeadFovDeadZone missing or invalid -> 0");
                s.dead_zone = 0;
            }
            if (!hf::valid(s)) {
                g_head_fov = 0;
                LOG("config: HeadFov min %d default %d max %d invalid -> cockpit view stock", s.min_deg, s.default_deg, s.max_deg);
            } else {
                g_head_fov = pack(s);
                LOG("config: HeadFov min %d default %d max %d speed %d dead zone %d", s.min_deg, s.default_deg, s.max_deg, s.speed,
                    s.dead_zone);
            }
        }
        g_aspect = read_number(path, L"GraphicsOptions", L"AspectRatio", 4.0 / 3.0, 0.5, 10.0, "x");
    }

    wchar_t bg[32] = {};
    const bool bg_present = !path.empty() && GetPrivateProfileStringW(L"OtherOptions", L"BackgroundMode", L"", bg,
                                                                      static_cast<DWORD>(std::size(bg)), path.c_str()) > 0;
    const int b = parse_choice_setting(bg_present ? bg : nullptr, 2);
    g_background = b < 0 ? BackgroundMode::Pause : static_cast<BackgroundMode>(b);
    static constexpr const char* kBgNames[] = {"pause (stock)", "keep running", "keep running with sound"};
    if (!bg_present)
        LOG("config: [OtherOptions] BackgroundMode not set -> pause (stock)");
    else
        LOG("config: [OtherOptions] BackgroundMode=%ls -> %s%s", bg, kBgNames[static_cast<int>(g_background.load())],
            b < 0 ? " (invalid; use 0, 1 or 2)" : "");
    return TRUE;
}

void ensure_loaded() { InitOnceExecuteOnce(&g_once, &load, nullptr, nullptr); }

}  // namespace

DisplayMode display_mode() {
    ensure_loaded();
    return g_display.load();
}

void set_display_mode(DisplayMode mode) {
    ensure_loaded();  // so a later first load can't overwrite it
    g_display = mode;
}

void apply_exporter_key_early() {
    wchar_t profile[MAX_PATH] = {}, exe[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_early_path = n > 0 && n < MAX_PATH ? early_options_ini_path(profile, exe) : std::wstring();
    {
        std::wstring core = exe;
        const size_t slash = core.find_last_of(L'\\');
        if (slash != std::wstring::npos &&
            GetFileAttributesW((core.substr(0, slash + 1) + L"Core\\LazySF2PatchTacview.dll").c_str()) == INVALID_FILE_ATTRIBUTES)
            LOG("tacview: Core\\LazySF2PatchTacview.dll is missing; Tacview recording is off");
    }
    if (g_early_path.empty()) {
        LOG("tacview: no early Options.ini path; ExporterDLL is set when the settings load");
        return;
    }
    apply_exporter_key(g_early_path);
}

int display_monitor() {
    ensure_loaded();
    return g_monitor.load();
}

void set_display_monitor(int number) {
    ensure_loaded();
    g_monitor = number > 0 ? number : 0;
}

void set_tacview_recording(bool on) {
    ensure_loaded();
    if (g_tacview.exchange(on ? 1 : 0) != (on ? 1 : 0)) LOG("config: Tacview Recording -> %s", on ? "on" : "off");
}

int tacview_recording_peek() { return g_tacview.load(); }

bool hud_clip() {
    ensure_loaded();
    return g_hud_clip.load() == 1;
}

void set_hud_clip(bool on) {
    ensure_loaded();
    if (g_hud_clip.exchange(on ? 1 : 0) != (on ? 1 : 0)) LOG("config: HUD Clip -> %s", on ? "on" : "off");
}

DrawRange draw_range() {
    ensure_loaded();
    return g_draw_range.load();
}

void set_draw_range(DrawRange mode) {
    ensure_loaded();
    if (g_draw_range.exchange(mode) != mode) {
        static constexpr const char* kNames[] = {"Stock", "Far", "Max"};
        LOG("config: Draw Range -> %s", kNames[static_cast<int>(mode)]);
    }
}

void set_draw_range_session(DrawRange mode) {
    ensure_loaded();
    static constexpr const char* kNames[] = {"Stock", "Far", "Max"};
    g_draw_range.store(mode);
    LOG("config: Draw Range -> %s (probe, not saved)", kNames[static_cast<int>(mode)]);
}

bool aircraft_draw_range_extended() {
    ensure_loaded();
    return g_aircraft_range.load();
}

void set_aircraft_draw_range_extended(bool on) {
    ensure_loaded();
    if (g_aircraft_range.exchange(on) != on) LOG("config: Aircraft Draw Range -> %s", on ? "Extended" : "Stock");
}

hooks::smart::Mode smart_scaling() {
    ensure_loaded();
    return g_smart_scaling.load();
}

namespace {
const char* smart_name(hooks::smart::Mode m) {
    static constexpr const char* kNames[] = {"Off", "On", "On, not up close"};
    return kNames[static_cast<int>(m)];
}
}  // namespace

void set_smart_scaling(hooks::smart::Mode m) {
    ensure_loaded();
    if (g_smart_scaling.exchange(m) != m) LOG("config: Smart Scaling -> %s", smart_name(m));
}

void set_smart_scaling_session(hooks::smart::Mode m) {
    ensure_loaded();
    g_smart_scaling.store(m);
    LOG("config: Smart Scaling -> %s (probe, not saved)", smart_name(m));
}

std::optional<hooks::head_fov::Settings> head_fov() {
    ensure_loaded();
    const uint64_t v = g_head_fov.load();
    if (!v) return std::nullopt;
    return unpack(v);
}

void set_head_fov(const hooks::head_fov::Settings& s) {
    ensure_loaded();
    if (!hooks::head_fov::valid(s)) return;
    if (g_head_fov.exchange(pack(s)) != pack(s)) g_head_dirty = true;
}

void refresh_aspect_ratio() {
    ensure_loaded();
    const std::wstring path = options_ini_path();
    wchar_t text[64] = {};
    const bool present = !path.empty() && GetPrivateProfileStringW(L"GraphicsOptions", L"AspectRatio", L"", text,
                                                                    static_cast<DWORD>(std::size(text)), path.c_str()) > 0;
    const double v = parse_number_setting(present ? text : nullptr, 4.0 / 3.0, 0.5, 10.0).value;
    const double old = g_aspect.exchange(v);
    if (v != old) LOG("config: [GraphicsOptions] AspectRatio changed -> %.4f x", v);
}

double aspect_ratio() {
    ensure_loaded();
    return g_aspect.load();
}

void set_pilot_twist_angle(double deg) {
    ensure_loaded();
    g_twist_angle = std::clamp(deg, 0.0, kPilotTwistAngleMax);
    g_head_dirty = true;
}

void set_pilot_twist_lean(double cm) {
    ensure_loaded();
    g_twist_lean = std::clamp(cm, 0.0, kPilotTwistLeanMax);
    g_head_dirty = true;
}

bool head_tracking_dirty() { return g_head_dirty.load(); }

void clear_head_tracking_dirty() { g_head_dirty = false; }

int hud_clip_peek() { return g_hud_clip.load(); }

int pilot_twist_peek() { return g_pilot_twist.load(); }

double pilot_twist_angle_peek() { return g_twist_angle.load(); }

double pilot_twist_lean_peek() { return g_twist_lean.load(); }

std::wstring game_data_dir() { return game_data_path(); }

bool background_sim() {
    static const bool on = [] {
        wchar_t v[8] = {};
        const DWORD n = GetEnvironmentVariableW(L"LAZYSF2_BG_SIM", v, 8);
        const bool off = n > 0 && n < 8 && wcscmp(v, L"0") == 0;
        LOG("config: LAZYSF2_BG_SIM -> background simulation in a session %s", off ? "off" : "on (Borderless)");
        return !off;
    }();
    return on;
}

BackgroundMode background_mode() {
    ensure_loaded();
    return g_background.load();
}

MouseMode mouse_mode() {
    ensure_loaded();
    return g_mouse.load();
}

void set_mouse_mode(MouseMode mode) {
    ensure_loaded();
    g_mouse = mode;
}

bool pilot_twist() {
    ensure_loaded();
    return g_pilot_twist.load() == 1;
}

void set_pilot_twist(bool on) {
    ensure_loaded();
    if (g_pilot_twist.exchange(on ? 1 : 0) != (on ? 1 : 0)) LOG("config: Pilot Twist -> %s", on ? "on" : "off");
}

}  // namespace LazyWorks::SF2Patch::config
