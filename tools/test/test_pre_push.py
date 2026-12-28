"""Tests for the git hook tools/git-hooks/pre-push: real pushes from a throwaway repo, with a stand-in for gates.ps1.

Run: python -I tools/test/test_pre_push.py   (needs git, git-lfs and pwsh)
"""
import os
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
HOOK = os.path.join(HERE, '..', 'git-hooks', 'pre-push')
# Notes that it ran, and fails if it did not get -SkipSlow or if git's own variables reach it: they point tests at the wrong repo.
GATES = '''param([switch]$SkipSlow)
Set-Content -LiteralPath '{ran}' 'ran'
if (-not $SkipSlow -or $env:GIT_DIR) {{ exit 7 }}
exit {code}
'''


class PrePush(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.dir = temp.name
        self.ran = os.path.join(self.dir, 'ran.txt')
        self.env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
        self.git('init', '-q', '--bare', 'remote', cwd=self.dir)
        self.git('init', '-q', '-b', 'main', 'work', cwd=self.dir)
        self.work = os.path.join(self.dir, 'work')
        self.git('remote', 'add', 'origin', os.path.join(self.dir, 'remote'))
        shutil.copy(HOOK, os.path.join(self.work, '.git', 'hooks', 'pre-push'))
        self.commit('first')

    def git(self, *args, cwd=None, ok=True):
        r = subprocess.run(['git', '-c', 'user.name=Test', '-c', 'user.email=test@example.invalid', '-c', 'commit.gpgsign=false', *args],
                           cwd=cwd or self.work, env=self.env, capture_output=True, text=True, encoding='utf-8', errors='replace')
        if ok:
            self.assertEqual(r.returncode, 0, r.stderr)
        return r

    def commit(self, message):
        self.git('commit', '-q', '--allow-empty', '-m', message)

    def gates(self, code, root=None):
        folder = os.path.join(root or self.work, 'tools', 'test')
        os.makedirs(folder, exist_ok=True)
        with open(os.path.join(folder, 'gates.ps1'), 'w', encoding='utf-8') as fh:
            fh.write(GATES.format(ran=self.ran, code=code))

    def on_remote(self, branch):
        return self.git('ls-remote', 'origin', 'refs/heads/' + branch).stdout != ''

    def test_push_goes_on_when_the_gates_pass(self):
        self.gates(0)
        self.git('push', 'origin', 'main')
        self.assertTrue(os.path.exists(self.ran))
        self.assertTrue(self.on_remote('main'))

    def test_push_stops_when_a_gate_fails(self):
        self.gates(1)
        self.assertNotEqual(self.git('push', 'origin', 'main', ok=False).returncode, 0)
        self.assertTrue(os.path.exists(self.ran))
        self.assertFalse(self.on_remote('main'))

    def test_a_worktree_is_checked_with_its_own_gates(self):
        self.gates(1)
        side = os.path.join(self.dir, 'side')
        self.git('worktree', 'add', '-q', '-b', 'side', side)
        self.gates(0, side)
        self.git('push', 'origin', 'side', cwd=side)
        self.assertTrue(self.on_remote('side'))

    def test_a_commit_that_is_not_checked_out_gives_a_warning(self):
        self.gates(0)
        self.git('branch', 'other')
        self.commit('second')
        self.assertIn('not checked out', self.git('push', 'origin', 'other').stderr)
        self.assertNotIn('not checked out', self.git('push', 'origin', 'main').stderr)

    def test_deleting_a_branch_runs_no_gates(self):
        self.git('push', 'origin', 'main:old')   # no gates.ps1 yet, as in an old branch: the push goes on
        self.assertTrue(self.on_remote('old'))
        self.gates(1)
        self.git('push', 'origin', '--delete', 'old')
        self.assertFalse(os.path.exists(self.ran))
        self.assertFalse(self.on_remote('old'))


if __name__ == '__main__':
    unittest.main()
