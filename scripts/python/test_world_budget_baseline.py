"""Parser regressions for scripts/world-budget-baseline."""

import unittest

from world_budget_baseline import calibrate, parse_rows, summarize_runs

SAMPLE = """\
WBMETRIC,estimate,peak_gpu_bytes,107082048,lower_bound,402653184,unverified
WBSUMMARY,estimate,0,9,
WBADMISSION,admitted
WBMETRIC,warm,frame_gpu_p99,0.00025,measured,0.0166666667,within
WBSUMMARY,warm,1,3,stall_frames
WBREDUCTION,coarser_sample_spacing,peak_gpu_bytes,0.25,1,2
WBRUN,warm,frames=11521,gpu_samples=11500,route_metres=1152
WBCALIBRATION,warm,read_bytes_per_second=1.5e9,startup_seconds=0.2
WBSUBMISSION,fallback,frames=2881,maximum_draws=170,terrain_record_p50=2.5e-4
WBADAPTER,Apple M5
WBRENDERER,over,capacity_exceeded
Catch2 noise,not,a,row
"""


class ParseRowsTest(unittest.TestCase):
    def test_rows_are_typed(self):
        record = parse_rows(SAMPLE)
        self.assertEqual(len(record["metrics"]), 2)
        self.assertEqual(record["metrics"][0]["evidence"], "lower_bound")
        self.assertEqual(record["metrics"][1]["verdict"], "within")
        self.assertIsNone(record["summary"][0]["limiting"])
        self.assertEqual(record["summary"][1]["limiting"], "stall_frames")
        self.assertEqual(record["admission"], ["admitted"])
        self.assertEqual(record["reduction"][0]["steps"], 2)
        self.assertEqual(record["run"][0]["frames"], 11521)
        self.assertEqual(record["calibration"][0]["read_bytes_per_second"], 1.5e9)
        self.assertEqual(record["submission"], [{"run": "fallback", "frames": 2881, "maximum_draws": 170,
                                                 "terrain_record_p50": 2.5e-4}])
        self.assertEqual(record["adapter"], ["Apple M5"])
        self.assertEqual(record["renderer"][0]["status"], "capacity_exceeded")

    def test_malformed_rows_are_ignored(self):
        record = parse_rows("WBMETRIC,too,few\nWBSUMMARY,x\n")
        self.assertEqual(record["metrics"], [])
        self.assertEqual(record["summary"], [])


class SummarizeRunsTest(unittest.TestCase):
    def test_median_and_spread_use_measured_rows_of_one_run(self):
        records = [parse_rows(f"WBMETRIC,warm,frame_gpu_p99,{value},measured,0.0166666667,within\n"
                              "WBMETRIC,warm,preview,0,unknown,0.25,unverified\n"
                              "WBMETRIC,estimate,frame_gpu_p99,9,measured,0.0166666667,within\n")
                   for value in (0.003, 0.001, 0.002, 0.004)]
        summary = summarize_runs(records, "warm")
        self.assertEqual(set(summary), {"frame_gpu_p99"})
        self.assertAlmostEqual(summary["frame_gpu_p99"]["median"], 0.0025)
        self.assertEqual(summary["frame_gpu_p99"]["minimum"], 0.001)
        self.assertEqual(summary["frame_gpu_p99"]["maximum"], 0.004)
        self.assertEqual(summary["frame_gpu_p99"]["runs"], 4)


class CalibrateTest(unittest.TestCase):
    def test_best_rate_and_shortest_startup_ignore_unmeasured_rates(self):
        records = [parse_rows(f"WBCALIBRATION,{run},cook_samples_per_second={cook},read_bytes_per_second={rate},"
                              f"startup_seconds={startup}\n")
                   for run, cook, rate, startup in (("cold", 5e5, 1e9, 0.8), ("cold", 6e5, 2e9, 0.3),
                                                    ("warm", 0, 3e9, 0.5))]
        self.assertEqual(calibrate(records),
                         {"cook_samples_per_second": 6e5, "read_bytes_per_second": 3e9, "startup_seconds": 0.3})
        self.assertEqual(calibrate([parse_rows("")]), {})


if __name__ == "__main__":
    unittest.main()
