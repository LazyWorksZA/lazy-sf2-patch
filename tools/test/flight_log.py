"""Finds the lines in lazysf2.log that say a multiplayer test flight did not test what it should: the game refused the host's
aircraft, radars, guns or flak, the mod logged an error, the bot's jet slept, or none of its flak
played. Exit code 1 if there are any.

Run: python -I tools/test/flight_log.py [--bot-options="<the bot's options>"] <lazysf2.log> [more logs]
With --bot-options that use the bot's own jet (--jet, --jet-lock, --launch-hit, or --launch without --launch-shooter), the jet must
have been awake; with --flak, a burst must have played. Without a log it checks only the options, before a flight: a warning if nothing in them wakes that jet.
"""
import re
import sys

KEYS = re.compile(r'world: key table \d+ from the host: (\d+) of (\d+) keys match')
OTHER_MISSION = re.compile(r'world: key table \d+ from the host is for mission .* not ours')
STREAM = re.compile(r'world: stream: 0 states applied, (.*)')
REFUSED = re.compile(r'(?:radar state|gun states|flak): .*(?:: REFUSED|not fired, its target)')
# A pilot who comes back to their jet just as the host orders its guns is normal; a bot's order for that jet is a wrong setup.
PLAYERS_GUN = re.compile(r"gun states: (\w) (\d+)\.(\d+) .*: REFUSED \(it is a player's jet\)")
ERROR = re.compile(r'\bERR\b')
SHOWN = re.compile(r'net: remote \d+ ".*": first State shown')
ASLEEP = ("the bot's jet never moved (no 'first State shown'): it is asleep, and its missiles drop their target at once. "
          'Wake it with --world-event, see docs/agents/bot.md')
FLAK_PLAYED = re.compile(r'flak: plays a burst')
NO_FLAK = "no flak burst of --flak was played (no 'flak: plays a burst'): none came in time, or the game left out every effect"
NOT_WOKEN = ("warning: these options use the bot's jet and none wakes it (--world-event awake,A,SLOT,MEMBER,1). In a flight that "
             'starts later it sleeps, see docs/agents/bot.md')
BOT_OPTIONS = '--bot-options='


def is_problem(line, options=''):
    jet = PLAYERS_GUN.search(line)
    if jet:
        aimed = re.findall(r'--gun-fire[ =](\w),(\d+),(\d+),', options)
        return (jet[1], int(jet[2]), int(jet[3])) in [(k, int(a), int(b)) for k, a, b in aimed]
    keys = KEYS.search(line)
    if keys:
        return keys[1] != keys[2]
    stream = STREAM.search(line)
    if stream:   # nothing applied is only wrong when states came in and were dropped
        return any(int(n) for n in re.findall(r'(?:^|, )(\d+) (?!events)', stream[1]))
    return any(p.search(line) for p in (OTHER_MISSION, REFUSED, ERROR))


def uses_bot_jet(options):
    words = options.split()
    return bool({'--jet', '--jet-lock', '--launch-hit'} & set(words)) or ('--launch' in words and '--launch-shooter' not in words)


def problems(text, options=''):
    found = [line for line in text.splitlines() if is_problem(line, options)]
    if uses_bot_jet(options) and not SHOWN.search(text):
        found.insert(0, ASLEEP)
    if '--flak' in options.split() and not FLAK_PLAYED.search(text):
        found.insert(0, NO_FLAK)
    return found


def main(args):
    paths = [a for a in args if not a.startswith(BOT_OPTIONS)]
    given = [a[len(BOT_OPTIONS):] for a in args if a.startswith(BOT_OPTIONS)]
    options = ' '.join(given)
    if given and not paths:
        if uses_bot_jet(options) and ' awake,A,' not in options:
            print(NOT_WOKEN)
        return 0
    if not paths:
        print(__doc__)
        return 2
    bad = False
    for path in paths:
        with open(path, encoding='utf-8', errors='replace') as fh:
            found = problems(fh.read(), options)
        print(f'{path}: {len(found)} problem(s)' if found else f'{path}: ok')
        for line in found[:10]:
            print('  ' + line[:200])
        bad = bad or bool(found)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
