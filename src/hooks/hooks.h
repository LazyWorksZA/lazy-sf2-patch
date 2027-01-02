#pragma once

#include <windows.h>

#include <unknwn.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "acmi/live_objects.h"
#include "hooks/aircraft_side.h"
#include "hooks/brief_deco.h"
#include "hooks/brief_map.h"
#include "hooks/map_units.h"
#include "hooks/route_plan.h"
#include "net/auth.h"
#include "net/host_core.h"
#include "net/launch_decision.h"
#include "net/missile_path.h"
#include "net/route_table.h"
#include "net/world_proto.h"
#include "probe_dir.h"

struct ID3D10Device;

namespace LazyWorks::SF2Patch::net {
class LaunchBook;
struct HandoverSnapshot;
struct ObjKey;
}

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Strips WS_EX_TOPMOST from the game window at creation and keeps it non-topmost (Borderless).</summary>
bool install_window_hooks();
HWND game_window();
/// <summary>Rect of the Screen chosen in Options; false means the stock monitor choice.</summary>
bool window_chosen_screen(RECT* r);
/// <summary>True (with the chosen Screen's rect) if the game window is not on the chosen Screen.</summary>
bool window_needs_move(RECT* target);
/// <summary>Asks the game window's thread to apply config::display_mode() to the running game.</summary>
void request_display_mode_apply();
/// <summary>Applies config::display_mode() to the game's swap chain. Window thread only.</summary>
void dxgi_apply_display_mode();
/// <summary>True if the swap chain is in exclusive fullscreen (diagnostics).</summary>
bool dxgi_is_exclusive();
/// <summary>The game's ID3D10Device (from the swap chain), or nullptr. Not reference-counted: valid while the swap chain lives. Any thread.</summary>
ID3D10Device* dxgi_game_device();
/// <summary>The game swap chain's last Present result (S_OK before any; D3D9 fallback: always S_OK). Any thread.</summary>
long dxgi_last_present_result();
/// <summary>
/// Confines the cursor to the game's client area in Fullscreen with "Match Windows cursor" (while the game is the
/// active app) and releases it otherwise, only ever releasing a clip this mod set. Any thread; logs on change.
/// </summary>
void cursor_clip_update(const char* why);
/// <summary>As cursor_clip_update, for periodic calls: also requires the foreground window to belong to this process.</summary>
void cursor_clip_poll(const char* why);
/// <summary>DLL detach: lets go of a clip we hold. Lock-free, safe at process exit.</summary>
void cursor_clip_release_at_exit();
/// <summary>True while "Match Windows cursor" is active (chosen in Options and the mouse read hook is in place).</summary>
bool mouse_cursor_mode_active();

/// <summary>
/// Hooks the exe's focus handler and message pump ([OtherOptions] BackgroundMode, or a network session): in Borderless a
/// focus loss can keep the game running (input is still released), paced by our frame limiter while minimised; otherwise stock. Call from
/// DllMain.
/// </summary>
bool install_focus_hooks();
/// <summary>Window thread: true when the message was held back because a game modal loop is running (Borderless).</summary>
bool modal_pump_defer(unsigned int msg, unsigned long long wp);

/// <summary>
/// BackgroundMode 2: hooks dsound!DirectSoundCreate8, then IDirectSound8::CreateSoundBuffer, so new secondary buffers
/// get DSBCAPS_GLOBALFOCUS. Module watch callback; reads no settings.
/// </summary>
void sound_on_modules_loaded();
/// <summary>True once a sound buffer was created with the GLOBALFOCUS flag we added.</summary>
bool sound_global_focus_active();
/// <summary>Stops every playing channel of the game's SND service (stamp-checked). Game thread only.</summary>
void sound_stop_all_channels(const char* why);

/// <summary>
/// Hooks kernelbase!LoadLibraryExW. After every load each feature gets a chance to hook the modules that
/// just appeared.
/// </summary>
bool install_module_watch();

/// <summary>Hooks the game's DXGI swap chain so it never enters exclusive fullscreen. Module watch callback.</summary>
void dxgi_on_modules_loaded();

/// <summary>Hooks DirectInput (Windows key in Borderless, mouse Cursor mode). Module watch callback.</summary>
void input_on_modules_loaded();
/// <summary>Re-applies keyboard and mouse cooperative levels after a live setting change. Window thread only.</summary>
void input_apply_settings();

/// <summary>
/// Device slots (device_bindings.cpp): hooks IDirectInput8W::EnumDevices on the game's DirectInput object so the game
/// sees one fixed joystick slot per remembered device. Once; called from the DirectInput8Create detour.
/// </summary>
void device_bindings_hook_di(IUnknown* di);
/// <summary>For a slot GUID, hands out that slot's proxy (AddRef) and returns true; otherwise false.</summary>
bool device_bindings_create(REFGUID guid, IUnknown** out);
/// <summary>True while the slot (0-based) has no real device behind it. Lock-free; false for a slot out of range.</summary>
bool device_bindings_is_stand_in(int slot);
/// <summary>
/// Stops the hot-plug watcher (device_bindings.cpp). At process exit (process_exit) it only signals; otherwise it waits
/// up to 1 s. Call before MH_Uninitialize.
/// </summary>
void device_bindings_shutdown(bool process_exit);
/// <summary>The game's own DirectInput8Create (input_hooks.cpp), bypassing the detour; E_FAIL when not hooked.</summary>
HRESULT direct_input8_create_original(HINSTANCE inst, DWORD version, REFIID riid, LPVOID* out);
/// <summary>
/// Stand-in axes in flight (device_bindings.cpp): hooks ControlMap.dll's per-command update once it is loaded, so an
/// axis bound to a slot with no real device is treated as unbound and the keyboard keeps control. Once.
/// </summary>
void device_bindings_on_modules_loaded();

/// <summary>
/// Pilot Twist (pilot_twist.cpp): creates the ViewManager.dll inside-view hooks once it is loaded, and enables them
/// only while the setting is on (no detour runs while it is off). Module watch callback.
/// </summary>
void pilot_twist_on_modules_loaded();
/// <summary>
/// Enables or disables the view hooks to match config::pilot_twist(). Game thread, never under the loader lock: at
/// game window creation and when an Options page is left. Idempotent.
/// </summary>
void pilot_twist_apply_setting();

/// Head tracking cockpit FOV (head_fov.cpp): once ViewManager.dll is loaded, hooks the view list load and the view's
/// FOV update. Both pass through unless the HeadFov settings are set. Maybe under the loader lock.
void head_fov_on_modules_loaded();

/// <summary>
/// Draw Range (draw_range.cpp): as each of TerrainEngine, GraphicsEngineDX10, SingleMission and Campaign loads, hooks the terrain
/// rings, fade and tile skip, the model pre-check and SetCamera, and the target-area gates. All pass through while the setting is
/// Stock. Module watch callback, maybe under the loader lock.
/// </summary>
void draw_range_on_modules_loaded();

/// <summary>
/// HUD Clip (hud_clip.cpp): creates the HUD glass and draw hooks once AircraftObject, GraphicsEngineDX10 and FlightEngine
/// are loaded, enabled only while the setting is on. Module watch callback.
/// </summary>
void hud_clip_on_modules_loaded();
/// <summary>Enables or disables the HUD Clip hooks to match config::hud_clip(). Game thread, not under the loader lock. Idempotent.</summary>
void hud_clip_apply_setting();
/// <summary>Releases the glass mask and HUD copy objects (the game released its swap chain). Game thread.</summary>
void hud_clip_device_gone();
/// <summary>Developer (probe hotkey thread, Ctrl+Shift+G): asks for the glass mask to be written as hudmask-N.jpg to the probe folder at the next HUD draw.</summary>
void hud_clip_probe_request();
/// <summary>
/// Developer (probe hotkey thread, Ctrl+Shift+W): turns the twist on or off for this session without touching the
/// setting; the view hooks follow at once.
/// </summary>
void pilot_twist_dev_toggle();
/// <summary>
/// Developer (probe hotkey thread, Ctrl+Shift+H): steps the head hold off, 120 left, 160 left, 120 right, 160 right,
/// off. The held yaw (pitch 0) is written to the view's head target angles before each update, so the game clamps
/// and smooths it as it does a hat or tracker head movement.
/// </summary>
void pilot_twist_dev_cycle_hold();

/// <summary>
/// Hooks the exe's file service so the Options menu can offer Display Mode (Options.ini [GraphicsOptions]
/// DisplayMode). Call from DllMain.
/// </summary>
bool install_menu_hooks();

/// Registers the Head Tracking popup with the mod screen layer (head_tracking_popup.cpp); call before MenuSystem.ini is read.
void install_head_tracking_popup();

