"""Checks that the multiplayer files and the trackers (LAZYSF2_MP_SOURCES and LAZYSF2_TRACKER_SOURCES in CMakeLists.txt)
reach hooks only through src/hooks/mp_hooks.h: no MH_* call, no create_and_enable, and every detour starts with the guard.

A detour is a function defined with a calling convention keyword (__fastcall, __cdecl, __stdcall) or one whose address is
passed as a detour (reinterpret_cast<void*>(&name...)). Its first statement must declare a DetourGuard. A game-held
callback that is not a hook is listed in CALLBACK_ALLOW with the reason.

Run: python -I tools/test/test_mp_hooks.py   (from the repo root; no build needed)
"""
import os
import re
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SRC = os.path.join(ROOT, 'src')

# file name -> function names that carry a calling convention but are not hooks
CALLBACK_ALLOW = {}


def group_files():
    with open(os.path.join(ROOT, 'CMakeLists.txt'), encoding='utf-8') as fh:
        cmake = fh.read()
    files = []
    for name in ('LAZYSF2_MP_SOURCES', 'LAZYSF2_TRACKER_SOURCES'):
        m = re.search(r'set\(' + name + r'\s*(.*?)\n\)', cmake, re.S)
        assert m, name
        files += re.findall(r'(src/[\w/.]+\.cpp)', m.group(1))
    assert len(files) > 30
    return files


def strip_comments(text):
    """Blanks // and /* */ comments and string and char literals, keeping the line structure."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('//', i):
            while i < n and text[i] != '\n':
                out.append(' ')
                i += 1
        elif text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', text[i:j]))
            i = j
        elif c in '"\'':
            j = i + 1
            while j < n and text[j] != c and text[j] != '\n':
                j += 2 if text[j] == '\\' else 1
            out.append(c + ' ' * (j - i - 1) + (c if j < n and text[j] == c else ''))
            i = j + 1
        else:
            out.append(c)
            i += 1
    return ''.join(out)


CONV_DEF = re.compile(r'\b(?:__fastcall|__cdecl|__stdcall)\s+(\w+)\s*\([^;{]*\)\s*(?:noexcept\s*)?\{')
DETOUR_REF = re.compile(r'reinterpret_cast<void\*>\(\s*&\s*(\w+)(?!\w|\s*##)')
FIRST_STMT = re.compile(r'\s*(?:mp::)?DetourGuard\s+\w+\s*;')


def body_start(code, name):
    """Index just after the opening brace of every definition of name."""
    starts = []
    for m in re.finditer(r'\b' + re.escape(name) + r'\s*(?:<[^>;{]*>)?\s*\(', code):
        depth, i = 1, m.end()
        while i < len(code) and depth:
            depth += {'(': 1, ')': -1}.get(code[i], 0)
            i += 1
        rest = re.match(r'\s*(?:noexcept\s*)?\{', code[i:])
        if rest and code[m.start() - 1:m.start()] not in ('.', '>') and not code[:m.start()].rstrip().endswith(('return', '=')):
            starts.append(i + rest.end())
    return starts


class MpHooks(unittest.TestCase):
    def setUp(self):
        self.files = {}
        for f in group_files():
            with open(os.path.join(ROOT, f), encoding='utf-8', errors='replace') as fh:
                raw = fh.read()
            self.files[f] = strip_comments(raw)

    def test_no_direct_hook_calls(self):
        bad = []
        for f, code in self.files.items():
            for m in re.finditer(r'\bMH_\w+|\bcreate_and_enable\b', code):
                bad.append('%s:%d: %s' % (f, code.count('\n', 0, m.start()) + 1, m.group(0)))
        self.assertEqual([], bad)

    def test_every_detour_starts_with_the_guard(self):
        bad = []
        detours = 0
        names = set()
        for f, code in self.files.items():
            found = {m.group(1) for m in CONV_DEF.finditer(code)} | set(DETOUR_REF.findall(code))
            names |= found - set(CALLBACK_ALLOW.get(os.path.basename(f), ()))
        for name in sorted(names):
            defined = False
            for f, code in self.files.items():  # a file may hook another file's detour
                for s in body_start(code, name):
                    defined = True
                    detours += 1
                    if not FIRST_STMT.match(code, s):
                        bad.append('%s:%d: detour %s does not start with a DetourGuard' % (f, code.count('\n', 0, s) + 1, name))
            if not defined:
                bad.append('no definition found for detour %s' % name)
        self.assertEqual([], bad)
        self.assertGreater(detours, 30)  # the check found the detours at all


if __name__ == '__main__':
    unittest.main()
