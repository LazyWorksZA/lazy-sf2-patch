# The net tests

`lazysf2-net-tests` tests the network code and the logic of the features, without the game. Run it from `build\Release`.

## Run it

- `.\tools\lazysf2-net-tests.exe` runs everything and ends with `ALL PASSED` or `FAILED (n)`, exit code 0 or 1.
- `--group <text>`: the groups whose name contains the text. A failed check prints the `--group` that repeats it.
- `--list`: the groups. `--jobs <n>`: the children at once (default 6). `--serial`: everything in one process.
- The old modes still work: `latency`, `simclock`, `botloop`, `fetch16`, `loadout`, `route`, `briefv2`, `perf`, `lobby`.
- Before you queue for the machine lease, build with `.\build.ps1 -Target lazysf2-net-tests` (about a minute, no lease): a compile error costs the turn.
- `tools\test\net-tests-loop.ps1` repeats the run to catch checks that fail now and then. It saves the output of each failing run and counts the failures. Crashes at the same place are one row; for a place outside our code, that is the same place and first caller of ours.
- `-Group <text>` repeats only those groups, in one process. With `-Load`, it shows in minutes how often a group fails on a busy PC, and `-Exe` runs a copy of the old test program to compare with.
- To find why a check fails now and then, add `-Measure '<pattern with one group>'`: the spread of that number over all runs, also those that passed. Take a limit from that spread. To compare two programs or priorities, run them at the same time, each loop with an `-Out` folder of its own: how busy the PC is changes from minute to minute.
- To hunt a rare failure, give the loop `-StopOnCrash`, `-Load <n>` (a busy PC) and `-MaxMinutes 28` (one machine lease). When it stops early it prints the `-First <n>` that goes on in the next lease, with one table over all batches. Give each hunt an `-Out` folder of its own: a new loop deletes the saved runs there.
- To tell Windows from the mod, run a **control** beside the loop: a few copies of `.\tools\lazysf2-net-tests.exe watch <seconds>`, which run nothing of ours and print each thread that appears in them, with the time (they look twice a second). What shows up in the controls too does not come from the mod.

Send the output of the gates to a file and read that: `.\tools\test\gates.ps1 *> <file>` (a plain `>` in PowerShell leaves the file empty). Read the file whole: what failed is lost if `tail` cuts it.

## How it runs

A full run shares the groups out over about six child processes at once, each with its own `TEMP` and `LOCALAPPDATA`. Then the groups that depend on timing (`kAlone`) run one by one. The groups are printed whole and in table order.

| File in `tests\` | What it has |
|---|---|
| `net_tests.cpp` | the groups, their table `kGroups`, the runner's main part and the command line |
| `test_checks.h`, `.cpp` | `expect`, `note` and the summary, for every test source file |
| `test_runner.h` | sharing out, children, transcripts, verdicts, map lookup |
| `crash_report.h` | the crash handler of a child, and the dump |
| `runner_tests.cpp` | the tests of the runner, with its fake children |
| `thread_list.h`, `.cpp` | the threads of the process and where each started, and which of them are left behind |

## Add a group or a check

- A new group goes into `kGroups`: name, function, seconds, and `kAlone` only if its checks depend on timing.
- A group can have a source file of its own, which builds faster: include `test_checks.h`, add the file to `CMakeLists.txt` and declare the function in `net_tests.cpp`.
- A busy PC may make a check slower, not wrong. Wait for the event with a generous limit, and service every client meanwhile. A limit of the host or client that the check is not about must not be able to run out. To have a port that does not answer, keep a socket open on it: a port that was closed can go to another child.
- A check of how closely something follows must not depend on chance either. Fix the times it depends on (`FakeHost::frame_lead`), run at high priority (`HighPriority`), and measure separately whether the PC kept those times. Repeat only a run in which it did not, a fixed number of times, and fail if none was clean: `bot_formation_tests` does this.
- A check that no thread is left compares lists with `threads_left`, not the number of threads: Windows starts pool workers of its own in every process, when a DLL loads and also at any other time, in all programs at once. On a failure, put `describe_threads` in a `note`: it names the module where each thread started, also one of the last 64 that were unloaded.
- To show that a new or changed check can fail, use `tools/test/break_check.py` (start with `--help`; `--one-build` for many breaks, `--group` once for each group), also when the check passed at once because its code was there already.

## A failed run

- The summary near the end lists the failed checks and the failed children. A child fails when it crashes, hangs (5 minutes) or stops without its closing line.
- `while running <group>` is not always the guilty group: a thread left by an earlier group can crash later.
- A failed run keeps its folder `%TEMP%\lzs<number>` and prints the path (`kept: ...`) with the names of the failed children's output files. A run in one process (`--group`, `--serial`, the old modes) has no folder. A run that passes deletes its folder; a run that was killed leaves it without printing the path.
- The folder and its dumps have user paths in them: keep them out of commits and tickets, and delete the folder when you are done.

## A crashed child

Its line in the summary has a report: exception code, main or another thread, `module+0xoffset`, the address read, written or executed, and the return addresses on the stack, innermost first. An entry of the stack can be left over from an earlier call: Release code keeps no frame pointers, so the handler looks at every word. `(cut off)` means that the report was not written to its end.

The kept folder also has a small dump (`c<n>\crash.dmp`) and the maps of the test program and its two test DLLs, because the next build overwrites those. To turn offsets into functions, also after a rebuild:

```powershell
.\tools\lazysf2-net-tests.exe --resolve <kept folder>\lazysf2-net-tests.map 0x1BE512 0x2B7972
```

Use the map of the module in the report; the map of a DLL has the DLL's name. The shipped DLLs have no map. The function names are as the linker has them.

A fail-fast and some heap corruption bypass the handler: those give only the exit code and the group.