/// Registers the lobby briefing's edit and changes popups with the mod screen layer (lobby_screen.cpp).
void install_lobby_popups();
/// The popup's button and field hint texts by key, or nullptr.
const wchar_t* head_tracking_text(const wchar_t* key);
/// Opens the popup from the Controls page object `page`. False if refused.
bool head_tracking_open(void* page);
/// <summary>Hooks OptionsScreen.dll once it is loaded.</summary>
void menu_on_modules_loaded();
/// <summary>
/// Whether the lobby can run: MenuSystem.dll is loaded and the exe and MenuSystem.dll are the expected build. Decides once and logs it.
/// False while MenuSystem.dll is not loaded yet (asked again later). Menu thread or the loading thread.
/// </summary>
bool lobby_build_ok();
/// <summary>InitMenuCode and ExitMenuCode of the lobby screens and their popups; see menu_code.cpp.</summary>
void lobby_init_menu_code(void* sys, void** handler);
void lobby_exit_menu_code();
/// <summary>The end of the netcode DLL (mp_end; menu thread): a lobby screen that is still open is closed as ExitMenuCode would (the brief's map and lines, the
/// tab rules, the menu service), and the state the next screen would otherwise find is cleared. Safe with no screen open and twice.</summary>
void lobby_screens_end();
/// <summary>lobby_flow.cpp, menu thread: the menu system is opening the screen `name`; the lobby's menu code reads it on that screen's
/// first frame (lobby_alias_of), so an alias screen runs the step it stands for.</summary>
void lobby_screen_opening(const wchar_t* name);
/// <summary>loadout_sync.cpp: hooks SingleMission.dll's Loadout screen exit, so an aircraft the pilot edited there is sent. Module
/// watch callback.</summary>
void loadout_on_modules_loaded();
/// <summary>loadout_sync.cpp, menu thread: this PC has just loaded the shared mission `mission_id` (0: unshared): the aircraft's
/// stores are what the file says, so the shared edits of that mission are applied again and what is there now is what later
/// edits are measured against.</summary>
void loadout_loaded(uint32_t mission_id);
/// <summary>loadout_sync.cpp, menu thread: sends the aircraft this PC edited since it last looked (only when send: the Loadout
/// screen's exit, Launch, before a reload), then applies the edits that have arrived. Cheap outside a lobby session.</summary>
void loadout_moment(const char* why, bool send = true);
/// <summary>loadout_sync.cpp: the lobby session ended; what it held is forgotten.</summary>
void loadout_session_end();
/// <summary>loadout_sync.cpp, menu thread: the stores of a flight's lead aircraft (member 0) as this PC's game holds them now;
/// false when no lobby mission is loaded here yet.</summary>
bool loadout_flight_stations(int flight, std::vector<net::LoadoutStation>* out);
/// <summary>route_sync.cpp, menu thread: the lobby's shared mission `mission_id` as received (host: as published), kept as it is.
/// Another id drops the old one and everything built on it.</summary>
void route_mission_held(uint32_t mission_id, const std::vector<uint8_t>& msn);
/// <summary>route_sync.cpp, host, menu thread, at each publish of a lobby mission: gives the host's table the mission's flights
/// (who may edit what), and once per mission lines the packages up for the flights that hold a seated human, as one host entry.
/// </summary>
void route_host_published(uint32_t mission_id, const std::vector<uint8_t>& msn);
/// <summary>route_sync.cpp, host, menu thread (before the Briefing and Launch reloads): lines up each package that now holds a
/// seated human and has no table entry yet, as host LineUp entries. Packages with entries are never lined up again.</summary>
void route_host_lineup();
/// <summary>route_sync.cpp, menu thread: the file to load for the held mission: `msn` itself when the table changes nothing, else a
/// copy of the same name in a `route` folder beside it (the game shows the file's name) holding the pristine text with every table entry put on, written whole (temp, rename).
/// `msn` is never changed: the host's publish reads it again and its content id must not move.</summary>
std::filesystem::path route_apply_to_file(const std::filesystem::path& msn, uint32_t mission_id);
/// <summary>route_sync.cpp, menu thread: the game loaded what route_apply_to_file last returned.</summary>
void route_load_ok();
/// <summary>route_sync.cpp, menu thread: the table holds entries the game's loaded mission does not have yet.</summary>
bool route_reload_due(uint32_t mission_id);
/// <summary>route_sync.cpp: the lobby session ended.</summary>
void route_session_end();
/// <summary>route_sync.cpp, menu thread: the held mission's plan with the table put on, for the planning screen. Valid until the next call.</summary>
const route::Plan& route_current_plan();
/// <summary>route_sync.cpp, menu thread: a lead's (or the host's) change, as the flights of `after` that differ from `before`. The
/// host stores it; a pilot sends it, and learns a refusal through route_poll_refusal. `undoes` names the entry an Undo takes back.
/// False with `refusal` set when it was not taken.</summary>
bool route_submit(net::RouteKind kind, std::string summary, const route::Plan& before, const route::Plan& after,
                  std::string& refusal, uint32_t undoes = 0);
/// <summary>route_sync.cpp, host, menu thread: takes back table entry `seq`: its flights go to the state before it (the pristine
/// flight when it was the first for that flight).</summary>
bool route_undo(uint32_t seq, std::string summary, std::string& refusal);
/// <summary>route_sync.cpp, menu thread: the host refused this pilot's newest edit (once), as a sentence for the screen.</summary>
bool route_poll_refusal(std::string* text);
/// <summary>route_sync.cpp, menu thread: the held mission's table entries, oldest first (false without a held mission).</summary>
bool route_entries(std::vector<net::RouteEdit>* out);
/// <summary>route_sync.cpp, menu thread: the plan as it was before the table's newest entry (false when the table is empty).</summary>
bool route_plan_before_newest(route::Plan* out);
/// <summary>route_sync.cpp, menu thread: the held mission's plan exactly as the file has it, before any table entry.</summary>
const route::Plan& route_pristine_plan();
/// <summary>route_sync.cpp, menu thread: the mission as the host's line-up left it (the file plus the line-up entries only).</summary>
route::Plan route_agreed_plan();

/// <summary>brief_deco.cpp, menu thread: the brief screens' backdrop and flat boxes (brief_deco.h) through DSP, under the menu's items.</summary>
void brief_deco_open();
void brief_deco_set(const std::vector<deco::Box>& boxes);
void brief_deco_close();
bool brief_deco_active();
/// <summary>brief_deco.cpp, menu thread: the gold rules under the host and join screens' Flights and Pilots tab labels (DSP line segments, like the stock
/// Single Mission rule). Open when the screen opens, close on its exit; both are safe to repeat.</summary>
void session_tab_rules_open();
void session_tab_rules_close();

/// <summary>brief_map.cpp: what the brief screen shows on its map each frame. `serial` changes whenever the screen read the plan again.</summary>
struct BriefMapState {
    const route::Plan* plan = nullptr;
    const std::vector<int>* flights = nullptr;   // the plan indexes shown, coloured by their place in the list
    const std::vector<int>* editable = nullptr;  // the flights whose waypoints this pilot may drag
    int selected = -1;                           // the selected flight (its route highlighted, the others dimmed)
    int selected_wp = -1;                        // the selected waypoint of it (the route editor)
    bool overview = false;                       // only the marshal points and targets are marked
    const std::vector<route::Issue>* issues = nullptr;  // the plan checks: a leg into a waypoint with an issue is drawn red
    const std::vector<units::Icon>* units = nullptr;    // the stock map's unit icons (map_units.h); null draws none
    const std::vector<int>* pickable = nullptr;         // the flights a click on their square selects (every tab's); null: `flights`
    int viewer = -1;                                    // the plan index of the viewer's flight (the target area icon's flight)
    bool metric = false;                                // the player's display unit is metric (the hover text)
    int clock_origin = -1;                              // the mission clock's origin for arrival times (see brief::clock_text)
    uint32_t serial = 0;
};
/// <summary>What the map saw the pilot do: a click on a waypoint or on a route, a drag dropped, or a wheel notch with the cursor outside the map
/// (Scroll: `wp` is -1 for wheel up, +1 for down; `at` is the cursor).</summary>
struct BriefMapEvent {
    enum class Kind { PickFlight, PickWaypoint, DragEnd, Scroll } kind = Kind::PickFlight;
    int flight = -1;
    int wp = -1;
    briefmap::Px at{};
};
/// <summary>brief_map.cpp, menu thread: makes the map's DSP nodes in the rectangle (the brief screen's Init). Failures leave the map out.</summary>
void brief_map_open(int rect_x, int rect_y, int rect_w, int rect_h, int note_item);
/// <summary>brief_map.cpp, menu thread: every frame of the brief screen.</summary>
void brief_map_frame(const BriefMapState& state);
/// <summary>brief_map.cpp: destroys every node (the screen's Exit and the lobby session's end; off the menu thread it only asks).</summary>
void brief_map_close();
void brief_map_zoom_step(int delta);
/// <summary>brief_map.cpp, menu thread: the hover text of the unit or waypoint under the pointer as one line; empty when none (or a press, drag or pan).</summary>
std::wstring brief_map_tip();
/// <summary>brief_map.cpp, menu thread: a menu event of the brief screen (the left button: click, drag, pan; the wheel zooms).</summary>
void brief_map_event(const int* ev);
/// <summary>brief_map.cpp, menu thread: the next click or dropped drag, oldest first; false when none.</summary>
bool brief_map_poll(BriefMapEvent* out);
/// <summary>brief_map.cpp, menu thread: a waypoint is being dragged: its flight, waypoint and where the cursor is.</summary>
bool brief_map_drag(int* flight, int* wp, briefmap::Px* at);
void brief_map_drag_cancel();
/// <summary>Drops the wheel notches queued for the legs list (a popup opened over the brief).</summary>
void brief_map_drop_scrolls();
/// <summary>brief_map.cpp, menu thread: the world position (metres) under a screen point of the map; false without a map.</summary>
bool brief_map_world(briefmap::Px at, float* x, float* z);
/// <summary>brief_map.cpp, menu thread: the pointer in screen pixels (false before the screen's input service is known).</summary>
bool brief_map_cursor(int* x, int* y);
/// <summary>brief_map.cpp, menu thread: the current theatre's name (empty when TER cannot say).</summary>
std::wstring brief_theatre_name();

