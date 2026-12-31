"""Tests for break_check.py, with a stand-in for the build and the test program.

Run: python -I tools/test/test_break_check.py
"""
import importlib.util
import os
import re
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

    # --one-build: the stand-in for the test program does what the switches in the code do.
    def switched(self, on):
        text = self.read().decode()
        while m := re.search(r'\(lz_break\((\d+)\)(?!.*lz_break\() \? \((.*?)\) : \((.*?)\)\)|if \(lz_break\((\d+)\)\)(?!.*lz_break\() \{ (.*?) \} else \{ (.*?) \}', text, re.S):
            k, new, old = m.groups()[:3] if m[1] else m.groups()[3:]
            text = text[:m.start()] + (new if on == int(k) else old) + text[m.end():]
        return text

    def run_one_build(self, *breaks, checks='sum:', test=None):
        def fake_test(on=0):
            self.ran.append(on)
            text = self.switched(on)
            if 'a - b' in text:
                return GREEN.replace('[ok] sum: two and two', '[FAIL] sum: two and two  {group: g; t.cpp:1; t=0.0 s}')
            return GREEN.replace('[ok] sum: none', '[FAIL] sum: none  {g}') if 'return 7' in text else GREEN
        self.ran = []
        items = [{'name': n, 'file': self.file, 'old': o, 'new': w} for n, o, w in breaks]
        return bc.run(items, checks, self.fake_build, test or fake_test, self.lines.append, one_build=True)

    def test_one_build_has_every_break(self):
        self.original = b'int sum(int a, int b) {\n    if (!a) return b;\n    return a + b;\n}\n'
        bc.write(self.file, self.original)
        self.assertEqual(self.run_one_build(('minus', 'a + b', 'a - b'), ('seven', 'return b;', 'return 7;')), 0)
        self.assertEqual(self.relaxed, [False, True, False])
        self.assertEqual(self.ran, [0, 0, 1, 2])
        self.assertEqual(self.lines, ['minus: 1 red', '  sum: two and two', 'seven: 1 red', '  sum: none'])
        self.assertEqual(self.read(), self.original)
        self.assertFalse(os.path.exists(self.file + bc.BACKUP))

    def test_one_build_breaks_the_same_text_in_two_ways(self):
        self.run_one_build(('minus', 'a + b', 'a - b'), ('swap', 'a + b', 'b + a'))
        self.assertIn(b'(lz_break(1) ? (a - b) : ((lz_break(2) ? (b + a) : (a + b))))', self.builds[1])

    def test_one_build_has_a_break_inside_the_text_of_another(self):
        for breaks in ((('minus', 'a + b', 'a - b'), ('seven', 'return a + b;', 'return 7;')),
                       (('seven', 'return a + b;', 'return 7;'), ('minus', 'a + b', 'a - b'))):
            self.lines = []
            self.assertEqual(self.run_one_build(*breaks), 0)
            self.assertEqual(set(self.lines), {'minus: 1 red', '  sum: two and two', 'seven: 1 red', '  sum: none'})

    def test_one_build_refuses_texts_that_cross(self):
        with self.assertRaises(SystemExit):
            self.run_one_build(('one', 'return a', 'return b'), ('two', 'a + b', 'a - b'))
        self.assertEqual(self.builds, [])

    def second_file(self):
        """A second file, and one break in each file; the second file's name in another spelling."""
        other = os.path.join(os.path.dirname(self.file), 'two.h')
        bc.write(other, b'return x;\n')
        spelled = os.path.join(os.path.dirname(self.file), '.', 'two.h')
        return other, [{'name': 'minus', 'file': self.file, 'old': 'a + b', 'new': 'a - b'},
                       {'name': 'y', 'file': other, 'old': 'return x;', 'new': 'return y;'},
                       {'name': 'z', 'file': spelled, 'old': 'x', 'new': 'z'}]

    def test_one_build_in_two_files_stopped_during_a_break(self):
        other, items = self.second_file()
        seen = []

        def stop(on=0):
            if on == 2:
                for file in (self.file, other):
                    with open(file, 'rb') as f, open(file + bc.BACKUP, 'rb') as b:
                        seen.append((f.read(), b.read()))
                raise KeyboardInterrupt
            return GREEN
        with self.assertRaises(KeyboardInterrupt):
            bc.run(items, 'sum:', self.fake_build, stop, self.lines.append, one_build=True)
        self.assertIn(b'(lz_break(1) ? (a - b)', seen[0][0])
        self.assertIn(b'if (lz_break(2)) { return y; }', seen[1][0])
        self.assertIn(b'(lz_break(3) ? (z) : (x))', seen[1][0])  # one file, in two spellings
        self.assertEqual([b for _, b in seen], [self.original, b'return x;\n'])
        self.assertEqual(self.read(), self.original)
        with open(other, 'rb') as f:
            self.assertEqual(f.read(), b'return x;\n')
        self.assertEqual([f for f in os.listdir(os.path.dirname(self.file)) if f.endswith(bc.BACKUP)], [])
        self.assertEqual(self.relaxed, [False, True, False])

    def test_a_file_that_cannot_be_restored_does_not_keep_the_others_broken(self):
        other, items = self.second_file()
        real = bc.write

        def write(path, data):
            if os.path.basename(path) == 'sum.h' and data == self.original:
                raise PermissionError(path)
            real(path, data)
        self.addCleanup(setattr, bc, 'write', real)
        bc.write = write
        with self.assertRaises(PermissionError):
            bc.run(items, 'sum:', self.fake_build, lambda on=0: GREEN, self.lines.append, one_build=True)
        with open(other, 'rb') as f:
            self.assertEqual(f.read(), b'return x;\n')
        self.assertFalse(os.path.exists(other + bc.BACKUP))
        self.assertTrue(os.path.exists(self.file + bc.BACKUP))

    def test_one_build_over_two_lines_of_a_crlf_file(self):
        self.run_one_build(('body', 'return a + b;\n}', 'return a - b;\n}'), ('minus', 'a + b', 'a - b'))
        self.assertIn(b'(return a - b;\r\n})', self.builds[1])

    def test_one_build_refuses_a_label(self):
        for label in ('case 1:', 'default:', 'again:', '// why\n case 1:', '/* why */ case 1:'):
            bc.write(self.file, b'x; ' + label.encode() + b' return 5;\n')
            for old in (label + ' return 5;', 'x; ' + label + ' return 5;'):
                with self.assertRaises(SystemExit):
                    self.run_one_build(('label', old, ''))
        self.assertEqual(self.builds, [])
        for line in ('y = std::max(a ? b : c, 1);', 'LOG("lost; peer: %d", id);', 'f();  // then; so: g();'):
            self.builds = []
            bc.write(self.file, line.encode())
            self.run_one_build(('no label', line, ''))
            self.assertEqual(len(self.builds), 3)

    def test_one_build_stops_if_a_check_is_missing_while_the_breaks_are_off(self):
        def test(on=0):
            return GREEN.replace('  [ok] sum: none\n', '') if b'lz_break' in self.read() else GREEN
        with self.assertRaises(SystemExit):
            self.run_one_build(('minus', 'a + b', 'a - b'), test=test)

    def test_one_build_stops_if_a_break_acts_while_it_is_off(self):
        def test(on=0):  # as when the text was only a part of an expression
            return GREEN.replace('[ok] sum: none', '[FAIL] sum: none  {g}') if b'lz_break' in self.read() else GREEN
        with self.assertRaises(SystemExit):
            self.run_one_build(('minus', 'a + b', 'a - b'), test=test)
        self.assertEqual(self.read(), self.original)
        self.assertEqual(self.builds[-1], self.original)

    def test_one_build_that_does_not_build_stops_and_restores(self):
        with self.assertRaises(SystemExit) as e:
            self.run_one_build(('minus', 'a + b', 'a - b'), ('bad', 'int b', 'nope'))
        self.assertIn('error C2065: nope', str(e.exception))
        self.assertEqual(self.read(), self.original)
        self.assertEqual(self.builds[-1], self.original)

    def run_with_values(self, green, red):
        """Runs one break; the unbroken code gives green, the broken code red."""
        test = lambda: (red if b'a - b' in self.read() else green) + 'ALL PASSED\n'
        items = [{'name': 'minus', 'file': self.file, 'old': 'a + b', 'new': 'a - b'}]
        return bc.run(items, '', self.fake_build, test, self.lines.append)

    def test_a_measured_value_in_the_text_does_not_split_a_check(self):
        self.assertEqual(self.run_with_values('  [ok] Bye after 400 ms\n', '  [FAIL] Bye after 120.5 ms  {g}\n'), 0)
        self.assertNotIn('never red', '\n'.join(self.lines))

    def test_checks_that_differ_only_in_a_number_stay_apart(self):
        code = self.run_with_values('  [ok] client 1 gets in\n  [ok] client 2 gets in\n',
                                    '  [FAIL] client 1 gets in  {g}\n  [ok] client 2 gets in\n')
        self.assertEqual(code, 1)
        self.assertEqual(self.lines[-2:], ['never red (1):', '  client 2 gets in'])

    def test_checks_with_the_same_words_are_told_apart_by_their_order(self):
        code = self.run_with_values('  [ok] took 4 ms\n  [ok] took 5 ms\n', '  [FAIL] took 5 ms  {g}\n  [ok] took 6 ms\n')
        self.assertEqual(code, 1)
        self.assertEqual(self.lines[-2:], ['never red (1):', '  took 5 ms'])

    def test_checks_with_the_same_words_and_value_are_two_checks(self):
        code = self.run_with_values('  [ok] took 4 ms\n  [ok] took 4 ms\n', '  [FAIL] took 9 ms  {g}\n  [ok] took 4 ms\n')
        self.assertEqual(code, 1)
        self.assertEqual(self.lines[-2:], ['never red (1):', '  took 4 ms'])

    def test_a_red_check_that_the_unbroken_code_does_not_print_clears_no_other(self):
        code = self.run_with_values('  [ok] client 1 gets in\n', '  [ok] client 1 gets in\n  [FAIL] client 2 gets in  {g}\n')
        self.assertEqual(code, 1)
        self.assertIn('never red (1):', self.lines)

    def test_when_one_of_several_is_missing_none_is_cleared(self):
        code = self.run_with_values('  [ok] took 4 ms\n  [ok] took 5 ms\n', '  [FAIL] took 5 ms  {g}\n')
        self.assertEqual(code, 1)
        self.assertIn('never red (2):', self.lines)

    def test_a_check_in_a_loop_without_a_value_is_one_check(self):
        self.assertEqual(self.run_with_values('  [ok] stays up\n  [ok] stays up\n', '  [ok] stays up\n  [FAIL] stays up  {g}\n'), 0)

    def test_one_build_accepts_a_measured_value_that_changes(self):
        runs = []

        def test(on=0):
            runs.append(on)
            return f"  [{'FAIL' if on else 'ok'}] took {len(runs)} ms{'  {g}' if on else ''}\nALL PASSED\n"
        self.assertEqual(self.run_one_build(('minus', 'a + b', 'a - b'), test=test, checks=''), 0)

    def test_one_build_stops_if_a_check_is_gone_while_the_breaks_are_off(self):
        two = '  [ok] client 1 gets in\n  [ok] client 2 gets in\nALL PASSED\n'
        with self.assertRaises(SystemExit):
            self.run_one_build(('minus', 'a + b', 'a - b'), checks='',
                               test=lambda on=0: two.replace('  [ok] client 2 gets in\n', '') if b'lz_break' in self.read() else two)

    def test_one_build_accepts_a_check_that_a_loop_prints_more_often(self):
        runs = []

        def test(on=0):
            runs.append(on)
            return ('  [FAIL] stays up  {g}\n' if on else '  [ok] stays up\n' * len(runs)) + 'ALL PASSED\n'
        self.assertEqual(self.run_one_build(('minus', 'a + b', 'a - b'), test=test, checks=''), 0)

    def test_one_build_keeps_a_byte_order_mark_first(self):
        bc.write(self.file, b'\xef\xbb\xbf' + self.original)
        self.run_one_build(('minus', 'a + b', 'a - b'))
        self.assertTrue(self.builds[1].startswith(b'\xef\xbb\xbf#ifndef'))

    def test_several_groups_are_one_run(self):
        ran = []

        def one(group):
            ran.append(group)
            return f'  [ok] {group}: x\nALL PASSED\n'
        self.assertEqual(bc.checks_of(bc.run_groups(['a', 'b'], one)), [('a\0a: x', False), ('b\0b: x', False)])
        self.assertEqual(ran, ['a', 'b'])

    def test_a_group_that_stops_early_spoils_the_run_also_beside_a_finished_one(self):
        for bad in ('a', 'b'):
            output = bc.run_groups(['a', 'b'], lambda g: f'  [ok] {g}: x\n' + ('' if g == bad else 'ALL PASSED\n'))
            self.assertIsNone(bc.checks_of(output), bad)

    def test_a_red_check_of_the_first_group_counts(self):
        output = bc.run_groups(['a', 'b'], lambda g: '  [FAIL] x  {g}\nFAILED (1)\n' if g == 'a' else '  [ok] y\nALL PASSED\n')
        self.assertEqual(bc.checks_of(output), [('a\0x', True), ('b\0y', False)])

    def test_several_texts_choose_the_checks_of_each(self):
        self.assertEqual(self.run_breaks(('minus', 'a + b', 'a - b'), checks=['two', 'other:']), 1)
        self.assertEqual(self.lines[-2:], ['never red (1):', '  other: x'])

    def test_each_text_must_match_a_check(self):
        with self.assertRaisesRegex(SystemExit, 'typo'):
            self.run_breaks(('minus', 'a + b', 'a - b'), checks=['two', 'typo'])

    def test_the_same_words_in_two_groups_are_two_checks(self):
        def test():
            def one(group):
                red = group == 'a' and b'a - b' in self.read()
                return f"  [{'FAIL' if red else 'ok'}] stays up{'  {g}' if red else ''}\nALL PASSED\n"
            return bc.run_groups(['a', 'b'], one)
        item = {'name': 'minus', 'file': self.file, 'old': 'a + b', 'new': 'a - b'}
        self.assertEqual(bc.run([item], 'stays', self.fake_build, test, self.lines.append), 1)
        self.assertEqual(self.lines, ['minus: 1 red', '  stays up', 'never red (1):', '  stays up  (group b)'])

    def test_checks_does_not_look_in_the_group_name(self):
        with self.assertRaises(SystemExit):
            bc.run([], 'missile', self.fake_build, lambda: bc.run_groups(['missile end', 'b'], lambda g: GREEN), self.lines.append)

    def test_a_crash_after_the_last_line_is_no_finished_run(self):
        self.assertEqual(bc.finished(GREEN, 0), GREEN)
        self.assertEqual(bc.finished('FAILED (1)\n', 1), 'FAILED (1)\n')
        self.assertEqual(bc.finished(GREEN, 0xC0000005), '')


if __name__ == '__main__':
    unittest.main()
