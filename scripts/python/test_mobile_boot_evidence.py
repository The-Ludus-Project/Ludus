import copy
import unittest

from mobile_boot_evidence import evaluate, read_events


class MobileBootEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.observation = {
            "model": "SM-F731N", "osVersion": "16", "osBuild": "test", "revision": "123456789abc",
            "mode": "healthy", "observed": dict(zip(("launch", "home", "foreground", "end"),
                (f"1970-01-01T00:00:{second:02}+00:00" for second in (5, 20, 30, 45)))),
        }
        events = [("ready", 5, 0), ("inactive", 5, 0), ("active", 5, 0), ("baseline", 5, 0),
                  ("ticking", 6, 1), ("inactive", 20, 20), ("background", 20, 20),
                  ("inactive", 30, 20), ("active", 30, 20), ("baseline", 30, 20),
                  ("ticking", 31, 21), ("inactive", 45, 22), ("background", 45, 22), ("shutdown", 45, 22)]
        lines = ["I LudusM1: event=shell pid=521 ms=5000"]
        for seq, (name, second, ticks) in enumerate(events, 1):
            lines.append(f"I LudusM1: event={name} pid=521 ms={second * 1000} seq={seq} ticks={ticks} "
                         "generation=1 target=Android build=123456789abc")
        self.events = read_events("\n".join(lines))

    def test_healthy_and_withheld_ready(self):
        self.assertTrue(evaluate(self.observation, self.events)["passed"])
        self.observation["mode"] = "control"
        self.assertFalse(evaluate(self.observation, self.events)["passed"])
        control = [e.copy() for e in self.events if e["event"] not in ("baseline", "ticking")]
        control[1]["event"] = "control"
        for seq, event in enumerate(control[1:], 1):
            event.update(ticks=0, seq=seq)
        record = evaluate(self.observation, control)
        self.assertTrue(record["passed"])
        self.assertEqual((record["shellLaunch"], record["engineBoot"]), ("observed", "unverified"))

    def test_shell_only_relaunch_and_catch_up(self):
        self.assertFalse(evaluate(self.observation, self.events[:1])["passed"])
        for key, value in (("pid", 777), ("ticks", 21), ("seq", 100)):
            with self.subTest(key=key):
                events = copy.deepcopy(self.events)
                next(e for e in events if e["event"] == "baseline" and e["ms"] == 30000)[key] = value
                self.assertFalse(evaluate(self.observation, events)["passed"])

    def test_wrong_foreground_observation(self):
        self.observation["observed"]["foreground"] = "1970-01-01T00:00:39+00:00"
        self.assertFalse(evaluate(self.observation, self.events)["passed"])


if __name__ == "__main__":
    unittest.main()
