"""Exercise the installed report boundary with synthetic consumer output, including under python -O."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import compare_pbrt
import regression
import rt1_fixtures as fixtures


class ReportTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name)
        self.args = argparse.Namespace(binary=root / "consumer", output=root / "results",
                                       gpu=True, staircase2=None, pbrt=None)
        self.args.binary.write_bytes(b"fixture consumer")
        self.case = dict(fixtures.ROUTINE[0], extent=2)
        cases = patch.object(fixtures, "ROUTINE", (self.case,))
        cases.start()
        self.addCleanup(cases.stop)
        self.defect = None

    def launch(self, command, **kwargs):
        _, bundle, path, _, _, mode, *_ = command
        gpu = mode == "report-gpu-compute"
        if gpu and self.defect == "unsupported":
            return subprocess.CompletedProcess(command, 6)
        if gpu and self.defect == "tamper":
            (path.parent / "cpu/capture.luhdr").write_bytes(b"replaced after validation")
        if gpu and self.defect == "stale":
            (bundle / "scene.luscn").write_bytes(b"new scene")
        hdr = bytearray(256)
        hdr[:8] = b"LUHDR01\0"
        flags = 64 if gpu and self.defect != "traversal" else 1
        struct.pack_into("<10I", hdr, 8, 1, regression.acceptance.hdr_module().REFERENCE_PROFILE_VERSION, 1, 256, 2, 2, 2, 1, 3, flags)
        struct.pack_into("<4Q", hdr, 48, 871, 1, 12, 34)
        data = bytearray(regression.HEADER.pack(b"RT1AOV01", 0, 22, 1, 0))
        for sample in (1, 2):
            for pixel in range(4):
                damaged = gpu and sample == 2 and pixel == 2
                total = (.1 if damaged and self.defect == "pixel" else .5, .5, .5)
                direct = total if damaged and self.defect == "component" else (0.,) * 3
                emission = tuple(a - b for a, b in zip(total, direct))
                count = 1 if damaged and self.defect == "count" else sample
                data += regression.PIXEL.pack(count, *emission, *direct, 0, 0, 0, *total)
                if sample == 2:
                    hdr += struct.pack("<fffI", *total, count)
        (path / "prefixes.bin").write_bytes(data)
        (path / "capture.luhdr").write_bytes(hdr)
        (path / "adapter-name.txt").write_text("test device")
        (path / "sdk-revision.txt").write_text("frozen")
        return subprocess.CompletedProcess(command, 0)

    def run_report(self):
        with patch.object(regression.subprocess, "run", side_effect=self.launch), \
             patch.object(regression.platform, "platform", return_value="test host"):
            return regression.run(self.args)

    def test_failures_link_attempt_and_preserve_last_accepted_evidence(self):
        good = self.run_report()
        self.assertTrue(good["passed"], good)
        accepted = self.args.output / "accepted.json"
        raw = self.args.output / good["attempt"] / "emitter/gpu-compute/capture.luhdr"
        old_report, old_capture = accepted.read_bytes(), raw.read_bytes()
        for defect, message in (("count", "uncommitted"), ("traversal", "traversal"),
                                ("unsupported", "admission"), ("stale", "changed"),
                                ("pixel", "tolerance"), ("component", "tolerance")):
            with self.subTest(defect=defect):
                self.defect = defect
                bad = self.run_report()
                self.assertFalse(bad["passed"])
                case = bad["cases"][0]
                self.assertIn(message, case["failure"])
                latest = self.args.output / "latest.json"
                self.assertEqual(latest.read_bytes(), (self.args.output / bad["attempt"] / "report.json").read_bytes())
                self.assertEqual(old_report, accepted.read_bytes())
                self.assertEqual(old_capture, raw.read_bytes())
                if defect in ("pixel", "component"):
                    first = case["parity"]["first_failing_prefix"]
                    self.assertEqual((first["sample"], first["x"], first["y"]), (1, 0, 1))
                    self.assertEqual(case["parity"]["components"]["total"]["passed"], defect == "component")

    def test_replaced_raw_evidence_cannot_commit(self):
        self.defect = "tamper"
        result = self.run_report()
        self.assertFalse(result["passed"])
        self.assertIn("Stale evidence", result["failure"])
        self.assertFalse((self.args.output / "accepted.json").exists())

    def test_independent_failure_does_not_publish_paired_success(self):
        self.args.pbrt = self.args.binary
        room = dict(self.case, name="room")
        paired = {"identity": {"sdk_revision": "fixture"}}

        def run_case(args, attempt, case, row):
            row["runs"]["cpu"] = dict(paired, capture={"sha256": regression.sha(args.binary)},
                                     prefixes_sha256=regression.sha(args.binary))
            destination = attempt / "room/cpu"
            destination.mkdir(parents=True)
            for name in ("prefixes.bin", "capture.luhdr"):
                (destination / name).write_bytes(args.binary.read_bytes())
            return attempt

        with patch.object(fixtures, "ROUTINE", (room,)), patch.object(regression, "run_case", run_case), \
             patch.object(compare_pbrt, "render_depth", side_effect=[{"passed": True}, {"passed": False}]):
            result = self.run_report()
        self.assertFalse(result["passed"])
        self.assertFalse(result["independent"]["depths"][4]["passed"])
        self.assertFalse((self.args.output / "accepted.json").exists())

    def test_stale_staircase_manifest_rejected_before_render(self):
        self.args.staircase2 = self.args.binary.parent
        (self.args.staircase2 / "scene.luscn").write_bytes(fixtures.check_capture.fixture())
        (self.args.staircase2 / "manifest.json").write_text(json.dumps({"bundle_sha256": "stale"}))
        result = self.run_report()
        self.assertFalse(result["passed"])
        self.assertIn("manifest mismatch", result["cases"][-1]["failure"])
        self.assertFalse((self.args.output / "accepted.json").exists())

    def test_room_and_receiver_controls_reject_black_or_wrong_transport(self):
        black = {name: [(0, 0, 0)] for name in regression.PLANES}
        for name in ("clear", "room", "emitter"):
            with self.assertRaises(ValueError):
                regression.check_control(name, black)
        with self.assertRaises(ValueError):
            regression.check_control("blocked", dict(black, total=[(.1, 0, 0)]))


if __name__ == "__main__":
    unittest.main()
