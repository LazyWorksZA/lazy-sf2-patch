"""Finds the lines in lazysf2.log that say a multiplayer test flight did not test what it should: the game refused the host's
aircraft or radars, or the mod logged an error. Exit code 1 if there are any.

Run: python -I tools/test/flight_log.py <lazysf2.log> [more logs]
"""
import re
import sys

KEYS = re.compile(r'world: key table \d+ from the host: (\d+) of (\d+) keys match')
OTHER_MISSION = re.compile(r'world: key table \d+ from the host is for mission .* not ours')
STREAM = re.compile(r'world: stream: 0 states applied, (.*)')
REFUSED = re.compile(r'radar state: .*: REFUSED')
ERROR = re.compile(r'\bERR\b')


def is_problem(line):
    keys = KEYS.search(line)
    if keys:
        return keys[1] != keys[2]
    stream = STREAM.search(line)
    if stream:   # nothing applied is only wrong when states came in and were dropped
        return any(int(n) for n in re.findall(r'(?:^|, )(\d+) (?!events)', stream[1]))
    return any(p.search(line) for p in (OTHER_MISSION, REFUSED, ERROR))


def problems(text):
    return [line for line in text.splitlines() if is_problem(line)]


def main(paths):
    if not paths:
        print(__doc__)
        return 2
    bad = False
    for path in paths:
        with open(path, encoding='utf-8', errors='replace') as fh:
            found = problems(fh.read())
        print(f'{path}: {len(found)} problem(s)' if found else f'{path}: ok')
        for line in found[:10]:
            print('  ' + line[:200])
        bad = bad or bool(found)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
