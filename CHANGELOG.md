# Changelog

All notable changes to the Lazy SF2 Patch, the runtime mods for Strike Fighters 2 (July 2013).
Newest first. Each release is tagged `vX.Y.Z`; its files are on the GitHub Releases page.

## Unreleased

- **Tacview recording now runs as an add-on the game loads itself.** The recorder moved out of `winmm.dll` into `LazySF2PatchTacview.dll`, which the installer puts in the game's `Core` folder. The mod sets the game's `[MotionExporter] ExporterDLL` setting in `Options.ini` to load it, and the game calls it at flight start, every frame and flight end. The recorder no longer patches game code. Recordings have the same content. If another tool already uses `ExporterDLL` (a motion-rig exporter, for example), the mod leaves it alone and Tacview recording stays off. The log then says `tacview: ExporterDLL is taken by <name>; recording is off`. Uninstall clears the setting if it names our DLL. The new DLL writes its own log, `lazysf2-tacview.log`, in the game folder. A manual install needs both files: `winmm.dll` in the game folder and `LazySF2PatchTacview.dll` in its `Core` folder. Without the second file the log says `tacview: Core\LazySF2PatchTacview.dll is missing; Tacview recording is off`.

## 1.2.5 (2026-12-13)

- **Aircraft Draw Range** in Options > Graphics (Stock or Extended, default Stock): Extended draws other aircraft out to 40 km at their true size. Stock stops at about 13 km. The row does not follow the Graphics Detail Level. A change applies from the next flight.
- **Smart Scaling** in Options > Gameplay (Off, On, or On, not up close, default Off): distant aircraft are drawn larger, so they are as easy to see as in real life. The size follows the Sanpat v2 curve, based on G. Serfoss (2003, DTIC ADA414893), and depends on the distance, the field of view and the screen width. The factor is at most 10. "Not up close" keeps true size inside 1 km. Only aircraft are scaled. Each player's own choice applies. The two options work best together. See the manual for the sources.

## 1.2.4 (2026-12-13)

- **Tacview recordings show 3D models for ground units, ships and placed targets** (SAM launchers, radars, AA guns, parked vehicles). Before, they were plain boxes. A table in the mod maps SF2 unit names to Tacview's own models. You can add or replace rows in `Objects\LazySF2PatchTacview.ini` in your SF2 mod folder. For units that the table does not list (mod units), the mod uses the unit's category and a stand-in model from the game. Placed vehicles are no longer recorded as buildings. Buildings are still boxes, because Tacview has no building models.

## 1.2.3 (2026-12-12)

- **Draw Range** in Options > Graphics (default Stock): Far and Max keep towns, trees and placed objects visible further. Far and Max show towns and trees out to where they would still be about a pixel tall: Far 1.5 pixels, Max 0.75 pixels. When you zoom in, they show more, up to about 60 km. Nearby tiles come first. After a fast turn, far tiles fill in over about a second. Stock is about 6 km and 12 km. Far and Max use up to 256 MB more memory. Buildings outside the view are no longer drawn in the far (background) pass. The row follows the Graphics Detail Level (Low and Normal Stock, High Far, Max Max) and is hidden with a preset level, as the other detail rows are. Pick Customize to show it and set it yourself. A change applies from the next flight. The row is at the bottom of the scrolling page. The setting is saved in `Options.ini`.
- **Options > Graphics scrolls** when its rows do not fit. It uses the game's own scroll bar. You can also use the mouse wheel and the keys Up, Down, PageUp, PageDown, Home and End. After you switch tabs, the page comes back at the top. The Draw Range row means the page always scrolls.

## 1.2.2 (2026-12-12)

- **Borderless: the game no longer freezes when a menu box such as the campaign save name stays open for a few seconds.** The game does not process window messages while such a box is open, so Windows marked the window as not responding and the click on the box was lost. The mod now processes the messages itself during those waits.

## 1.2.1 (2026-12-09)

