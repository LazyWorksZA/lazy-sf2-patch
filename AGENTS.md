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

- **Gates:** `.\tools\test\gates.ps1` runs every check of a finished build (also CI and the Release workflow). Before every push of code, run `.\tools\test\check.ps1` (`tools/land.ps1` does this itself, on the merged code): it builds, then runs the gates, and its exit code and last line give the result; `gates.ps1 -SkipSlow` is enough before a push that changes no code. The `pre-push` hook runs `-SkipSlow` on every push; install it once per clone, after `git lfs install`: `cp tools/git-hooks/pre-push .git/hooks/pre-push`.

- **Toolchain:** VS 2026 (v18), generator `"Visual Studio 18 2026" -A Win32`, triplet `x86-windows-static`, with a static CRT (`CMAKE_MSVC_RUNTIME_LIBRARY`).
- **vcpkg:** use the copy bundled with VS. It requires `builtin-baseline` in `vcpkg.json`.
- **Three DLLs:** `winmm.dll` (the proxy and all single-player features), `LazySF2PatchNet.dll` (all of multiplayer, ENet and ws2_32) and `LazySF2PatchTacview.dll` (the recorder, no hooks). They share no state (one export excepted, see `docs/agents/build.md`). Keep multiplayer code, ENet and ws2_32 out of `winmm.dll`, and hook a target from one DLL only; the gates check it.
- **Runtime log:** `lazysf2.log` in the game folder, or `%LOCALAPPDATA%\LazySF2Patch\lazysf2.log` when that is not writable. Use it to check that hooks were installed and what they did.
- **`LAZYSF2_DISABLE=1`** runs the mod as a pure pass-through proxy; the netcode DLL then hooks and mounts nothing either.
- **Windows 7 (best effort, untested):** every shipped DLL has `${LAZYSF2_WIN7_SOURCES}` in its target, and the gates check it (see `docs/agents/build.md`).
- **A file that the mod adds to the game folder** goes in two lists: `$ManagedFiles` in `scripts/common.ps1` and `ManagedFiles` in `ModInstaller.cs`. The manual install zip needs it too (`installer/build-manual-zip.ps1`).

## Reference by area

Before you change or test one of these areas, read its file. When you change what it describes, update it in the same change.

- `docs/agents/build.md`: the build targets, which DLL a source file or hook belongs to, or where the logs go.
- `docs/agents/net-tests.md`: running the net tests (`lazysf2-net-tests`), a failed, crashed or flaky run of the net tests, a new test group, or a test run mode.
- `docs/agents/text.md`: a string that comes from or goes to the game, a file, the wire or a Windows API.
- `docs/agents/tools.md`: Ghidra, a `.cat` archive, a capture, or a script that drives the game, takes screenshots or saves the player's state.
- `docs/agents/settings.md`: an Options row, a key in `Options.ini`, or the controller slots (`devices.ini`).
- `docs/agents/installer.md`: the installer, its C# helper, the payload, the manifest, or how the game folder is found.
- `docs/agents/tacview.md`: the recorder DLL, the exported terrain and textures, the Tacview add-on, or the ground object table.
- `docs/agents/dev-switches.md`: any `LAZYSF2_*` variable (the session password is in `bot.md`), the Ctrl+Shift probe hotkeys, or a cost comparison.
- `docs/agents/bot.md`: a run with `lazysf2-bot`, and its password.

Rules from there that a change elsewhere can break:

- Keep the literals `proxy: forwarded` and the wide `lazysf2.log` in `winmm.dll`: the installer knows our DLL by them.
- Keep the `vpk` tool version in step with the `Velopack` package version in the csproj.
- The mod never touches the registry; only the installer helper does.
- Developer tools build into `build\Release\tools\`, never next to `winmm.dll`: they would load the proxy as their own winmm.
- `sf2drive.ps1` and `tvshot.ps1` send input to the desktop, so use them only with the user's OK.

## Code conventions

- C++20, `/W4 /permissive-`, everything in namespace `LazyWorks::SF2Patch` (C# uses `LazyWorks.SF2Patch.*`).
- Each feature is its own `src/hooks/*.cpp`. Features that need modules loaded later register with the module watch (`module_watch.cpp`) instead of hooking `LoadLibrary` again.
- Settings go in `src/config.*`. Defaults must give stock behaviour, unless the brief says a feature is always on.
- Log every hook install and every behaviour change once, with `LOG(...)`. Don't log every frame.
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
  - **Land a branch with `tools/land.ps1`** once the user has given the OK: it takes in the newest release branch, builds, runs the gates, merges and pushes, or stops at the first problem. Its help has the rest. Then run the command it prints: the work is done when CI on that commit passes, and a red CI comes before other work.
  - Do each piece of work on its own branch and commit there. **Never commit to `master` or a release branch directly.** Merge and push **only when the user explicitly says so**. An OK to merge also covers the push, removing the branch and its worktree, and closing the ticket when `issue-tracker.md` says it can close. Don't open pull requests.
- **Code review: run the `review-task` skill**, also when another skill (such as `implement`) names its own `code-review`.
- Delete branches after they are merged.
- **Images go through Git LFS.** `docs/images/*.jpg` and `*.png` are tracked by LFS (`.gitattributes`). Run `git lfs install` once per clone. Add a new image type or folder to `.gitattributes` with `git lfs track` before you commit it.
- **Scripts that contain Windows paths go in a file.** Write the script to a file, then run it. Don't inline it in a shell heredoc or a quoted `-Command` string: backslashes get mangled (`\\` collapses, `\L` turns into something else). The same applies to Python that edits paths.
- **Live tests use the scripts in `tools/test/`** (`sf2drive.ps1`, `tvshot.ps1`), not ad-hoc input or screenshot code. Read the `-small.png` copies; the full-size shots are for the user.
- Each branch adds its user-visible changes to `CHANGELOG.md` under **Unreleased**, in the same branch.
- End commit messages with the `Co-Authored-By` lines given in your session instructions, if any.
- Testing needs the live game. Ask for the user's OK, then drive it yourself with the `live-test` skill; ask the user only about what a script cannot judge, such as feel or mouse behaviour.
- The user often works over RustDesk. Judge mouse behaviour at the machine, or with Cursor mode on.
