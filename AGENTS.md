# AGENTS.md

These are instructions for AI coding agents, and for humans, working on this repository. Read this file before changing anything.

This is the repo's **only** rules file. Don't add a `CLAUDE.md` or tool-specific copies. Claude Code reads `AGENTS.md` natively, but only when no `CLAUDE.md` exists. Put new conventions and rules here. Step-by-step procedures live in skills (see Skills below); they must not add or override rules.

## What this is

This repo holds runtime mods for Strike Fighters 2, the July 2013 final patch: a 32-bit x86 D3D10 game with a D3D9 fallback. The mod is a `winmm.dll` proxy that hooks the game with MinHook, plus two DLLs the game loads itself: the Tacview recorder and the netcode DLL (multiplayer). The briefs in `docs/` set the scope and the phases. The reverse-engineering notes live in a separate private repo, `lazy-sf2-recon` (check it out next to this one, at `../lazy-sf2-recon`). Its `recon-notes.md` is the living findings file; read the section that concerns you before starting.

## Machine-specific locations

These locations differ per machine, so this repo doesn't name them: the game install, the game backup, the tools folder (Ghidra, x64dbg, DXVK and the like), the recon scratch folder (logs, captures, decompiles, extracted data), the Ghidra project, and the junction to the game used for Ghidra imports. Keep them in your local agent memory, and ask the user for any you don't have.

## Ground rules (non-negotiable)

1. **Never put game files in the repo.** That includes ThirdWire binaries, `.cat` contents, extracted inis, STR files, textures, the EULA text and decompiled game code.
   - `.gitignore` covers the common cases, but check `git status` before every commit.
   - Notes describe behaviour and give RVAs. Paraphrase instead of pasting decompiled code (EULA 3(d)).
2. **Never patch the game on disk.** No byte patches to the exe or DLLs, and no edits to game ini or cat files that you leave behind. The one exception: the installer (`scripts/install.ps1` and the helper) may set keys in game ini files, such as `[System] NetworkLayerDLL` in `StrikeFighters2.ini`, when it records them and undoes them on uninstall (only while the key still holds our value; a key naming another DLL is left alone).
   - The mod may only add its own files to the game folder, and must list them in `lazysf2.manifest.txt` (see `scripts/install.ps1`). Running `scripts/uninstall.ps1` must return the folder to stock.
   - Temporary experiments on a game file must be restored from the game backup, then hash-checked.
3. **Test against the original install. Don't run a copy of the game.** EULA 3(b) allows copies only as backups. The game backup exists only to restore files.
4. **Stay compatible with DXVK, but don't vendor it.** Don't assume we own `d3d9.dll`, `dxgi.dll` or the `d3d10*.dll` files. Hook the COM objects the game actually gets, rather than replacing system DLLs.
   - DXVK isn't part of this project: never commit it, ship it, or install it with the mod. We only make sure the mod works when a player has installed it.
   - For compatibility tests, keep it outside the repo (in the tools folder), add it to the game folder only for the test, and remove it afterwards (see `lazy-sf2-recon`, `recon-notes.md` §15).
