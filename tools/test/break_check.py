"""Shows that tests can fail: breaks the code on purpose, one break at a time, and names the checks that go red.

  python tools/test/break_check.py breaks.json --group "missile end" --checks "launch decision"

breaks.json is a list of {"name", "file", "old", "new"}; file is relative to the repo, old must be in it exactly once.
Keep it outside the repo. For each break it builds lazysf2-net-tests (warnings are not errors then), runs the group and
restores the file; at the end it builds the restored code again. --checks limits the report to the checks whose text
contains it. A measured value may differ in a check's text from run to run. A check that depends on timing can go red by chance, so leave those groups out. Exit code 0 only if every
break built and turned a check red, and every check went red at least once.

--one-build is for many breaks: it puts them all into one build, each behind a switch, and runs the group once per
break. Each old and new must then be a whole expression, or whole statements that end in ";" (new may be empty) and
declare nothing that later code uses. The old text of a break may be that of another one, or inside it; two may not
cross. It stops if the breaks do not build together, or if the checks differ while they are off. It does not suit code
that is evaluated at compile time. Two things to look out for: an old and a new of different types become one type (give
new a cast to the type of old), and after an "if" without braces, old may be only one statement.
"""
import argparse
import contextlib
import json
import os
import re
import subprocess
import sys

BACKUP = '.unbroken'  # next to the broken file: its original, for when this program is killed
TEST_LIMIT_S = 300
SWITCH = b'''#ifndef LZ_BREAK_CHECK
#define LZ_BREAK_CHECK
#pragma warning(push)
#pragma warning(disable : 4996)
#include <cstdlib>
inline bool lz_break(int k) {
    static const int on = std::getenv("LZ_BREAK") ? std::atoi(std::getenv("LZ_BREAK")) : 0;
    return k == on;
}
#pragma warning(pop)
#endif
'''
COMMENT_OR_STRING = re.compile(rb'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)
LABEL = re.compile(rb'(?:^|[;{}])\s*(?:case\b|[A-Za-z_]\w*\s*:(?!:))')
NUMBER = re.compile(r'(?<![\w.])-?\d+(?:\.\d+)?')  # as in net-tests-loop.ps1
BOM = b'\xef\xbb\xbf'
REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))


def checks_of(output, text):
    """The green and red checks whose text contains text, or None if the program did not reach its last line."""
    if not re.search(r'^(ALL PASSED|FAILED \(\d+\))\s*$', output, re.M):
        return None
    ok = re.findall(r'^\s*\[ok\] (.*?)\s*$', output, re.M)
    red = re.findall(r'^\s*\[FAIL\] (.*?)\s+\{.*$', output, re.M)
    return {c for c in ok if text in c}, {c for c in red if text in c}


def without_values(checks):
    """The texts with # for each number: a measured value is another one in each run."""
    return {NUMBER.sub('#', c) for c in checks}


def went_red(red, known):
    """Those of known, the green checks of the unbroken code, that are red. Without the same text, it is the one check that
    differs only in its numbers; if several do, none, so that a check is never cleared by mistake."""
    found = red & known
    for check in red - known:
        alike = [c for c in known if NUMBER.sub('#', c) == NUMBER.sub('#', check)]
        if len(alike) == 1:
            found.add(alike[0])
    return found


def located(item):
    """The file's bytes, and the old and new text as bytes with the file's line ends."""
    with open(item['file'], 'rb') as f:
        original = f.read()
    old, new = item['old'], item['new']
    if b'\r\n' in original:
        old, new = (t.replace('\r\n', '\n').replace('\n', '\r\n') for t in (old, new))
    old, new = old.encode('utf-8'), new.encode('utf-8')
    count = original.count(old)
    if count != 1:
        raise SystemExit(f"{item['name']}: its old text is {count} times in {item['file']}, not once")
    return original, old, new


def broken(item):
    """The file's bytes as they are, and with the break in them."""
    original, old, new = located(item)
    return original, original.replace(old, new)


def switched(breaks):
    """{file: (its bytes, its bytes with every break in them)}; break k (from 1) acts only while LZ_BREAK is k."""
    files = {}
    for k, item in enumerate(breaks, 1):
        original, old, new = located(item)
        if old.rstrip().endswith(b';') and LABEL.search(COMMENT_OR_STRING.sub(b' ', old)):
            raise SystemExit(f"{item['name']}: a label in its old text would jump past the switch; leave the label out")
        start = original.index(old)
        files.setdefault(item['file'], (original, {}))[1].setdefault((start, start + len(old)), []).append((k, new))
    result = {}
    for file, (original, spans) in files.items():
        def render(lo, hi, inside):
            """original[lo:hi] with the breaks inside it, the outer ones first in the list."""
            out = b''
            while inside:
                (start, stop), choices = inside[0]
                nested = [s for s in inside[1:] if s[0][0] < stop]
                if any(s[0][1] > stop for s in nested):
                    raise SystemExit(f"{breaks[choices[0][0] - 1]['name']}: its old text crosses that of another break")
                code = render(start, stop, nested)
                statement = original[start:stop].rstrip().endswith(b';')
                form = b'if (lz_break(%d)) { %s } else { %s }' if statement else b'(lz_break(%d) ? (%s) : (%s))'
                for k, new in reversed(choices):
                    code = form % (k, new, code)
                out += original[lo:start] + code
                lo, inside = stop, inside[1 + len(nested):]
            return out + original[lo:hi]

        out = render(0, len(original), sorted(spans.items(), key=lambda s: (s[0][0], -s[0][1])))
        bom = BOM if out.startswith(BOM) else b''
        result[file] = original, bom + SWITCH + out[len(bom):]
    return result


