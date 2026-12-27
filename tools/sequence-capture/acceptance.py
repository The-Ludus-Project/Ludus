#!/usr/bin/env python3
"""SQ1 and object-track acceptance for ludus-sequence-capture (docs/architecture/sequencer-cinematics.md).

Runs the installed or built CLI on the corridor fixture without a display server and checks,
independently of the engine:

* exactly 96 images at 24 fps, committed in ordinal order with exact rational times, while
  preparation and readback are delayed;
* the analytic camera of every frame, including the first, middle and last;
* the landmark's projected position and the camera identity on both sides of the exact-frame
  cut, using a separate pinhole projection and a raster tolerance;
* the same ordinals captured on their own match the complete run;
* an intentionally misoriented shot fails the same landmark check (the control);
* concurrent object tracks move, turn and hide corridor boxes in the images at exact frame times,
  and never carry a pose from one frame into another;
* rerunning into a used directory, a track bound to a missing object and (on Linux) a missing
  Vulkan driver are refused without committing images.

Usage: acceptance.py CLI FIXTURE_DIRECTORY WORK_DIRECTORY

Thanks to Amy Pavel, Bjoern Hartmann and Maneesh Agrawala, "Shot Orientation Controls for
Interactive Cinematography with 360 Video", UIST 2017
(https://people.eecs.berkeley.edu/~bjoern/papers/pavel-orientation-uist2017.pdf): aligning
important content across a shot boundary informs the cut landmark check, asked here of a
conventional raster cut with authored poses and a misoriented control shot.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from fractions import Fraction
from pathlib import Path

WIDTH = 320
HEIGHT = 180
FRAME_COUNT = 96
CUT_ORDINAL = 48
TICKS_PER_SECOND = 48000
FRAMES_PER_SECOND = 24
# corridor_objects.luseq.json uses the default sequence timebase.
FLICKS_PER_SECOND = 705_600_000
ENTRANCE_CAMERA = 1
TARGET_CAMERA = 2
LANDMARK_CENTER = (1.0, 1.0, -5.0)
# Pixels between the red pixels' centroid and the projected landmark center: rasterization,
# the box's perspective asymmetry (under half a pixel here) and 8-bit coverage.
LANDMARK_TOLERANCE_PIXELS = 2.0
# Fewest red pixels that identify the landmark; it covers about 50 pixels at the cut.
# A silhouette edge lands within the pixel that holds its projection.
EDGE_TOLERANCE_PIXELS = 1.5
MINIMUM_LANDMARK_PIXELS = 20
POSITION_TOLERANCE = 1e-9
LENS_TOLERANCE = 1e-6
DELAY_ARGUMENTS = ["--preparation-delay-polls", "3", "--readback-delay-polls", "5"]

# The corridor World table from corridor_world.h: center, half extents and linear color.
CORRIDOR_BOXES = [
    ((0, -0.05, -6.5), (3, 0.05, 18.5), (0.18, 0.18, 0.18)),
    ((-3.1, 2, -6.5), (0.1, 2, 18.5), (0.05, 0.1, 0.3)),
    ((3.1, 2, -6.5), (0.1, 2, 18.5), (0.05, 0.3, 0.1)),
    ((-1.5, 0.5, 4), (0.5, 0.5, 0.5), (0.9, 0.8, 0.1)),
    ((1.5, 0.5, -12), (0.5, 0.5, 0.5), (0.1, 0.8, 0.9)),
    ((-1.75, 1.5, -8), (1.25, 1.5, 0.1), (0.6, 0.6, 0.6)),
    ((-1.5, 1, -18), (0.5, 1, 0.5), (0.6, 0.1, 0.6)),
    ((0, 3.9, 11), (3, 0.1, 0.3), (0.3, 0.2, 0.1)),
    ((1, 1, -5), (0.25, 0.25, 0.25), (1, 0, 0)),
]


def world_digest() -> str:
    """SHA-256 the CLI pins: every box's nine values as little-endian float32."""
    digest = hashlib.sha256()
    for center, half, color in CORRIDOR_BOXES:
        digest.update(struct.pack("<9f", *center, *half, *color))
    return digest.hexdigest()


