"""Tests of rigid_replay_compare.py, the native and Wasm replay comparison."""

import unittest

import rigid_replay_compare

SAMPLE = "rigid-replay sample tick={tick} body={body} px=0 py={y} pz=0 vx=0 vy={vy} vz=0"
SUMMARY = "rigid-replay summary state-hash={hash} step-microseconds=1 result={result}"


def make_run(y: float = 1.0, vy: float = -2.0, result: str = "pass", ticks=(15, 30), hash_value: int = 7,
             body: str = "ball") -> str:
    lines = [SAMPLE.format(tick=tick, y=y, vy=vy, body=body) for tick in ticks]
    lines.append(SUMMARY.format(hash=hash_value, result=result))
    return "\n".join(lines)


class RigidReplayCompareTest(unittest.TestCase):
    def test_identical_runs_pass_and_report_bitwise_equality(self):
        is_passing, lines = rigid_replay_compare.compare(make_run(), make_run())
        self.assertTrue(is_passing)
        self.assertIn("bitwise-equal=True", lines[-1])

    def test_difference_within_tolerance_passes_without_bitwise_claim(self):
        is_passing, lines = rigid_replay_compare.compare(make_run(), make_run(y=1.0 + 1.0e-12, hash_value=8))
        self.assertTrue(is_passing)
        self.assertIn("bitwise-equal=False", lines[-1])
        self.assertIn("state-hash=7,8", lines[-1])

    def test_difference_beyond_tolerance_fails_and_names_the_sample(self):
        is_passing, lines = rigid_replay_compare.compare(make_run(), make_run(vy=-2.001))
        self.assertFalse(is_passing)
        self.assertIn("worst=tick=15 body=ball", lines[0])

    def test_contact_bodies_use_the_settling_tolerance(self):
        first = make_run(body="stack-top")
        is_passing, lines = rigid_replay_compare.compare(first, make_run(y=1.001, vy=-2.01, body="stack-top"))
        self.assertTrue(is_passing)
        self.assertIn("contact max-position-difference=1.000e-03", lines[1])
        is_passing, _ = rigid_replay_compare.compare(first, make_run(y=1.01, body="stack-top"))
        self.assertFalse(is_passing)

    def test_missing_sample_is_reported_unavailable(self):
        is_passing, lines = rigid_replay_compare.compare(make_run(), make_run(ticks=(15,)))
        self.assertFalse(is_passing)
        self.assertIn("unavailable tick=30 body=ball in second", lines)

    def test_many_missing_samples_are_summarized(self):
        is_passing, lines = rigid_replay_compare.compare(make_run(ticks=range(10)), "")
        self.assertFalse(is_passing)
        self.assertIn("unavailable samples=10", lines)

    def test_run_that_failed_its_own_checks_fails_the_comparison(self):
        is_passing, lines = rigid_replay_compare.compare(make_run(), make_run(result="FAIL"))
        self.assertFalse(is_passing)
        self.assertIn("second run did not pass its own checks", lines)

    def test_empty_runs_fail(self):
        is_passing, _ = rigid_replay_compare.compare("", "")
        self.assertFalse(is_passing)


if __name__ == "__main__":
    unittest.main()
