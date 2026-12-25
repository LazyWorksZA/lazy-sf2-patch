---
name: net-repro
description: Reproduce a multiplayer bug on one PC before fixing it - the opt-in latency relay test (real host and lobby client through a delay, jitter, loss and outage relay), the bot as a lobby host or pilot, and the game against the bot. Use after net-triage when a field report (drops, lockouts, sync gaps) must be proven and later guarded by a test.
---

# Reproduce a network bug on one PC

Follow `live-test` for anything that starts the game (owner's OK, game not running, no input while the owner works).
The test and bot routes below need no game and send no input.

## Pick the route

| Symptom | Route |
|---|---|
| Lobby or connection trouble that the logs pin to the host or client code (drops, "no answer", lockouts) | 1. latency relay test |
| A message flow between two PCs (roster, seats, loadouts, launch) | 2. bot against the host core (`net_tests` loopback groups) or the bot |
| Something only the game shows (menus, the briefing, a jet on screen) | 3. the game against the bot |

Reproduce first, fix second: the repro must fail before the fix and pass after it. Keep it as a regression test.

## 1. The latency relay test (`tests/net_tests.cpp`, `lobby_fetch_under_latency`)

A real `HostCore` and a real lobby `MissionFetch` talk through `DelayRelay`, a UDP relay on 127.0.0.1 that holds
each datagram for a delay (one way), with optional jitter, seeded loss, outages, and a trace of ENet connect,
verify and disconnect commands. The host reports `open_peers()` each second.

```powershell
$env:LAZYSF2_LATENCY_TEST = '1'            # without it the test prints a skip line
$env:LAZYSF2_LATENCY_FIELD = '1'           # field-sized: ~6 KB mission in 7 chunks, 315-type inventory, ±30 ms jitter;
                                           # 2 = the factor split (each of jitter, mission size, inventory alone)
$env:LAZYSF2_LATENCY_EXTRA = '50'          # one more run at this one-way delay (ms), counts only
$env:LAZYSF2_LATENCY_LOSS = '5'            # loss % for the extra run
$env:LAZYSF2_LATENCY_SECS = '60'           # run length (default 40)
build\Release\tools\lazysf2-net-tests.exe latency   # this test alone; the full suite also runs it when enabled
```

Each run prints counts (`no-answer`, `lost`, `gone`, refusals, `not-heard-of`, first failure time) and the first
host and fetch log lines. The delay-0 control must pass; if it fails, fix the relay, not the product.

**Lesson (2026-12-09):** a clean 200 ms delay with a 10-byte mission did not reproduce the field drop; the field's
inventory upload did. Use the field's sizes, rtt and jitter from the logs (`net-triage`), and split the factors once it
fails to find the necessary one. Starlink-like links: add short total outages (300 ms to 1.5 s every 15 s).

Each run takes its length in real time, so run single scenarios while iterating (`latency`, one `EXTRA`), and the full
set once at the end.

## 2. The bot (`build\Release\tools\lazysf2-bot.exe`, password in every mode)

- **Flight stream peer:** `--host ADDR:PORT --script straight|orbit|breaks|climb|formation [--duration S]`, with
  `--lag MS`, `--jitter MS`, `--loss P` on the bot's own traffic. Use it for remote-jet smoothing and sync bugs.
- **Lobby host:** `--serve-lobby PORT --content HEX --mission world_NNN.msn [--world manifest] [--difficulty ...]
  [--pilots-use 0|1]`. It takes the last seat of the last friendly flight and launches 3 s after every pilot is Ready.
- **Lobby pilot:** `--lobby ADDR:PORT --content HEX` logs the roster as it changes.
- `--content` is the build check: FNV-1a over the protocol version, the exe's TimeDateStamp and SizeOfImage
  (`src/hooks/content_hash.cpp`). After a protocol bump, compute it again.
- `--help` lists the rest (`--world-join`, `--seat`, `--launch` with `--launch-station N|auto` for the avatar's own store and `--launch-effectiveness 0|1|2` for the Weapon Effectiveness it carries (default 2), `--hit`, `--stores`, `--record`).

The bot's `--lag`, `--jitter` and `--loss` shape the bot's flight traffic. For the lobby connections, use route 1.

## 3. The game against the bot

Start the bot as the lobby host on 127.0.0.1, then drive the game to the connect screen and join it
(`sf2drive.ps1 goto`, `click`, `key`; the address field has no '.' or ':' key in sf2drive, so use `localhost` and the
default port 7777). Read `lazysf2.log` from a mark, and the bot's log at the end (it is locked while the bot runs).

## Report

The route, the exact command and environment, the counts or log lines that show the bug before the fix, and the same
after the fix. Commit the repro with the fix (or before it, opt-in, if the fix comes later).
