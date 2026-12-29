"""Tests for break_check.py, with a stand-in for the build and the test program.

Run: python -I tools/test/test_break_check.py
"""
import importlib.util
import os
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('break_check', os.path.join(HERE, 'break_check.py'))
bc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bc)

GREEN = '  [ok] sum: two and two\n  [ok] sum: none\n  [ok] other: x\nALL PASSED\n'


class BreakCheck(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.file = os.path.join(temp.name, 'sum.h')
        self.original = b'int sum(int a, int b) {\r\n    return a + b;\r\n}\r\n'
        with open(self.file, 'wb') as f:
            f.write(self.original)
        self.lines = []
        self.builds = []
        self.relaxed = []

    def read(self):
        with open(self.file, 'rb') as f:
            return f.read()

    def fake_build(self, relaxed):
        text = self.read()
        self.relaxed.append(relaxed)
        self.builds.append(text)
        return 'error C2065: nope' if b'nope' in text else ''

    def fake_test(self):
        text = self.read()
        if b'a - b' in text:
            return GREEN.replace('[ok] sum: two and two', '[FAIL] sum: two and two  {group: g; t.cpp:1; t=0.0 s}')
        if b'crash' in text:
            return '  [ok] sum: two and two\n'
        return GREEN

    def run_breaks(self, *breaks, checks='sum:'):
        items = [{'name': n, 'file': self.file, 'old': o, 'new': w} for n, o, w in breaks]
        return bc.run(items, checks, self.fake_build, self.fake_test, self.lines.append)

    def test_names_the_checks_each_break_turns_red(self):
        self.run_breaks(('minus', 'a + b', 'a - b'))
        text = '\n'.join(self.lines)
        self.assertIn('minus: 1 red', text)
        self.assertIn('sum: two and two', text)

    def test_names_the_checks_that_never_went_red_and_fails(self):
        self.assertEqual(self.run_breaks(('minus', 'a + b', 'a - b')), 1)
        self.assertEqual(self.lines[-2:], ['never red (1):', '  sum: none'])

    def test_passes_when_every_check_went_red(self):
        self.assertEqual(self.run_breaks(('minus', 'a + b', 'a - b'), checks='two and'), 0)

    def test_a_break_that_turns_nothing_red_fails(self):
        self.assertEqual(self.run_breaks(('minus', 'a + b', 'a - b'), ('swap', 'a + b', 'b + a'), checks='two and'), 1)
        self.assertIn('swap: NOTHING red', self.lines)

    def test_a_break_that_does_not_build_fails_and_says_why(self):
        self.assertEqual(self.run_breaks(('minus', 'a + b', 'a - b'), ('bad', 'a + b', 'nope'), checks='two and'), 1)
        self.assertIn('bad: DOES NOT BUILD', self.lines)
        self.assertIn('  error C2065: nope', self.lines)

    def test_a_test_program_that_stops_early_is_not_a_red_check(self):
        self.assertEqual(self.run_breaks(('stop', 'a + b', 'crash'), checks='two and'), 1)
        self.assertIn('stop: the test program STOPPED EARLY', self.lines)

    def test_the_file_is_restored_and_built_again(self):
        self.run_breaks(('minus', 'a + b', 'a - b'), ('bad', 'a + b', 'nope'))
        self.assertEqual(self.read(), self.original)
        self.assertEqual(self.builds[-1], self.original)

    def test_the_file_is_restored_when_the_run_is_stopped(self):
        def stop():
            if b'a - b' in self.read():
                raise KeyboardInterrupt
            return GREEN
        with self.assertRaises(KeyboardInterrupt):
            bc.run([{'name': 'minus', 'file': self.file, 'old': 'a + b', 'new': 'a - b'}], '', self.fake_build, stop, self.lines.append)
        self.assertEqual(self.read(), self.original)

    def test_the_original_is_on_disk_while_the_file_is_broken(self):
        def look():
            if b'a - b' in self.read():
                with open(self.file + bc.BACKUP, 'rb') as f:
                    self.lines.append(f.read())
            return GREEN
        self.fake_test = look
        self.run_breaks(('minus', 'a + b', 'a - b'))
        self.assertIn(self.original, self.lines)
        self.assertFalse(os.path.exists(self.file + bc.BACKUP))

    def test_nothing_runs_while_a_killed_run_left_its_backup(self):
        with open(self.file + bc.BACKUP, 'wb') as f:
            f.write(self.original)
        with self.assertRaises(SystemExit):
            self.run_breaks(('minus', 'a + b', 'a - b'))
        self.assertEqual(self.builds, [])
        self.assertTrue(os.path.exists(self.file + bc.BACKUP))

    def test_warnings_are_errors_again_in_the_first_and_last_build(self):
        self.run_breaks(('minus', 'a + b', 'a - b'), ('swap', 'a + b', 'b + a'))
        self.assertEqual(self.relaxed, [False, True, True, False])

    def test_a_last_build_that_fails_is_a_failure(self):
        real = self.fake_build
        self.fake_build = lambda relaxed: real(relaxed) or ('LNK1104' if len(self.builds) == 3 else '')
        self.assertEqual(self.run_breaks(('minus', 'a + b', 'a - b'), checks='two and'), 1)
        self.assertIn('the restored code DOES NOT BUILD: build it again before you use the test program', self.lines)

    def test_a_break_over_two_lines_matches_a_crlf_file(self):
        self.run_breaks(('body', '{\n    return a + b;\n', '{\n    return a - b;\n'))
        self.assertIn(b'{\r\n    return a - b;\r\n', self.builds[1])

    def test_old_text_must_be_there_once_before_anything_is_built(self):
        for old in ('a * b', 'int'):
            with self.assertRaises(SystemExit):
                self.run_breaks(('minus', 'a + b', 'a - b'), ('x', old, ''))
        self.assertEqual(self.builds, [])

    def test_nothing_is_broken_when_the_tests_are_red_already_or_no_check_matches(self):
        with self.assertRaises(SystemExit):
            self.run_breaks(('minus', 'a + b', 'a - b'), checks='no such check')
        self.fake_test = lambda: GREEN.replace('[ok] other: x', '[FAIL] other: x  {g}')
        with self.assertRaises(SystemExit):
            self.run_breaks(('minus', 'a + b', 'a - b'))
        self.assertEqual(self.read(), self.original)
        self.assertEqual(set(self.builds), {self.original})


if __name__ == '__main__':
    unittest.main()
