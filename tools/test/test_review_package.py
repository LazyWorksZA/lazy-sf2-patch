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
                           env=self.env, capture_output=True, text=True, encoding='utf-8', errors='replace')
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

    def test_refuses_missing_evidence_and_an_older_package_does_not_stay(self):
        self.commit('new.txt', 'new', 'topic work')
        self.assertEqual(self.package()[0], 0)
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

    def test_refuses_an_unknown_option_and_an_older_package_does_not_stay(self):
        self.commit('new.txt', 'new', 'topic work')
        self.assertEqual(self.package()[0], 0)
        self.refused('no evidence file', '-Evidnce', self.write_out('a.txt', 'one red'))

    def test_refuses_empty_evidence(self):
        self.commit('new.txt', 'new', 'topic work')
        self.refused('empty evidence file', '-Evidence', self.write_out('a.txt', '\n'))

    def test_does_not_overwrite_its_evidence(self):
        self.commit('new.txt', 'new', 'topic work')
        self.write_out('package.diff', 'one red')
        code, said = self.package('-Evidence', self.out)
        self.assertEqual(code, 1, said)
        self.assertIn('NO PACKAGE: ', said)
        self.assertEqual(self.read(), 'one red')

    def test_refuses_to_write_into_the_repo(self):
        self.commit('new.txt', 'new', 'topic work')
        self.out = os.path.join(self.repo, 'new.txt')
        code, said = self.package()
        self.assertEqual(code, 1, said)
        self.assertIn('NO PACKAGE: ', said)
        self.assertEqual(self.read(), 'new\n')

    def link(self, folder):
        """Another path of the same folder, as a short 8.3 name also is."""
        path = os.path.join(self.dir, 'link')
        subprocess.run(['cmd', '/c', 'mklink', '/J', path, folder], check=True, capture_output=True)
        self.addCleanup(os.rmdir, path)
        return path

    def test_knows_the_repo_under_another_path(self):
        self.commit('new.txt', 'new', 'topic work')
        self.out = os.path.join(self.link(self.repo), 'new.txt')
        code, said = self.package()
        self.assertEqual(code, 1, said)
        self.assertIn('NO PACKAGE: ', said)
        self.assertEqual(self.read(), 'new\n')

    def test_knows_its_evidence_under_another_path(self):
        self.commit('new.txt', 'new', 'topic work')
        folder = os.path.join(self.dir, 'evidence')
        os.mkdir(folder)
        red = self.write_out(os.path.join('evidence', 'red.txt'), 'one red')
        self.out = os.path.join(self.link(folder), 'red.txt')
        code, said = self.package('-Evidence', red)
        self.assertEqual(code, 1, said)
        self.assertIn('NO PACKAGE: ', said)
        self.assertEqual(self.read(), 'one red')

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
