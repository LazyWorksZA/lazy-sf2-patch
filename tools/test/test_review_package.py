"""Tests for tools/test/review_package.ps1, in throwaway repos.

Run: python -I tools/test/test_review_package.py   (needs git and pwsh)
"""
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, 'review_package.ps1')


class ReviewPackage(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.repo, self.out = os.path.join(temp.name, 'repo'), os.path.join(temp.name, 'package.diff')
        self.dir = temp.name
        self.env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
        for who in ('AUTHOR', 'COMMITTER'):
            self.env.update({f'GIT_{who}_NAME': 'Test', f'GIT_{who}_EMAIL': 'test@example.invalid'})
        os.mkdir(self.repo)
        self.git('init', '-q', '-b', 'rel')
        self.git('config', 'commit.gpgsign', 'false')
        self.commit('old.txt', 'old', 'first')
        self.git('checkout', '-q', '-b', 'topic')

    def git(self, *args):
        subprocess.run(['git', *args], cwd=self.repo, env=self.env, check=True, capture_output=True)

    def commit(self, name, text, message):
        with open(os.path.join(self.repo, name), 'w', encoding='utf-8') as f:
            f.write(text + '\n')
        self.git('add', '-A')
        self.git('commit', '-q', '-m', message)

    def package(self, *more):
        r = subprocess.run(['pwsh', '-NoProfile', '-File', SCRIPT, '-Into', 'rel', '-Out', self.out, *more], cwd=self.repo,
                           env=self.env, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding='utf-8',
                           errors='replace', timeout=60)
        return r.returncode, r.stdout + r.stderr

    def read(self):
        with open(self.out, encoding='utf-8') as f:
            return f.read()

    def test_holds_the_commits_the_files_and_the_diff_since_the_branch_point(self):
        self.commit('new.txt', 'caf\u00e9 \u2192', 'topic work')
        self.git('checkout', '-q', 'rel')
        self.commit('other.txt', 'elsewhere', 'release work')
        self.git('checkout', '-q', 'topic')
        code, said = self.package()
        self.assertEqual(code, 0, said)
        text = self.read()
        for part in ('topic work', 'new.txt | 1 +', '+caf\u00e9 \u2192'):
            self.assertIn(part, text)
        self.assertNotIn('elsewhere', text)
        self.assertNotIn('release work', text)

    def test_adds_the_evidence_files_at_the_end(self):
        self.commit('new.txt', 'new', 'topic work')
        red = os.path.join(self.dir, 'red.txt')
        with open(red, 'w', encoding='utf-8') as f:
            f.write('sum: 1 red\n')
        code, said = self.package('-Evidence', red)
        self.assertEqual(code, 0, said)
        self.assertTrue(self.read().rstrip().endswith('sum: 1 red'))
        self.assertIn('red.txt', self.read())

    def test_lists_added_cpp_lines_over_160(self):
        self.git('checkout', '-q', 'rel')
        self.commit('a.cpp', 'o' * 170, 'old long line')
        self.git('checkout', '-q', 'topic')
        self.git('merge', '-q', '--ff-only', 'rel')
        self.commit('a.cpp', 'o' * 170 + '\nshort\n' + 'x' * 160 + '\n' + '+' * 161, 'topic work')
        self.commit('b.h', 'y' * 200, 'a header')
        self.commit('c.md', 'z' * 300, 'text')
        code, said = self.package()
        self.assertEqual(code, 0, said)
        self.assertIn('C++ lines over 160 characters: 2', said)
        section = self.read().split('===== added C++ lines over 160 characters =====\n')[1].split('\n\n')[0]
        self.assertEqual(section.splitlines(), ['  a.cpp:4 (161)', '  b.h:1 (200)'])

    def test_long_lines_whatever_the_git_settings_and_the_file_name(self):
        lines = ['x'] * 12
        self.git('checkout', '-q', 'rel')
        self.commit('\u00e9.cpp', '\n'.join(lines), 'old')
        self.git('checkout', '-q', 'topic')
        self.git('merge', '-q', '--ff-only', 'rel')
        self.git('config', 'diff.interHunkContext', '5')
        lines[1] = lines[4] = lines[7] = 'y' * 170
        self.commit('\u00e9.cpp', '\n'.join(lines), 'topic work')
        code, said = self.package()
        self.assertEqual(code, 0, said)
        for number in (2, 5, 8):
            self.assertIn(f'  \u00e9.cpp:{number} (170)', self.read())

    def merge_release(self, resolution=None):
        """Merges rel into topic; both changed a.txt when there is a resolution to write."""
        self.commit('a.txt' if resolution else 'topic.txt', 'topic line', 'topic work')
        self.git('checkout', '-q', 'rel')
        self.commit('a.txt', 'release line', 'release work')
        self.git('checkout', '-q', 'topic')
        if not resolution:
            self.git('merge', '-q', '--no-edit', 'rel')
            return
        with self.assertRaises(subprocess.CalledProcessError):
            self.git('merge', '-q', '--no-edit', 'rel')
        self.commit('a.txt', resolution, 'the merge')

    def merges(self):
        code, said = self.package()
        self.assertEqual(code, 0, said)
        return self.read().split('===== merges resolved by hand =====\n')[1].split('\n=====')[0].strip(), said

    def test_shows_what_a_conflict_resolution_dropped(self):
        self.merge_release('topic line')
        part, said = self.merges()
        self.assertIn('the merge', part)
        self.assertIn('\n-release line', part)
        self.assertIn('merges resolved by hand: 1', said)

    def test_shows_a_resolution_made_on_a_branch_that_was_merged_in(self):
        self.git('branch', 'outer')
        self.merge_release('topic line')
        self.git('checkout', '-q', '-B', 'outer', 'outer')
        self.commit('outer.txt', 'outer', 'outer work')
        self.git('merge', '-q', '--no-edit', 'topic')
        self.commit('last.txt', 'merge abc123 x', 'more work')
        self.git('checkout', '-q', '-b', 'side', 'HEAD~1')
        self.commit('last.txt', 'side line', 'side work')
        self.git('checkout', '-q', 'outer')
        with self.assertRaises(subprocess.CalledProcessError):
            self.git('merge', '-q', '--no-edit', 'side')
        self.commit('last.txt', 'merge abc123 x', 'the second merge')
        part, said = self.merges()
        self.assertIn('\n-release line', part)
        self.assertIn('\n-side line', part)
        self.assertNotIn("Merge branch 'topic'", part)
        self.assertIn('merges resolved by hand: 2', said)

    def test_a_merge_without_conflicts_is_not_listed(self):
        self.merge_release()
        part, said = self.merges()
        self.assertEqual(part, 'none')
        self.assertIn('merges resolved by hand: 0', said)

    def test_says_none_without_long_lines(self):
        self.commit('a.cpp', 'x' * 160, 'topic work')
        code, said = self.package()
        self.assertEqual(code, 0, said)
        self.assertIn('C++ lines over 160 characters: 0', said)

    def refused(self, reason, *more):
        code, said = self.package(*more)
        self.assertEqual(code, 1, said)
        self.assertIn('NO PACKAGE: ' + reason, said)
        self.assertFalse(os.path.exists(self.out))

    def test_refuses_uncommitted_changes(self):
        self.commit('new.txt', 'new', 'topic work')
        with open(os.path.join(self.repo, 'loose.txt'), 'w') as f:
            f.write('x')
        self.refused('uncommitted changes')

    def test_refuses_a_branch_without_commits(self):
        self.refused('no commits')

    def test_refuses_missing_evidence(self):
        self.commit('new.txt', 'new', 'topic work')
        self.refused('no evidence file', '-Evidence', os.path.join(self.dir, 'none.txt'))

    def write_out(self, name, text):
        path = os.path.join(self.dir, name)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)
        return path

    def test_takes_several_evidence_files_with_commas_from_a_command_line(self):
        self.commit('new.txt', 'new', 'topic work')
        code, said = self.package('-Evidence', self.write_out('a.txt', 'one red') + ',', self.write_out('b.txt', 'all ok'))
        self.assertEqual(code, 0, said)
        self.assertIn('one red', self.read())
        self.assertIn('all ok', self.read())

    def never_failed(self, *evidence):
        self.commit('new_tests.cpp', 'expect(x, "sum: new");\nexpect(y, "sum: also new");', 'topic work')
        files = [self.write_out(f'{i}.txt', text) for i, text in enumerate(evidence)]
        code, said = self.package('-Evidence', ','.join(files))
        self.assertEqual(code, 0, said)
        part = self.read().split('===== checks that never failed =====\n')[1].split('\n=====')[0]
        return part.strip().splitlines(), said

    def test_lists_the_new_checks_that_are_in_no_failing_run(self):
        lines, said = self.never_failed('  [ok] sum: new\n  [ok] sum: also new\n  [ok] sum: old\nALL PASSED\n',
                                        '  [FAIL] sum: also new  {group: sums; t.cpp:2}\nFAILED (1)\n')
        self.assertEqual(lines, ['named in the diff (1):', '  sum: new', 'other, so old or named at run time (1):', '  sum: old'])
        self.assertIn('never failed: 1 named in the diff, 1 other', said)

    def test_takes_the_red_checks_of_break_check_but_not_its_never_red_list(self):
        lines, _ = self.never_failed('  [ok] sum: new\n  [ok] sum: also new\nALL PASSED\n',
                                     'plus is minus: 1 red\n  sum: new\nnothing: NOTHING red\nnever red (1):\n  sum: also new\n')
        self.assertEqual(lines, ['named in the diff (1):', '  sum: also new'])

    def test_says_none_when_every_check_failed_once(self):
        lines, _ = self.never_failed('  [ok] sum: new\nALL PASSED\n', '  [FAIL] sum: new  {group: sums}\nFAILED (1)\n')
        self.assertEqual(lines, ['none of the 1 checks'])

    def test_says_so_when_there_is_no_passing_run_to_compare(self):
        lines, said = self.never_failed('build and gates ok\n')
        self.assertEqual(lines, ['NOT LOOKED FOR: the evidence has no net test run that ends in ALL PASSED'])
        self.assertIn('NOT LOOKED FOR', said)

    def test_a_run_that_failed_or_was_cut_off_is_no_passing_run(self):
        for run in ('  [ok] sum: new\n', '  [ok] sum: new\n  [FAIL] sum: also new  {group: sums}\nFAILED (1)\n'):
            with self.subTest(run):
                self.out = os.path.join(self.dir, f'{len(run)}.diff')
                lines, _ = self.never_failed(run, 'x: 1 red\n  sum: new\n')
                self.assertEqual(lines[0], 'NOT LOOKED FOR: the evidence has no net test run that ends in ALL PASSED')
                self.git('checkout', '-q', '-B', 'topic', 'rel')

    def test_lists_a_check_that_failed_and_is_in_no_passing_run(self):
        lines, said = self.never_failed('  [ok] sum: new\nALL PASSED\n',
                                        '  [FAIL] sum: new  {g}\n  [FAIL] sum: also new  {g}\nFAILED (2)\n')
        self.assertEqual(lines, ['none of the 1 checks', 'failed, and in no passing run (1):', '  sum: also new'])
        self.assertIn('1 failed and in no passing run', said)

    def test_names_a_check_without_a_name(self):
        lines, _ = self.never_failed('  [ok] \nALL PASSED\n')
        self.assertEqual(lines, ['other, so old or named at run time (1):', '  (a check without a name)'])

    def test_refuses_an_unknown_option(self):
        self.commit('new.txt', 'new', 'topic work')
        self.refused('no evidence file', '-Evidnce', self.write_out('a.txt', 'one red'))

    def test_refuses_empty_evidence(self):
        self.commit('new.txt', 'new', 'topic work')
        self.refused('empty evidence file', '-Evidence', self.write_out('a.txt', '\n'))

    def link(self, folder):
        """Another path of the same folder, as a short 8.3 name also is."""
        path = os.path.join(self.dir, 'link')
        subprocess.run(['cmd', '/c', 'mklink', '/J', path, folder], check=True, capture_output=True)
        self.addCleanup(os.rmdir, path)
        return path

    def test_never_touches_a_file_that_exists(self):
        """Whatever it is: an older package, evidence, a file of the repo or of git, also under another path."""
        self.commit('new.txt', 'new', 'topic work')
        link = self.link(self.repo)
        red = self.write_out('red.txt', 'one red')
        for path in (red, os.path.join(self.repo, 'new.txt'), os.path.join(link, 'new.txt'),
                     os.path.join(self.repo, '.git', 'config'), os.path.join(link, '.git', 'config')):
            with self.subTest(path):
                self.out = path
                before = self.read()
                code, said = self.package('-Evidence', red)
                self.assertEqual(code, 1, said)
                self.assertIn('NO PACKAGE: ', said)
                self.assertIn('exists already', said)
                self.assertEqual(self.read(), before)

    def test_never_touches_a_folder_that_exists(self):
        self.commit('new.txt', 'new', 'topic work')
        self.out = os.path.join(self.dir, 'folder')
        os.mkdir(self.out)
        self.write_out(os.path.join('folder', 'inside.txt'), 'x')
        code, said = self.package()
        self.assertEqual(code, 1, said)
        self.assertIn('NO PACKAGE: ', said)
        self.assertEqual(os.listdir(self.out), ['inside.txt'])

    def test_refuses_to_write_into_the_repo(self):
        self.commit('new.txt', 'new', 'topic work')
        for folder in (self.repo, self.link(self.repo)):
            with self.subTest(folder):
                self.out = os.path.join(folder, 'package.diff')
                self.refused('')

    def test_sees_a_new_file_that_git_status_is_set_to_hide(self):
        self.commit('new.txt', 'new', 'topic work')
        self.git('config', 'status.showUntrackedFiles', 'no')
        with open(os.path.join(self.repo, 'loose.txt'), 'w') as f:
            f.write('x')
        self.refused('uncommitted changes')

    def test_says_so_when_it_cannot_write(self):
        self.commit('new.txt', 'new', 'topic work')
        self.out = os.path.join(self.dir, 'none', 'package.diff')
        self.refused('')

    def test_refuses_an_unknown_release_branch(self):
        self.commit('new.txt', 'new', 'topic work')
        self.git('branch', '-m', 'rel', 'renamed')
        self.refused('no branch point')


if __name__ == '__main__':
    unittest.main()