/// <summary>host.cpp, a hosted lobby: the host's own route entry; the route entries numbered after `after`; the flights pilots'
/// edits are checked against. False outside a hosted lobby.</summary>
bool host_route_local(const net::RouteEdit& m, net::RouteResult* result);
bool host_routes(uint32_t after, std::vector<net::RouteEdit>* out, uint32_t* mission, uint32_t* seq);
bool host_route_model(net::RouteModel model);
/// <summary>world_sync.cpp, a joined lobby session: a route edit to the host; the entries it has sent; its newest refusal of ours.</summary>
bool world_route_send(const net::RouteEdit& m);
bool world_routes(uint32_t after, std::vector<net::RouteEdit>* out, uint32_t* mission, uint32_t* seq);
bool world_route_refusal(net::RouteResult* result, uint32_t* base_seq);
/// <summary>world_sync.cpp, host, menu thread: loads the host's own copy of its mission again with the route table put on, when it
/// holds entries the game's copy lacks (the aircraft edits are kept as for a client's reload). False when nothing was due or it failed.</summary>
bool world_host_reload_routes(const char* why);
/// <summary>loadout_sync.cpp: SingleMission.dll's mission object (the MSN, not the +0xc0 view the screens use), or null when the DLL
/// is not the expected build or not loaded.</summary>
void* sm_msn_object();
/// <summary>msn_units.cpp, menu thread: the stock Planning Map's unit data from the loaded mission (flights, second list, base
/// table, side mask) for the viewer's flight. False and an empty scene when the DLL is not the expected build, the MSN is null or
/// the flight list can't be walked; a base table or naval list that can't be read stays empty and it still returns true.</summary>
bool read_unit_scene(int viewer_flight, units::Scene* out);
/// <summary>briefing_seat.cpp, menu thread: a screen is about to open. In a lobby session a briefing screen (Hangar, Loadout,
/// Planning Map) points the mission's player flight at this pilot's seat (Ready is kept); any other screen puts the
/// mission's own player flight back.</summary>
void briefing_seat_screen(const wchar_t* name);
/// <summary>briefing_seat.cpp, menu thread: puts the mission's own player flight back if the briefing moved it. Before a start,
/// a Save, a Launch and wherever the mission is read as shared.</summary>
void briefing_seat_restore(const char* why);
/// <summary>lobby_screen.cpp, menu thread: a briefing screen opens (Ready is kept; the roster says "In briefing" for a pilot not Ready), and the
/// lobby is back (the roster says it no more).</summary>
void lobby_briefing_opened();
void lobby_briefing_closed();
/// <summary>lobby_flow.cpp: hooks the menu system's screen open and ini loader.</summary>
void lobby_flow_on_modules_loaded();
/// <summary>remote_wheels.cpp: AircraftObject.dll's wheel step, so a remote jet's wheels see the ground.</summary>
void remote_wheels_on_modules_loaded();
/// <summary>host_exit_gate.cpp: FlightEngine.dll's EXIT_FLIGHT callback, for the host's two-press Esc.</summary>
void host_exit_on_modules_loaded();
/// <summary>host_difficulty.cpp: FlightEngine.dll's flight unload, where the pilot's own difficulty comes back.</summary>
void host_difficulty_on_modules_loaded();
/// <summary>host_difficulty.cpp, client, menu thread, every roster: keeps the newest flag and block.</summary>
void host_difficulty_note_roster(const net::LobbyRosterMsg& m);
/// <summary>host_difficulty.cpp, client, menu thread: when the newest roster says pilots use the host's difficulty and the
/// block is valid, puts the host's ten values in the in-memory Options.ini (the pilot's own are kept for the restore).</summary>
void host_difficulty_apply_for_flight();
/// <summary>host_difficulty.cpp: puts the pilot's own values back if a swap is active (no-op and no log otherwise). where is
/// one of: flight unload, options, lobby address, lobby screen, session end, exit. Off the menu thread the restore waits for
/// the next call on it (except "exit").</summary>
void host_difficulty_restore(const char* where);
/// <summary>host_difficulty.cpp: the DLL's hooks are removed; the next visit makes the exe's save hook and the unload hook again.</summary>
void host_difficulty_forget_hooks();
/// <summary>lobby_flow.cpp, menu thread, MenuSystem's screen open (the one way into any screen): opening the Options screen while a pilot flies
/// with the host's borrowed difficulty puts the pilot's own values back first, before any Options page reads or saves them. Also notes the
/// menu thread for the host's save refresh.</summary>
void host_difficulty_screen_opening(const wchar_t* name);
/// <summary>host_difficulty.cpp, host, menu thread: reads the toggle, Simulation and the ten keys from the Options.ini tree, keeps
/// them and hands them to the lobby host. Called when hosting starts and after an Options page is left; never per frame.</summary>
void host_difficulty_host_refresh();
/// <summary>host_difficulty.cpp: the cached toggle (On when missing or invalid).</summary>
bool host_difficulty_host_flag();
/// <summary>host_difficulty.cpp, joined pilot: the newest roster says pilots use the host's difficulty.</summary>
bool host_difficulty_pilots_flag();
/// <summary>host_difficulty.cpp, host, menu thread: the toggle was flipped and written; caches it and hands it to the lobby host.</summary>
void host_difficulty_host_set_flag(bool on);
/// <summary>lobby_screen.cpp: a game text (file as the screen's TextFilename, key as in the .str), through the TXT service of the open
/// screen's ISystem (checked against TextUSEnglish.dll's vtable); menu thread, a lobby screen open. Null when the service is not
/// the expected one, or the key is unknown.</summary>
const wchar_t* game_text(const wchar_t* file, const wchar_t* key);
/// <summary>lobby_screen.cpp: loads (or releases) a .str file in the game's text service, as a stock screen does around its texts
/// (see lazy-sf2-recon: recon-notes §40.7.9). Menu thread only; false when the service is not the expected one.</summary>
bool game_text_file(const wchar_t* file, bool load);
/// <summary>lobby_screen.cpp: an int from the game's Options.ini object; false if it is not there.</summary>
bool game_option_int(const wchar_t* section, const wchar_t* key, int* out);
/// <summary>Menu thread: the menus start again (MenuSystem.ini read), as after a flight.</summary>
void lobby_menus_entered();
/// <summary>lobby_screen.cpp: the Launch number this client last followed into a flight (0: none).</summary>
uint32_t lobby_flown_launch();
/// <summary>lobby_screen.cpp, menu thread, with a lobby screen open: makes theatre the next flight's terrain (TER slot
/// 9, as the New page and the Briefing do), which mounts its cat. False when not possible here.</summary>
bool lobby_select_theatre(const std::string& theatre);
/// <summary>Join: the id of the host's mission the next load flies (0: none).</summary>
uint32_t world_lobby_fetched_id();

/// <summary>Reads LAZYSF2_PROBE_DIR (probe_dir.h) and, when the probe is on, starts the hotkey thread. Call from DllMain.</summary>
void install_probe_hooks();

/// <summary>
/// Aircraft tracker (aircraft_track.cpp): runs on every module load and, whenever an AircraftObject.dll image
/// appears, installs the constructor, destructor and Update hooks while a lobby session is open. Re-hooks after the DLL is reloaded.
/// </summary>
void aircraft_track_on_modules_loaded();
/// <summary>
/// Game thread, menus only (a lobby session starts or ends): installs or removes the hooks as the session requires.
/// </summary>
void aircraft_track_reevaluate();

/// <summary>Sim step hooks (sim_hooks.cpp); the tracker calls these after its own build check.</summary>
bool sim_install(HMODULE aircraft_dll);
void sim_remove(HMODULE aircraft_dll);

using acmi::LiveAircraft;
using acmi::LiveWeapon;
/// <summary>
/// The tracker's sequence number of the live aircraft at obj, or 0 if none or tracking is off. Takes the
/// table lock shared; the caller must not hold the weapon table's lock.
/// </summary>
unsigned long long aircraft_seq_for_object(const void* obj);
/// <summary>The FRIENDLY, ENEMY and NEUTRAL flag masks of the hooked AircraftObject.dll (0 for one that cannot be read); false when tracking is off.</summary>
bool aircraft_side_masks(uint32_t* friendly, uint32_t* enemy, uint32_t* neutral);
/// <summary>
/// Runs callback while holding the aircraft table lock shared, so no listed object is destroyed until it
/// returns. The callback must not log or do file I/O. The table is empty unless tracking is active.
/// </summary>
void probe_with_aircraft(void (*callback)(const LiveAircraft* list, size_t count, void* ctx), void* ctx);
/// <summary>
/// Weapon tracker (weapon_track.cpp): follows weapons from release, under the same enable rule and calling
/// pattern as the aircraft tracker (module watch; reevaluate is called by aircraft_track_reevaluate()).
/// </summary>
void weapon_track_on_modules_loaded();
void weapon_track_reevaluate();
bool weapon_track_active();
/// <summary>A new flight begins: forgets (and logs, if non-zero) the count of weapons skipped because the table was full.</summary>
void weapon_track_new_flight();
/// <summary>
/// Clears the weapon table when the flight is over; returns the live weapons dropped. Takes only the weapon
/// lock; call with no other tracker lock held.
/// </summary>
size_t weapon_track_drop_all();
/// <summary>
/// Runs callback while holding the weapon table lock shared; the callback must not log or do file I/O. Empty
/// unless the weapon hooks are installed. Do not call while holding the aircraft table lock exclusively.
/// </summary>
void probe_with_weapons(void (*callback)(const LiveWeapon* list, size_t count, void* ctx), void* ctx);
/// <summary>
/// Incremented (release) when a tracked aircraft is destroyed, its address is reused, or the tracker re-hooks
/// a reloaded AircraftObject.dll. A cached aircraft pointer is trusted only while this still has the value it
/// had at the last validation.
/// </summary>
extern std::atomic<uint32_t> g_aircraft_generation;

/// <summary>Draw Range probe (draw_range.cpp): counts real frames (called at the top of Present); no-op unless the probe is on.</summary>
void draw_range_on_present();
/// <summary>Probe only: brackets the original Present, to time the frame's work apart from Present.</summary>
void draw_range_present_enter();
void draw_range_present_leave();
/// <summary>Starts the probe's frame window afresh (after a Draw Range switch).</summary>
void draw_range_probe_reset_window();

// Simulation step (sim_hooks.cpp): hooks the aircraft's Update(dt), which runs once per simulation step on the
// game thread and not while paused. The aircraft tracker installs it. The game clock advances on each step of
// the player's aircraft. The readers below are valid on the game thread only (inside a step callback).

