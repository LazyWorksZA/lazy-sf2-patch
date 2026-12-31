# Lazy SF2 Patch

These are quality-of-life mods for **Strike Fighters 2**, the merged install with the final July 2013 patch.

- **Display Mode and Screen** in the game's own **Options → Graphics**: Borderless or stock exclusive Fullscreen, on the monitor of your choice.
- **Mouse Pointer** in **Options → Controls**. The game normally builds its own pointer from raw mouse movement, so it never quite lines up with Windows' pointer and feels off (and wanders over remote desktop). "Match Windows cursor", the default, puts the game's pointer exactly on Windows' pointer.
- **Tacview Recording** in **Options → Gameplay** (default Off). Every flight, single-player included, is recorded to a compact Tacview file (`.zip.acmi`, which Tacview opens directly): aircraft, weapons, ground units, ships, flares, chaff, tracers and explosions. Buildings and bridges are recorded too, with their destruction. Each theatre's terrain, ground texture and airfields are exported for Tacview, and a small Tacview add-on, which the installer turns on, shows the right theatre for each recording (if Tacview's Add-ons menu shows **Lazy SF2 Patch** off, turn it on there). Recording runs as a game-loaded add-on, `Core\LazySF2PatchTacview.dll`: the mod sets the game's `ExporterDLL` setting to load it. If another tool already uses that setting, the mod leaves it and recording stays off (the log says so). See [`INSTALL.md`](INSTALL.md).
- **HUD Clip** in **Options → Gameplay** (default On): in the cockpit view, HUD symbols and the gunsight pipper stay on the HUD glass when your head moves, and canopy frames in front of the glass hide them.
- **Head Tracking…** in **Options → Controls** opens a window for the cockpit view: zoom when you lean in or back (narrowest, rest and widest field of view, how fast the view follows, a dead zone), without the stock 90-degree limit on wide screens. The same window sets **Pilot Twist** (default Off): looking far to the side or behind turns the view a little further and leans you toward that side.
- **Draw Range** in **Options → Graphics** (Stock, Far, Max): towns, trees and placed objects stay visible further.
- **Aircraft Draw Range** in **Options → Graphics** (default Stock): Extended draws other aircraft out to 40 km, at their true size.
- **Smart Scaling** in **Options → Gameplay** (default Off): distant aircraft are drawn larger, so they are as easy to see as in real life. It follows the Sanpat v2 curve, based on Serfoss (2003); see [`MANUAL.md`](MANUAL.md) for the sources.
- **Control bindings stay on their own device** (always on): a stick or HOTAS that is missing at start-up, or plugged into another port, no longer moves your bindings to the wrong device. A known device works as soon as you plug it in, also during a flight.
- **Fixes:** Alt-Tab back into Fullscreen works again (a stock bug), display scaling other than 100% no longer breaks the picture, the Windows key works in Borderless, and lock/unlock recovers. Control bindings also stay on their own device when a stick is missing or plugged in later. Borderless also works with anti-aliasing and with OBS Game Capture, and does not hang while a campaign or mission is created or saved.
- **Background mode** (Borderless only, set by hand in `Options.ini`, `[OtherOptions] BackgroundMode`): `1` keeps the game running when its window loses focus, `2` also keeps the sound. `0`, the default, pauses as stock.
- **Installer:** a normal MSI wizard (license and third-party notices included) that copies the mod (`winmm.dll` into the game folder, `LazySF2PatchTacview.dll` and the multiplayer DLL `LazySF2PatchNet.dll` into its `Core` folder, and the lobby screens `LazySF2PatchLobby.cat` into its `Menu` folder) and turns on the Tacview add-on. It adds one Start-menu entry, **Lazy SF2 Patch**, to choose the game folder if the installer did not find it. Uninstall it from *Installed apps*.
- **Coming: multiplayer.** Co-op single missions over the network, with a lobby, a shared briefing and seats in any friendly flight. It is in test as the 1.3.0 alphas (pre-releases on the [Releases](../../releases) page). See `docs/SF2 Network Layer — Claude Code Brief.md`.

> **Status:** 1.2.6 is the current release. Multiplayer is in alpha test (1.3.0 alphas); every pilot in a session needs the same alpha build.

This project is not affiliated with or endorsed by Third Wire Productions. It contains no ThirdWire code or game data, and you need your own copy of the game.

## How it works

