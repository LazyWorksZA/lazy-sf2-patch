---
name: live-test
description: Live-test a Lazy SF2 Patch build against the real Strike Fighters 2 install - build, install, drive the game, read lazysf2.log, check Tacview output and network host/client runs. Use when a change needs checking in the running game.
---

# Live test

Rules first (see AGENTS.md): test on the original install only, never a copy; never patch game files; keep captures and logs in the recon scratch folder, not the repo. Get the game install and scratch paths from local agent memory, or ask the owner.

## Before you start

1. **Refuse if the game is running** (`Get-Process StrikeFighters2`). It may be the owner's session. `sf2drive.ps1 start/run` also refuses without `-Force`; do not use `-Force` on a game you did not start.
2. **Synthetic input needs the owner's OK**, and never while the owner is using the machine. `sf2drive.ps1` and `tvshot.ps1` send keys, clicks and mouse-wheel to the desktop. Check for remote-desktop sessions (`query user`, RustDesk or RDP processes) and idle time first. If in doubt, ask.
3. Write multi-line scripts to a file first (in the scratch folder), then run the file. Avoid long inline one-liners with paths.

## Save the player's state

Before anything installs or starts, run save into a new folder in the recon scratch folder. It refuses while the game or the bot runs.

```powershell
.\tools\test\game-state.ps1 save -Out <scratch>\<run>\state
```

Then silence the game before it starts: set `SoundVolume`, `SpeechVolume` and `MusicVolume` in `[SoundOptions]` of `Options.ini` to 0 (`botflight.ps1` does this itself). The restore puts the player's values back. Ask the user before a run that must record sound.

## Build and install

```powershell
.\build.ps1                       # output build\Release\winmm.dll, build\Release\LazySF2PatchTacview.dll, build\Release\net\LazySF2PatchNet.dll and build\Release\LazySF2PatchLobby.cat
.\scripts\install.ps1             # copies winmm.dll, the exporter, the netcode DLL and the lobby archive, sets the NetworkLayerDLL key, writes lazysf2.manifest.txt
```

Run `.\scripts\uninstall.ps1` when done unless the owner wants the mod left in place.

## Drive the game (`tools/test/sf2drive.ps1`)

- `start`, `focus`, `stop`: launch, bring to front, close.
- `run -Seconds N -Shots <dir>`: full Single Mission flight (Strike by default, `-MissionType`), prints the new `lazysf2.log` lines.
- `fly -Seconds N`: main menu to cockpit and back.
- `goto -Screen options-graphics` (also `main`, `options`, `options-gameplay|sound|controls`, `single-mission`, `instant-action`, `campaign`, `pilot-record`): from the main menu, click to a screen; waits for the main menu first, so it is safe right after `start`. `back -Screen options` leaves Options. `wheel -Delta N [-X vx -Y vy]`: N mouse-wheel notches (positive = up) at a virtual point (1024 x 768).
- `shot -Out <png>`, `key -Key ctrl+shift+t`, `hold -Key numpad4 -Ms 2000 -Out <png>`, `click`, `away`.
- Read the `-small.png` copy (1280 px wide) of each shot, not the full-size PNG.

## Read the log from a mark

