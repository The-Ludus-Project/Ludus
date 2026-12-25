"""Tests for the comparison of ambience traces from Editor Play and an exported app."""
import contextlib
import copy
import io
import json
from pathlib import Path
import tempfile
import unittest

import compare_ambience


def make_trace():
    return {"version": 1, "cues": ["music/forest", "music/river"], "maximumVoices": 2, "truncated": False,
            "droppedEvents": 0, "events": [[1, "Start", 0], [40, "Start", 1]],
            "samples": [[6, 0.0, 1.7, 0.0, 1, 0.5, 0.0], [12, 1.0, 1.7, 0.0, 2, 0.4, 0.3]],
            "audio": {"renderFrames": 9600, "sampleRate": 48000, "starvations": 0, "endedStreams": 0,
                      "clippedFrames": 0, "errors": 0}}


class CompareAmbienceTests(unittest.TestCase):
    def setUp(self):
        self.play = make_trace()
        self.exported = copy.deepcopy(self.play)

    def run_main(self):
        with tempfile.TemporaryDirectory() as directory:
            paths = []
            for name, trace in (("play", self.play), ("exported", self.exported)):
                path = Path(directory) / f"{name}.json"
                path.write_text(json.dumps(trace), encoding="utf-8")
                paths.append(str(path))
            output = io.StringIO()
            with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                status = compare_ambience.main(paths)
        return status, output.getvalue()

    def test_equal_decisions_agree_within_tolerance(self):
        self.exported["events"][1][0] += 1
        self.exported["samples"][1][5] += 0.01
        status, output = self.run_main()
        self.assertEqual(status, 0)
        self.assertIn("Decisions: agree", output)

    def test_device_discontinuities_do_not_change_the_decision_result(self):
        self.exported["audio"]["starvations"] = 3
        status, output = self.run_main()
        self.assertEqual(status, 0)
        self.assertIn("Audio device, Exported app: 3 times", output)
        self.assertIn("Audio device, Play: no discontinuity reported", output)

    def test_each_decision_is_compared(self):
        changes = {"most voices": lambda trace: trace.update(maximumVoices=1),
                   "events differ": lambda trace: trace["events"].append([50, "Release", 0]),
                   "at tick 40 and 90": lambda trace: trace["events"][1].__setitem__(0, 90),
                   "gain 0.300 and 0.900": lambda trace: trace["samples"][1].__setitem__(6, 0.9),
                   "2 and 1 voices": lambda trace: trace["samples"][1].__setitem__(4, 1),
                   "listeners are apart": lambda trace: trace["samples"][1].__setitem__(1, 5.0),
                   "differ in length": lambda trace: trace["samples"].pop(),
                   "cues differ": lambda trace: trace["cues"].reverse()}
        for expected, change in changes.items():
            with self.subTest(expected):
                self.exported = copy.deepcopy(self.play)
                change(self.exported)
                status, output = self.run_main()
                self.assertEqual(status, 1)
                self.assertIn(expected, output)

    def test_an_unusable_trace_names_its_repair(self):
        for change in (lambda trace: trace.update(version=2), lambda trace: trace.pop("audio"),
                       lambda trace: trace["samples"].clear(), lambda trace: trace["samples"][0].pop(),
                       lambda trace: trace["events"][0].__setitem__(2, 7)):
            self.exported = copy.deepcopy(self.play)
            change(self.exported)
            status, output = self.run_main()
            self.assertEqual(status, 2)
            self.assertIn("Run --verify-walk again", output)
        self.exported = {**self.play, "truncated": True}
        self.assertIn("Walk a shorter plan", self.run_main()[1])


if __name__ == "__main__":
    unittest.main()
