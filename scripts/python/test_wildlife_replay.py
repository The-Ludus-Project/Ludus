"""Regression for the required SDK replay comparison, including optimized Python."""

import unittest

import engine


class WildlifeReplayTests(unittest.TestCase):
    def test_requires_nonempty_equal_tick_traces(self):
        baseline = "1 abc\n2 def\n"
        engine.verify_wildlife_replay(baseline, baseline)
        for play, installed in (("", ""), (baseline, "1 abc\n"), (baseline, "1 xyz\n2 def\n")):
            with self.subTest(installed=installed), self.assertRaises(engine.EngineError):
                engine.verify_wildlife_replay(play, installed)


if __name__ == "__main__":
    unittest.main()
