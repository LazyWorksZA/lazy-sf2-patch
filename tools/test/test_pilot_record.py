"""Tests for pilot_record.py, with made-up records.

Run: python -I tools/test/test_pilot_record.py
"""
import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pilot_record  # noqa: E402


def record(**values):
    data = bytearray(0x3e0)
    struct.pack_into('<i', data, 0, 4)
    offsets = {'score': (0x290, '<i'), 'missions': (0x294, '<h'), 'successes': (0x296, '<h'), 'hours': (0x29c, '<h'),
               'minutes': (0x29e, '<h'), 'seconds': (0x2a0, '<h'), 'air': (0x2a2, '<h'), 'ground': (0x2a4, '<h'),
               'lost': (0x2a6, '<h'), 'buildings': (0x2a8, '<h'), 'friendly': (0x2aa, '<h')}
    for name, value in values.items():
        struct.pack_into(offsets[name][1], data, offsets[name][0], value)
    return bytes(data)


class PilotRecord(unittest.TestCase):
    def test_what_a_flight_added(self):
        before = record(score=100, missions=3, hours=1, minutes=59, seconds=30, air=2, ground=7, buildings=1)
        after = record(score=350, missions=4, successes=1, hours=2, minutes=0, seconds=32, air=3, ground=9, lost=1, buildings=1, friendly=1)
        self.assertEqual(pilot_record.added(before, after),
                         {'missions': 1, 'successes': 1, 'flying time (s)': 62, 'air kills': 1, 'ground kills': 2,
                          'buildings': 0, 'friendly kills': 1, 'lost': 1, 'score': 250})

    def test_not_a_record(self):
        for bad in (b'', record()[:-1], b'\x03' + record()[1:]):
            with self.assertRaises(ValueError):
                pilot_record.read(bad)

    def run_main(self, before, after):
        with tempfile.TemporaryDirectory() as d:
            paths = [os.path.join(d, n) for n in ('a.plt', 'b.plt')]
            for path, data in zip(paths, (before, after)):
                with open(path, 'wb') as f:
                    f.write(data)
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = pilot_record.main(paths)
            return code, out.getvalue()

    def test_main(self):
        code, out = self.run_main(record(missions=1), record(missions=2, seconds=5))
        self.assertEqual(code, 0)
        self.assertIn('missions +1', out)
        self.assertIn('flying time (s) +5', out)

    def test_main_says_when_nothing_was_written(self):
        code, out = self.run_main(record(missions=1), record(missions=1))
        self.assertEqual((code, out.strip()), (1, 'the record did not change: the Debrief was not accepted'))


if __name__ == '__main__':
    unittest.main()
