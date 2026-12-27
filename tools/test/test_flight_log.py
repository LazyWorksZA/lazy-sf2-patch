"""Tests for flight_log.py, with made-up log lines.

Run: python -I tools/test/test_flight_log.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flight_log  # noqa: E402

GOOD = """10:36:34.687 [ 6176] world: key table 1 from the host: 65 of 65 keys match ours; 1 slot(s) differ and get no states here: 14 (host -1 members, here 1)
10:36:44.753 [ 6176] world: stream: 6236 states applied, 0 stale, 101 without an object, 0 not remote, 0 for slots that differ from ours, 0 before the host's key table, 0 events
10:38:56.214 [ 4516] radar state: A 001.00 mode 3 at A 000.01: set
"""


class FlightLog(unittest.TestCase):
    def problems(self, line):
        return flight_log.problems(GOOD + line + "\n")

    def test_good_flight(self):
        self.assertEqual(flight_log.problems(GOOD), [])

    def test_all_keys_as_ours(self):
        self.assertEqual(self.problems("10:00:00.000 [1] world: key table 1 from the host: 65 keys in 14 slots, all as ours"), [])

    def test_no_key_matches(self):
        line = ("09:29:19.872 [36736] world: key table 1 from the host: 0 of 65 keys match ours; "
                "15 slot(s) differ and get no states here: 0 (host 2 members, here 2)")
        self.assertEqual(self.problems(line), [line])

    def test_some_keys_do_not_match(self):
        self.assertEqual(len(self.problems("1 [1] world: key table 1 from the host: 60 of 65 keys match ours; 1 slot(s) differ")), 1)

    def test_table_for_another_mission(self):
        self.assertEqual(len(self.problems("1 [1] world: key table 1 from the host is for mission 0x00000001, not ours (0x00000002): "
                                           "its states are not applied")), 1)

    def test_no_state_applied(self):
        self.assertEqual(len(self.problems("1 [1] world: stream: 0 states applied, 0 stale, 0 without an object, 0 not remote, "
                                           "6437 for slots that differ from ours, 0 before the host's key table, 0 events")), 1)

    def test_radar_refused(self):
        self.assertEqual(len(self.problems("1 [1] radar state: G 014.00 mode 3 at A 000.01: REFUSED (its class is not one we know)")), 1)

    def test_error_line(self):
        self.assertEqual(len(self.problems("1 [1] ERR something")), 1)


if __name__ == "__main__":
    unittest.main()
