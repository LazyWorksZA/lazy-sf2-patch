"""Tests for tools/wait_ci.ps1, with a stand-in for gh.

Run: python -I tools/test/test_wait_ci.py   (needs pwsh)
"""
import os
import subprocess
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'wait_ci.ps1')
# "gh run list" gives a run from call $env:FAKE_FROM on, "gh run view" gives $env:FAKE_RESULT.
FAKE_GH = '''
$log = Join-Path $PSScriptRoot 'calls.txt'
Add-Content $log "$args"
if ($args[1] -eq 'watch') { exit 0 }
if ($args[1] -eq 'view') { $env:FAKE_RESULT; exit 0 }
if (@(Get-Content $log | Where-Object { $_ -like 'run list*' }).Count -ge [int]$env:FAKE_FROM) { '77 https://example.invalid/77' }
exit 0
'''


class WaitCi(unittest.TestCase):
    def wait(self, from_call, result):
        with tempfile.TemporaryDirectory() as folder:
            with open(os.path.join(folder, 'gh.ps1'), 'w') as f:
                f.write(FAKE_GH)
            env = dict(os.environ, PATH=folder + os.pathsep + os.environ['PATH'], FAKE_FROM=str(from_call), FAKE_RESULT=result)
            r = subprocess.run(['pwsh', '-NoProfile', '-File', SCRIPT, 'abc123', '-Tries', '3', '-Pause', '0'], env=env,
                               stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding='utf-8', timeout=60)
            with open(os.path.join(folder, 'calls.txt')) as f:
                self.calls = f.read()
        return r.returncode, r.stdout.strip().splitlines()[-1]

    def test_a_run_that_passes(self):
        self.assertEqual(self.wait(1, 'success'), (0, 'CI passed for abc123'))
        self.assertIn('--commit abc123', self.calls)
        self.assertIn('run watch 77', self.calls)

    def test_a_run_that_fails_gives_its_address(self):
        self.assertEqual(self.wait(1, 'failure'), (1, 'CI FAILED for abc123: https://example.invalid/77'))

    def test_waits_until_the_run_is_there(self):
        self.assertEqual(self.wait(3, 'success'), (0, 'CI passed for abc123'))

    def test_without_a_run_it_does_not_say_that_ci_failed_or_passed(self):
        self.assertEqual(self.wait(99, 'success'), (2, 'NO CI RUN for abc123'))
        self.assertNotIn('run watch', self.calls)

    def test_a_lost_connection_is_not_a_failed_ci(self):
        self.assertEqual(self.wait(1, ''), (2, 'NO ANSWER about abc123: https://example.invalid/77'))


if __name__ == '__main__':
    unittest.main()