def read_png(path: Path) -> tuple[int, int, bytes]:
    """Decode an 8-bit RGBA PNG with unfiltered rows, as the runner writes it."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise AssertionError(f"{path} is not a PNG")
    offset = 8
    width = height = 0
    stream = b""
    while offset < len(data):
        (length,) = struct.unpack(">I", data[offset : offset + 4])
        kind = data[offset + 4 : offset + 8]
        body = data[offset + 8 : offset + 8 + length]
        (crc,) = struct.unpack(">I", data[offset + 8 + length : offset + 12 + length])
        if zlib.crc32(kind + body) != crc:
            raise AssertionError(f"{path}: bad {kind!r} CRC")
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if (depth, color, interlace) != (8, 6, 0):
                raise AssertionError(f"{path}: expected RGBA8 without interlace")
        elif kind == b"IDAT":
            stream += body
        offset += 12 + length
    raw = zlib.decompress(stream)
    row = width * 4 + 1
    if len(raw) != row * height:
        raise AssertionError(f"{path}: {len(raw)} bytes of scanlines for {width}x{height}")
    pixels = bytearray()
    for y in range(height):
        if raw[y * row] != 0:
            raise AssertionError(f"{path}: row {y} uses a filter")
        pixels += raw[y * row + 1 : (y + 1) * row]
    return width, height, bytes(pixels)


def expected_camera(ordinal: int) -> tuple[int, tuple[float, float, float], tuple[float, ...], float]:
    """Binding, position, orientation (x, y, z, w) and vertical FOV from the fixture's keys."""
    seconds = Fraction(ordinal, FRAMES_PER_SECOND)
    if ordinal < CUT_ORDINAL:
        z = 10 + (-10 - 10) * float(seconds / 4)
        return ENTRANCE_CAMERA, (0.0, 1.5, z), (0.0, 0.0, 0.0, 1.0), 1.0
    fov = 0.75 + (0.5 - 0.75) * float((seconds - 2) / 2)
    return TARGET_CAMERA, (0.0, 1.5, -20.0), (0.0, 1.0, 0.0, 0.0), fov


def rotate(quaternion: tuple[float, ...], vector: tuple[float, float, float]) -> tuple[float, float, float]:
    x, y, z, w = quaternion
    vx, vy, vz = vector
    # v + 2w (q x v) + 2 q x (q x v)
    cx, cy, cz = y * vz - z * vy, z * vx - x * vz, x * vy - y * vx
    ddx, ddy, ddz = y * cz - z * cy, z * cx - x * cz, x * cy - y * cx
    return (vx + 2 * (w * cx + ddx), vy + 2 * (w * cy + ddy), vz + 2 * (w * cz + ddz))


def project(ordinal: int, point: tuple[float, float, float], camera=None) -> tuple[float, float]:
    """Pinhole projection to top-left pixel coordinates, independent of the engine's matrices."""
    _, position, orientation, fov = camera if camera is not None else expected_camera(ordinal)
    inverse = (-orientation[0], -orientation[1], -orientation[2], orientation[3])
    relative = tuple(point[i] - position[i] for i in range(3))
    x, y, z = rotate(inverse, relative)
    if z >= 0:
        raise AssertionError("landmark behind the camera")
    scale = math.tan(fov / 2)
    aspect = WIDTH / HEIGHT
    ndc_x = (x / -z) / (scale * aspect)
    ndc_y = (y / -z) / scale
    return (ndc_x + 1) / 2 * WIDTH, (1 - ndc_y) / 2 * HEIGHT


def find_landmark(pixels: bytes) -> tuple[int, float, float]:
    """Count and centroid (pixel centers) of saturated red pixels."""
    count = 0
    sum_x = sum_y = 0.0
    for index in range(WIDTH * HEIGHT):
        red, green, blue = pixels[index * 4 : index * 4 + 3]
        if red >= 150 and green <= 60 and blue <= 60:
            count += 1
            sum_x += index % WIDTH + 0.5
            sum_y += index // WIDTH + 0.5
    if count == 0:
        return 0, math.nan, math.nan
    return count, sum_x / count, sum_y / count


def object_camera(ordinal: int) -> tuple[int, tuple[float, float, float], tuple[float, ...], float]:
    """Camera of corridor_objects.luseq.json: a four-unit approach over four seconds."""
    return ENTRANCE_CAMERA, (0.0, 1.5, 10 - 4 * ordinal / FRAME_COUNT), (0.0, 0.0, 0.0, 1.0), 1.0


def object_landmark(ordinal: int) -> tuple[float, float, float]:
    """Landmark center from the fixture's linear translation keys."""
    fraction = ordinal / FRAME_COUNT
    return 1 - 2 * fraction, 1 + 1.5 * fraction, -5.0


def count_pixels(pixels: bytes, matches) -> int:
    return sum(1 for index in range(WIDTH * HEIGHT) if matches(*pixels[index * 4 : index * 4 + 3]))


