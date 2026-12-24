#pragma once

// Settings, all stored in the player's own Saved Games\ThirdWire\<exe>\Options.ini by the game's
// Options menu (rows added by the mod). They are read once on first use and can then change while
// the game runs. None of these may be first called from DllMain or under the loader lock (finding
// Saved Games uses the shell); hooks check them when they are called, not when they are installed.
#include <optional>
#include <string>

#include "hooks/head_fov_logic.h"
#include "hooks/smart_scale_logic.h"

namespace LazyWorks::SF2Patch::config {

/// <summary>Options.ini [ControlOptions] MouseMode (Options &gt; Controls &gt; Mouse Pointer).</summary>
enum class MouseMode : int {
    Stock = 0,   // the game builds its own pointer from raw DirectInput deltas, exclusive mouse
    Cursor = 1,  // the game pointer sits on the Windows cursor (default, also when the key is missing:
                 // the stock pointer never quite matches Windows' and wanders over remote desktop)
};

/// <summary>Options.ini [GraphicsOptions] DisplayMode (Options &gt; Graphics &gt; Display Mode).</summary>
enum class DisplayMode : int {
    Fullscreen = 0,  // stock exclusive fullscreen (also used when the key is missing or invalid)
    Borderless = 1,
};

DisplayMode display_mode();
void set_display_mode(DisplayMode mode);
inline bool borderless() { return display_mode() == DisplayMode::Borderless; }

/// <summary>
/// Options.ini [GraphicsOptions] DisplayMonitor: n = Windows display number (\\.\DISPLAYn) to run
/// on; 0 / missing = stock (the game picks the monitor).
/// </summary>
int display_monitor();
void set_display_monitor(int number);

MouseMode mouse_mode();
void set_mouse_mode(MouseMode mode);

/// <summary>Options.ini [ControlOptions] PilotTwist (Options &gt; Controls &gt; Pilot Twist): 1 = on, else off (default).</summary>
bool pilot_twist();
void set_pilot_twist(bool on);
/// <summary>For the module watch: the loaded value only, never loads. -1 = not loaded yet, 0 = off, 1 = on.</summary>
int pilot_twist_peek();

// Options.ini [ControlOptions] PilotTwistAngle and PilotTwistLean: hand-edited for now (no Options row yet), read
// with the other settings. Missing or invalid values give the defaults; values out of range are clamped.
constexpr double kPilotTwistAngleDefault = 30.0, kPilotTwistAngleMax = 45.0;  // degrees of extra view yaw
constexpr double kPilotTwistLeanDefault = 4.0, kPilotTwistLeanMax = 6.0;      // cm sideways
/// <summary>The extra view yaw in degrees. Never loads: the default until the settings are loaded (any thread).</summary>
double pilot_twist_angle_peek();
/// <summary>The sideways lean in cm. Never loads: the default until the settings are loaded (any thread).</summary>
double pilot_twist_lean_peek();

/// <summary>
/// Options.ini [ControlOptions] HeadFovMin/HeadFovDefault/HeadFovMax (screen degrees), HeadFovSpeed (missing or invalid
/// = 60) and HeadFovDeadZone (missing or invalid = 0). Empty when a FOV key is missing or the set is invalid: the
/// cockpit view stays stock. Loads on first use; any thread but not the loader lock.
/// </summary>
std::optional<hooks::head_fov::Settings> head_fov();
void set_head_fov(const hooks::head_fov::Settings& s);  // the Head Tracking popup, Accept
/// <summary>Options.ini [GraphicsOptions] AspectRatio (the game's own camera aspect), default 4/3.</summary>
double aspect_ratio();
/// <summary>Reads AspectRatio from Options.ini again (the player may change it in Options); logs a change.</summary>
void refresh_aspect_ratio();
void set_pilot_twist_angle(double deg);  // the Head Tracking popup, Accept; live
void set_pilot_twist_lean(double cm);
/// <summary>Set by the setters above; the Controls page writes Options.ini on Exit and then clears it.</summary>
bool head_tracking_dirty();
void clear_head_tracking_dirty();

/// <summary>Options.ini [OtherOptions] TacviewRecording (0 or 1, default 0 = off), loaded with the other settings.</summary>
void set_tacview_recording(bool on);  // the Options page, on Exit
/// <summary>
/// For the module watch (it can run under the loader lock): reads the loaded value only, never loads anything.
/// -1 = not loaded yet (treat as off), 0 = off, 1 = on.
/// </summary>
int tacview_recording_peek();

/// <summary>Options.ini [OtherOptions] HudClip (0 or 1, default 1 = on), loaded with the other settings.</summary>
bool hud_clip();
void set_hud_clip(bool on);  // the Options page, on Exit
/// <summary>For any thread, never loads: -1 = not loaded yet, 0 = off, 1 = on.</summary>
int hud_clip_peek();

/// <summary>Options.ini [GraphicsOptions] DrawRange (Options &gt; Graphics &gt; Draw Range).</summary>
enum class DrawRange : int {
    Stock = 0,  // also when the key is missing or invalid
    Far = 1,
    Max = 2,
};
DrawRange draw_range();
void set_draw_range(DrawRange mode);  // the Options page, on Exit; logs a change
void set_draw_range_session(DrawRange mode);  // developer probe: this process only, never saved; logs

/// <summary>Options.ini [GraphicsOptions] AircraftDrawRange (0 = Stock, 1 = Extended; missing or invalid = Stock).</summary>
bool aircraft_draw_range_extended();
void set_aircraft_draw_range_extended(bool on);  // logs a change

/// <summary>Options.ini [OtherOptions] SmartScaling (0 = Off, 1 = On, 2 = On, not up close; missing or invalid = Off).</summary>
hooks::smart::Mode smart_scaling();
void set_smart_scaling(hooks::smart::Mode m);  // logs a change
void set_smart_scaling_session(hooks::smart::Mode m);  // developer probe: this process only, never saved; logs

/// <summary>Options.ini [OtherOptions] BackgroundMode: what the game does when its window loses focus.</summary>
enum class BackgroundMode : int {
    Pause = 0,                // stock: the game pauses (also when the key is missing or invalid)
    KeepRunning = 1,          // the game keeps running (Borderless); input is released
    KeepRunningWithSound = 2, // as 1, and new sound buffers keep playing without focus
};
/// <summary>The BackgroundMode read once per process with the other settings (hand-edited; no Options row).</summary>
BackgroundMode background_mode();

/// <summary>
/// Points [MotionExporter] ExporterDLL at our Tacview exporter. Called from DllMain before the hooks exist, so it uses
/// kernel32 only (Options.ini path from %USERPROFILE%, no shell). Later the full config load applies the same rule if the
/// known-folder path differs (a relocated Saved Games).
/// </summary>
void apply_exporter_key_early();

/// <summary>
/// The game's per-user folder, Saved Games\ThirdWire\&lt;exe name&gt; (where Options.ini lives), or empty if it cannot be
/// found. A shell call: game thread at a safe moment only, never from the module watch or under a lock.
/// </summary>
std::wstring game_data_dir();

/// <summary>
/// LAZYSF2_BG_SIM (environment, read once): a network session keeps the game running while unfocused (Borderless),
/// whatever BackgroundMode says. Default on; "0" turns that reason off (BackgroundMode still applies).
/// </summary>
bool background_sim();

}  // namespace LazyWorks::SF2Patch::config