/// <summary>True while sim has a cached player aircraft.</summary>
bool sim_player_known();
/// <summary>Mission start, before the first step (game thread): forgets the cached player without counting a loss, so
/// the next step takes the tracker's (re-designated) player.</summary>
void sim_player_retarget();
/// <summary>The aircraft table emptied (game thread, not under the table lock): the flight is over. Clears the cached
/// player and moves the epoch once if a player was found in it; the next player found is a change. The clock goes on
/// until then (the table can empty during a flight).</summary>
void sim_player_flight_end();
/// <summary>Makes obj the tracker's player (the first aircraft built is only a guess: a seat swap flies another member).
/// False when obj is not tracked.</summary>
bool track_set_player(const void* obj, wchar_t* name, size_t cap);
/// <summary>The cached player aircraft, or null (game thread).</summary>
void* sim_player_object();
/// <summary>True when the clock follows the ObjectManager Update pass (after every aircraft of a step), not the player's Update.</summary>
bool sim_clock_on_pass();
/// <summary>True once the player's jet was live and no longer is (until a new player is found).</summary>
bool sim_player_jet_gone();
/// <summary>The cached player if its jet still steps (alive), else null (game thread).</summary>
void* sim_live_player_object();
/// <summary>Incremented on every player loss and change of player. A run stores it at its start and ends when it differs.</summary>
uint32_t sim_player_epoch();
/// <summary>Incremented only when a different player is found than the last one: a loss alone leaves it. A network session ends on it.</summary>
uint32_t sim_player_change_epoch();
double sim_game_time();
/// <summary>
/// Called on the game thread after an aircraft's Update returns, for every aircraft. is_player marks the player's
/// jet only: it is not once per step, and stops when the jet is destroyed. Use a clock callback for once-per-step work.
/// The aircraft is valid only for the call. Keep it cheap.
/// </summary>
using SimStepCallback = void (*)(void* aircraft, float dt, bool is_player);
/// <summary>Registers a step callback (8 slots; register once at install time). False if the set is full.</summary>
bool sim_register_step_callback(SimStepCallback cb);
/// <summary>
/// Called on the game thread once per simulation step, after the clock has advanced by dt, whether or not the
/// player's jet is still alive (the ObjectManager Update pass; in the fallback, after the player's Update).
/// Use sim_live_player_object() for the jet. Keep it cheap.
/// </summary>
using SimClockCallback = void (*)(float dt);
/// <summary>Registers a clock callback (12 slots; register once at install time). False if the set is full.</summary>
bool sim_register_clock_callback(SimClockCallback cb);
/// <summary>While a host or client session runs, logs one clock line per second of game time.</summary>
void sim_set_run_active(bool active);
/// <summary>Forgets every registered step and clock callback (they point into this image) and the run flag. The end of multiplayer (mp_end); game thread, while the detours pass through.</summary>
void sim_clear_callbacks();

/// <summary>True while any client holds an avatar.</summary>
bool host_has_clients();

/// <summary>True from the client's Welcome until its session ends. Any thread.</summary>
bool client_welcomed();
/// <summary>
/// Shared mission world (world_sync.cpp): the variables need the probe; a lobby session (world_session_begin) does not.
/// LAZYSF2_WORLD_SAVE=1
/// saves each Single Mission accepted on the New page to &lt;probe dir&gt;\world_NNN.msn (plus world_NNN.sidecar.txt:
/// seed and start options) and runs from it; LAZYSF2_WORLD_LOAD=&lt;file&gt; runs that file instead, with the
/// sidecar's seed and options forced. Both write world_NNN.manifest.txt after the mission's objects are created.
/// LAZYSF2_WORLD_SEED=n fixes the seed for a save. LAZYSF2_WORLD_SEAT=n puts the player in seat byte n (flight * 4 +
/// member; n = 1 is "x-2" of the first flight) in every single mission. LAZYSF2_WORLD_REMOTE=1 makes every mission object but the player's
/// REMOTEOBJECT after the start and blocks local damage to REMOTEOBJECT objects (the client's world).
/// A lobby host with LAZYSF2_WORLD_SAVE serves the mission it flies. world_install() reads the variables (DllMain, after
/// install_probe_hooks()); world_on_modules_loaded() hooks SingleMissionScreen.dll and SingleMission.dll images.
/// </summary>
void world_install();
void world_on_modules_loaded();

/// <summary>
/// Lobby sessions (net_session.cpp; menus only, the menu thread): start a host or a client and the shared world at run
/// time, without the probe, and close them again. The variables LAZYSF2_WORLD_* win:
/// with them set, a start is refused with the reason in why.
/// </summary>
enum class NetRole { None, Host, Client };
bool net_session_host(uint16_t port, const char* callsign, const std::string& password, std::string* why,
                      const char* bind_address = "0.0.0.0");
bool net_session_join(const char* host, uint16_t port, const char* callsign, const std::string& password,
                      std::string* why);
/// <summary>A joined session's mission fetch was refused for the password. Menus.</summary>
bool net_session_wrong_password();
/// <summary>A joined session's mission fetch met a host of another protocol version: that version, else 0. Menus.</summary>
uint8_t net_session_host_version();
/// <summary>world_sync.cpp: the mission fetch was refused for the password.</summary>
bool world_fetch_wrong_password();
/// <summary>world_sync.cpp: the host's protocol version the mission fetch met, when it is not ours; else 0.</summary>
uint8_t world_fetch_host_version();
/// <summary>world_sync.cpp: the mission fetch could not find the host (its name did not resolve).</summary>
bool world_fetch_host_unknown();
/// <summary>A joined session cannot find its host. Menus.</summary>
bool net_session_host_unknown();
void net_session_close();
NetRole net_session_role();
/// <summary>A lobby session is open: the aircraft and weapon trackers are wanted. Any thread.</summary>
bool net_session_wanted();
/// <summary>host.cpp: host mode is on (the variable or a lobby session). Any thread.</summary>
bool host_configured();
/// <summary>host.cpp, menus only: starts or stops host mode for a lobby session; why: a reason literal.</summary>
bool host_session_start(const char* addr, uint16_t port, const char* callsign, const std::string& password,
                        uint32_t content_hash, const char** why);
