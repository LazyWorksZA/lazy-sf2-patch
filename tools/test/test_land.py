"""Tests for tools/land.ps1, tools/test/check.ps1 and the last line of build.ps1: real merges and pushes between throwaway repos, with stand-ins for
build.ps1 and gates.ps1.

Run: python -I tools/test/test_land.py   (needs git and pwsh)
"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
LAND = os.path.join(HERE, '..', 'land.ps1')
CHECK = os.path.join(HERE, 'check.ps1')
BUILD = os.path.join(HERE, '..', '..', 'build.ps1')
GATES_OK = "Add-Content '{ran}' 'gates'; exit 0"


class Build(unittest.TestCase):
    def build(self, cmake_exit, after=''):
        """The exit code and the last line, of both streams. after: a command that the caller runs next, in the same process."""
        with tempfile.TemporaryDirectory() as folder:
            shutil.copy(BUILD, folder)
            for name, text in (('cmake.cmd', f'@exit /b {cmake_exit}'), ('cl.exe', '')):
                with open(os.path.join(folder, name), 'w', encoding='utf-8') as fh:
                    fh.write(text)
            env = dict(os.environ, PATH=folder + os.pathsep + os.environ['PATH'], VCPKG_ROOT=folder)
            with open(os.path.join(folder, 'caller.ps1'), 'w', encoding='utf-8') as fh:
                fh.write(f"& (Join-Path $PSScriptRoot 'build.ps1')\n{after}")
            r = subprocess.run([shutil.which('pwsh'), '-NoProfile', '-File', os.path.join(folder, 'caller.ps1' if after else 'build.ps1')],
                               env=dict(env, NO_COLOR='1'), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8')
        return r.returncode, re.sub(r'\x1b\[[0-9;]*m', '', r.stdout).strip().splitlines()[-1].lstrip(' |')

    def test_the_last_line_says_how_it_ended(self):
        self.assertEqual(self.build(0), (0, 'BUILD OK'))
        self.assertEqual(self.build(3), (1, 'BUILD FAILED: configure failed (3)'))

    def test_a_failed_build_stops_the_script_that_called_it(self):
        self.assertEqual(self.build(0, "'packed'"), (0, 'packed'))
        self.assertEqual(self.build(3, "'packed'"), (1, 'BUILD FAILED: configure failed (3)'))


class Land(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.dir = temp.name
        self.ran = os.path.join(self.dir, 'ran.txt')
        self.env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
        for who in ('AUTHOR', 'COMMITTER'):
            self.env.update({f'GIT_{who}_NAME': 'Test', f'GIT_{who}_EMAIL': 'test@example.invalid'})
        self.main, self.work = os.path.join(self.dir, 'main'), os.path.join(self.dir, 'work')
        self.git('init', '-q', '--bare', 'remote', cwd=self.dir)
        self.git('init', '-q', '-b', 'rel', 'main', cwd=self.dir)
        self.git('config', 'commit.gpgsign', 'false')
        self.git('remote', 'add', 'origin', os.path.join(self.dir, 'remote'))
        with open(LAND, encoding='utf-8') as fh:
            self.land_script = fh.read()
        self.write('.gitignore', '*.log\nbuild/\n')
        self.write('build.ps1', f"Add-Content '{self.ran}' 'build'")
        self.write('tools/test/gates.ps1', GATES_OK.format(ran=self.ran))
        self.write('tools/land.ps1', self.land_script)
        if os.path.exists(CHECK):
            shutil.copy(CHECK, os.path.join(self.main, 'tools', 'test', 'check.ps1'))
        self.commit('first')
        self.git('push', '-q', 'origin', 'rel')
        self.git('worktree', 'add', '-q', '-b', 'topic', self.work)
        self.write('topic.txt', 'topic', self.work)
        self.commit('topic work', self.work)
        self.message = os.path.join(self.dir, 'message.txt')
        with open(self.message, 'w', encoding='utf-8') as fh:
            fh.write("Merge branch 'topic': what it does\n\nCo-Authored-By: Someone <x@example.invalid>\n")

    def git(self, *args, cwd=None):
        r = subprocess.run(['git', *args], cwd=cwd or self.main, env=self.env, capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def write(self, name, text, root=None):
        path = os.path.join(root or self.main, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w', encoding='utf-8') as fh:
            fh.write(text)

    def commit(self, message, cwd=None):
        self.git('add', '-A', cwd=cwd)
        self.git('commit', '-q', '-m', message, cwd=cwd)

    def land(self, *more):
        r = subprocess.run([shutil.which('pwsh'), '-NoProfile', '-File', os.path.join(self.work, 'tools', 'land.ps1'), '-Into', 'rel',
                            '-MessageFile', self.message, *more], cwd=self.dir, env=self.env, capture_output=True, text=True, encoding='utf-8')
        return r.returncode, r.stdout + r.stderr

    def check(self):
        r = subprocess.run([shutil.which('pwsh'), '-NoProfile', '-File', os.path.join(self.work, 'tools', 'test', 'check.ps1')],
                           cwd=self.dir, env=self.env, capture_output=True, text=True, encoding='utf-8')
        return r.returncode, r.stdout.strip().splitlines()[-1:]

    def test_check_passes_and_leaves_both_logs(self):
        self.assertEqual(self.check(), (0, ['build and gates ok']))
        self.assertEqual(self.steps(), ['build', 'gates'])
        for log in ('check-build.log', 'check-gates.log'):
            self.assertTrue(os.path.exists(os.path.join(self.work, 'build', log)), log)

    def test_check_names_the_commit_and_the_time_of_the_net_tests(self):
        self.write('tools/test/gates.ps1', "'net tests                    ok      150,3 s'; exit 0", self.work)
        self.commit('gates with a time', self.work)
        script = os.path.join(self.work, 'tools', 'test', 'check.ps1')
        run = lambda: subprocess.run([shutil.which('pwsh'), '-NoProfile', '-File', script], cwd=self.work, env=self.env,
                                     capture_output=True, text=True, encoding='utf-8').stdout.strip().splitlines()
        head = self.git('rev-parse', '--short', 'HEAD', cwd=self.work)
        self.assertEqual(run(), [f'commit {head}', 'net tests                    ok      150,3 s', 'build and gates ok'])
        self.write('topic.txt', 'changed', self.work)
        self.assertEqual(run()[0], f'commit {head} with uncommitted changes')
        self.commit('all in', self.work)
        self.write('tools/test/gates.ps1', "git commit -q --allow-empty -m 'during the gates'; exit 0", self.work)
        self.commit('gates in which someone commits', self.work)
        head = self.git('rev-parse', '--short', 'HEAD', cwd=self.work)
        self.assertEqual(run()[0], f'commit {head}, but the checkout changed during the run')

    def test_check_fails_with_its_first_problem(self):
        self.write('tools/test/gates.ps1', "'net tests FAILED'; exit 1", self.work)
        code, last = self.check()
        self.assertEqual(code, 1)
        self.assertTrue(last[0].startswith('FAILED: the gates failed, see '), last)
        self.write('build.ps1', "'a.cpp(3): warning C4189: not used'", self.work)
        code, last = self.check()
        self.assertEqual(code, 1)
        self.assertTrue(last[0].startswith('FAILED: the build has warnings, see '), last)

    def test_a_step_that_could_not_run_is_a_failure(self):
        self.write('tools/test/gates.ps1', "'net tests FAILED'; exit 1", self.work)
        self.commit('break a gate', self.work)
        log = os.path.join(self.work, 'build', 'check-gates.log')
        self.write(log, 'of another run', '')
        os.chmod(log, 0o444)
        self.addCleanup(os.chmod, log, 0o666)
        code, last = self.check()
        self.assertEqual(code, 1)
        self.assertTrue(last[0].startswith('FAILED: the gates failed, see '), last)
        before = self.remote_head()
        code, text = self.land()
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: the gates failed', text)
        self.assertEqual(self.remote_head(), before)

    def test_does_not_land_without_the_word_of_check(self):
        for script in ('exit 0', "'something else'; exit 0"):
            self.write('tools/test/check.ps1', script, self.work)
            self.commit('a check that says nothing: ' + script, self.work)
            self.assert_stopped('check.ps1 did not say that all is ok', [])

    def steps(self):
        if not os.path.exists(self.ran):
            return []
        with open(self.ran, encoding='utf-8') as fh:
            return fh.read().split()

    def remote_head(self):
        return self.git('ls-remote', 'origin', 'refs/heads/rel').split()[0]

    def assert_stopped(self, why, steps):
        before = self.remote_head()
        local = self.git('rev-parse', 'rel')
        code, text = self.land()
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: ' + why, text)
        self.assertNotIn('LANDED', text)
        self.assertEqual(self.steps(), steps)
        self.assertEqual((self.remote_head(), self.git('rev-parse', 'rel')), (before, local))

    def test_lands_with_the_newest_release_branch(self):
        self.write('other.txt', 'other')
        self.commit('work of another session')
        self.git('push', '-q', 'origin', 'rel')
        code, text = self.land()
        self.assertEqual(code, 0, text)
        self.assertIn('LANDED', text)
        wait = next(line for line in text.splitlines() if 'wait_ci.ps1' in line)
        self.assertTrue(wait.endswith('main/tools/wait_ci.ps1" ' + self.git('rev-parse', 'rel')), wait)
        self.assertEqual(self.steps(), ['build', 'gates'])
        self.assertEqual(self.remote_head(), self.git('rev-parse', 'rel'))
        self.assertEqual(self.git('log', '-1', '--format=%s', 'rel'), "Merge branch 'topic': what it does")
        # What was built and tested is what landed.
        self.assertEqual(self.git('rev-parse', 'rel^{tree}'), self.git('rev-parse', 'topic^{tree}'))
        self.assertTrue(os.path.exists(os.path.join(self.main, 'other.txt')) and os.path.exists(os.path.join(self.main, 'topic.txt')))

    def test_stops_when_there_is_nothing_to_land(self):
        self.git('reset', '-q', '--hard', 'rel', cwd=self.work)
        self.assert_stopped('topic has no commits that rel lacks', [])

    def test_stops_on_an_empty_message(self):
        with open(self.message, 'w', encoding='utf-8') as fh:
            fh.write('\n')
        self.assert_stopped('the message file is empty', [])

    def test_a_failed_merge_leaves_the_release_checkout_clean(self):
        self.write('.git/hooks/commit-msg', '#!/bin/sh\n! grep -q "what it does" "$1"\n')
        os.chmod(os.path.join(self.main, '.git', 'hooks', 'commit-msg'), 0o755)
        self.assert_stopped('the merge into rel failed', ['build', 'gates'])
        self.assertEqual(self.git('status', '--porcelain'), '')
        self.assertFalse(os.path.exists(os.path.join(self.main, '.git', 'MERGE_HEAD')))

    def test_stops_when_a_gate_fails(self):
        self.write('tools/test/gates.ps1', f"Add-Content '{self.ran}' 'gates'; 'net tests FAILED'; exit 1", self.work)
        self.commit('break a gate', self.work)
        self.assert_stopped('the gates failed', ['build', 'gates'])

    def test_stops_when_the_build_fails(self):
        self.write('build.ps1', f"Add-Content '{self.ran}' 'build'; throw 'no'", self.work)
        self.commit('break the build', self.work)
        self.assert_stopped('the build failed', ['build'])

    def test_stops_on_a_build_warning(self):
        self.write('build.ps1', f"Add-Content '{self.ran}' 'build'; 'a.cpp(3): warning C4189: not used'", self.work)
        self.commit('add a warning', self.work)
        self.assert_stopped('the build has warnings', ['build'])

    def test_stops_on_a_conflict_and_leaves_the_branch_clean(self):
        self.write('topic.txt', 'something else')
        self.commit('the same file')
        self.git('push', '-q', 'origin', 'rel')
        self.assert_stopped('rel does not merge cleanly', [])
        self.assertEqual(self.git('status', '--porcelain', cwd=self.work), '')

    def test_stops_on_uncommitted_work(self):
        self.write('new.txt', 'x', self.work)
        self.assert_stopped('uncommitted changes in', [])

    def test_stops_on_uncommitted_work_in_the_release_checkout(self):
        self.write('new.txt', 'x')
        self.assert_stopped('uncommitted changes in', [])

    def test_stops_when_the_release_branch_is_not_pushed(self):
        self.write('local.txt', 'x')
        self.commit('not pushed')
        self.assert_stopped('rel and origin/rel differ', [])

    def test_stops_when_the_release_branch_moves_during_the_gates(self):
        other = os.path.join(self.dir, 'other')
        self.git('clone', '-q', '-b', 'rel', os.path.join(self.dir, 'remote'), 'other', cwd=self.dir)
        self.write('tools/test/gates.ps1', f"Add-Content '{self.ran}' 'gates'; git -C '{other}' commit -q --allow-empty -m moved; "
                                           f"git -C '{other}' push -q origin rel; exit 0", self.work)
        self.commit('another session pushes meanwhile', self.work)
        local = self.git('rev-parse', 'rel')
        code, text = self.land()
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: rel and origin/rel differ', text)
        self.assertEqual(self.git('rev-parse', 'rel'), local)
        self.assertEqual(self.git('log', '-1', '--format=%s', self.remote_head(), cwd=other), 'moved')

    def break_calls(self, service, calls, at=0, action='', after=False):
        """Makes these calls (from 1) of the remote's git-upload-pack or git-receive-pack fail, as when GitHub cannot be reached.
        The fetches of land.ps1 use the first, its push the second. Call number `at` runs the shell command `action` first. after: the
        calls do their work and then fail. Returns a function that counts the calls and ends this."""
        log = os.path.join(self.dir, service + '.txt').replace('\\', '/')
        script = os.path.join(self.dir, service + '.sh').replace('\\', '/')
        self.write(script, f'#!/bin/sh\necho call >> "{log}"\nn=$(wc -l < "{log}")\n'
                           f'if [ "$((n))" = {at} ]; then ( unset $(git rev-parse --local-env-vars); {action or ":"} ) >&2; fi\n'
                           f'case " {" ".join(map(str, calls))} " in *" "$((n))" "*) '
                           f'{f"git {service} " + chr(34) + "$@" + chr(34) + ";" if after else ""} echo "no network" >&2; exit 1 ;; esac\n'
                           f'exec git {service} "$@"\n', '')
        key = {'upload-pack': 'remote.origin.uploadpack', 'receive-pack': 'remote.origin.receivepack'}[service]
        self.git('config', key, f"sh '{script}'")

        def done():
            self.git('config', '--unset', key)
            with open(log, encoding='utf-8') as fh:
                return len(fh.readlines())
        return done

    def test_a_fetch_that_fails_for_a_moment_does_not_waste_the_gates(self):
        done = self.break_calls('upload-pack', [2, 3])
        code, text = self.land('-RetrySeconds', '60')
        self.assertEqual(done(), 4)
        self.assertEqual(code, 0, text)
        self.assertEqual(self.steps(), ['build', 'gates'])
        self.assertEqual(self.remote_head(), self.git('rev-parse', 'rel'))

    def test_stops_when_the_fetch_keeps_failing(self):
        before = self.remote_head()
        done = self.break_calls('upload-pack', range(2, 50))
        code, text = self.land('-RetrySeconds', '3')
        self.assertGreater(done(), 2)
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: git fetch failed', text)
        self.assertEqual((self.remote_head(), self.git('rev-parse', 'rel')), (before, before))

    def test_a_push_that_fails_for_a_moment_is_tried_once_more(self):
        done = self.break_calls('receive-pack', [1])
        code, text = self.land()
        self.assertEqual(done(), 2)
        self.assertEqual(code, 0, text)
        self.assertEqual(self.remote_head(), self.git('rev-parse', 'rel'))

    def test_a_push_that_arrived_although_it_failed_is_not_repeated(self):
        done = self.break_calls('receive-pack', [1], after=True)
        code, text = self.land()
        self.assertEqual(code, 0, text)
        self.assertEqual(done(), 1)
        self.assertEqual(self.remote_head(), self.git('rev-parse', 'rel'))

    def test_a_push_that_arrived_counts_also_when_another_session_pushed_on_top(self):
        other, remote = os.path.join(self.dir, 'other').replace('\\', '/'), os.path.join(self.dir, 'remote').replace('\\', '/')
        pushed = self.break_calls('receive-pack', [1], after=True)
        self.break_calls('upload-pack', [], 3, f'git clone -q -b rel "{remote}" "{other}" && git -C "{other}" commit -q --allow-empty '
                                               f'-m other && git -C "{other}" push -q origin rel')
        code, text = self.land()
        self.assertEqual(self.git('log', '-1', '--format=%s', 'refs/remotes/origin/rel'), 'other')
        self.assertEqual(code, 0, text)
        self.assertEqual(pushed(), 1)
        self.assertIn('LANDED', text)

    def test_the_second_push_has_only_what_was_tested(self):
        pushed = self.break_calls('receive-pack', [1])
        asked = self.break_calls('upload-pack', [], 3, f'git -C "{self.main}" commit -q --allow-empty -m untested')
        code, text = self.land()
        self.assertEqual((pushed(), asked()), (2, 3))
        self.assertEqual(code, 0, text)
        self.assertEqual(self.git('log', '-1', '--format=%s', 'rel'), 'untested')
        self.assertEqual(self.remote_head(), self.git('rev-parse', 'rel~1'))

    def test_is_not_landed_when_the_release_checkout_went_away(self):
        release = os.path.join(self.dir, 'release').replace('\\', '/')
        self.git('checkout', '-q', '--detach')
        self.git('worktree', 'add', '-q', release, 'rel')
        before = self.remote_head()
        self.break_calls('receive-pack', range(1, 9))
        asked = self.break_calls('upload-pack', [], 3, f'git -C "{self.main}" worktree move "{release}" "{release}2"')
        code, text = self.land()
        self.assertGreaterEqual(asked(), 3)
        self.assertEqual(self.git('ls-remote', os.path.join(self.dir, 'remote'), 'refs/heads/rel').split()[0], before)
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: the push failed', text)
        self.assertNotIn('LANDED', text)

    def test_a_merge_that_is_not_what_was_tested_is_not_pushed(self):
        self.write('.git/hooks/post-merge', "#!/bin/sh\n[ -e topic.txt ] && [ ! -e late.txt ] && [ \"$(git branch --show-current)\" = rel ] && "
                                            "echo late > late.txt && git add late.txt && git commit -q -m late\nexit 0\n")
        before = self.remote_head()
        code, text = self.land()
        self.assertEqual(self.git('log', '-1', '--format=%s', 'rel'), 'late')
        self.assertEqual(code, 1, text)
        self.assertIn('is not what was tested', text)
        self.assertEqual(self.remote_head(), before)

    def test_says_so_when_it_cannot_know_whether_the_push_arrived(self):
        self.break_calls('receive-pack', range(1, 9))
        self.break_calls('upload-pack', range(3, 50))
        code, text = self.land('-RetrySeconds', '1')
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: the push failed; rel holds the merge, and origin could not be asked whether it arrived', text)

    def test_a_refused_push_is_not_landed(self):
        self.write('.git/hooks/pre-push', '#!/bin/sh\nexit 1\n')
        os.chmod(os.path.join(self.main, '.git', 'hooks', 'pre-push'), 0o755)
        before = self.remote_head()
        code, text = self.land()
        self.assertEqual(code, 1, text)
        self.assertIn('STOPPED: the push failed; rel holds the merge, only locally', text)
        self.assertNotIn('LANDED', text)
        self.assertEqual(self.remote_head(), before)


if __name__ == '__main__':
    unittest.main()
