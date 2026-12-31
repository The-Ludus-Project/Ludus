import json
from pathlib import Path
import tempfile
import unittest

import render_graph_timing_lookup as lookup


REVISION = "1" * 64
REBUILT = "2" * 64
LEFT = "Main/Left/draw"
RIGHT = "Main/Right/draw"
LEADING = "Main/Lighting/first"
FOLLOWING = "Main/Lighting/second"
PLAN = {1: [LEFT], 2: [RIGHT], 3: [LEADING, FOLLOWING]}


class RenderGraphTimingLookupTests(unittest.TestCase):
    def test_frame_and_scope_identity_survive_editor_and_sdk_export(self):
        frames = [
            {"deviceSession": 7, "frameId": frame, "runtime_sha256": revision}
            for frame, revision in [(4, REVISION), (5, REBUILT), (6, REVISION)]
        ]
        events = []
        csv_rows = [f"plan_sha256,{REVISION}", "frame,4,40,12,0", "frame,6,41,12,0", "prepare_ns,90"]
        for scope, name, count, duration in [(1, LEFT, 1, 10), (2, RIGHT, 1, 11), (3, LEADING, 2, 12)]:
            identity = {"frameId": 4, "deviceSession": 7, "scopeIdentity": scope, "scopePassIndex": 0,
                        "passName": name, "logicalPassCount": count}
            common = {"ts": 15, "pid": 2, "tid": 1}
            events.append({**common, "ph": "C", "name": f"GPU/Pass/{name} [{scope}:0:Raster]/DurationNanoseconds",
                           "args": {"value": duration}})
            events.append({**common, "ph": "C", "name": f"GPU/Pass/{name} [{scope}:0:Raster]/PassingSamples",
                           "args": {"value": 999}})
            events.append({**common, "ph": "i", "name": "GPU sample identity", "args": identity})
            csv_rows.append(f"scope,4,{scope},0,{count},{name},{duration}")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            trace = root / "trace.json"
            trace.write_text(json.dumps({"traceEvents": events, "ludusGpuGraphFrames": frames}), encoding="utf-8")
            timing = root / "timing.csv"
            timing.write_text("\n".join(csv_rows), encoding="utf-8")
            for capture, reader, preparation in [(trace, lookup.read_editor_trace, None),
                                                   (timing, lookup.read_sdk_timing, 90)]:
                with self.subTest(capture=capture):
                    data = reader(capture)
                    plans = {REVISION: PLAN}
                    report = lookup.build_report(capture, *data, plans, 4, 6, None)
                    measured = [row for row in report["scopes"] if row["frame"] == 4]
                    self.assertEqual([row["operations"] for row in measured], [[LEFT], [RIGHT], [LEADING, FOLLOWING]])
                    self.assertEqual(measured[-1]["status"], "group_only")
                    self.assertEqual([row["gpu_duration_nanoseconds"] for row in measured], [10, 11, 12])
                    # Frame 6 resolves its plan but recorded no sample: each planned scope stays unmeasured.
                    skipped = [row for row in report["scopes"] if row["frame"] == 6]
                    self.assertEqual([row["scope_identity"] for row in skipped], [1, 2, 3])
                    self.assertEqual({row["duration"] for row in skipped}, {"not_observed"})
                    self.assertEqual(report["cpu_preparation_nanoseconds"], preparation)
                    self.assertEqual(report["frames"][-1]["status"], "timing_unavailable")
                    for operation, scope in [(LEFT, 1), (RIGHT, 2), (LEADING, 3), (FOLLOWING, 3)]:
                        reverse = lookup.build_report(capture, *data, plans, 4, 4, operation)
                        row, = reverse["scopes"]
                        self.assertEqual(row["scope_identity"], scope)
                        self.assertIn(operation, row["operations"])
                    culled = lookup.build_report(capture, *data, plans, 4, 4, "Main/unused")
                    self.assertEqual(culled["frames"][0]["status"], "operation_not_in_plan")
                    self.assertEqual(culled["scopes"], [])
            rebuilt = lookup.build_report(trace, *lookup.read_editor_trace(trace), {REVISION: PLAN}, 5, 5, LEFT)
            self.assertEqual(rebuilt["frames"][0]["status"], "plan_unavailable")

    def test_same_label_in_new_plan_does_not_reassign_old_capture(self):
        frames = {(9, 20): REVISION}
        samples = [((9, 20), 1, 0, 1, LEFT, 13)]
        report = lookup.build_report("recording", frames, samples, None, {}, {REBUILT: PLAN}, 20, 20, None)
        row, = report["scopes"]
        self.assertEqual(row["status"], "plan_unavailable")
        self.assertEqual(row["operations"], [])
        self.assertEqual(row["runtime_sha256"], REVISION)
        self.assertEqual(row["gpu_duration_nanoseconds"], 13)
        self.assertEqual(row["membership"], "unresolved")
        self.assertEqual(row["duration"], "measured")

    def test_reject_group_count_mismatch_and_preserve_unavailable_sample(self):
        frames = {(9, 20): REVISION}
        samples = [((9, 20), 3, 0, 1, LEADING, 13), ((9, 20), 2, 0, 1, RIGHT, None)]
        report = lookup.build_report("recording", frames, samples, None, {}, {REVISION: PLAN}, 20, 20, None)
        missing, unavailable, mismatch = report["scopes"]
        self.assertEqual(missing["scope_identity"], 1)
        self.assertEqual(missing["status"], "timing_unavailable")
        self.assertEqual(mismatch["status"], "scope_unmapped")
        self.assertEqual(mismatch["operations"], [])
        self.assertEqual(unavailable["status"], "timing_unavailable")
        self.assertEqual(unavailable["operations"], [RIGHT])
        self.assertIsNone(unavailable["gpu_duration_nanoseconds"])


    def test_evidence_boundaries_keep_membership_and_duration_separate(self):
        # One frame on each revision. The rebuilt plan reuses the same names, so the second frame's sample
        # must not resolve through the first plan (negative control).
        frames = {(1, 30): REVISION, (1, 31): REBUILT}
        samples = [((1, 30), 1, 0, 1, LEFT, 21), ((1, 30), 3, 0, 2, LEADING, 22), ((1, 31), 1, 0, 1, LEFT, 23)]
        dropped = {(1, 30): 2}
        plans = {REVISION: PLAN}
        report = lookup.build_report("recording", frames, samples, None, dropped, plans, 30, 31, None)
        rows = {(row["frame"], row["scope_identity"]): row for row in report["scopes"]}

        exact = rows[(30, 1)]
        self.assertEqual((exact["status"], exact["membership"], exact["duration"]), ("measured", "resolved", "measured"))
        self.assertEqual(exact["operations"], [LEFT])
        self.assertIn("other passes of this scope may be missing", exact["duration_reason"])
        group = rows[(30, 3)]
        self.assertEqual((group["status"], group["duration"]), ("group_only", "group_wide"))
        self.assertEqual(group["operations"], [LEADING, FOLLOWING])

        skipped = rows[(30, 2)]
        self.assertEqual((skipped["status"], skipped["membership"], skipped["duration"]),
                         ("timing_unavailable", "resolved", "not_observed"))
        self.assertEqual(skipped["operations"], [RIGHT])
        self.assertIsNone(skipped["gpu_duration_nanoseconds"])
        self.assertIn("dropped 2 physical passes", skipped["duration_reason"])

        unplanned = rows[(31, 1)]
        self.assertEqual((unplanned["status"], unplanned["membership"], unplanned["duration"]),
                         ("plan_unavailable", "unresolved", "measured"))
        self.assertEqual(unplanned["operations"], [])
        self.assertEqual(unplanned["gpu_duration_nanoseconds"], 23)
        self.assertNotIn("dropped", unplanned["duration_reason"])
        self.assertIn(REBUILT[:12], unplanned["membership_reason"])
        self.assertEqual(len(report["scopes"]), 4)
        frame_status = {frame["frame"]: frame["status"] for frame in report["frames"]}
        self.assertEqual(frame_status, {30: "matched", 31: "plan_unavailable"})

        culled = lookup.build_report("recording", frames, samples, None, dropped, plans, 30, 31, "Main/unused/draw")
        self.assertEqual(culled["scopes"], [])
        culled_frames = {frame["frame"]: frame for frame in culled["frames"]}
        self.assertEqual(culled_frames[30]["status"], "operation_not_in_plan")
        self.assertIn("maps no GPU scope", culled_frames[30]["reason"])
        self.assertEqual(culled_frames[31]["status"], "plan_unavailable")

        reverse = lookup.build_report("recording", frames, samples, None, dropped, plans, 30, 31, RIGHT)
        row, = reverse["scopes"]
        self.assertEqual((row["frame"], row["status"], row["duration"]), (30, "timing_unavailable", "not_observed"))

    def test_one_package_can_merge_for_one_submission_only(self):
        frames = lookup.EditorFrames()
        frames.update({(1, 1): REVISION, (1, 2): REVISION})
        frames.groups[(1, 2)] = [[1, 2]]
        samples = [((1, 1), 2, 0, 1, RIGHT, 7), ((1, 2), 1, 0, 2, LEFT, 20)]
        plan = {1: [LEFT], 2: [RIGHT]}
        report = lookup.build_report("same", frames, samples, None, {}, {REVISION: plan}, 1, 2, RIGHT)
        self.assertEqual([(row["operations"], row["status"], row["gpu_duration_nanoseconds"])
                          for row in report["scopes"]], [([RIGHT], "measured", 7), ([LEFT, RIGHT], "group_only", 20)])
        self.assertEqual(plan, {1: [LEFT], 2: [RIGHT]})
        frames.groups[(1, 2)] = [[1, 1]]
        with self.assertRaisesRegex(ValueError, "physical group"):
            lookup.build_report("same", frames, samples, None, {}, {REVISION: plan}, 1, 2, None)

    def test_sdk_frame_rows_report_dropped_passes(self):
        with tempfile.TemporaryDirectory() as directory:
            timing = Path(directory) / "timing.csv"
            timing.write_text("\n".join([f"plan_sha256,{REVISION}", "frame,0,100,50,3", f"scope,0,1,0,1,{LEFT},9",
                                         "prepare_ns,7"]), encoding="utf-8")
            report = lookup.build_report(timing, *lookup.read_sdk_timing(timing), {REVISION: PLAN}, 0, 0, None)
        frame, = report["frames"]
        self.assertEqual(frame["dropped_passes"], 3)
        statuses = {row["scope_identity"]: row["status"] for row in report["scopes"]}
        self.assertEqual(statuses, {1: "measured", 2: "timing_unavailable", 3: "timing_unavailable"})
        self.assertEqual(report["cpu_preparation_nanoseconds"], 7)
        self.assertEqual(report["plans"], [REVISION])

if __name__ == "__main__":
    unittest.main()