/// <summary>host.cpp, lobby sessions: the roster as the host sees it; the host's own seat wish (-1: keep; also applied
/// to its flight through world_set_own_seat); the mission summary lines and Launch count sent to the clients.</summary>
bool host_lobby_view(net::HostCore::LobbyView* out);
/// <summary>Hosting a lobby session (not a plain host session).</summary>
bool host_lobby_on();
/// <summary>host.cpp: the joined pilots' complete inventories, and the callsigns of those still sending one.</summary>
bool host_lobby_inventories(std::vector<std::vector<net::InventoryEntry>>* complete, std::vector<std::string>* waiting);
/// <summary>host.cpp: each joined pilot's callsign and inventory (complete or still arriving).</summary>
bool host_lobby_pilots(std::vector<net::HostCore::LobbyPilotInventory>* out, const std::function<bool(uint32_t, uint32_t)>& want);
/// <summary>host.cpp, a hosted lobby, any thread (the menu thread's capture): the host's own edit of an aircraft's stores into the table the pilots'
/// statuses are answered from. False outside a hosted lobby.</summary>
bool host_loadout_local(const net::AircraftLoadout& m, net::LoadoutResult* result);
/// <summary>host.cpp, a hosted lobby, any thread: the table's edits numbered after `after`, the host's mission and the newest
/// number. False outside a hosted lobby.</summary>
bool host_loadouts(uint32_t after, std::vector<net::AircraftLoadout>* out, uint32_t* mission, uint32_t* seq);
/// <summary>world_sync.cpp, a joined lobby session, any thread: an edit of an aircraft's stores to the host; the edits the
/// host has sent that are numbered after `after`; the world tag; the seat the lobby gave this pilot (-1: none).</summary>
bool world_loadout_send(const net::AircraftLoadout& m);
bool world_loadouts(uint32_t after, std::vector<net::AircraftLoadout>* out, uint32_t* mission, uint32_t* seq);
int world_own_seat();
/// <summary>A joined pilot that cannot fly the armed mission, and why ("missing: ...; differs: ...").</summary>
struct HostPilotLack {
    std::string callsign, diff;
};
struct HostMissionReport {
    std::vector<HostPilotLack> lacks;
    std::vector<std::string> waiting;  // joined pilots whose inventory has not all arrived
    size_t pilots = 0;                 // joined pilots
};
/// <summary>world_sync.cpp, menu thread: the joined pilots whose complete inventories lack what the mission armed and
/// published as mission_id uses, and those not checked yet. False when no such mission is armed or no lobby is
/// hosted. Logs each result once per mission and pilot; compares again when an inventory or the mission changes.</summary>
bool host_mission_lacks(uint32_t mission_id, HostMissionReport* out);
uint8_t host_lobby_seat(int want_seat);
void host_lobby_info(const char* const lines[3]);
void host_lobby_launch(uint32_t launch_seq);
/// <summary>Menu thread: the host's difficulty for every roster (whether pilots use it, Simulation, the ten keys). No-op unless
/// hosting.</summary>
void host_lobby_difficulty(bool pilots_use, const uint8_t block[11]);
/// <summary>Hosting a lobby: the host has a briefing screen open (its roster row says so).</summary>
void host_lobby_briefing(bool briefing);
/// <summary>Game thread, at the flight's start: the hosting lobby's seat for the host among the mission's seats (seat
/// bytes; the book decides, so the host never flies a client's seat); -2 outside a hosted lobby, -1 if none is free.
/// </summary>
int host_lobby_seat_in(const std::vector<int>& seats);
/// <summary>Game thread, in flight: a lobby seat's aircraft is lost (destroyed or never built), or not.</summary>
void host_lobby_seat_dead(int seat, bool dead);
/// <summary>Game thread: the seats the hosting lobby's pilots hold (the host's too); empty outside a hosted lobby.</summary>
std::vector<int> host_lobby_held_seats();
/// <summary>world_sync.cpp, a joined lobby session: this flight's seat could not be taken (the Welcome is refused).
/// world_take_seat_failure hands the status text to the lobby once.</summary>
bool world_seat_failed();
bool world_take_seat_failure(std::string* text);
/// <summary>client.cpp, game thread: leaves a welcomed session because our seat could not be taken (Bye 8, no retry
/// this flight).</summary>
void client_leave_seat_failed();
/// <summary>world_sync.cpp: a host session's mission is armed for the next flight (Set up mission was Accepted).</summary>
bool world_host_armed();
/// <summary>world_sync.cpp, a host session: the theatre of the mission it has armed or shares (empty: none yet).</summary>
std::string world_host_mission_theatre();
/// <summary>world_sync.cpp, menu thread: the shared mission's start time of day in seconds (host: the armed mission; client: the
/// fetched one), or -1 when this PC does not know it.</summary>
int world_mission_clock();
/// <summary>content_hash.cpp: the build check (the exe's build and the mod's protocol) host and clients compare.
/// </summary>
uint32_t content_hash();
/// <summary>mission_content.cpp: what a mission file uses, each entry hashed from this PC's files (host). Menu thread.
/// </summary>
struct ContentEntry;
struct SharedTypes;
/// <summary>shared: the set a filtered mission was generated with (its ground pool entry covers those types only).
/// </summary>
std::vector<ContentEntry> mission_content(const std::vector<uint8_t>& msn, const SharedTypes* shared);
/// <summary>mission_content.cpp: the host's list (sidecar content lines) checked against this PC: "missing: ...;
/// differs: ..." or empty when all match. Menu thread.</summary>
std::string mission_content_check(const std::string& sidecar_text);
/// <summary>world_sync.cpp: the content check of the host's mission (client).</summary>
enum class ContentCheck { Pending, Passed, Lacks, Failed };
/// <summary>world_sync.cpp: where the check of this mission stands (the fetched mission is taken and checked here
/// when it has arrived). *text: what this PC lacks (Lacks) or why it could not check (Failed; it asks again).</summary>
ContentCheck world_lobby_content(uint32_t mission_id, std::string* text);
/// <summary>world_sync.cpp: the seat byte this PC's player flies (the host's lobby seat; -1: stock).</summary>
void world_set_own_seat(int seat);
/// <summary>world_sync.cpp, a joined lobby session: the latest roster (and round trip), Ready, a seat wish.</summary>
/// <summary>world_sync.cpp: this PC's content hash for the joined lobby session (0: none).</summary>
uint32_t world_lobby_hash();
bool world_lobby_roster(net::LobbyRosterMsg* out, uint32_t* rtt_ms, uint64_t* age_ms = nullptr);
void world_lobby_ready(bool ready, uint32_t mission_id);
/// <summary>world_sync.cpp, a joined lobby session: a briefing screen is open (Ready is kept; the host's roster says so).</summary>
void world_lobby_briefing(bool briefing);
void world_lobby_want_seat(int seat);
bool world_lobby_wish_answer(int* seat, uint8_t* result);
/// <summary>world_sync.cpp, a joined lobby session, menu thread: takes the fetched mission (0 ok, 1 none yet, 2 its
/// theatre is not installed, 3 not usable) and its theatre; then loads it into the running Single Mission with its
/// seed and forced options, as an Accept would (true when armed for the flight).</summary>
int world_lobby_fetched(std::string* theatre);
bool world_lobby_load();
/// <summary>world_sync.cpp, the lobby's menu thread: the friendly flights (with their facts) of the shared mission
/// mission_id, from this host's published mission or the joined client's fetched file. False when this PC does not hold
/// that mission (yet): the roster then lists flights it cannot name.</summary>
bool world_lobby_flights(uint32_t mission_id, std::vector<net::SeatFlight>* out);
void host_session_stop();
/// <summary>host.cpp: after host_session_stop, deletes the objects kept for the next session (core, peers, stream writer, avatar slots). Nothing while a session runs. The end of multiplayer (mp_end); never the loader lock.</summary>
void host_free_objects();
/// <summary>host.cpp: the bound port once the network thread runs (false before); failed: it could not bind.</summary>
bool host_session_port(uint16_t* port, bool* failed);
/// <summary>client.cpp, menus only: starts or stops client mode for a lobby session (it connects when a flight starts).</summary>
bool client_session_start(const char* host, uint16_t port, const char* callsign, const std::string& password,
                          const char** why);
/// <summary>client.cpp: the configured client's session password (for the mission fetch).</summary>
bool client_auth(net::AuthClient* out);
void client_session_stop();
/// <summary>client.cpp: after client_session_stop, deletes the objects kept for the next session (core, stream writer, remote slots, world packet buffer). Nothing while a session runs. The end of multiplayer (mp_end).</summary>
void client_free_objects();
/// <summary>world_sync.cpp, menus only: the shared world for a lobby session (host: save and serve each Accept;
/// client: fetch the host's mission and fly it). dir holds the world files unless the probe is on.</summary>
bool world_session_begin(bool host, const std::wstring& dir, const char* callsign = nullptr, uint32_t content_hash = 0);
void world_session_end();
/// <summary>world_sync.cpp: deletes the host and client stream states that were kept for the next session. Game thread, after world_session_end; the end of multiplayer (mp_end).</summary>
void world_free_streams();

/// <summary>
/// Host mode: the mission package (net/world_proto.h) to serve to clients that ask for it (T5). Any thread; kept
/// until replaced, and handed to the network core once it runs. No-op without a host session.
/// </summary>
/// flight, members and host_member describe the host's own flight, for the seat rule (net/world_proto.h assign_seat);
/// flights are the mission's friendly flights, the lobby's seats.
void host_publish_mission(const uint8_t* packed, size_t n, uint32_t id, uint32_t raw, int flight, int members,
                          int host_member, const std::vector<net::SeatFlight>& flights);
/// <summary>Sends one world message to every welcomed client (reliable: WorldEvents). True if any took a reliable
/// one; an unreliable one only if every client took it.</summary>
using WorldSendFn = bool (*)(const uint8_t* data, size_t len, bool reliable);
/// <summary>True once this host serves a mission (T5): it then streams its world to its clients (T6).</summary>
bool world_host_streaming();
/// <summary>
/// Host, game thread, the player's step, with clients: sends the moving mission objects' states (10/2/1 Hz by distance to
/// the nearest of players[0..n_players)) and, once a second, the events (destroyed, awake, asleep, damage). T6.
/// </summary>
/// <summary>Sends one world message to one client slot (reliable: on the events queue).</summary>
using WorldSendToFn = bool (*)(int slot, const uint8_t* data, size_t len, bool reliable);
/// <summary>send_to carries a joiner's catch-up (every object's state once, a few messages a tick).</summary>
void world_host_tick(double now, const double (*players)[3], int n_players, WorldSendFn send, WorldSendToFn send_to);
/// <summary>
/// Host, game thread, right after a client's Welcome in a shared world: sends it the late-join snapshot (T8), a
/// WorldSnapshot head and the current events in WorldEvents messages. False if a part could not be queued.
/// </summary>
bool world_host_snapshot(int slot, uint32_t mission_id, WorldSendToFn send);
/// <summary>Client in a world join, game thread: applies one WorldStates or WorldEvents message to the remote copies.</summary>
void world_client_apply(const uint8_t* data, size_t len, double host_now);
/// <summary>world_sync.cpp: the client's session ended (the host is gone) while its flight runs: hands the world back, once. Game thread.</summary>
void world_client_session_lost(const char* why);
/// <summary>world_sync.cpp: once per game step on a joined client: retries a hand-back that failed.</summary>
void world_client_hand_back_tick();
/// <summary>
/// The aircraft in a seat (a seat byte: member of a flight), for a peer's avatar in a shared world (its seat, from
/// the host: the Welcome or PeerInfo). Null outside a shared world, for kNoSeat, or when that member does not exist.
/// </summary>
void* world_member_object(int seat);
/// <summary>Client in a world join: the tag its fetch and its Hello carry (the host's seat key); 0 when not joining.</summary>
uint32_t world_client_tag();
/// <summary>
/// Client, game thread, on a Welcome: false when it flies another mission than the host's (the caller leaves with
/// kByeWrongMission). Takes the host's seat numbers. True outside a world join.
/// </summary>
bool world_client_welcome(uint32_t mission_id, uint8_t seat, uint8_t host_seat);
/// <summary>Client, game thread: the session ended; the next Accept flies only a mission fetched again.</summary>
void world_client_session_end();
/// <summary>True if the host's or the client's Phase 4 code drives this aircraft as an avatar (game thread).</summary>
bool host_drives_object(const void* obj);
bool client_drives_object(const void* obj);
/// <summary>Sends one AvatarState of the local player's jet (to the host, or from the host to every client).</summary>
using AvatarSendFn = bool (*)(const uint8_t* data, size_t len);
/// <summary>
/// Game thread, the player's step, in a shared world: sends the player's radar mode and lock target (by stable key)
/// and its configuration bits when they change (T7).
/// </summary>
void world_avatar_tick(void* player, uint16_t own_peer, AvatarSendFn send);
/// <summary>Game thread: applies a peer's AvatarState to the aircraft that is its avatar here (config, radar, RWR,
/// throttle and engines).</summary>
void world_avatar_apply(const uint8_t* data, size_t len, void* avatar);
/// <summary>From the avatar's own step: writes that peer's last controls (throttle, engines) again, so an avatar taken
/// or retaken after the state came still shows them. Does nothing before the peer's first AvatarState this flight.</summary>
void world_avatar_refresh(int peer, void* avatar);
/// <summary>world_sync.cpp, game thread: our jet's animation inputs (axes, throttle, engines, guns, configuration and
/// look) for the JetFrame the sender builds on its send tick. False if they cannot be read (out is not written).</summary>
bool world_anim_sample(void* player, net::JetAnimMsg* out);
/// <summary>pilot_head.cpp: hooks the AircraftPilotClass head step in AircraftObject.dll (verified build) so a remote avatar's pilot head
/// follows world_head_target. Called with the tracker's other AircraftObject hooks.</summary>
bool pilot_head_install(HMODULE aircraft_dll);
void pilot_head_remove(HMODULE aircraft_dll);
/// <summary>world_sync.cpp, game thread: the look (head yaw, pitch, radians) of the player whose avatar is obj, if its
/// last JetFrame carried one under a second ago. False for any other aircraft: the game's own pilot behaviour stays.</summary>
bool world_head_target(const void* obj, float* yaw, float* pitch);
/// <summary>pilot_look.cpp, game thread: the player's own head yaw and pitch (radians, seat-relative, positive left), read
/// from the current view with no hook. `player` is our aircraft object. False in an external or snap view, with no flight, or
/// when the view manager is not the expected build; a missed read keeps the last good look for 250 ms.</summary>
bool pilot_look_read(void* player, float* yaw, float* pitch);
/// <summary>pilot_look.cpp, game thread, each step of a client session: with the developer probe on, logs the object that the
/// view shows when it changes. flight_compare.py reads the line.</summary>
void viewed_object_log_tick();
/// <summary>A received JetFrame's animation inputs onto that peer's avatar (kept for its refresh; with no avatar yet only
/// kept). Never applied to our own jet.</summary>
void world_frame_apply(const net::JetFrame& f, void* avatar);
/// <summary>The avatar is handed back: a retake gets its peer's whole radar again.</summary>
void world_avatar_radar_forget(const void* avatar);
/// <summary>A peer left: its next state is applied as new (the RWR hears its lock again).</summary>
void world_avatar_forget(int peer);
/// <summary>A session starts or ends: our own state is sent again in full, and every peer's applied as new.</summary>
void world_avatar_session_reset();
/// <summary>Client: the aircraft that shows peer id here (its Phase 4 avatar), or null.</summary>
void* client_avatar_object(int peer);