5. **Stop at each phase checkpoint** listed in the brief, report, and wait for review. If something contradicts the brief, stop and say so; don't work around it.
6. **Write findings down as you go** in the `lazy-sf2-recon` repo, never in this one: addresses as RVAs (offsets from the module base), function roles, file formats and open questions.
7. **Third-party notices.** Every third-party component we *distribute* (statically linked libraries such as MinHook; shipped assemblies and binaries such as Velopack's) must be listed in `THIRD_PARTY_NOTICES.md` with its full license text, taken from the package itself rather than from memory. The installer ships that file with `LICENSE`. When you add, upgrade or remove a dependency, update the file in the same change.
8. **Privacy.** Process Monitor captures and logs contain the machine's hostname and user paths. Keep them in the recon scratch folder, and keep them out of commits.

## Fixed-address hooks

The July 2013 binaries never change, so hooking by RVA is acceptable. But **every RVA hook must first check the module's PE `TimeDateStamp` and `SizeOfImage`**, and skip with a log line if they don't match. See `is_expected_build` in `src/hooks/hook_util.h`.

The game DLLs are linked at `0x10000000`, and the exe at `0x00400000`.

## Build and install

```powershell
.\build.ps1                    # enters the VS dev shell (x86) and runs the CMake preset; output build\Release\winmm.dll, build\Release\LazySF2PatchTacview.dll, build\Release\net\LazySF2PatchNet.dll and build\Release\LazySF2PatchLobby.cat
.\build.ps1 -Target <target>    # builds one target only, for quick test cycles (for example lazysf2-net-tests)
.\scripts\install.ps1 [-MouseMode Cursor|Stock]
.\scripts\uninstall.ps1
dotnet test installer\LazyWorks.SF2Patch.Manager.Tests   # xUnit tests for the installer helper
```

The test project is only for development: it is not published or shipped.

- **Gates:** `.\tools\test\gates.ps1` runs every check of a finished build (also CI and the Release workflow). Run it after `.\build.ps1`, before a merge and before every push; `-SkipSlow` is enough before a push that changes no code.

- **Toolchain:** VS 2026 (v18), generator `"Visual Studio 18 2026" -A Win32`, triplet `x86-windows-static`, with a static CRT (`CMAKE_MSVC_RUNTIME_LIBRARY`).
- **vcpkg:** use the copy bundled with VS. It requires `builtin-baseline` in `vcpkg.json`.
- **MSVC `C1083 Cannot open compiler generated file: ''`** is the long-path limit. Keep build directories short.
- **`lazysf2-net-tests`** (run it from `build\Release`) runs its groups in about six child processes at once, each with its own `TEMP` and `LOCALAPPDATA`, then the timing-sensitive groups (the `kAlone` rows of the table in `tests/net_tests.cpp`) one by one; it prints the groups whole and in table order, and ends with `ALL PASSED` or `FAILED (n)`, exit code 0 or 1. A child that crashes, hangs (5 minutes) or stops without its closing line counts as failed and is named. `--serial` runs everything in one process, `--group <text>` the groups whose name contains the text, `--list` shows them, `--jobs <n>` sets the children (default 6); the old modes `latency`, `simclock`, `botloop`, `fetch16`, `loadout`, `route`, `briefv2`, `perf` and `lobby` still work. A new group goes into the table (name, function, seconds, `kAlone` only if its checks depend on timing).
- **Developer tools** (`lazysf2-bot`, `lazysf2-acmi`, `lazysf2-net-tests`) build into `build\Release\tools\`, not next to `winmm.dll`, so they never load the proxy as their own winmm. The same goes for the test DLLs of the netcode DLL (`lazysf2-netdll-mp-test`, `lazysf2-netdll-lifetime-test`). The installer copies the four shipped files: `winmm.dll`, `LazySF2PatchTacview.dll`, `net\LazySF2PatchNet.dll` and `LazySF2PatchLobby.cat`.
- **Three DLLs:** the build makes `winmm.dll` (the proxy, with MinHook: Options rows and settings, display, input, draw range, head tracking, Tacview key, device slots, the Multiplayer button and the main-menu splice), `LazySF2PatchNet.dll` (the netcode DLL: all of multiplayer, the lobby screens' code, ENet and ws2_32; it has the multiplayer source group `LAZYSF2_MP_SOURCES` in `CMakeLists.txt` and its own MinHook table) and `LazySF2PatchTacview.dll` (the Tacview recorder, with no hooks). The shared code (log, settings, the ACMI writer and the game file reader) is a static library, compiled into all three. They share no state, except that winmm asks the netcode DLL's `LazySF2NetSessionLive` export whether a session is live (`src/hooks/session_netdll.cpp`). winmm.dll contains none of the multiplayer group, links no ENet and imports no ws2_32; no hook target is made by both DLLs (the gates check it, with `tools/test/test_mp_hooks.py` and `tools/test/netdll-undefined.ps1`). The game loads the netcode DLL itself, through `[System] NetworkLayerDLL`, when the player presses Multiplayer, and unloads it when the main menu is set up again (`src/netdll/`). `install.ps1` and the installer put the exporter and the netcode DLL in the game's own `Core\` folder.
- **Runtime logs:** `lazysf2.log` in the game folder, or `%LOCALAPPDATA%\LazySF2Patch\lazysf2.log` when the game folder is not writable (its first line then says why). At each start the previous session's log is copied to `%LOCALAPPDATA%\LazySF2Patch\logs\lazysf2-YYYYMMDD-HHMMSS.log` (the last 10, at most 50 MB); that folder is outside the game folder, so uninstall leaves it. Use it to check that hooks were installed and what they did. The exporter writes its own log, `lazysf2-tacview.log`, next to it (no history copies, no fallback folder), and the netcode DLL (`LazySF2PatchNet.dll`) appends its lines to the same `lazysf2.log` through the shared log (the first opener, normally `winmm.dll`, truncates and publishes the path in `LAZYSF2_LOG_PATH`; every write is one `WriteFile` at the end of the file). Older versions wrote `lazysf2-net.log`: it stays in `lazysf2.manifest.txt` and the uninstaller so an old file is removed. All are in `lazysf2.manifest.txt`.
- **`LAZYSF2_DISABLE=1`** runs the mod as a pure pass-through proxy; the netcode DLL then hooks and mounts nothing either.

## Reference by area

Before you change or test one of these areas, read its file. When you change what it describes, update it in the same change.

- `docs/agents/settings.md`: an Options row, a key in `Options.ini`, or the controller slots (`devices.ini`).
- `docs/agents/installer.md`: the installer, its C# helper, the payload, the manifest, or how the game folder is found.
- `docs/agents/tacview.md`: the recorder DLL, the exported terrain and textures, the Tacview add-on, or the ground object table.
- `docs/agents/dev-switches.md`: any `LAZYSF2_*` variable (the session password is in `bot.md`), the Ctrl+Shift probe hotkeys, or a cost comparison.
- `docs/agents/bot.md`: a run with `lazysf2-bot`, and its password.

Three rules from there that a change elsewhere can break:

- Keep the literals `proxy: forwarded` and the wide `lazysf2.log` in `winmm.dll`: the installer knows our DLL by them.
- Keep the `vpk` tool version in step with the `Velopack` package version in the csproj.
- The mod never touches the registry; only the installer helper does.

## Reverse-engineering tools

| Tool | Use |
|---|---|
| Ghidra 12.2 (in the tools folder, needs JDK 25) | The analysed Ghidra project: the exe at the root, then `/Core`, `/Flight`, `/Menu`, `/Objects`. |
| `tools/ghidra/Invoke-Ghidra.ps1` | Runs a script from `tools/ghidra/` read-only, for example `-Folder /Core -Program MenuSystem.dll -Script StringXrefs.java -ScriptArgs foo`. Only one run at a time, because the project locks. |
| `tools/ghidra/*.java` | Cross-references from strings, wide tags, imports and addresses; vtable dump; decompile everything. Write output to `decomp` in the recon scratch folder. |
| `tools/catx.py` | Lists and extracts `.cat` archives. It refuses to extract into the repo. |
| `tools/recon/` | Inventory of PE imports and exports, a Process Monitor filter generator, and a capture summariser. |
| `tools/test/sf2drive.ps1` | Unattended game checks: start (optionally with DXVK logs and HUD), focus, screenshot (full size plus a 1280 px `-small` copy), key chords (`key -Key ctrl+shift+t`), `hold -Key <chord> -Ms N [-Out png]` (screenshot while held), `goto -Screen <name>` (main menu to Options and its tabs, Single Mission and other main-menu screens) and `back -Screen options`, `wheel -Delta N [-X vx -Y vy]` (mouse wheel), switch away and back, stop, and `run -Seconds N -Shots DIR`, a full Single Mission flight (Strike by default, `-MissionType`) from launch to quit that prints the new `lazysf2.log` lines; `run -Campaign -Backup DIR` flies a new campaign's first mission, backing up and restoring the player's campaign saves and Options.ini. It sends input to the desktop, so use it only with the user's OK. |
| `tools/test/tvshot.ps1` | Opens a Tacview recording and captures zoom-step screenshots of its window (`-Recording`, `-Out`, `-Zoom`, `-ZoomOut`, `-Tacview`, `-Settle`, `-Keep`), then prints the add-on lines from Tacview's trace log. Exits 2 if Tacview is already running. It sends input to the desktop, so use it only with the user's OK. |
| `tools/test/game-state.ps1` | Saves the player's state before a live test (`save -Out <new folder outside the repo>`: the mod's files and `StrikeFighters2.ini` in the game folder, `Options.ini`, `Version.ini`, pilots, `%LOCALAPPDATA%\LazySF2Patch`) and puts it back (`restore -From <that folder>`); the test's changed and new files are moved to `<folder>\after\`, not deleted. Test: `tools/test/test_game_state.ps1` (fake folders, no game). |
| `tools/test/acmi_jitter.py` | Lists the aircraft in a Tacview recording, or measures how smoothly given aircraft move (jumps over 15 g per minute). For remote-jet jitter (see `net-triage`). No input, no game. |
| `tools/gen_winmm_proxy.py` | Regenerates `src/proxy/winmm.def` and `winmm_exports.inc` from the system `winmm.dll`. |

**Gotcha:** Ghidra's `.bat` breaks on `(x86)` in a path, so import the game through a junction whose path has no parentheses.

## Code conventions

- C++20, `/W4 /permissive-`, everything in namespace `LazyWorks::SF2Patch` (C# uses `LazyWorks.SF2Patch.*`). The build must have no warnings.
- Each feature is its own `src/hooks/*.cpp`. Features that need modules loaded later register with the module watch (`module_watch.cpp`) instead of hooking `LoadLibrary` again.
- Settings go in `src/config.*`. Defaults must give stock behaviour, unless the brief says a feature is always on.
- Log every hook install and every behaviour change once, with `LOG(...)`. Don't log every frame.
- **Text encoding.** A `std::string` in the mod holds UTF-8. Game bytes are decoded where they are read (`acmi::parse_ini` for inis and mission files; `widen_ansi` only for a narrow string read from the game's memory or a Windows ANSI API). Text becomes UTF-16 only through `src/text_codec.h` (`text::utf8_to_wide`), and UTF-16 becomes UTF-8 only through `text::wide_to_utf8`. Exempt: code that copies a file's bytes and writes them back unchanged (the MenuSystem.ini splice, the route wire), which keeps them byte for byte. Exception: content names (theatre and aircraft folder names) and the names on the wire are ASCII by protocol (`content_name_ok`, `printable_name`); a non-ASCII one is refused, not converted.
- **Comments stay minimal.** Use `///` XML doc comments (`<summary>`, and `<param>`/`<returns>` only when they add something) on functions and types whose purpose isn't obvious. Don't restate the code. Keep short "why" comments for threading, lifetime and other non-obvious constraints. How the game works inside belongs in `lazy-sf2-recon`; point to it (`// See lazy-sf2-recon: recon-notes §4.3.`) instead of explaining it in the code.

## Skills

Procedures live in `.claude/skills/*/SKILL.md`, in the open Agent Skills format (a folder with a `SKILL.md`: YAML `name` and `description`, then plain markdown). Any agent or person can read them. They follow the rules in this file.

- `live-test`: build, install, drive and check a build against the real game, including Tacview and network runs.
- `review-task`: review a branch or task with a fresh-context reviewer and run the fix loop.
- `net-triage`: read a multiplayer problem from the players' logs and the host's Tacview recording.
- `net-repro`: reproduce a network bug on one PC (latency relay test, the bot, the game against the bot) before fixing it.
- `cut-release`: the release checklist, from release branch to tagged GitHub release.

## Agent skills

### Issue tracker

GitHub Issues of the private `lazy-sf2-recon` repo, never of this public repo. Before you read, create, comment on or close a ticket, read `docs/agents/issue-tracker.md`: it has the exact commands.

### Domain docs

Single-context. Game-engine terms and decisions stay in `lazy-sf2-recon`. See `docs/agents/domain.md`.

## Workflow

- **Branches, without pull requests.**
  - **`master` holds released versions only:** the code of the latest production release and its patch releases. Pre-release work never lands on it.
  - **The next version collects on `release-X.Y`** (now `release-1.3`). Its pre-releases (alpha, beta, rc) are built from that branch, and the final release merges it into `master` (see `cut-release`).
  - **New features** for the next version: branch off `release-X.Y`, and merge back into it.
  - **Fixes for the production version:** branch off `master`. Merge the fix into `master` (for a patch release) and also into `release-X.Y`, so the next version keeps it.
  - Do each piece of work on its own branch and commit there. **Never commit to `master` or a release branch directly.** Merge and push **only when the user explicitly says so**. Don't open pull requests.
- Delete branches after they are merged.
- **Images go through Git LFS.** `docs/images/*.jpg` and `*.png` are tracked by LFS (`.gitattributes`). Run `git lfs install` once per clone. Add a new image type or folder to `.gitattributes` with `git lfs track` before you commit it.
- **Scripts that contain Windows paths go in a file.** Write the script to a file, then run it. Don't inline it in a shell heredoc or a quoted `-Command` string: backslashes get mangled (`\\` collapses, `\L` turns into something else). The same applies to Python that edits paths.
- **Live tests use the scripts in `tools/test/`** (`sf2drive.ps1`, `tvshot.ps1`), not ad-hoc input or screenshot code. Read the `-small.png` copies; the full-size shots are for the user.
- Each branch adds its user-visible changes to `CHANGELOG.md` under **Unreleased**, in the same branch.
- End commit messages with the `Co-Authored-By` lines given in your session instructions, if any.
- Testing needs the live game. Get the user to drive it, ask specific questions, and read `lazysf2.log` yourself.
- The user often works over RustDesk. Judge mouse behaviour at the machine, or with Cursor mode on.
