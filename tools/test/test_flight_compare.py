"""Tests for the rounds command of flight_compare.py, with a made-up recording and log.

Run: python -I tools/test/test_flight_compare.py
"""
import contextlib
import datetime
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flight_compare  # noqa: E402

# The recording starts 1 s before the bot's Welcome, so its 11 s is 10 s of the run: the switch goes on.
START = datetime.datetime(2026, 12, 29, 18, 35, 10, tzinfo=datetime.timezone.utc)
WELCOME = (START + datetime.timedelta(seconds=1)).astimezone().strftime('%H:%M:%S.000')   # the log has local times
LOG = WELCOME + ' [1] world: join: welcomed into mission 0x00000001; we fly seat 1\n'
MIG = '10005,T=1|1|1,Type=Air+FixedWing,Name=MiG-17F,Pilot=A003 11'


def bullet(n, t, parent=',Parent=10005'):
    return f'#{t}\n400{n:04d},T=1|1|1,Type=Projectile+Bullet{parent}\n#{t + 0.1}\n400{n:04d},T=2|2|2\n'


class Rounds(unittest.TestCase):
    def rounds(self, *lines, others=()):
        """What the command prints. others: minutes between this recording and other ones, which hold one round each."""
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(d + '/tacview')
            with open(d + '/lazysf2-m1.log', 'w', encoding='utf-8') as fh:
                fh.write(LOG)
            for minutes, body in [(0, ''.join(lines))] + [(m, bullet(9, 30)) for m in others]:
                start = (START + datetime.timedelta(minutes=minutes)).strftime('%Y-%m-%dT%H:%M:%SZ')
                with open(f'{d}/tacview/SF2 {minutes}.txt.acmi', 'w', encoding='utf-8') as fh:
                    fh.write(f'FileType=text/acmi/tacview\n0,ReferenceTime={start},Title=x\n#0\n{MIG}\n{body}')
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                flight_compare.main(['rounds', d, 'm1'])
            return out.getvalue()

    def test_counts_each_round_once_in_its_phase(self):
        text = self.rounds(bullet(1, 13), bullet(2, 14), bullet(3, 23), bullet(4, 18))
        self.assertIn('MiG-17F A003 11: 3 on, 1 off, 0 near a change; by second: 12:1 13:1 17:1 22:1', text)

    def test_a_round_near_a_change_is_neither(self):
        self.assertIn('0 on, 0 off, 1 near a change', self.rounds(bullet(1, 11.2)))

    def test_a_round_up_to_a_second_early_is_not_off(self):
        # The recording gives its start in whole seconds.
        self.assertIn('0 on, 0 off, 1 near a change', self.rounds(bullet(1, 20)))

    def test_a_round_without_a_shooter(self):
        self.assertIn('unknown shooter: 1 on', self.rounds(bullet(1, 13, parent='')))

    def test_a_round_before_the_first_time_on_is_off(self):
        self.assertIn('0 on, 1 off', self.rounds(bullet(1, 5)))

    def test_takes_the_recording_of_the_run(self):
        self.assertIn('1 on, 0 off, 0 near a change; by second: 12:1', self.rounds(bullet(1, 13), others=(-4, 4)))

    def test_does_not_take_the_recording_of_another_run(self):
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(d + '/tacview')
            for run, seconds in (('m1', -90), ('m2', 1)):
                welcome = (START + datetime.timedelta(seconds=seconds)).astimezone().strftime('%H:%M:%S.000')
                with open(f'{d}/lazysf2-{run}.log', 'w', encoding='utf-8') as fh:
                    fh.write(welcome + ' [1] world: join: welcomed into mission 0x00000001; we fly seat 1\n')
            with open(d + '/tacview/SF2.txt.acmi', 'w', encoding='utf-8') as fh:
                fh.write(f'0,ReferenceTime={START:%Y-%m-%dT%H:%M:%SZ}\n#0\n{MIG}\n' + bullet(1, 13))
            with self.assertRaisesRegex(SystemExit, 'm1: no Tacview recording'):
                flight_compare.main(['rounds', d, 'm1'])

    def test_no_recording_of_the_run(self):
        with tempfile.TemporaryDirectory() as d:
            with open(d + '/lazysf2-m1.log', 'w', encoding='utf-8') as fh:
                fh.write(LOG)
            with self.assertRaisesRegex(SystemExit, 'm1: no Tacview recording'):
                flight_compare.main(['rounds', d, 'm1'])

    def test_no_rounds(self):
        self.assertIn('m1: no rounds', self.rounds())


if __name__ == '__main__':
    unittest.main()