def object_near_corners(ordinal: int) -> list[tuple[float, float, float]]:
    """Corners of the near unit box, which the fixture turns by 270 degrees through a 135-degree middle key."""
    angle = math.radians(270 * ordinal / FRAME_COUNT)
    center = (-1.5, 0.5, 4.0)
    return [
        (
            center[0] + x * math.cos(angle) + z * math.sin(angle),
            center[1] + y,
            center[2] - x * math.sin(angle) + z * math.cos(angle),
        )
        for x in (-0.5, 0.5)
        for y in (-0.5, 0.5)
        for z in (-0.5, 0.5)
    ]


def right_edge(pixels: bytes, matches) -> int:
    """Right border, in pixels, of the last column holding a matching pixel."""
    return 1 + max(index % WIDTH for index in range(WIDTH * HEIGHT) if matches(*pixels[index * 4 : index * 4 + 3]))


def is_cyan(red: int, green: int, blue: int) -> bool:
    return red <= 100 and green >= 170 and blue >= 170


def is_yellow(red: int, green: int, blue: int) -> bool:
    return red >= 170 and green >= 170 and blue <= 100


def landmark_error(directory: Path, ordinal: int) -> float:
    """Distance between the red centroid and the analytic projection; infinite when absent."""
    width, height, pixels = read_png(directory / f"frame-{ordinal:06d}.png")
    if (width, height) != (WIDTH, HEIGHT):
        raise AssertionError(f"frame {ordinal} is {width}x{height}")
    count, x, y = find_landmark(pixels)
    if count < MINIMUM_LANDMARK_PIXELS:
        return math.inf
    expected_x, expected_y = project(ordinal, LANDMARK_CENTER)
    return math.hypot(x - expected_x, y - expected_y)