Each game start clears `lazysf2.log` and first copies the old one to `%LOCALAPPDATA%\LazySF2Patch\logs\`. After a run that started the game, read the whole log. Use a byte mark only for a test inside a game that is already running: record the byte length of `lazysf2.log` before the test, then read only what follows (`run` does this itself, once the game is at the main menu). Earlier sessions are in that logs folder. Check that each hook logged its install line and that no `ERR` lines appear.

## Probe and dev hotkeys

Set `LAZYSF2_PROBE_DIR` (to a scratch folder) before starting the game; the probe is inert without it. Hotkeys (Ctrl+Shift+V, S, G, W, H, and X for the Tacview recorder) are listed in `src/hooks/probe_hooks.cpp` and in CHANGELOG. Output goes to that folder.

## Tacview

Turn on Tacview Recording in Options > Gameplay, fly, quit. The `.acmi` lands in `Saved Games\ThirdWire\StrikeFighters2\Tacview\`. Then:

```powershell
.\tools\test\tvshot.ps1 -Recording <file.acmi> -Out <scratch>\tv [-Zoom 8,8,8 -ZoomOut 20 -Keep]
```

It exits 2 if Tacview is already running. It prints add-on lines from the newest Tacview trace log. Read the `-small.png` shots.

## Bot flights (the game joins a bot host)

1. Start from a mission and a run that already worked: `../lazy-sf2-recon/kb/test-missions.md` lists them, with their options and the traps. Write the missions that are missing and the run list, then fly **one** run with `.\tools\test\botflight.ps1` (its help has the parameters). It saves and restores the player's state itself. On a PC with a machine lease, pass `-Lease` and `-LeaseWho` and don't take the lease yourself: the script queues only once the PC is idle. Run it in the background then, because it can wait for more than an hour. If the user has said that they will keep their hands off, pass `-Idle 0`.
2. Read its `flight_log.py` result. Done when it says `ok`: then the game used what the bot sent. A problem line is a fault in the setup or the build; find its cause before any other flight.
3. Check in that run that the thing under test can show at all: the unit is awake (its `StartTime` has passed), in range and pointed the right way, inside the receiver's band, on the side the effect needs, and in the camera's view at the moment it happens (work out where it is then, seen from the view that `-Keys` sets). A lobby seats only friendly flights: an effect that needs a hostile player cannot occur there.
4. Fly the other runs as a batch, and compare them with the `flight_compare.py` commands that `botflight.ps1` prints at its end. For guns, `rounds` counts what the recording shows, and `aim` says how far the rounds go from the target. For a close-up, `-Keys` presses view keys; the sheet then names the object on each shot. Before you say what a shot shows or does not show, read that name.

After a multiplayer flight driven any other way, run `python -I tools\test\flight_log.py <lazysf2.log>` too, with `--bot-options="<the bot's options>"` if a bot flew.

## Network runs (host and client)

Developer tools, off unless enabled. Bots build to `build\Release\tools\` (not next to `winmm.dll`).

- Multiplayer is in the netcode DLL (`Core\LazySF2PatchNet.dll`), which the game loads when Multiplayer is pressed and unloads at the main menu: its lines in `lazysf2.log` start with `netdll:` or are the group's own (`lobby:`, `world:`, `brief:`). winmm.dll logs only the Multiplayer button's gate (`menu: Multiplayer button: game build as expected`, `menu: Multiplayer button left hidden: <reason>`). The netcode DLL logs `lobby: available (expected game build) in LazySF2PatchNet.dll`. A lobby that does not open: look for those lines and the `netdll:` lines first.
- Host and client: use the Multiplayer screen (Host with a session password; Join with the same password). The old `LAZYSF2_HOST` and `LAZYSF2_CONNECT` modes are gone.
- `lazysf2-bot` needs `--password TEXT` (or `LAZYSF2_PASSWORD` in its environment) in every mode from v5.
- Synthetic peer: `build\Release\tools\lazysf2-bot.exe --host 127.0.0.1:7777 --script straight|orbit|breaks|climb [--duration S --loss P --jitter MS --config HEX --gear up|down]`. Use `--serve`, `--script formation` and `--lag` where `lazysf2-bot` usage lists them.
- Bot lobby host (one PC): `lazysf2-bot.exe --serve-lobby PORT --content HEX --mission world_NNN.msn [--world ...manifest.txt] [--difficulty S,FM,WE,AV,TG,HUD,LD,COL,BO,AMMO,FUEL] [--pilots-use 0|1]` hosts a lobby on 127.0.0.1 that the game joins as a pilot; it launches 3 s after every pilot is Ready. `--lobby ADDR:PORT --content HEX` is the bot as a lobby pilot and logs the roster's difficulty.
- Driving the briefing: its "Changes..." and "Loadout..." react only on their text, not on the button around it. Click the text (Changes: virtual 960,628). The host's Done is logged as `brief: item N clicked (Done)`, a pilot's Ready as `(Ready)`.
- Ending a hosted flight: while pilots fly, press Esc twice within 3 seconds (the first press only shows a message and logs `host exit: Esc held`).
- Unit tests: run `build\Release\tools\lazysf2-net-tests.exe` from `build\Release` (options in `docs/agents/net-tests.md`; loopback tests are sometimes flaky, so rerun once before calling a failure; `tools\test\net-tests-loop.ps1` repeats the run).

## Report

With the game and the bot stopped, run `.\tools\test\game-state.ps1 restore -From <scratch>\<run>\state`. Its last line must be `restored: N files verified`; otherwise report every line it printed. The test's own logs and files are then in `<run>\state\after\`: every file restore replaced, and every new one, including a mod the test installed. Restore does not revert other changes to the game folder, and it reports them.

State what you ran, the log lines that prove each hook, the screenshots read, and anything you could not check. Leave the game stopped and the folder as you found it.