// ---- Phase 5: keys, damage and gun hits across PCs (game thread) ----
/// <summary>The mission key (slot and member, aircraft or ground) of an object id; false if it has none.</summary>
bool world_key_of_object(uint32_t id, uint8_t* kind, uint16_t* a, uint16_t* b);
/// <summary>The object a key names here (and its id), or null.</summary>
void* world_object_of_key(uint8_t kind, uint16_t a, uint16_t b, uint32_t* id);
/// <summary>The aircraft or ground object with this id here, or null.</summary>
void* world_object_of_id(uint32_t id);
/// <summary>No v11 stream key (world_key_of).</summary>
inline constexpr uint16_t kNoWorldKey = 0xffff;
/// <summary>
/// The v11 stream key of an object (its index in the key table this PC uses: the host's own, or on a client the host's
/// where its slot matches ours), or kNoWorldKey.
/// </summary>
uint16_t world_key_of(void* obj);
/// <summary>The object a v11 stream key names here, or null (also for a slot that differs from the host's).</summary>
void* world_obj_of(uint16_t key);
/// <summary>The local player's object id, or 0xffffffff.</summary>
uint32_t world_player_id();
/// <summary>An object's position, id and whether its damage level is below destroyed. SEH-guarded.</summary>
bool world_object_state(const void* obj, double pos[3], uint32_t* id, bool* alive);
/// <summary>An object's position and world velocity (none for a placed one). SEH-guarded.</summary>
bool world_object_motion(const void* obj, double pos[3], float vel[3]);
/// <summary>Calls the object's damage interface slot 4, 5 or 6 with the call's own arguments, after checking the slot
/// is a function we read. 0 done, 1 refused, 2 faulted.</summary>
int world_damage_call(void* obj, int slot, const uint32_t* args);
/// <summary>
/// From the damage hooks (hit_claims.cpp): a hit this PC must report on a remote copy becomes a claim to the host
/// (remote), and on the host a hit on a client's avatar goes to that client. True if taken (the call is dropped).
/// </summary>
bool hits_on_damage(void* obj, int slot, const uint32_t* args, bool remote);
/// <summary>Host: a client's claim (checked, then applied here or forwarded to the target's owner).</summary>
void hits_host_claim(int slot, const uint8_t* data, size_t len);
/// <summary>Client: a hit on our own jet from the host.</summary>
void hits_client_apply(const uint8_t* data, size_t len);
/// <summary>A session starts or ends: the claim rate limits and shot records start again.</summary>
void hits_session_reset();
/// <summary>Host: a client slot was released (its limits and shots start again); its guns trigger (AvatarState) and
/// its launches (WeaponLaunch, its own weapon id), which its claims must match.</summary>
void hits_forget(int slot);
void hits_note_guns(int slot, uint8_t guns);
void hits_note_launch(int slot, uint16_t weapon_id);
/// <summary>Host: the slot's guns trigger is on now or was just released, so a gun claim of it may be true.</summary>
bool hits_allow_gun(int slot);
/// <summary>A player's guided missile launch: on the host every one (slot: the client's, or -1 for our own), on a
/// client the received ones (-1).</summary>
void hits_note_missile(int slot, const net::WeaponLaunchMsg& m);
/// <summary>An AI guided missile whose live copy a joined pilot flies: on the host slot is that client's, on a client
/// -1.</summary>
void hits_note_ai_missile(int slot, const net::WeaponLaunchMsg& m);
/// <summary>This PC's id for a weapon type name (weapon_net.cpp), or -1.</summary>
int weapon_id_by_name(const char* name);
/// <summary>Host (host.cpp): the client slot whose avatar obj is, or -1; that slot's avatar; a reliable or unreliable
/// world message for one client; and whether a shared-world session with clients is running.</summary>
int host_avatar_slot(const void* obj);
void* host_avatar_object(int slot);
bool host_world_send_to(int slot, const uint8_t* data, size_t len, bool reliable);
bool host_world_active();
/// <summary>Bases wake for every player's jet (base_wake.cpp). The hook is SingleMission's per-area update, which runs on
/// the game's worker threads; world_sync.cpp installs it on a host.</summary>
using AreaUpdate_t = void(__fastcall*)(void* area, void* edx, float dt, int moving);
extern AreaUpdate_t o_AreaUpdate;
void __fastcall h_AreaUpdate(void* area, void* edx, float dt, int moving);
/// <summary>Host, game thread, once a clock step: takes the positions of the active, not parked avatars.</summary>
void base_wake_tick();
/// <summary>The SingleMission.dll whose area update is hooked, for the detour.</summary>
void base_wake_module(HMODULE sm);
/// <summary>No jets, and no area woken yet.</summary>
void base_wake_reset();
/// <summary>The index of a target area in the mission's array, or -1. SEH-guarded.</summary>
int world_area_index(const void* msn, const void* area);
/// <summary>Client (client.cpp): a reliable world message for the host, and whether a shared-world session runs.</summary>
bool client_world_send(const uint8_t* data, size_t len, bool reliable = true);
bool client_world_active();
/// <summary>Host: a reliable world message for every client (true alone or if any queued it).</summary>
bool host_world_send_all(const uint8_t* data, size_t len, bool reliable = true);
/// <summary>Stores and consumables (stores_sync.cpp), game thread: the player's step sends its loadout (every 10 s
/// and on change) and consumables (every 2 s); a peer's message goes onto the avatar that shows that peer.</summary>
void stores_tick(void* player);
/// <summary>A peer became ready (our Welcome, or a client joined us): our loadout, damage state and jet state go out
/// again at the next tick, whatever changed. Game thread.</summary>
void stores_resend();
void damage_resend();
void world_avatar_resend();
void stores_apply(const uint8_t* data, size_t len, void* avatar);
/// <summary>Seat takeover helpers: an aircraft's loaded stations as wire entries; the same entries rebuilt on a local
/// (not REMOTEOBJECT) jet through the game's rearm called directly; its internal and external fuel, read and set.</summary>
size_t stores_read_entries(void* obj, net::LoadoutEntry* out, size_t max);
void stores_apply_entries(void* obj, const net::LoadoutEntry* e, size_t n, const char* what);
bool stores_read_fuel(void* obj, float* internal, float* external);
void stores_set_fuel(void* obj, float internal, float external);
/// <summary>Fixed guns' rounds (system order, up to 4; *guns is the count read) and the jet's chaff and flare totals.</summary>
bool stores_read_rounds(void* obj, int16_t rounds[4], int* guns, int16_t* chaff, int16_t* flares);
/// <summary>Writes the first `guns` fixed guns' rounds.</summary>
void stores_set_rounds(void* obj, const int16_t* rounds, int guns);
/// <summary>Lowers the jet's chaff and flares to the targets across its dispensers (never raises; the due-counts are
/// untouched). True when either was lowered.</summary>
bool stores_set_countermeasures(void* obj, int chaff, int flares);
/// <summary>Seat takeover (seat_takeover.cpp): the host sends a client its seat aircraft's state after the Welcome;
/// the client's jet takes it over in place. world_player_object: our player's aircraft, or null.</summary>
bool seat_state_capture(int seat, void* obj, net::SeatStateMsg* out);
void seat_state_send(int slot, const net::SeatStateMsg& m);
void seat_state_apply(const uint8_t* data, size_t len, double host_now);
/// <summary>Client, game thread: the host answered our world offer (net::kHandover*), in either order with our seat's
/// state. Where the host's own world stands, that state is applied; otherwise our jet stays where it is.</summary>
void seat_state_offer_answered(uint8_t answer);
/// <summary>Client, game thread, per world message: retries a seat takeover our jet could not take yet.</summary>
void seat_state_retry();
void* world_player_object();
/// <summary>Client: writes the player's pose (position, velocity, angles; the matrix, heading copy and speed follow),
/// as the join move does.</summary>
void client_place_player(void* player, const double pos[3], const float vel[3], const float ang[3]);
/// <summary>Damage, death, ejection and countermeasures (damage_sync.cpp), game thread: the player's step sends its
/// jet's damage (polled 4 times a second, on change) and its chaff/flare releases; a peer's goes onto its avatar.</summary>
void damage_tick(void* player);
void damage_apply(const uint8_t* data, size_t len, void* avatar);
/// <summary>The damage hooks' detours (installed with the other AircraftObject hooks in world_sync.cpp).</summary>
void __fastcall h_aircraft_kill_event(void* obj);
void __fastcall h_incoming_missile(void* iface, void* edx, int missile, int stage);
extern void* g_o_aircraft_kill_event;
extern void* g_o_incoming_missile;
/// <summary>A joined client's world is remote (the T4 block is on); the aircraft REMOTEOBJECT mask (0 before).</summary>
/// <summary>The mission clock (handover task 1, mission_clock.cpp): the host sends it every 2 s; a client sets its own
/// through the mission's setter when it is off. world_*: MSN +0x10/+0x14, read, and set through MSN slot 19 (checked;
/// 0 done, 1 refused, 2 faulted).</summary>
void mission_clock_tick();
/// <summary>Client: ENet's smoothed round trip to the host in seconds (0 outside a session).</summary>
double client_rtt_s();
void mission_clock_apply(const uint8_t* data, size_t len, double host_now);
bool world_mission_clock(float* t10, float* t14);
int world_set_mission_clock(float t10, float t14);
/// <summary>The ground-contact step's detour (remote_ground.cpp, handover task 2).</summary>
void __fastcall h_ground_contact(void* obj);
extern void* g_o_ground_contact;
/// <summary>Authority handover (handover.cpp, task 4): the step callback;
/// the client's offer when the host's session starts (if it loaded first); the host's handling of an offer; the
/// client's handling of the answer.</summary>
void handover_on_modules_loaded();
/// <summary>handover.cpp: sim_clear_callbacks() dropped the clock callback; the next handover_on_modules_loaded registers it again.</summary>
void handover_callbacks_cleared();
void handover_client_welcomed();
void handover_host_message(int slot, const uint8_t* data, size_t len, double rtt_s);
void handover_client_message(const uint8_t* data, size_t len);
/// <summary>We ran the world in this flight and offered it (no seat takeover then); the client's session ended (the
/// unsent offer is dropped); the host's client slot was released (its offer is dropped).</summary>
bool handover_we_owned_world();
void handover_session_end();
void handover_host_forget(int slot);
/// <summary>world_sync.cpp: destroys an aircraft or ground object through its own slot 29 (checked; no kill entry).
/// 0 done, 1 refused, 2 faulted.</summary>
int world_destroy_object(void* obj);
/// <summary>Logs a kill as the game does (the object's class kill event: aircraft slot 30 and its ground, vehicle and
/// ship equivalents; slot-checked), with killer and weapon written first (+0x318/+0x31c). On the host the hooks keep
/// it, so it lands on the host's single record. 0 done, 1 refused, 2 faulted.</summary>
int world_log_kill(void* obj, uint32_t killer, uint32_t weapon);
/// <summary>world_sync.cpp: a joined client's mark pass waits (it loaded first and runs the world); run it now; mark
/// or hand back the whole world (fix-ups included; players' avatars stay remote; the count, -1 on failure); every
/// live slot member but the player and the avatars; the flights (aircraft slots) and a flight's waypoint, read or set.</summary>
bool world_remote_deferred();
void world_remote_now();
int world_set_remote_all(bool remote);
void world_for_each_object(void (*cb)(uint8_t kind, uint16_t a, uint16_t b, void* obj, void* ctx), void* ctx);
/// <summary>The same for the live objects of the active bases (kind Placed: area and structure index).</summary>
void world_for_each_base_object(void (*cb)(uint8_t kind, uint16_t a, uint16_t b, void* obj, void* ctx), void* ctx);
/// <summary>The awake and asleep flag bits of aircraft [0] and of ground objects [1], read once per pass.</summary>
struct WorldAwake {
    uint32_t awake[2], asleep[2];
};
bool world_read_awake(WorldAwake* out);
bool world_object_awake(const WorldAwake& w, const void* obj, bool aircraft);
/// <summary>radar_lock.cpp, game thread, host: before a launch that needs it, this radar's state goes out if it
/// changed.</summary>
void radar_states_before_launch(const net::ObjKey& radar);
/// <summary>radar_lock.cpp, host, once per simulation step: the radars that changed, to every client.</summary>
void radar_states_host_tick(double now);
/// <summary>radar_lock.cpp, host: the full list, for a joiner.</summary>
void radar_states_send_to(int slot);
/// <summary>radar_lock.cpp, a joined PC: a RadarStates message from the host.</summary>
void radar_states_apply(const uint8_t* data, size_t len);
/// <summary>radar_lock.cpp, a joined PC: the held states are set again, once a second.</summary>
void radar_states_client_tick(double now);
/// <summary>radar_lock.cpp, a joined PC whose world is its own again: every AI radar off, once.</summary>
void radar_states_hand_back();
/// <summary>radar_lock.cpp: forgets everything, writing to no radar (each mission start and session end).</summary>
void radar_states_reset();
/// <summary>gun_fire.cpp, game thread, host, once per simulation step: the AI guns that started or stopped, to every
/// client.</summary>
void gun_states_host_tick(double now);
/// <summary>gun_fire.cpp, host: the full list, for a joiner.</summary>
void gun_states_send_to(int slot);
/// <summary>gun_fire.cpp, a joined PC: a GunStates message from the host.</summary>
void gun_states_apply(const uint8_t* data, size_t len);
/// <summary>gun_fire.cpp, a joined PC, every simulation step: the triggers of the copies are set.</summary>
void gun_states_client_tick(double now);
/// <summary>gun_fire.cpp, a joined PC whose world is about to be its own again: every trigger we set, off.</summary>
void gun_states_hand_back();
/// <summary>gun_fire.cpp: logs the counts and forgets everything, writing to no object.</summary>
void gun_states_reset();
/// <summary>gun_fire.cpp, host: the places of the joined pilots' jets (room for net::kMaxClients); returns how many.
/// </summary>
size_t host_pilot_places(double (*out)[3]);
/// <summary>flak.cpp, a host, any thread: an explosion record the game queues; a flak burst is noted for the next tick.
/// </summary>
void flak_note(const void* rec);
/// <summary>flak.cpp, game thread, host, once per simulation step: the noted bursts, to every client.</summary>
void flak_host_tick(double now);
/// <summary>flak.cpp, a joined PC: a FlakBursts message from the host, read at host time host_now.</summary>
void flak_apply(const uint8_t* data, size_t len, double host_now);
/// <summary>flak.cpp, a joined PC, every simulation step: the effect and sound of the bursts that are due.</summary>
void flak_client_tick(double now);
/// <summary>flak.cpp, a joined PC: the waiting bursts are not played.</summary>
void flak_hand_back();
/// <summary>flak.cpp: logs the counts and forgets everything.</summary>
void flak_reset();
/// <summary>gun_fire.cpp: WorldManager's explosion queue (+0x25a0, thiscall, one record). On a joined PC the explosions
/// that the guns of copies queue are dropped; on a host the flak bursts are noted. world_sync.cpp makes the hook.
/// </summary>
using QueueBlast_t = void(__fastcall*)(void* wld, void* edx, void* rec);
extern QueueBlast_t o_QueueBlast;
void __fastcall h_QueueBlast(void* wld, void* edx, void* rec);
/// <summary>The end of a guided missile (missile_end.cpp), game thread. install and remove go with the weapon hooks,
/// after their build check.</summary>
void missile_end_install(HMODULE missile_object);
void missile_end_remove(HMODULE missile_object);
/// <summary>A new session or flight: nothing held belongs to it.</summary>
void missile_end_reset();
/// <summary>A launch's missile here is the real one or a copy (net::launch_side); id is its WeaponLaunch's as
/// every PC has it.</summary>
void missile_end_note(net::MissileSide side, void* missile, net::LaunchId id, const net::ObjKey& launch_target);
/// <summary>The host: the peer that flies a launch's real missile.</summary>
void missile_end_note_flyer(net::LaunchId id, uint16_t flyer);
/// <summary>The host: a client's MissileEnd. True: taken and shown here, so it goes on to the other clients.</summary>
bool missile_end_host_take(const uint8_t* data, size_t len, int slot);
void missile_end_client_apply(const uint8_t* data, size_t len);
/// <summary>The host: a client's MissilePath. The states of missiles that client flies move the copies here and go on to
/// the other clients with the next tick.</summary>
void missile_path_host_take(const uint8_t* data, size_t len, int slot);
void missile_path_client_apply(const uint8_t* data, size_t len);
/// <summary>A pilot left: the next one in the slot restarts its launch numbers.</summary>
void missile_end_peer_left(int peer);
/// <summary>A missile object is being destroyed.</summary>
void missile_end_destroyed(const void* missile);
/// <summary>Once per simulation step: reads the flown missiles again, sends their path, and gives up copies held too
/// long.</summary>
void missile_end_tick(double now);
/// <summary>A hit on a CruiseMissileObject, the aircraft-like object that stands for a cruise missile in flight. True: it
/// stands for a copy, so the hit must do nothing here.</summary>
bool missile_end_ignores_hit(const void* cruise_object);
/// <summary>The other PCs are gone: the copies that wait for their end go, the others fly and end by themselves
/// again.</summary>
void missile_end_session_over();
/// <summary>client.cpp: our own peer number in this session.</summary>
uint16_t client_peer_id();
/// <summary>radar_missiles.cpp, game thread: a live missile here (a player's, or the AI's at our jet) that needs its
/// shooter's radar (guidance types 11 and 12); weapon names it in the log.</summary>
void radar_missile_note(void* missile, const char* weapon);
/// <summary>radar_missiles.cpp, once per simulation step: reads them again, forgets the ended ones and logs.</summary>
void radar_missiles_tick(double now);
/// <summary>radar_missiles.cpp: true if a live missile shot by this object is on the object with id target.</summary>
bool radar_missile_guides(const void* shooter, uint32_t target);
/// <summary>radar_lock.cpp: the mode (0..4) and target id (0xffffffff none) of an aircraft's or ground object's radar.
/// False if not readable.</summary>
bool world_radar_state(const void* obj, int* mode, uint32_t* target);
/// <summary>world_sync.cpp: the placed structure and scenery records with damage above 0 (area, record index, 1..100),
/// and raising one's damage the way the world stream's WorldEvents write it (the record's damage word; 1 raised, 0
/// already as high, -1 not found).</summary>
void world_for_each_placed_damage(void (*cb)(uint16_t area, uint16_t index, int damage, void* ctx), void* ctx);
int world_raise_placed_damage(uint16_t area, uint16_t index, int damage);
int world_flight_count();
bool world_flight_waypoint(int slot, int* wp, bool set, int value);
int world_slot_count();
int world_first_ground_slot();
/// <summary>A ground group's or ship group's route index (its formation's route +0x18). With `set`, moves it forward
/// only (not past a finished route), through the route's own setter, and returns true if it did; `*index` is the index
/// before. `flags` (bit 0 released, bit 1 finished) is read, never written. Game thread.</summary>
bool world_ground_route(int slot, int* index, bool set, int value, int* flags = nullptr);
bool world_remote_on();
uint32_t world_remote_mask();
uint32_t world_remote_mask_ground();
/// <summary>The peer's jet was destroyed in its current life (no aircraft is taken for it until a new one).</summary>
bool damage_peer_dead(int peer);
template <int K>
void __fastcall h_ground_kill_event(void* obj);
extern void* g_o_ground_kill_event[3];
/// <summary>The host's game time: the game time on the host, the client's estimate of it on a client.</summary>
double net_host_now();
double client_host_now();
/// <summary>Weapon launches (weapon_net.cpp): the weapon id's seeker (GuidanceType != 0); a released weapon (from
/// the weapon tracker's Release hook, in flight only); a peer's launch to replay here (host_now in host time).</summary>
bool weapon_guided(uint32_t weapon_id);
void weapons_on_release(void* missile);
/// <summary>The weapon id's GuidanceType in this PC's data; 0 = none.</summary>
int weapon_guidance_type(uint32_t weapon_id);
/// <summary>This PC's data gives the weapon bomblets (warhead_dispenses).</summary>
bool weapon_dispenses(uint32_t weapon_id);
/// <summary>The blast of a client's live copy on the host (missile_blast.cpp). install and remove go with the weapon
/// tracker's hooks on MissileObject.dll, after its build check.</summary>
void missile_blast_install(HMODULE missile_object);
void missile_blast_remove(HMODULE missile_object);
/// <summary>A live copy was spawned (track; kept only if blast_as_own), or a missile has exploded or is being
/// destroyed (forget).</summary>
void missile_blast_track(const void* missile, net::LaunchRole role, bool guided, int data_type, int guidance_type,
                         int weapon_effectiveness);
