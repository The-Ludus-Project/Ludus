"""Fast core and H2 acceptance tests. Set LUDUS_TEST_FACE_VIDEO to exercise PyAV."""

from argparse import Namespace
from copy import deepcopy
from fractions import Fraction
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from face import fingerprint, process, stage_revision
from face_motion import CHANNELS, RATE, calibrate, correct, poses, segments, solve
from face_provider import track
from face_trial import evaluate, schedule
from recording import decode, digest_file


def manual():
    frames = []
    for pts, aim in ((900, 0.2), (940, 0.6), (1000, None), (1100, -0.4), (1133, 0.2)):
        values = dict.fromkeys(CHANNELS, 0)
        values["aim-x"] = aim
        frames.append(dict(pts=pts, values=values if aim is not None else None))
    return dict(timeBase=[1, 1000], settings=dict(neutral=0), frames=frames)


class FaceTake(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.take = manual()
        self.output = self.root / "bake.json"
        self.marks = dict(
            edits=[dict(channel="aim-x", keys=[[2, 0.3], [4, -0.1]])],
            hold=[2, 5],
            beats=[dict(channel="aim-x", threshold=0, direction="down", seconds=4 / RATE, window=[1, 6])],
        )

    def test_neutral_variable_rate_hold_and_undo(self):
        saved = deepcopy(self.take)
        data = solve(self.take, self.marks)
        variants = data["variants"]
        self.assertEqual(self.take, saved)
        self.assertEqual(data["flaggedFrames"], [2, 3, 4, 5])
        self.assertEqual(variants["raw"]["aim-x"], [0, 0.33333, 0.4, 0.4, 0.4, 0.4, -0.6, 0])
        self.assertEqual(variants["corrected"]["aim-x"], [0, 0.33333, 0.3, 0.1, -0.1, 0.4, -0.6, 0])
        self.assertEqual(solve(self.take, dict(edits=[]))["variants"]["corrected"], variants["raw"])
        self.assertEqual(data["metrics"]["raw"]["beatErrorsMs"], [66.667])
        self.assertEqual(data["metrics"]["corrected"]["beatErrorsMs"], [0])
        self.assertEqual(data["metrics"]["neutral"]["beatErrorsMs"], [None])
        self.assertGreater(data["metrics"]["corrected"]["jitterRms"]["aim-x"], 0)

    def test_bad_clock_and_calibration(self):
        for pts in (None, True, 900, 899, 31001):
            doc = manual()
            doc["frames"][1]["pts"] = pts
            with self.assertRaises(ValueError):
                calibrate(doc)
        self.take["settings"]["neutral"] = 2
        with self.assertRaisesRegex(ValueError, "visible neutral"):
            calibrate(self.take)
        self.take["settings"]["neutral"] = 0
        self.take["frames"][0]["values"]["left-lid"] = float("nan")
        with self.assertRaises(ValueError):
            calibrate(self.take)

    def test_model_and_permission_checked_before_inference(self):
        model = self.root / "model.task"
        model.write_bytes(b"wrong revision")
        settings = dict(
            allowLocalProcessing=False,
            modelSha256="mismatch",
            sourceTerms="private",
            modelTerms="private",
            subject="synthetic",
        )
        with self.assertRaisesRegex(ValueError, "permission"):
            track(self.root, model, settings, lambda: None)
        settings["allowLocalProcessing"] = True
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            track(self.root, model, settings, lambda: None)

    def test_edits_local_and_bounded(self):
        raw = solve(self.take, self.marks)["variants"]["raw"]
        for keys in ([], [[3, 2]], [[8, 0]], [[1, 0], [1, 1]], [[2, float("inf")]]):
            with self.assertRaises(ValueError):
                correct(raw, [dict(channel="left-lid", keys=keys)])

    @patch("face.peak_mib", return_value=16)
    def test_failure_stale_completion_and_cancellation(self, peak):
        source = self.root / "settings"
        source.write_bytes(b"initial")
        cancelled = self.root / "cancel"
        options = Namespace(
            command="track",
            output=self.output,
            video=source,
            model=source,
            settings=source,
            memory_mib=0,
            cancel=cancelled,
        )
        with self.assertRaisesRegex(ValueError, "memory"):
            process(options)
        options.memory_mib = 1024
        cancelled.touch()
        with self.assertRaisesRegex(ValueError, "Cancelled"):
            process(options)
        with self.assertRaisesRegex(ValueError, "local file"):
            track(
                source,
                self.root / "missing",
                dict(allowLocalProcessing=True, sourceTerms="MIT", modelTerms="private", subject="synthetic"),
                lambda: None,
            )

        def cancel_at_publish(path):
            path.write_bytes(b"partial")
            cancelled.touch()

        def check():
            if cancelled.exists():
                raise ValueError("cancelled")

        cancelled.unlink()
        with self.assertRaisesRegex(ValueError, "cancelled"):
            stage_revision(self.output, [source], cancel_at_publish, check)
        self.assertFalse(self.output.exists())

        def stale(path):
            path.write_bytes(b"candidate")
            source.write_bytes(b"modified")

        with self.assertRaisesRegex(ValueError, "Inputs changed"):
            stage_revision(self.output, [source], stale, lambda: None)
        self.assertFalse(self.output.exists())

        def late(path):
            path.write_bytes(b"late")
            self.output.write_bytes(b"already accepted")

        with self.assertRaises(FileExistsError):
            stage_revision(self.output, [source], late, lambda: None)
        self.assertEqual(self.output.read_bytes(), b"already accepted")

    @patch("face.peak_mib", return_value=16)
    def test_changed_observations_and_relinked_source(self, peak):
        video = self.root / "selected"
        video.write_bytes(b"original")
        take = self.root / "take.json"
        self.take["sourceSha256"] = digest_file(video)
        self.take["observationSha256"] = fingerprint(self.take)
        take.write_text(json.dumps(self.take))
        options = Namespace(
            command="solve", output=self.output, take=take, video=video, memory_mib=1024, cancel=None
        )
        video.write_bytes(b"different")
        with self.assertRaisesRegex(ValueError, "Source changed"):
            process(options)
        video.write_bytes(b"original")
        self.take["settings"]["neutral"] = 1
        take.write_text(json.dumps(self.take))
        with self.assertRaisesRegex(ValueError, "Observations changed"):
            process(options)
        self.assertFalse(self.output.exists())

    def test_authored_control_independent_of_tracking(self):
        self.marks["authored"] = [dict(channel="jaw-open", keys=[[0, 0], [6, 0.9]])]
        variants = solve(self.take, self.marks)["variants"]
        self.assertEqual(variants["authored"]["jaw-open"][2], 0.3)
        self.assertEqual(variants["raw"]["jaw-open"][2], 0)

    def test_trial_requires_independent_answers(self):
        rows = schedule()
        with self.assertRaises(ValueError):
            evaluate(rows)
        for i, row in enumerate(rows):
            answer = "AB"[row["order"].index("relief")]
            row.update(viewer=str(i), unseen=True, sincere=answer, beats="test", mismatches="none")
        self.assertIn("Revise the solve", evaluate(rows)["decision"])
        for row in rows:
            if row["group"] == "jaw":
                row["sincere"] = "unsure"
        self.assertIn("Recognition passed", evaluate(rows)["decision"])
        rows[1]["viewer"] = rows[0]["viewer"]
        with self.assertRaises(ValueError):
            evaluate(rows)

    def test_fifteen_seconds_and_native_seams(self):
        curves = {name: [round(0.1 * (i % 8), 5) for i in range(450)] for name in CHANNELS}
        clips = list(segments(curves))
        self.assertEqual(len(clips), 8)
        for start, payload in clips:
            self.assertLessEqual(len(payload), 16384)
            clip = json.loads(payload)
            self.assertEqual(clip["curves"]["left-lid"][0], [0, curves["left-lid"][start]])
        if os.environ.get("LUDUS_INSPECT_HUMAN"):
            inspector = Path(os.environ["LUDUS_INSPECT_HUMAN"])
            self.assertEqual(sum(1 for _ in poses(curves, inspector, self.root, lambda: None)), 450)

    @unittest.skipUnless(os.environ.get("LUDUS_TEST_FACE_VIDEO"), "requires av and numpy")
    def test_rotated_variable_rate_video(self):
        import av
        import numpy as np

        video = self.root / "rotation.mp4"
        with av.open(str(video), "w") as movie:
            stream = movie.add_stream("libx264", rate=30)
            stream.width, stream.height = 64, 32
            stream.set_display_rotation(90)
            stream.codec_context.time_base = Fraction(1, 1000)
            pixels = np.zeros((32, 64, 3), dtype=np.uint8)
            pixels[:, :32] = 255
            for pts in (0, 40, 100):
                frame = av.VideoFrame.from_ndarray(pixels, format="rgb24")
                frame.pts, frame.time_base = pts, Fraction(1, 1000)
                for packet in stream.encode(frame):
                    movie.mux(packet)
            for packet in stream.encode():
                movie.mux(packet)
        info = {}
        frames = list(decode(video, info))
        self.assertEqual(info["size"], [32, 64])
        self.assertEqual([t for _, t, _ in frames], [0, Fraction(1, 25), Fraction(1, 10)])
        self.assertGreater(frames[0][2][-1].mean(), 245)
        with self.assertRaisesRegex(ValueError, "memory"):
            list(decode(video, {}, pixel_limit=128))
        with self.assertRaisesRegex(ValueError, "upright"):
            list(decode(video, {}, upright_only=True))


if __name__ == "__main__":
    unittest.main()