- **Control bindings stay on their own device.** In stock SF2, a stick that is missing or plugged into another port changes the numbers of the others, and the bindings land on the wrong stick or are lost. Now the mod keeps one slot per device and always gives the game the same order. The first run takes the order from the `[DeviceName]` list of your control map. After that the order is kept in `%LOCALAPPDATA%\LazySF2Patch\devices.ini`. A device that is missing at start keeps its slot and its bindings, but it sends no input. Its axes count as unbound, so the keys for throttle and the other axes still work. A device that the mod knows works as soon as you plug it in, also during a flight. A device that the mod has never seen gets a slot at the next start. The mod does not change the control map. It does not repair a map that is already wrong. There is no setting. Uninstall leaves `devices.ini`.

## 1.2.0 (2026-12-08)

- **Head tracking: zoom on lean, set in a new window.** Options > Control has a new button, "Head Tracking...". In its window you set the narrowest, rest and widest view (Min, Default and Max FOV, in degrees on the screen), how fast the view follows (0 = at once, with no lag), and a dead zone. Leaning forward zooms in to Min FOV, leaning back zooms out to Max FOV. The stock limit that kept wide screens to 90 degrees is gone. The same window sets the Pilot Twist angle and lean. "Stock values" fills in the stock FOV values, speed and dead zone. It leaves the Pilot Twist fields as they are.
- **A manual with screenshots**, `MANUAL.md`, shows every setting the mod adds.
- **HUD symbols and the gunsight pipper now stay on the HUD glass in the cockpit view.** They show only where the glass is visible from the pilot's eye, so they no longer drift off the glass when the head moves, and canopy frames in front of the glass hide them. Nothing changes with the cockpit hidden or in outside views. Options > Gameplay has a new row, "HUD Clip" (on by default). If a cockpit's HUD node name does not match its model, the mod looks for the glass by name (a part called like "HUD glass"); a cockpit with no such part keeps the stock HUD.
- **Testers of the 1.2.0 alphas:** this release installs over a 1.2.0 alpha and has no multiplayer. The multiplayer test builds continue as 1.3.0 alphas.

## 1.1.6 (2026-12-02)

- **Borderless no longer freezes on the menu picture when a flight starts while OBS Game Capture or a similar overlay is hooked into the game.** The game makes a new device at every screen change, and OBS kept the old one alive, so Windows refused the new flip-model swap chain; the mod now retires the old chain through OBS first.

## 1.1.5 (2026-12-02)

- **Borderless with anti-aliasing no longer shows a frozen picture in flight.** The game renders to a multisampled buffer that the mod resolves into the flip-model swap chain, so anti-aliasing works in Borderless.

## 1.1.4 (2026-12-02)

- **Borderless no longer hangs while creating or saving a campaign or mission.** The game's swap chain now uses the flip model in Borderless (with the system DXGI), so Present no longer waits for the desktop compositor to hand out the window's surface.

## 1.1.3 (2026-11-26)

### Tacview

