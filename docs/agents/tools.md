# Tools

The reverse-engineering and test tools, and what each is for.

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
| `tools/test/botflight.ps1` | Joins the game to a bot host and flies a list of runs: saves and restores the player's state, takes screenshots, presses or holds keys at given times (`-Keys`), takes a given seat (`-SeatClicks`, checked against `-Seat`), accepts the Debrief and shows what the pilot record got (`-Accept`), records sound, and stops at the first flight whose log fails `flight_log.py`. Can queue for the machine lease (`-Lease`). Its functions that need no game are in `botflight-lib.ps1`. Sends input to the desktop. |
| `tools/test/flight_log.py` | Fails on lines in `lazysf2.log` that mean a multiplayer flight tested nothing: refused keys, dropped states, refused radars and guns, errors, and with `--bot-options` a bot jet that slept or `--flak` that never played. |
| `tools/test/flight_compare.py` | Contact sheets of a `botflight.ps1` run, what looks or sounds different while the bot's switch is on, and the gun rounds of each shooter with it on and off (`rounds`, from the Tacview recording), and how far from the target their rounds go (`aim`). |
| `tools/test/pilot_record.py` | What a flight added to a pilot record: kills, losses, flying time and score, from a copy of `PilotNNN.plt` before and after the Debrief's Accept. Test: `tools/test/test_pilot_record.py`. |
| `tools/wait_ci.ps1` | Waits for CI on a pushed commit and says whether it passed. Test: `tools/test/test_wait_ci.py`. |
| `tools/test/review_package.ps1` | Writes the package for a reviewer: commits, files, diff since the branch point, the added C++ lines over 160 characters, the net test checks that never failed in the evidence, and the evidence files. Test: `tools/test/test_review_package.py`. |
| `tools/test/check.ps1` | Builds and runs the gates; exit code 1 and `FAILED: <reason>, see <log>` at the first problem, a build warning included. Test: `tools/test/test_land.py`. |
| `tools/test/break_check.py` | Shows that new net tests can fail, when they passed at once: breaks the code as a JSON file says, one break at a time, names the checks each break turns red and those that never went red, and restores the files. `--one-build` puts all breaks into one build. No input, no game. |
| `tools/test/acmi_jitter.py` | Lists the aircraft in a Tacview recording, or measures how smoothly given aircraft move (jumps over 15 g per minute). For remote-jet jitter (see `net-triage`). No input, no game. |
| `tools/land.ps1` | Lands a branch after the owner's OK: takes in the newest release branch, builds, runs the gates, merges and pushes, or stops at the first problem. Test: `tools/test/test_land.py` (throwaway repos). |
| `tools/close_ticket.py` | Closes a ticket and lists the lines of open milestones that name it (see `issue-tracker.md`). |
| `tools/gen_winmm_proxy.py` | Regenerates `src/proxy/winmm.def` and `winmm_exports.inc` from the system `winmm.dll`. |

**Gotcha:** Ghidra's `.bat` breaks on `(x86)` in a path, so import the game through a junction whose path has no parentheses.