The mod is `winmm.dll`, placed next to `StrikeFighters2.exe`, plus two DLLs in the game's `Core` folder that the game loads itself: the Tacview recorder `LazySF2PatchTacview.dll`, and the multiplayer DLL `LazySF2PatchNet.dll` (with the lobby screens in `Menu\LazySF2PatchLobby.cat`), which the game loads when you press Multiplayer.
- It forwards every `winmm` function to the real Windows DLL.
- It uses [MinHook](https://github.com/TsudaKageyu/minhook) to adjust the game at runtime. The game's files on disk are never changed.
- **Borderless.** SF2 already creates a monitor-sized popup window. It enters exclusive fullscreen only through DXGI (`SetFullscreenState`), and the mod suppresses that. It also removes the window's "always on top" flag and turns off Alt+Enter.
- **Matching the Windows cursor** ("Cursor" mode) makes DirectInput's mouse non-exclusive, and sets the game's pointer from the Windows cursor, scaled to the menu's 1024×768 space.
- **The Options rows** are added in memory as the game reads its menu files; no game files are shipped or changed.
- Everything hooks the DirectX objects the game actually loads, so it also works with DXVK.

The reverse-engineering notes are kept in a separate private repository.

## Quick start

**Players:** download `Lazy-SF2-Patch-<version>.msi` from the [Releases](../../releases) page and run it. The installer needs Windows 10 or later. For older versions there is a **manual install**, `Lazy-SF2-Patch-<version>-Manual.zip`; Windows 7 and 8 are best effort and untested, so please report whether it works. See [`INSTALL.md`](INSTALL.md), and [`MANUAL.md`](MANUAL.md) for the settings.

Every release file is built by GitHub Actions from the tagged commit, never on a developer's machine. To confirm that a download came from this repository's code:

```
gh attestation verify <downloaded file> --repo LazyWorksZA/lazy-sf2-patch
```

The release notes also list each file's SHA-256.

**Developers:** you need Windows, Visual Studio 2026 with **Desktop development with C++** (x86 toolset), and for the installer the .NET 10 SDK plus `vpk`.

```powershell
.\build.ps1                                       # x86 build: build\Release\winmm.dll
.\scripts\install.ps1                             # copy into the game folder (found from the registry)
.\scripts\uninstall.ps1                           # remove exactly the files the mod added
.\installer\build-installer.ps1 -Version 0.1.0 -Clean   # MSI + Setup.exe -> installer\Releases\
```

## Repository layout

| Path | Contents |
|---|---|
| `src/` | The mod: winmm proxy (`proxy/`), hooks (`hooks/`), the multiplayer DLL (`netdll/`, `net/`), the Tacview recorder (`exporter/`), config and logging |
| `installer/` | The headless Lazy SF2 Patch helper (C#, Velopack install/uninstall hooks), installer texts, and `build-installer.ps1` |
| `scripts/` | Install and uninstall for development, using a file manifest |
| `tools/` | The winmm proxy generator, the `.cat` unpacker, Ghidra scripts, Process Monitor helpers, and the unattended test driver |
| `tacview/` | The Lazy SF2 Patch Tacview add-on (Lua), built into the DLL |
| `docs/` | The briefs (borderless, network, quality of life) and the [host stream format](docs/stream-format.md) |
| `.github/` | CI (build and tests on every push) and the release workflow |

## Roadmap

**Done (v1.0)**

- Borderless brief: recon, borderless, the Display Mode and Screen options, mouse pointer, Alt-Tab, device lost, DPI, Windows key, DXVK check, MSI installer.
- Tacview Recording: aircraft, weapons, ground objects, ships, countermeasures, tracers and explosions; each theatre's terrain, ground texture and airfields; the Lazy SF2 Patch Tacview add-on.
- Releases built on GitHub Actions with build provenance.

**Done (v1.1)**

- Tacview: buildings and bridges in recordings, with destruction; a sharper (8000 × 8000) ground texture; rockets as rockets, radar and weapon lock lines, better shapes for ground objects, accented airfield names; the add-on turned on by the installer and offered as its own download; old pre-rename files cleaned up.
- Pilot Twist: the cockpit view twists further and leans a little when looking far to the side or behind.
- The game can keep running in the background (`BackgroundMode`).
- The installer finds more installs and lets you choose the game folder.
- Borderless: no hang when saving, anti-aliasing works, OBS Game Capture works.
- Developer tools: automatic probe world snapshot a few seconds into each flight.

**Done (v1.2)**

- HUD Clip: HUD symbols stay on the HUD glass in the cockpit view.
- Head Tracking window: zoom on lean, field-of-view limits, speed and dead zone, and the Pilot Twist settings.
- Device-aware bindings: controls stay bound to the right device when a HOTAS or stick is missing at start-up or plugged into another port.
- [`MANUAL.md`](MANUAL.md), with screenshots of every setting.
- Borderless: the game no longer freezes when a menu box (such as the campaign save name) stays open for a few seconds (1.2.2).
- Draw Range (Stock, Far, Max): towns, trees and placed objects stay visible further, with more of the theatre's buildings loaded around the view; the Graphics page scrolls to make room for it (1.2.3).
- Tacview: ground units, ships and placed targets show Tacview's own 3D models, with a table you can extend (1.2.4).
- Aircraft Draw Range and Smart Scaling: other aircraft drawn out to 40 km, and distant aircraft drawn larger (Sanpat v2); the Gameplay page scrolls too (1.2.5).
- Manual install: a zip with the mod's files on every release, for players who do not use the installer (1.2.6).

**Now: multiplayer** (the [network brief](docs/SF2%20Network%20Layer%20%E2%80%94%20Claude%20Code%20Brief.md))

Multiplayer comes in this order:

1. **Co-op single missions** (in alpha test as 1.3.0). Done: a shared mission world with weapons and damage; encrypted, password-protected sessions of up to 16 pilots; a lobby with seats in any friendly flight; a shared briefing where each flight lead edits the route; shared loadouts; the host's difficulty for every pilot. Next: two-PC testing, then the 1.3.0 release.
   Also planned for multiplayer: a ready countdown before launch (the host starts a deadline; a short countdown when everyone is Ready) and a bullseye reference point for each mission.
2. Co-op campaigns.
3. PvP dogfights.

**Quality of life** (the [QoL brief](docs/SF2%20Quality-of-Life%20Follow-up%20%E2%80%94%20Claude%20Code%20Brief.md); each item ships on its own)

1. Z-fighting and depth precision (investigating).
2. Per-mission start position, with end-of-runway starts.
3. Clickable cockpits (feasibility first).

Smaller items:

- Toe brakes: use rudder pedals' toe-brake axes for the wheel brakes (the game only has a toggle key), later with differential braking for steering on the ground.
- Ramp starts, using the airfields' parking spots.
- Esc in flight pauses first instead of ending the flight.
- Rebind controls while flying (needs our own in-flight pause screen, like the Esc item).
- Voice commands to wingmen through a FoxVox plugin.
- Tougher AI air combat: enemy pilots that are harder to out-turn and out-fly (needs recon on the AI skill settings and manoeuvre logic).
- Rear-view mirror performance: the mirror re-renders the whole world every frame; make it optional or update it less often.
- Tacview: sharp ground everywhere at low level. The add-on streams the game's own ground tiles at native resolution around the camera (prototype works: about 0.16 ms a tile, no extra load time).
- Tacview: draw whole aerodromes (taxiways, aprons and ramps), not just runways.
- Tacview: better models for buildings and units that Tacview has no model for, using models from the game (the units now use Tacview's own models).
- Mission templates from campaigns: generate single missions with a campaign's aircraft, units and theatre.
- Sortie length for generated missions: tip the generator toward longer or shorter sorties.
- Menus keep running in the background too (`BackgroundMode`), for multiplayer pilots waiting in the lobby.
- Font scaling: menu and HUD text follows the resolution and Windows display scaling.

**Developer tools**

- Render probe: fix its aircraft LOD/cull readings.

**Later**

- Auto-update, and Authenticode signing of the installer.
- Keep the game simulating in the background in exclusive Fullscreen during a network session (Phase 4 covers Borderless).
- A headless dedicated server (needs its own licensed install; revisit after Phase 6).
- Extension points for other mods: a way for other mods to add their own hooks alongside this one (plugin loading, a shared hook API).

## Contributing

Contributors, human or AI, should read [`AGENTS.md`](AGENTS.md) first. It lists the ground rules (EULA, no game files in the repo, never patch the exe), the toolchain and its quirks, and the workflow.

## License

[MIT](LICENSE), for this project's own code and documentation only. Third-party components we distribute (MinHook, ENet, Velopack) are listed with their licenses in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
