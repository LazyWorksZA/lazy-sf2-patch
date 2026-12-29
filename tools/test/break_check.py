"""Shows that tests can fail: breaks the code on purpose, one break at a time, and names the checks that go red.

  python tools/test/break_check.py breaks.json --group "missile end" --checks "launch decision"

breaks.json is a list of {"name", "file", "old", "new"}; file is relative to the repo, old must be in it exactly once.
Keep it outside the repo. For each break it builds lazysf2-net-tests (warnings are not errors then), runs the group and
restores the file; at the end it builds the restored code again. --checks limits the report to the checks whose text
contains it. A check that depends on timing can go red by chance, so leave those groups out. Exit code 0 only if every
break built and turned a check red, and every check went red at least once.
"""
import argparse
import json
import os
import re
import subprocess
import sys

BACKUP = '.unbroken'  # next to the broken file: its original, for when this program is killed
TEST_LIMIT_S = 300
REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))


def checks_of(output, text):
    """The green and red checks whose text contains text, or None if the program did not reach its last line."""
    if not re.search(r'^(ALL PASSED|FAILED \(\d+\))\s*$', output, re.M):
        return None
    ok = re.findall(r'^\s*\[ok\] (.*?)\s*$', output, re.M)
    red = re.findall(r'^\s*\[FAIL\] (.*?)\s+\{.*$', output, re.M)
    return {c for c in ok if text in c}, {c for c in red if text in c}


def broken(item):
    """The file's bytes as they are, and with the break in them."""
    with open(item['file'], 'rb') as f:
        original = f.read()
    old, new = item['old'], item['new']
    if b'\r\n' in original:
        old, new = (t.replace('\r\n', '\n').replace('\n', '\r\n') for t in (old, new))
    count = original.count(old.encode('utf-8'))
    if count != 1:
        raise SystemExit(f"{item['name']}: its old text is {count} times in {item['file']}, not once")
    return original, original.replace(old.encode('utf-8'), new.encode('utf-8'))


def write(path, data):
    with open(path, 'wb') as f:
        f.write(data)


def run(breaks, text, build, test, say):
    """build(relaxed) gives the build's error text, '' if it built (relaxed: warnings are not errors); test() gives the
    test program's output."""
    for item in breaks:
        if os.path.exists(item['file'] + BACKUP):
            raise SystemExit(f"an earlier run was killed: put {item['file']}{BACKUP} back over the file, or delete it")
        broken(item)
    if error := build(False):
        raise SystemExit('the code does not build as it is:\n' + error)
    before = checks_of(test(), '')
    if before is None or before[1]:
        raise SystemExit('the tests are not green as they are')
    never = {c for c in before[0] if text in c}
    if not never:
        raise SystemExit(f"no check contains '{text}'")
    good = True
    try:
        for item in breaks:
            original, changed = broken(item)
            try:
                write(item['file'] + BACKUP, original)
                write(item['file'], changed)
                error = build(True)
                result = None if error else checks_of(test(), text)
            finally:
                write(item['file'], original)
                os.remove(item['file'] + BACKUP)
            if error:
                say(f"{item['name']}: DOES NOT BUILD")
                for line in error.splitlines()[:5]:
                    say('  ' + line)
            elif result is None:
                say(f"{item['name']}: the test program STOPPED EARLY")
            elif not result[1]:
                say(f"{item['name']}: NOTHING red")
            else:
                say(f"{item['name']}: {len(result[1])} red")
                for check in sorted(result[1]):
                    say('  ' + check)
                never -= result[1]
                continue
            good = False
    finally:
        error = build(False)
    if error:
        say('the restored code DOES NOT BUILD: build it again before you use the test program')
        good = False
    if never:
        say(f'never red ({len(never)}):')
        for check in sorted(never):
            say('  ' + check)
    return 0 if good and not never else 1


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('breaks')
    p.add_argument('--group', required=True, help='as for lazysf2-net-tests --group')
    p.add_argument('--checks', default='', help='only the checks whose text contains this')
    a = p.parse_args()
    with open(a.breaks, encoding='utf-8') as f:
        breaks = json.load(f)
    for item in breaks:
        item['file'] = os.path.join(REPO, item['file'])

    # cl adds _CL_ after its own options, so an unused parameter in broken code does not stop the build.
    # Only for the broken builds: the last build compiles the same files again, with warnings as errors.
    relaxed_env = dict(os.environ, _CL_='/WX-')
    release = os.path.join(REPO, 'build', 'Release')

    def build(relaxed):
        r = subprocess.run(['pwsh', '-NoProfile', '-File', os.path.join(REPO, 'build.ps1'), '-Target', 'lazysf2-net-tests'],
                           env=relaxed_env if relaxed else None, capture_output=True, text=True, encoding='utf-8', errors='replace')
        if r.returncode == 0:
            return ''
        lines = (r.stdout + r.stderr).splitlines()
        return '\n'.join([x.strip() for x in lines if re.search(r'\berror\b', x)] or lines[-5:])

    def test():
        try:
            r = subprocess.run([os.path.join(release, 'tools', 'lazysf2-net-tests.exe'), '--group', a.group], cwd=release,
                               capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=TEST_LIMIT_S)
        except subprocess.TimeoutExpired:
            return ''  # counts as stopped early
        return r.stdout

    return run(breaks, a.checks, build, test, lambda line: print(line, flush=True))


if __name__ == '__main__':
    sys.exit(main())
