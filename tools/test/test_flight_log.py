"""Tests for flight_log.py, with made-up log lines.

Run: python -I tools/test/test_flight_log.py
"""
import contextlib
import io
import os
import sys
import tempfile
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

    def test_gun_refused(self):
        line = "1 [1] gun states: A 003.01 fires 1 guns: REFUSED (no working gun there; this jet's are 17, 18, turrets 30, 31)"
        self.assertEqual(self.problems(line), [line])

    def test_gun_without_its_target(self):
        line = "1 [1] gun states: P 071.39 gun 4 not fired, its target (A 003.01) is unknown here (1 so far)"
        self.assertEqual(self.problems(line), [line])

    def test_gun_of_a_players_jet_refused(self):
        # A pilot can come back to their jet just as the host orders its guns: only a bot's order for that jet is a wrong setup.
        line = "1 [1] gun states: A 003.01 fires 1 guns: REFUSED (it is a player's jet)"
        self.assertEqual(self.problems(line), [])
        self.assertEqual(flight_log.problems(line, options="--gun-fire A,3,1,18"), [line])
        self.assertEqual(flight_log.problems(line, options="--gun-fire A,003,01,18"), [line])
        self.assertEqual(flight_log.problems(line, options="--gun-fire A,3,11,18 --gun-fire A,2,0,4"), [])

    def test_flak_refused(self):
        line = "1 [1] flak: gun type 12 has no burst here: REFUSED"
        self.assertEqual(self.problems(line), [line])

    def test_flak_that_never_played(self):
        found = flight_log.problems(GOOD, options="--jet-x --flak 69,60,2")
        self.assertEqual(len(found), 1)
        self.assertIn("no flak burst", found[0])
        line = "1 [1] flak: 0 bursts played, 0 refused, 12 came too late to play\n"
        self.assertEqual(len(flight_log.problems(GOOD + line, options="--flak 69,60,2")), 1)

    def test_flak_that_played(self):
        line = "1 [1] flak: plays a burst of gun type 69 (1 so far)\n"
        self.assertEqual(flight_log.problems(GOOD + line, options="--flak 69,60,2"), [])

    def test_gun_set(self):
        self.assertEqual(self.problems("1 [1] gun states: A 003.01 fires 2 guns: set"), [])

    def test_error_line(self):
        self.assertEqual(len(self.problems("1 [1] ERR something")), 1)

    def test_bot_jet_asleep(self):
        found = flight_log.problems(GOOD, options="--jet ab")
        self.assertEqual(len(found), 1)
        self.assertIn("asleep", found[0])

    def test_bot_jet_awake(self):
        line = '1 [1] net: remote 0 "BOTHOST": first State shown (snap, 218 m from where the avatar was placed)\n'
        self.assertEqual(flight_log.problems(GOOD + line, options="--jet ab"), [])

    def test_first_state_received_is_not_shown(self):
        line = '1 [1] net: remote 0 "BOTHOST": first State, seq 1, age 24 ms\n'
        self.assertEqual(len(flight_log.problems(GOOD + line, options="--jet ab")), 1)

    def test_options_that_use_the_bot_jet(self):
        for options in ("--jet ab", "--jet-lock HOLD", "--launch AIM-7E,1,A,0,1,20",
                        "--world-event awake,A,6,1,1 --launch AIM-7E,1,A,0,1,20 --jet-lock 4",
                        "--launch AA-2,1,A,0,0,14 --launch-shooter A,1,0,1,2,3 --launch-hit 600,0"):
            self.assertTrue(flight_log.uses_bot_jet(options), options)

    def test_options_that_do_not_use_the_bot_jet(self):
        for options in ("", "--radar-mode P,71,39,3", "--placed 1,2,3,4",
                        "--launch SA-2,1,A,0,1,20 --launch-shooter G,14,0,1,2,3"):
            self.assertFalse(flight_log.uses_bot_jet(options), options)

    def test_warns_before_the_flight(self):
        hit = "--launch AA-2,1,A,0,0,14 --launch-shooter A,1,0,1,2,3 --launch-hit 600,0"
        for options, warns in ((hit, True), ("", False), (hit + " --world-event awake,A,6,1,1", False), ("--radar-mode P,71,39,3", False)):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(flight_log.main(["--bot-options=" + options]), 0, options)
            self.assertEqual("awake" in out.getvalue(), warns, options)

    def test_main_takes_the_bot_options(self):
        with tempfile.TemporaryDirectory() as d:
            log = os.path.join(d, "lazysf2.log")
            with open(log, "w", encoding="utf-8") as fh:
                fh.write(GOOD)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(flight_log.main([log]), 0)
                self.assertEqual(flight_log.main(["--bot-options=--radar-mode P,71,39,3", log]), 0)
                self.assertEqual(flight_log.main(["--bot-options=--jet-lock HOLD", log]), 1)


if __name__ == "__main__":
    unittest.main()