void missile_blast_forget(const void* missile);
/// <summary>From the damage hooks: the radius squared (float bits) to pass on to obj's damage call.</summary>
uint32_t missile_blast_radius2(const void* obj, uint32_t shooter, uint32_t weapon, uint32_t radius2);
/// <summary>A joined pilot's laser weapon keeps its target (laser_target.cpp). install and remove go with the weapon
/// tracker's hooks on MissileObject.dll.</summary>
void laser_target_install(HMODULE missile_object);
void laser_target_remove(HMODULE missile_object);
/// <summary>Buildings (building_hits.cpp). The hooks are SingleMission's explosion damage and gun-round damage on
/// buildings (mission, then the call's arguments); world_sync.cpp installs them on a joined client, where the originals
/// run only while the world is local.</summary>
using BuildingBlast_t = void(__fastcall*)(void* msn, void* edx, uint32_t id, const double* pos, float energy,
                                          float radius2, uint32_t shooter, uint32_t weapon, uint32_t warhead);
using BuildingRound_t = void(__fastcall*)(void* msn, void* edx, uint32_t id, float energy, uint32_t shooter,
                                          uint32_t weapon);
extern BuildingBlast_t o_BuildingBlast;
extern BuildingRound_t o_BuildingRound;
void __fastcall h_BuildingBlast(void* msn, void* edx, uint32_t id, const double* pos, float energy, float radius2,
                                uint32_t shooter, uint32_t weapon, uint32_t warhead);