- **Tacview: radar and weapon locks are recorded; Tacview draws lock lines.** When an aircraft (yours or the AI's) tracks or locks another aircraft with its radar, the recording names the target, and clears it when the lock is lost. A guided missile names the aircraft it is guiding to.
- **Tacview: better shapes for ground vehicles, buildings, fuel tanks and bridges.** Ground objects and structures now get more specific Tacview types (truck, jeep, tank, armored vehicle, anti-aircraft, infantry, ship classes, storage and fuel tanks), chosen from the game's category with the name's generic words as a hint. Bridges are written as buildings, because Tacview has no bridge type.

### Fixed

- Airfield names with accented letters (such as ü or ö) show correctly in Tacview.

### Developer tools (off unless enabled)

- **Lock probe hotkeys.** With the probe on: Ctrl+Shift+A places an AI aircraft (an enemy if there is one) 3 km in front of you, at your altitude, heading and speed; Ctrl+Shift+O makes your radar lock it through the avionics' own commands; Ctrl+Shift+I makes that aircraft's radar lock you. Each logs the radar state (`lock probe:` lines).

### Gameplay

- **The game can keep running in the background** (`Options.ini` `[OtherOptions] BackgroundMode`, set by hand, default 0). With **0** the game pauses when its window loses focus, as stock. With **1** it keeps running in any flight (single player included) and in the menus; the keyboard, mouse and joystick are let go until you come back. While the game is minimised, the mod limits it to its normal frame rate so it doesn't use a whole CPU core. With **2** sounds keep playing as well (the menu music still goes quiet in the background). Borderless only: in Fullscreen the game pauses as stock and the log says so once. The value is read when the game starts; a change applies after a restart.

## 1.1.2 (2026-11-26)

### Fixed

- **The installer finds more Strike Fighters 2 installs, and lets you choose the game folder when it can't.** It now also looks in the 64-bit registry, the UAC VirtualStore, Windows' list of installed programs and a folder you chose before. If none works, Start menu > Lazy SF2 Patch lets you pick the folder.

## 1.1.1 (2026-11-26)

### Fixed

- **Rockets show as rockets in Tacview recordings, not as missiles.** Unguided rockets are now written with the Tacview rocket type. Bombs (including laser and TV guided ones) stay bombs, and missiles stay missiles.

### Releases

- **The Tacview add-on is published on its own.** Each release now also has `Lazy-SF2-Patch-<version>-Tacview-AddOn.zip`, for players who install `winmm.dll` by hand. Extract it into `%APPDATA%\Tacview\AddOns\`.

### Developer tools (off unless enabled)

- **Tacview destroy test hotkey.** With the probe on, Ctrl+Shift+X during a recorded single mission destroys the nearest building the recording tracks (its damage is set to 100), so the building's destruction can be checked in Tacview without flying a strike. The recording's end line now also counts all Destroyed events.

## 1.1.0 (2026-11-26)

### Tacview

- **Buildings and bridges in recordings, with their destruction.** Recordings now show the placed buildings and bridges (hangars, bunkers, factories, town buildings) of the target areas the mission uses, as static objects on the ground. Those the game already shows as live objects (guns, SAM sites, radars, mission targets) are not doubled. In single missions only the buildings the game actually draws are recorded, and a building that is destroyed gets Tacview's destroyed event and an explosion.
- **Sharper ground texture.** The theatre's full ground texture is now twice as sharp: 8000 x 8000 pixels (about 125 m a pixel) for GermanyCE instead of 4000 x 4000. An existing smaller texture is replaced once, on the first recorded flight in that theatre; if that fails, the old texture is kept. The file is about four times larger and takes a few seconds longer to make, in the background. The image is built in strips, so it needs less memory than before.
- **The add-on is turned on by the installer.** Tacview turns new add-ons off, so the Lazy SF2 Patch add-on did not run until you enabled it. If Tacview is installed, the installer now puts the add-on in place and turns it on once (close Tacview before installing). If you then turn it off in Tacview, it stays off, also after an upgrade. If Tacview's Add-ons menu shows **Lazy SF2 Patch** off, turn it on there. The add-on's theatre-switch setting from before the rename is kept. Uninstalling removes the add-on file; Tacview's switch for it stays.

### Cockpit

- **Pilot Twist** (Options › Controls, default Off): in the cockpit, looking far to the side or behind (hat or head tracker) turns the view up to 30 degrees further, as if you twist in the seat, and leans you 4 cm toward that side (and 2 cm up). Both amounts can be changed by hand in `Options.ini` (`[ControlOptions] PilotTwistAngle`, 0–45 degrees, and `PilotTwistLean`, 0–6 cm); a menu for them is planned.

### Developer tools (off unless enabled)

- **Automatic probe snapshot.** With the probe on, a world snapshot is taken 10 s into each flight (`snapNNN_auto*` in the probe folder: aircraft dumps, the object table and the theatre). The newest 5 flights are kept. It copies up to 32 aircraft and lists up to 2000 objects in one frame, so it may hitch for a frame.
- **Probe hotkeys for the Phase 4 recon.** Ctrl+Shift+J moves the player's own jet 1 km ahead and turns it 90 degrees right; Ctrl+Shift+K moves it 1 km ahead only. Either then logs the jet's state once a second for 5 s. The probe also logs once per flight whether the player's aircraft steps before or after the other aircraft in a frame.

## 1.0.0 (2026-11-25)

First public release.

### Display and mouse

- **Display Mode** (Options › Graphics): Fullscreen or Borderless. A change applies live when you leave Options.
- **Screen** (Options › Graphics): the monitor the game runs on.
- **Borderless** keeps the game out of exclusive fullscreen and off "always on top", turns off Alt+Enter, and lets the Windows key work.
- **Mouse Pointer** (Options › Controls): "Match Windows cursor" puts the game's pointer exactly on the Windows cursor, so it no longer drifts, including over remote-control tools such as RustDesk. In Fullscreen the cursor stays on the game screen while the game is active.
- **Fixes for stock game problems:** Alt-Tab back into exclusive Fullscreen works; a lost graphics device and display scaling other than 100% are handled; the Display Mode hint text shows in full.

### Tacview

- **Tacview Recording** (Options › Gameplay, default Off) records every flight, single-player included, to `Saved Games\ThirdWire\StrikeFighters2\Tacview\SF2 <date>.zip.acmi`, which Tacview opens directly. A recording holds:
  - aircraft at 10 Hz, with type names so Tacview shows 3D models;
  - missiles, bombs and rockets at 20 Hz, each linked to the aircraft that fired it;
  - ground objects (buildings, sites, AAA and SAM) at 1 Hz, and ground vehicles and ships at 5 Hz, with their type names;
  - flares and chaff at 10 Hz, and tracer rounds at 20 Hz (up to 128 at a time) linked to the shooter;
  - Destroyed events and explosions;
  - the theatre's airfields as named aerodrome markers.

  Recordings are compact: each line holds only the values that changed, and the finished file is zipped (one measured 19.6 MB recording came to about 1.4 MB). While a flight runs the file is a plain `.acmi`; if the game exits before packing finishes, it stays a plain `.acmi` that Tacview opens just the same. A recording is capped at 512 MB.
- **Tacview terrain.** The first recorded flight in each theatre exports that theatre for Tacview: its heightmap, a ground texture built from the theatre's own tiles, and a sharp patch of real ground tiles around each airfield's runways. A theatre whose ini gives a geographic position is placed there (GermanyCE sits over central Germany); the others sit on open Atlantic. The files go to `%APPDATA%\Tacview\Data\Terrain\` and are made once per theatre; delete them to have them made again.
- **Tacview add-on.** The patch writes a small add-on to `%APPDATA%\Tacview\AddOns\LazySF2Patch\`. Enable "Lazy SF2 Patch" in Tacview's Add-ons menu (Tacview 1.9.5 or newer) and it shows only the ground of the recording's theatre, hiding the others. Its "Lazy SF2 Patch: theatre switch" option turns this off.

### Install

- **MSI installer** with a welcome page, the licence and third-party notices, and a finish page. It copies one DLL into the game folder; uninstalling from Installed apps returns the folder to stock. The game's own files are never changed.
- **Works with DXVK**, which is never bundled.
- **Verifiable downloads:** every release file is built by GitHub Actions from the tagged commit, with signed build provenance (`gh attestation verify <file> --repo LazyWorksZA/lazy-sf2-patch`) and SHA-256 hashes in the release notes.

### Developer tools (off unless enabled)

- **Network groundwork** for multiplayer: a sim-step hook, a flight recorder with replay, host mode, a synthetic client (`lazysf2-bot`), host stream recording (`.lzst`, see `docs/stream-format.md`) and an ACMI converter (`lazysf2-acmi`).
- **Unattended test driver** `tools/test/sf2drive.ps1`: starts the game, flies a single mission, takes screenshots.
- **Reverse-engineering tools:** Ghidra scripts, a `.cat` archive lister and extractor, PE inventory, and Process Monitor helpers.
