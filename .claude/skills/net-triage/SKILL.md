---
name: net-triage
description: Triage a multiplayer problem from the host's and clients' lazysf2.log files and a Tacview recording - collect and line up the logs, read the lobby and flight net lines, measure remote-jet jitter, and decide whether to reproduce (net-repro) or fix. Use when a player reports drops, lag, jitter, missing weapons or desync in a network session.
---

# Network triage

Rules first (AGENTS.md): logs hold host names, user paths and Windows user names. Copy them to the recon scratch folder
(a dated folder such as `netlogs-YYYY-MM-DD`), never into the repo, and quote no user path in a commit or note.

## 1. Collect

- **Each PC's `lazysf2.log`** (game folder). It is rewritten at every game start: ask players to copy it **before**
  they start the game again. Remote players usually send theirs renamed (for example `lazysf2_-_attempt_2.log`).
- **The host's Tacview recording** if Tacview Recording was on: `Saved Games\ThirdWire\StrikeFighters2\Tacview\`.
  It shows every jet as the host drew it, so it measures how remote jets looked on the host.
- Note each log's first line: the build date and the exe path tell which PC and which build it is.
  Every PC must be on the same build (the lobby refuses others: "protocol vN; this build reads vM").
  Multiplayer lines come from the netcode DLL (`Core\LazySF2PatchNet.dll`, loaded for the visit to the Multiplayer screens and unloaded at the main menu: `netdll: multiplayer is on`, `netdll: ExitDLL`); a log with no `netdll:` line means it never loaded (the button gate line `menu: Multiplayer button left hidden: ...` says why).

## 2. Line up the clocks

Log times are each PC's local time. Find one event both sides log, then use the offset for the rest:

| host | client |
|---|---|
| `net: mission 0x... sent to peer N` | `net: mission 0x... received` |
| `net: host serves mission 0x...` | `net: mission offer 0x...` |
| `lobby: N pilot(s) not heard of for 20 s` | about 20 s after the client's last good round |

Whole-hour offsets mean different time zones; a few seconds mean clock drift (fine).

## 3. Read the lobby lines

- **Client** `net: mission fetch: no answer from the host` = a fetch round could not even connect (5 s).
  `connection lost` = connected, then the host went quiet (10 s). `lobby: no roster from the host for 5 s; the host has
  gone` follows either. The lobby fetch connects, asks and disconnects about once a second (`mission_fetch.cpp`).
- **Host** `net: peer N asked for the mission: none yet` = round N's connection; a new peer number while another is still
  open means the previous round had not closed. `lobby: N pilot(s) not heard of for 20 s` = a client dropped.
- **Host refusals** (since alpha.33) are logged with the reason, at most once per address and reason per 10 s:
  pending caps, no slot, silent-peer drop (`dropped: nothing heard for N ms`), refused-after-grace cut, every DISCONNECT.
  Find the first one before the symptom.
- `net: traffic:` lines (every 10 s) give rates, `sealed drops` and each peer's rtt. Datagrams still flowing while a
  client says "no answer" means the host is ignoring or refusing connects, not a dead link.

## 4. Read the flight lines

- **On a client, the host's jet:** `net: remote 0 "<callsign>" rate R Hz ... rtt ... err E m ... snaps S coast C`
  (once a minute). Healthy: rate near 20 Hz, err under 1 m, snaps and coast 0.
- **On the host, each client's jet:** the same `net: remote N` lines. Compare both directions: a clean client view and a
  bad host view points at the host's avatar path, not the link.
- `net: client dropped packets in the last second: ... States refused (the game is not draining)` at a flight start is
  the game loading; later it is a real backlog.
- **Weapons:** `weapons: launch of "X" from peer N: no such weapon here` = that PC has no weapon of that name (a missing
  mod, or before alpha.33 a different spelling in capitals). `stores: ... N of an unknown weapon` is the same for the
  loadout. List the weapon names of both PCs (stock `WEAPONDATA.INI` is UTF-16 in `Objects\ObjectData001.cat`; mod
  weapons in `Saved Games\...\Objects\Weapons\<folder>\*.ini`, `TypeName=`).

## 5. Measure jitter in Tacview

```powershell
python -I tools\test\acmi_jitter.py "<recording>.zip.acmi"            # list aircraft ids
python -I tools\test\acmi_jitter.py "<recording>.zip.acmi" 1 10048 10049
```

Compare the local player's jet, an AI wingman (0 g at the median) and the remote pilot's jet. Hundreds of jumps over
15 g and a p99 far above 10 g is visible jitter; the per-minute counts show when it was worst. Match those minutes to
the logs (Tacview time 0 is the recording start, in the host's file name).

## 6. Decide

- A cause you can name from the logs: write it down (recon notes, `lazy-sf2-recon`), then fix with a test.
- A cause you cannot name, or a fix you cannot check without the players: reproduce it first with `net-repro`.
  Reproduce with the field's sizes (real mission, inventory upload, the field rtt and jitter): small payloads hid the
  lobby drop of 2026-12-09.

## Report

Per PC: build, role, time offset. The symptom's timeline on both sides, the first log line that explains it, Tacview
figures if used, and the next step (fix, or the repro to build).