void __fastcall h_BuildingRound(void* msn, void* edx, uint32_t id, float energy, uint32_t shooter, uint32_t weapon);
/// <summary>Host, game thread: a client's BuildingHit (checked, then applied with the game's own call), and each of its
/// launches, which its claims must match.</summary>
void building_host_claim(int slot, const uint8_t* data, size_t len);
void building_note_launch(int slot, const net::WeaponLaunchMsg& m);
/// <summary>Host: what the slot's launches may still claim, or null.</summary>
net::LaunchBook* building_book(int slot);
/// <summary>A released client slot; a session start or end (both sides).</summary>
void building_forget(int slot);
void building_session_reset();
/// <summary>The joined pilots' debrief (kill_log.cpp). The hook is SingleMission's mission log on a host; world_sync.cpp
/// installs it. It can run on any thread.</summary>
using MissionLog_t = int(__fastcall*)(void* msn, void* edx, const int32_t* entry);
extern MissionLog_t o_MissionLog;
int __fastcall h_MissionLog(void* msn, void* edx, const int32_t* entry);
/// <summary>Host, game thread: sends the queued entries to the joined pilots.</summary>
void kill_log_host_tick();
/// <summary>Client, game thread: the host's entry, logged here with this PC's ids.</summary>
void kill_log_client_apply(const uint8_t* data, size_t len);
/// <summary>Client, game thread: the world we offer the host; what it reports dead is in our log already.</summary>
void kill_log_client_offered(const net::HandoverSnapshot& s);
/// <summary>A mission or a session starts: no earlier entry is sent or logged.</summary>
void kill_log_reset();
/// <summary>world_key_of_object, also for a base object that is gone.</summary>
bool world_key_of_dead(uint32_t id, uint8_t* kind, uint16_t* a, uint16_t* b);
/// <summary>The id a key has in this mission, whether or not the object still exists, or 0xffffffff. pos is written
/// where it is known.</summary>
uint32_t world_id_of_key(uint8_t kind, uint16_t a, uint16_t b, double pos[3]);
/// <summary>The mission has a structure at this place of this area; pos gets where it is.</summary>
bool world_has_structure(uint16_t area, uint16_t place, double pos[3]);
/// <summary>The id of a seat's aircraft in this mission, or 0xffffffff.</summary>
uint32_t world_seat_id(int seat);
/// <summary>Host (host.cpp): a client holds this slot; and the id of the aircraft it flies, or 0xffffffff.</summary>
bool host_client_active(int slot);
uint32_t host_client_jet_id(int slot);
/// <summary>Our own guided missiles (missile_blast.cpp), so a blast on a building can name its launch: noted at the
/// release (decides: launch_pilot_decides); own_launch gives the launch whose explosion was at exactly pos, or else the
/// dispenser whose bomblet that was, or 0 if there is none or another PC decides it.</summary>
void missile_blast_note_own(const void* missile, uint16_t seq, bool decides);
uint16_t missile_blast_own_launch(uint32_t weapon, const double pos[3]);
void missile_blast_own_reset();
/// <summary>decision: on the host, weapons_decide_launch's for this launch; a client has none.</summary>
void weapons_apply_launch(const uint8_t* data, size_t len, double host_now, const net::LaunchDecision& decision = {});
/// <summary>Host: logs the counts of the AI's launches, if there were any, and starts them again.</summary>
void weapons_ai_launches_reset();
/// <summary>The host, on a client's launch before it replays or relays it: with "Pilots use my difficulty" the Weapon
/// Effectiveness in effect here replaces the client's (net::stamp_host_effectiveness).</summary>
void weapons_stamp_host_launch(net::WeaponLaunchMsg& m);
/// <summary>The host, once for each client's launch, before it replays or relays it: who flies the missile, and which
/// client does not get the launch.</summary>
net::LaunchDecision weapons_decide_launch(const net::WeaponLaunchMsg& m);
/// <summary>Releases queued launches, one per avatar once its last fire order is consumed. Once per sim step.</summary>
void weapons_launch_tick(double host_now);
/// <summary>The avatar has a fire order waiting or launches queued: its station counts are about to change.</summary>
bool weapons_launch_busy(const void* avatar);
/// <summary>The weapon type's name for an id here; the id whose name has this weapon_name_hash (-1 none); an
/// aircraft's remote interface event (slot 1, the game's own remote-aircraft protocol: 2 fire a station, 0x16
/// rearm, ...; network-recon §11): 0 done, 1 refused (not the interface we read), 2 faulted.</summary>
bool weapon_name_of(uint32_t id, char* out, size_t cap);
int weapon_id_by_hash(uint16_t hash);
int aircraft_remote_event(void* obj, int type, void* payload);
/// <summary>An avatar was given back: no native fire on it is awaited any more.</summary>
void weapons_forget_avatar(const void* avatar);
/// <summary>Client mode: the host address and port of the running client session; false when there is none.</summary>
bool client_connect_target(char* host, size_t cap, uint16_t* port);
/// <summary>True if the environment variable is set to a non-empty value (an empty one counts as unset).</summary>
inline bool env_set(const wchar_t* name) {
    wchar_t b[2];
    return GetEnvironmentVariableW(name, b, 2) > 0;
}
/// <summary>A network session is running: the host has clients, or the client is welcomed. Any thread.</summary>
inline bool net_session_active() { return host_has_clients() || client_welcomed(); }

}  // namespace LazyWorks::SF2Patch::hooks
