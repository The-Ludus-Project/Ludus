"""Offline regressions for the advisory receiver trial, independent of native GPU access."""
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

try:
    import numpy as np
    from scipy.stats import ttest_ind
except ModuleNotFoundError as error:
    raise unittest.SkipTest("Install NumPy and SciPy to exercise the RT1 trial") from error

import rt1_bias as bias


class ReceiverTests(unittest.TestCase):
    def test_two_sided_welch_and_simultaneous_interval(self):
        gpu = [1., 2., 3., 8.]
        cpu = [1.1, 1.2, 1.3]
        row = bias.compare(gpu, cpu, 9)
        reference = ttest_ind(gpu, cpu, equal_var=False)
        self.assertAlmostEqual(row["difference"], 2.3)
        self.assertAlmostEqual(row["p"], reference.pvalue)
        self.assertAlmostEqual(row["df"], reference.df)
        np.testing.assert_allclose(row["interval"], reference.confidence_interval(1-bias.ALPHA/9))

    def test_holm_stops_at_first_failure_and_counts_missing_tests(self):
        rows = [dict(p=p, decision="inconclusive", interval=[-.01, .01]) for p in (.024, .003, .021, None)]
        bias.adjust(rows)
        self.assertEqual([r.get("adjusted_p") for r in rows], [.063, .012, .063, None])
        self.assertFalse(rows[0]["alert"])
        self.assertTrue(rows[1]["alert"])
        self.assertEqual(rows[1]["decision"], "inconclusive")

    def test_insufficient_or_degenerate_runs_do_not_reassure(self):
        for values in ([.2], [.2, .2]):
            row = bias.compare(values, values, 3)
            bias.adjust([row])
            self.assertIsNone(row["interval"])
            self.assertIsNone(row["alert"])
            self.assertEqual(row["decision"], "inconclusive")

    def test_shared_error_is_visible_only_against_quadrature(self):
        values = [.3, .3001, .2999]
        raw = {path: {"left": values} for path in bias.TRAVERSAL}
        rows = bias.family(raw, {"left": .28}, ["left"])["left"]
        self.assertFalse(rows["gpu_cpu"]["alert"])
        for path in bias.TRAVERSAL:
            self.assertEqual(rows[path + "_quadrature"]["decision"], "investigate")

    def test_overlap_scale_variance_and_frozen_holdout(self):
        oracle = np.full((bias.HEIGHT, bias.WIDTH), .5)
        residual = np.linspace(-.001, .001, bias.RUNS)[:, None, None]
        images = {"cpu": oracle - residual, "gpu": oracle + residual}
        expected = dict.fromkeys(bias.REGIONS, .5)
        discovery, frozen = bias.discover(images, oracle, expected)
        self.assertEqual(frozen["injected"], [bias.PATCH, "left", "right"])
        self.assertAlmostEqual(discovery["injected"]["differences"]["32,24"], .005)
        self.assertAlmostEqual(discovery["injected"]["differences"][bias.PATCH], .01)
        # Repeated zooms must neither mutate the input nor increase the degrees of freedom.
        self.assertEqual(bias.discover(images, oracle, expected), (discovery, frozen))
        control = discovery["unequal_variance"]["raw"]["gpu"][bias.PATCH]
        self.assertAlmostEqual(np.mean(control), .5)
        self.assertAlmostEqual(np.var(control) / np.var(residual), 4)
        bias.region(images["gpu"], "32,16")[:] += .1
        confirmed = bias.confirm(images, oracle, expected, frozen)
        tests = confirmed["injected"]["tests"]
        self.assertNotIn("32,16", tests)
        self.assertEqual(tests[bias.PATCH]["gpu_cpu"]["counts"], [bias.RUNS, bias.RUNS])

    def test_freeze_all_regions_before_reading_holdouts_and_score_stability(self):
        oracle = bias.quadrature(16)
        # First two runs bracket zero but give a wide interval. Later runs tighten it at the same mean.
        offsets = np.array([-.0006, .0006] * (bias.RUNS // 2))[:, None, None]
        reads = []

        def read(root, start, identity):
            reads.append(start)
            if start % (2 * bias.RUNS):
                frozen = json.loads((root / "frozen.json").read_text())
                self.assertEqual(len(frozen["families"]), 2)
                self.assertEqual(frozen["tests"], list(bias.TESTS))
            return {}, {"cpu": oracle - offsets, "gpu": oracle + offsets}

        with tempfile.TemporaryDirectory() as directory, patch.object(bias, "REPEATS", 2), \
                patch.object(bias, "read_phase", side_effect=read):
            report = bias.analyze(Path(directory), bias.make_plan())
        self.assertEqual(reads, [0, 20, 10, 30])
        self.assertEqual(report["summary"]["recovered"], 2)
        self.assertEqual(report["summary"]["unchanged"]["confirmation"]["any_alert"], 0)
        cases = bias.review_cases(report)
        self.assertEqual(list(cases), list("ABCD"))
        self.assertTrue(all(row["correct"] for row in bias.score(cases, "miwm").values()))
        report["repetitions"][1]["recovered"] = False
        self.assertEqual(bias.summarize(report["repetitions"], .8)["injection_status"], "inconclusive")

    def test_integral_converges_independently(self):
        oracle = bias.quadrature(16)
        self.assertLess(np.max(np.abs(oracle - bias.quadrature(8))), 1e-9)
        self.assertGreater(bias.region(oracle, bias.PATCH).mean(), .4)
        np.testing.assert_allclose(oracle, oracle[::-1, ::-1])

    def test_native_seed_camera_and_scene_integrity(self):
        header = bytearray(bias.HEADER_BYTES)
        header[:8] = b"LUHDR01\0"
        struct.pack_into("<10I4Qf", header, 8, 1, bias.REFERENCE_PROFILE_VERSION, 1, bias.HEADER_BYTES, bias.WIDTH, bias.HEIGHT,
                         bias.SPP, 1, 1, 7, bias.FIRST_SEED["cpu"], 1, 1, 0, 1e6)
        struct.pack_into("<19f", header, 96, *np.eye(4).ravel(), 0, 0, 1)
        data = header + bias.PIXEL.pack(.4, .4, .4, bias.SPP) * (bias.WIDTH * bias.HEIGHT)
        identity = {}
        bias.read_run(data, "cpu", 0, identity)
        with self.assertRaisesRegex(ValueError, "seed"):
            bias.read_run(data, "cpu", 1, identity)
        for offset in (12, 32, 44, 64, 96, bias.HEADER_BYTES + 12):
            changed = data.copy()
            changed[offset] += 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                bias.read_run(changed, "cpu", 0, identity)

    def test_review_keeps_estimates_and_scores_both_error_directions(self):
        cases = {label: dict(region="left", tests={"gpu_cpu": bias.compare(group, .5, 9)})
                 for label, group in zip("AB", ([.5], [.5, .49999, .50001]))}
        brief = bias.display(cases, False).splitlines()
        extended = bias.display(cases, True).splitlines()
        for a, b in zip(brief[1:], extended[2:]):
            self.assertTrue(b.startswith(a))
        self.assertIn("interval unavailable", extended[2])
        answers = bias.score(cases, "wi")
        self.assertTrue(answers["A"]["false_reassurance"])
        self.assertTrue(answers["B"]["spurious_escalation"])


if __name__ == "__main__":
    unittest.main()