def write(path, data):
    with open(path, 'wb') as f:
        f.write(data)


@contextlib.contextmanager
def changed_files(files):
    """Holds {file: (original, changed)} changed on disk, each original next to it."""
    try:
        for file, (original, changed) in files.items():
            write(file + BACKUP, original)
            write(file, changed)
        yield
    finally:
        failed = None
        for file, (original, _) in files.items():
            try:
                write(file, original)
                if os.path.exists(file + BACKUP):
                    os.remove(file + BACKUP)
            except OSError as e:  # its backup stays
                failed = e
        if failed:
            raise failed


def one_at_a_time(breaks, build, test):
    """For each break: it, the build's error text and the test program's output."""
    for item in breaks:
        with changed_files({item['file']: broken(item)}):
            error = build(True)
            output = '' if error else test()
        yield item, error, output


def in_one_build(files, breaks, before, build, test):
    """As one_at_a_time, from one build of files, which switched() made. before: the checks of the unbroken code."""
    with changed_files(files):
        if error := build(True):
            raise SystemExit('the breaks do not build together:\n' + error)
        off = checks_of(test(), '')
        if off is None or [without_values(x) for x in off] != [without_values(x) for x in before]:
            raise SystemExit('the breaks change the code also while they are off: give whole expressions or statements')
        for k, item in enumerate(breaks, 1):
            yield item, '', test(k)


def run(breaks, text, build, test, say, one_build=False):
    """build(relaxed) gives the build's error text, '' if it built (relaxed: warnings are not errors); test() gives the
    test program's output, and test(k) its output with break k of a one-build run on."""
    breaks = [dict(item, file=os.path.normcase(os.path.realpath(item['file']))) for item in breaks]
    for item in breaks:
        if os.path.exists(item['file'] + BACKUP):
            raise SystemExit(f"an earlier run was killed: put {item['file']}{BACKUP} back over the file, or delete it")
        broken(item)
    files = switched(breaks) if one_build else None
    if error := build(False):
        raise SystemExit('the code does not build as it is:\n' + error)
    before = checks_of(test(), '')
    if before is None or before[1]:
        raise SystemExit('the tests are not green as they are')
    never = {c for c in before[0] if text in c}
    if not never:
        raise SystemExit(f"no check contains '{text}'")
    good = True
    results = in_one_build(files, breaks, before, build, test) if one_build else one_at_a_time(breaks, build, test)
    try:
        for item, error, output in results:
            result = checks_of(output, text)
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
                never -= went_red(result[1], before[0])
                continue
            good = False
    finally:
        results.close()  # restores the files if the loop above stopped early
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
    p.add_argument('--one-build', action='store_true', help='all breaks in one build (see above)')
    a = p.parse_args()
    with open(a.breaks, encoding='utf-8') as f:
        breaks = json.load(f)
    for item in breaks:
        item['file'] = os.path.join(REPO, item['file'])

    # cl adds _CL_ after its own options, so an unused parameter in broken code does not stop the build.
    # A function that no longer returns (C4715) is an error there: what it gives is undefined.
    # Only for the broken builds: the last build compiles the same files again, with warnings as errors.
    relaxed_env = dict(os.environ, _CL_='/WX- /we4715')
    release = os.path.join(REPO, 'build', 'Release')

    def build(relaxed):
        r = subprocess.run(['pwsh', '-NoProfile', '-File', os.path.join(REPO, 'build.ps1'), '-Target', 'lazysf2-net-tests'],
                           env=relaxed_env if relaxed else None, capture_output=True, text=True, encoding='utf-8', errors='replace')
        if r.returncode == 0:
            return ''
        lines = (r.stdout + r.stderr).splitlines()
        return '\n'.join([x.strip() for x in lines if re.search(r'\berror\b', x)] or lines[-5:])

    def test(on=0):
        try:
            r = subprocess.run([os.path.join(release, 'tools', 'lazysf2-net-tests.exe'), '--group', a.group], cwd=release,
                               capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=TEST_LIMIT_S,
                               env=dict(os.environ, LZ_BREAK=str(on)))
        except subprocess.TimeoutExpired:
            return ''  # counts as stopped early
        return r.stdout

    return run(breaks, a.checks, build, test, lambda line: print(line, flush=True), a.one_build)


if __name__ == '__main__':
    sys.exit(main())
