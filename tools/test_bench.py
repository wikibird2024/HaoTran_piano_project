"""Bench runner: the pure checks, and a whole run against the fake piano."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from xml.etree import ElementTree

import bench
from piano_port import KeyEvent

FAKE_PIANO = Path(__file__).resolve().parent / "fake_piano.py"


def press(key_index: int, time_s: float = 0.0, velocity: int = 90) -> KeyEvent:
    return KeyEvent(time_s, key_index, True, velocity, None)


def release(key_index: int, time_s: float = 0.0) -> KeyEvent:
    return KeyEvent(time_s, key_index, False, 0, None)


class PureChecks(unittest.TestCase):
    def test_a_key_counts_once_pressed_and_released(self):
        events = [press(key) for key in range(64)] + [release(key) for key in range(63)]
        self.assertEqual(bench.missing_keys(events), [63])

    def test_ghost_chords_are_three_corners_of_a_rectangle(self):
        self.assertEqual(bench.ghost_chords(), [((0, 1, 8), 9), ((54, 55, 62), 63)])

    def test_extra_keys_are_the_ghosts(self):
        events = [press(0), press(1), press(8), press(9), release(9)]
        self.assertEqual(bench.extra_keys(events, (0, 1, 8)), [9])

    def test_chord_must_be_held_together_then_released(self):
        chord = (0, 1, 8)
        held = [press(0, 0.0), press(1, 0.1), press(8, 0.2), release(0, 1.5), release(1, 1.5), release(8, 1.6)]
        self.assertTrue(bench.chord_was_held(held, chord))
        too_short = [press(0, 0.0), press(1, 0.1), press(8, 0.2), release(0, 0.5), release(1, 0.5), release(8, 0.5)]
        self.assertFalse(bench.chord_was_held(too_short, chord))
        one_by_one = [press(0, 0.0), release(0, 2.0), press(1, 2.0), release(1, 4.0), press(8, 4.0), release(8, 6.0)]
        self.assertFalse(bench.chord_was_held(one_by_one, chord))

    def test_velocity_spread(self):
        self.assertEqual(bench.velocity_spread([80, 95, 88]), 15)
        self.assertEqual(bench.velocity_spread([]), 0)

    def test_hello_always_runs_first(self):
        steps = bench.pick_steps("m3")
        self.assertEqual([step.step_id for step in steps], ["link-hello", "m3-velocity"])
        with self.assertRaises(ValueError):
            bench.pick_steps("m9")

    def test_operator_answer_is_recorded(self):
        answers = iter(["maybe", "n"])
        operator = bench.Operator(False, ask_input=lambda _prompt: next(answers))
        self.assertEqual(operator.ask("ok?"), (False, "operator answered no"))
        self.assertIn("not a real check", bench.Operator(True).ask("ok?")[1])


class RunAgainstFakePiano(unittest.TestCase):
    def setUp(self):
        # 5 ms per demo key: every key in 0.3 s, 10 hits on one key in 3.2 s
        self.fake = subprocess.Popen([sys.executable, str(FAKE_PIANO), "--demo-every-ms", "5"],
                                     stdout=subprocess.PIPE, text=True)
        self.port_path = self.fake.stdout.readline().strip().removeprefix("FAKE_PIANO_PORT=")
        self.report_dir = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.fake.kill()
        self.fake.wait()
        self.fake.stdout.close()
        self.report_dir.cleanup()

    def test_steps_pass_and_junit_lists_each_step(self):
        junit_path = Path(self.report_dir.name) / "bench.xml"
        exit_code = bench.main(["--port", self.port_path, "--only", "m1-every-key,m3,m4,m5-pedal", "--answer-yes",
                                "--key-wait-s", "20", "--report-dir", self.report_dir.name, "--junit", str(junit_path)])
        self.assertEqual(exit_code, 0)
        suite = ElementTree.parse(junit_path).getroot()
        self.assertEqual(suite.tag, "testsuite")
        names = [case.get("name").split(":")[0] for case in suite.iter("testcase")]
        self.assertEqual(names, ["link-hello", "m1-every-key", "m3-velocity", "m4-test-note", "m4-chord-load",
                                 "m4-health", "m5-pedal"])
        self.assertEqual(suite.get("failures"), "0")
        json_reports = list(Path(self.report_dir.name).glob("*.json"))
        self.assertEqual(len(json_reports), 1)
        self.assertIn('"is_auto_yes": true', json_reports[0].read_text())

    def test_a_missing_key_fails_with_its_number(self):
        exit_code = bench.main(["--port", self.port_path, "--only", "m3", "--velocity-key", "99", "--key-wait-s", "0.5",
                                "--report-dir", self.report_dir.name])
        self.assertEqual(exit_code, 1)
        suite = ElementTree.parse(next(Path(self.report_dir.name).glob("*.xml"))).getroot()
        failure = suite.find("testcase/failure")
        self.assertIn("of 10 hits on key 99", failure.get("message"))

    def test_bad_port_is_not_started(self):
        self.assertEqual(bench.main(["--port", "/no/such/port", "--report-dir", self.report_dir.name]), bench.NOT_STARTED)


if __name__ == "__main__":
    unittest.main()