class SequenceCaptureAcceptance(unittest.TestCase):
    cli: Path
    fixtures: Path
    work: Path
    full: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.full = cls.make_directory("full")
        result = cls.run_cli(cls.fixtures / "corridor.luseq.json", cls.full, *DELAY_ARGUMENTS)
        if result.returncode != 0:
            raise AssertionError(f"complete run failed with {result.returncode}:\n{result.stdout}{result.stderr}")

    @classmethod
    def make_directory(cls, name: str) -> Path:
        directory = Path(tempfile.mkdtemp(prefix=f"{name}-", dir=cls.work))
        return directory

    @classmethod
    def run_cli(cls, sequence: Path, output: Path, *arguments: str, environment: dict[str, str] | None = None):
        # No compositor: the capture must not need X11 or Wayland.
        env = dict(environment if environment is not None else os.environ)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        command = [str(cls.cli), "--sequence", str(sequence), "--output", str(output), *arguments]
        return subprocess.run(command, env=env, capture_output=True, text=True, timeout=900, check=False)

    @staticmethod
    def read_manifest(directory: Path) -> dict:
        return json.loads((directory / "run.json").read_text(encoding="utf-8"))

    def test_complete_run_commits_every_frame_in_order(self) -> None:
        manifest = self.read_manifest(self.full)
        print(f"renderer: {manifest['renderer']}", file=sys.stderr)
        self.assertEqual(manifest["format"], "ludus.sequence-capture")
        self.assertEqual(manifest["state"], "complete")
        self.assertIsNone(manifest["failure"])
        self.assertTrue(manifest["renderer"]["backend"])
        self.assertTrue(manifest["renderer"]["adapter"])
        self.assertEqual(manifest["world"], "0b7e8c1d-2f43-4a96-9d51-6c2e4f8a1b3d")
        self.assertEqual(manifest["range"], {"first": 0, "end": FRAME_COUNT, "playback_frames": FRAME_COUNT})
        self.assertEqual(manifest["extent"], {"width": WIDTH, "height": HEIGHT})
        sequence_bytes = (self.fixtures / "corridor.luseq.json").read_bytes()
        self.assertEqual(manifest["sequence"]["sha256"], hashlib.sha256(sequence_bytes).hexdigest())
        frames = manifest["frames"]
        self.assertEqual([frame["ordinal"] for frame in frames], list(range(FRAME_COUNT)))
        images = sorted(path.name for path in self.full.glob("frame-*.png"))
        self.assertEqual(images, [f"frame-{n:06d}.png" for n in range(FRAME_COUNT)])
        for frame in frames:
            path = self.full / frame["file"]
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), frame["sha256"])

    def test_times_are_exact_ordinal_fractions(self) -> None:
        for frame in self.read_manifest(self.full)["frames"]:
            time = frame["time"]
            ticks = time["tick"] + Fraction(time["numerator"], time["denominator"])
            self.assertEqual(ticks, Fraction(frame["ordinal"] * TICKS_PER_SECOND, FRAMES_PER_SECOND))

    def test_every_camera_matches_the_fixture_keys(self) -> None:
        frames = self.read_manifest(self.full)["frames"]
        for ordinal in [0, CUT_ORDINAL - 1, CUT_ORDINAL, FRAME_COUNT - 1, *range(FRAME_COUNT)]:
            frame = frames[ordinal]
            binding, position, orientation, fov = expected_camera(ordinal)
            camera = frame["camera"]
            self.assertEqual(camera["binding"], binding, ordinal)
            self.assertEqual(camera["interval"], 0 if ordinal < CUT_ORDINAL else 1, ordinal)
            for actual, expected in zip(camera["position"], position):
                self.assertAlmostEqual(actual, expected, delta=POSITION_TOLERANCE, msg=ordinal)
            self.assertEqual(tuple(camera["orientation"]), orientation, ordinal)
            self.assertAlmostEqual(camera["lens"]["vertical_fov_radians"], fov, delta=LENS_TOLERANCE, msg=ordinal)

    def test_landmark_lands_where_each_shot_projects_it(self) -> None:
        for ordinal in [0, CUT_ORDINAL - 1, CUT_ORDINAL, FRAME_COUNT - 1]:
            self.assertLessEqual(landmark_error(self.full, ordinal), LANDMARK_TOLERANCE_PIXELS, ordinal)
        # The two sides of the cut put the landmark in clearly different places.
        before = project(CUT_ORDINAL - 1, LANDMARK_CENTER)
        after = project(CUT_ORDINAL, LANDMARK_CENTER)
        self.assertGreater(math.dist(before, after), 10 * LANDMARK_TOLERANCE_PIXELS)

    def test_ordinals_captured_alone_match_the_complete_run(self) -> None:
        subset = self.make_directory("subset")
        result = self.run_cli(
            self.fixtures / "corridor.luseq.json", subset, "--first", str(CUT_ORDINAL - 1), "--count", "2"
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        manifest = self.read_manifest(subset)
        self.assertEqual(manifest["range"]["first"], CUT_ORDINAL - 1)
        complete = {frame["ordinal"]: frame for frame in self.read_manifest(self.full)["frames"]}
        for frame in manifest["frames"]:
            reference = complete[frame["ordinal"]]
            self.assertEqual(frame["time"], reference["time"])
            self.assertEqual(frame["camera"], reference["camera"])
            _, _, alone = read_png(subset / frame["file"])
            _, _, together = read_png(self.full / reference["file"])
            difference = max(abs(a - b) for a, b in zip(alone, together))
            self.assertLessEqual(difference, 1, frame["ordinal"])
            self.assertLessEqual(landmark_error(subset, frame["ordinal"]), LANDMARK_TOLERANCE_PIXELS)

    def test_misoriented_control_fails_the_landmark_check(self) -> None:
        control = self.make_directory("control")
        result = self.run_cli(
            self.fixtures / "corridor_misoriented.luseq.json", control, "--first", str(CUT_ORDINAL), "--count", "1"
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreater(landmark_error(control, CUT_ORDINAL), 10 * LANDMARK_TOLERANCE_PIXELS)

    def test_used_directory_is_refused_without_overwriting(self) -> None:
        before = {path.name: path.read_bytes() for path in self.full.iterdir()}
        result = self.run_cli(self.fixtures / "corridor.luseq.json", self.full, "--count", "1")
        self.assertEqual(result.returncode, 4, result.stdout + result.stderr)
        self.assertEqual({path.name: path.read_bytes() for path in self.full.iterdir()}, before)

    def test_object_tracks_pose_every_image(self) -> None:
        output = self.make_directory("objects")
        result = self.run_cli(self.fixtures / "corridor_objects.luseq.json", output, *DELAY_ARGUMENTS)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        manifest = self.read_manifest(output)
        self.assertEqual(manifest["state"], "complete")
        self.assertEqual([frame["ordinal"] for frame in manifest["frames"]], list(range(FRAME_COUNT)))
        self.assertEqual(manifest["ticks_per_second"], FLICKS_PER_SECOND)
        self.assertEqual({frame["objects"]["count"] for frame in manifest["frames"]}, {3})
        for ordinal in [0, 1, CUT_ORDINAL - 1, CUT_ORDINAL, 80, FRAME_COUNT - 1]:
            frame = manifest["frames"][ordinal]
            time = frame["time"]
            ticks = time["tick"] + Fraction(time["numerator"], time["denominator"])
            self.assertEqual(ticks, Fraction(ordinal * FLICKS_PER_SECOND, FRAMES_PER_SECOND))
            _, _, pixels = read_png(output / frame["file"])
            count, x, y = find_landmark(pixels)
            self.assertGreaterEqual(count, MINIMUM_LANDMARK_PIXELS, ordinal)
            expected = project(ordinal, object_landmark(ordinal), object_camera(ordinal))
            self.assertLessEqual(math.dist((x, y), expected), LANDMARK_TOLERANCE_PIXELS, ordinal)
            # The far object is drawn until the exact frame of its Step key.
            if ordinal < CUT_ORDINAL:
                self.assertGreater(count_pixels(pixels, is_cyan), MINIMUM_LANDMARK_PIXELS, ordinal)
            else:
                self.assertEqual(count_pixels(pixels, is_cyan), 0, ordinal)
            # The turned near box ends where its outermost corner projects; a quarter turn would look unturned.
            corners = [project(ordinal, corner, object_camera(ordinal)) for corner in object_near_corners(ordinal)]
            self.assertAlmostEqual(
                right_edge(pixels, is_yellow), max(corner[0] for corner in corners), delta=EDGE_TOLERANCE_PIXELS
            )
        # The last frame alone matches the complete run: no pose is inherited from earlier frames.
        alone = self.make_directory("objects-alone")
        result = self.run_cli(
            self.fixtures / "corridor_objects.luseq.json", alone, "--first", str(FRAME_COUNT - 1), "--count", "1"
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        single = self.read_manifest(alone)["frames"][0]
        reference = manifest["frames"][FRAME_COUNT - 1]
        self.assertEqual(single["objects"], reference["objects"])
        _, _, first = read_png(alone / single["file"])
        _, _, second = read_png(output / reference["file"])
        self.assertLessEqual(max(abs(a - b) for a, b in zip(first, second)), 1)

    def test_missing_object_is_refused(self) -> None:
        document = json.loads((self.fixtures / "corridor_objects.luseq.json").read_text(encoding="utf-8"))
        next(row for row in document["bindings"] if row["id"] == 2)["object"] = "1f7c4a52-6b0e-4d39-8a51-90c3b2e7d614"
        directory = self.make_directory("missing")
        sequence = directory / "missing.luseq.json"
        sequence.write_text(json.dumps(document), encoding="utf-8")
        output = self.make_directory("missing-output")
        result = self.run_cli(sequence, output)
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn("Binding 2", result.stdout + result.stderr)
        self.assertIn("Rebind", result.stdout + result.stderr)
        self.assertEqual(list(output.iterdir()), [])

    def test_bare_and_fractional_rates_parse(self) -> None:
        for rate in ["24", "48/2"]:
            output = self.make_directory("rate")
            result = self.run_cli(self.fixtures / "corridor.luseq.json", output, "--rate", rate, "--count", "1")
            self.assertEqual(result.returncode, 0, rate + result.stdout + result.stderr)
            self.assertEqual(self.read_manifest(output)["rate"], {"numerator": int(rate.split("/")[0]),
                                                                  "denominator": int((rate + "/1").split("/")[1])})

    def test_invalid_options_are_usage_errors(self) -> None:
        # Zero rates and a timeout whose nanoseconds overflow uint64 are refused before any device work.
        for option, value in [("--rate", "0"), ("--rate", "24/0"), ("--timeout-seconds", "18446744074")]:
            output = self.make_directory("usage")
            result = self.run_cli(self.fixtures / "corridor.luseq.json", output, option, value)
            self.assertEqual(result.returncode, 1, option + value + result.stdout + result.stderr)
            self.assertIn(f"Option {option} has an invalid value", result.stdout + result.stderr)
            self.assertEqual(list(output.iterdir()), [])

    @unittest.skipUnless(platform.system() == "Linux", "Vulkan driver selection is Linux-specific")
    def test_missing_vulkan_driver_fails_at_startup(self) -> None:
        output = self.make_directory("no-driver")
        environment = dict(os.environ)
        missing = str(self.work / "missing-icd.json")
        environment["VK_ICD_FILENAMES"] = missing
        environment["VK_DRIVER_FILES"] = missing
        result = self.run_cli(self.fixtures / "corridor.luseq.json", output, environment=environment)
        self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
        self.assertIn("Vulkan", result.stdout + result.stderr)
        self.assertEqual(list(output.iterdir()), [])


def main() -> int:
    if len(sys.argv) == 2 and sys.argv[1] == "--world-digest":
        print(world_digest())
        return 0
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    SequenceCaptureAcceptance.cli = Path(sys.argv[1]).resolve()
    SequenceCaptureAcceptance.fixtures = Path(sys.argv[2]).resolve()
    work = Path(sys.argv[3]).resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    SequenceCaptureAcceptance.work = work
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SequenceCaptureAcceptance)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
