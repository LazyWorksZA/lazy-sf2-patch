"""Tests for the rounds and aim commands of flight_compare.py and the labels of its sheet, with a made-up recording and log.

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


def at(oid, east, north, up, more=''):
    return f'{oid},T=1|1|{up}|0|0|0|{east}|{north}|0{more}\n'


class Aim(unittest.TestCase):
    """A gun at 0,0,0; the jet 1,000 m north of it. The recording's 11 s is 10 s of the run."""
    JET = ',Type=Air+FixedWing,Name=F-4E,Pilot=RAMROD 12'
    BULLET = ',Type=Projectile+Bullet,Parent=20'

    def aim(self, body, *options):
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(d + '/tacview')
            with open(d + '/lazysf2-m1.log', 'w', encoding='utf-8') as fh:
                fh.write(LOG)
            with open(d + '/tacview/SF2.txt.acmi', 'w', encoding='utf-8') as fh:
                fh.write(f'0,ReferenceTime={START:%Y-%m-%dT%H:%M:%SZ}\n#0\n' + at(20, 0, 0, 0, ',Type=Ground,Name=ZU-23')
                         + at(1, 0, 1000, 0, self.JET) + body)
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                flight_compare.main(['aim', d, 'm1', '--target', 'RAMROD 12', *options])
            return out.getvalue()

    def fly(self, oid, start, *places):
        """A round from 0,0,0 at that second of the recording: (seconds after it, east, north, up) for each later sample."""
        return f'#{start}\n' + at(oid, 0, 0, 0, self.BULLET) + ''.join(f'#{start + s}\n' + at(oid, *where) for s, *where in places)

    def test_a_round_that_hits(self):
        self.assertEqual('m1: ZU-23 at F-4E RAMROD 12: 11:+0/+0\n', self.aim(self.fly(30, 12, (0.5, 0, 500, 0), (1.5, 0, 1500, 0))))

    def test_right_and_up_are_positive(self):
        self.assertIn('11:+90/+0', self.aim(self.fly(30, 12, (2, 2000, 0, 0))))
        self.assertIn('11:+0/+45', self.aim(self.fly(30, 12, (2, 0, 2000, 2000))))

    def test_the_lead_counts_as_on_target_also_for_a_round_that_slows_down(self):
        # 500 m in the first half second, then 500 m in a whole one: the jet is then 150 m further east.
        body = '#12\n' + at(1, 0, 1000, 0) + self.fly(30, 12, (0.5, 74, 494.5, 0), (1.5, 150, 1000, 0)) + at(1, 150, 1000, 0)
        self.assertIn('11:+0/+0', self.aim(body))

    def test_the_drop_counts(self):
        self.assertIn('11:+0/+0', self.aim(self.fly(30, 12, (0.5, 0, 500, 40), (1, 0, 1000, 0))))

    def test_across_south_the_short_way(self):
        self.assertIn('11:+2/+0', self.aim(at(1, 17.455, -1000, 0) + self.fly(30, 12, (2, -34.91, -2000, 0))))

    def test_a_round_that_does_not_get_there_is_marked(self):
        self.assertIn('11:+90/+0*', self.aim(self.fly(30, 12, (0.5, 500, 0, 0))))

    def test_a_round_that_hits_is_gone_before_it_is_as_far_out_as_the_target(self):
        hit = self.fly(30, 12, (0.4, 0, 480, 0), (0.8, 0, 960, 0))
        self.assertIn('11:+0/+0\n', self.aim(hit))
        self.assertIn('11:+0/+0\n', self.aim(hit + self.fly(31, 12, (0.4, 0, 480, 0), (0.8, 0, 960, 0)) + self.fly(32, 12, (2, 2000, 0, 0))))

    def test_the_median_of_each_second_from_the_rounds_that_get_there(self):
        far = (2, 0, 2000, 0)
        body = self.fly(30, 12, far) + self.fly(31, 12, far) + self.fly(32, 12, (2, 2000, 0, 0)) + ''.join(self.fly(n, 12, (0.1, -100, 0, 0)) for n in (33, 34, 35)) \
            + self.fly(40, 15, (2, 2000, 0, 0))
        self.assertIn('11:+0/+0 14:+90/+0\n', self.aim(body))

    def test_fields_left_empty_keep_their_value(self):
        self.assertIn('11:+0/+0\n', self.aim('#12\n' + at(30, 0, 0, 0, self.BULLET) + '#14\n30,T=1|1|||||0|2000|\n'))

    def test_no_such_target_and_two_of_them(self):
        with self.assertRaisesRegex(SystemExit, "no object named 'MIG 1'"):
            self.aim('', '--target', 'MIG 1')
        with self.assertRaisesRegex(SystemExit, "2 objects named 'RAMROD 12'"):
            self.aim(at(2, 5, 5, 5, self.JET))

    def test_no_rounds(self):
        self.assertEqual('m1: no rounds\n', self.aim(''))


class Labels(unittest.TestCase):
    def label(self, seconds, log='', shots=''):
        def stamp(s):
            return (START + datetime.timedelta(seconds=1 + s)).astimezone().strftime('%H:%M:%S.000')
        with tempfile.TemporaryDirectory() as d:
            with open(d + '/lazysf2-m1.log', 'w', encoding='utf-8') as fh:
                fh.write(LOG + ''.join(f'{stamp(s)} [1] {text}\n' for s, text in log or []))
            with open(d + '/shots.txt', 'w', encoding='utf-8') as fh:
                fh.write(''.join(f'{text.format(at=stamp(s))}\n' for s, text in shots or []))
            return flight_compare.label_at(d, 'm1', seconds)

    def test_the_view_of_that_moment(self):
        log = [(2, 'view: shows A 001.01'), (20, 'view: shows G 016.00'), (30, 'view: shows P 107.85')]
        self.assertEqual('G 016.00', self.label(25, log))
        self.assertEqual('', self.label(1, log))

    def test_a_view_of_nothing(self):
        log = [(2, 'view: shows A 001.01'), (20, 'view: shows nothing')]
        self.assertEqual('nothing', self.label(25, log))

    def test_the_last_key_before_it(self):
        self.assertEqual('G 016.00, f7 5.0 s before', self.label(25, [(20, 'view: shows G 016.00')], [(20, 'key m1 {at} f7'), (28, 'key m1 {at} f8')]))

    def test_a_key_of_another_run_does_not_count(self):
        self.assertEqual('', self.label(25, shots=[(20, 'key m2 {at} f7')]))


if __name__ == '__main__':
    unittest.main()
