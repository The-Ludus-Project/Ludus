"""Write the redistributable handheld camera take used by tests, documentation and Editor trials.

The take is synthetic. An analytic walk through the locked-door room supplies known lens positions and rotations;
hand shake, a 1.5 % tracking scale error, lost tracking and a recentred tracking frame are added on top. No person,
place or device was recorded.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path

RATE = 60
SECONDS = 6
START_US = 12_000_000
LOST = (2.6, 2.9)
RECENTRED = 4.5
TRACKED_SCALE = 0.985
SUBJECT = (1.1, -0.3, -5.5)
MARK_SECONDS = (0.0, 0.8, 1.6, 2.4, 3.2, 4.0, 5.2, 6.0)
# Frequency in hertz, metres, radians. Periods that do not share a factor keep the marks at mixed phases.
SHAKE = ((1.9, 0.0025, 0.0035), (4.7, 0.0020, 0.0030), (8.3, 0.0012, 0.0020))
DIGITS = 7

Vector = tuple[float, float, float]
Quaternion = tuple[float, float, float, float]


def multiply(a: Quaternion, b: Quaternion) -> Quaternion:
    """Rotate by b, then by a."""
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def conjugate(q: Quaternion) -> Quaternion:
    return (-q[0], -q[1], -q[2], q[3])


def rotate(q: Quaternion, v: Vector) -> Vector:
    x, y, z, _ = multiply(multiply(q, (*v, 0.0)), conjugate(q))
    return (x, y, z)


def turn(axis: Vector, radians: float) -> Quaternion:
    half = math.sin(radians / 2)
    return (axis[0] * half, axis[1] * half, axis[2] * half, math.cos(radians / 2))


def add(a: Vector, b: Vector) -> Vector:
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def scale(a: Vector, factor: float) -> Vector:
    return (a[0] * factor, a[1] * factor, a[2] * factor)


def known_position(seconds: float) -> Vector:
    """A dolly toward the door that arcs to the right, in metres from the starting lens."""
    travel = 0.5 - 0.5 * math.cos(math.pi * seconds / SECONDS)
    return (1.6 * travel * travel, 0.12 * math.sin(math.pi * travel), -2.4 * travel)


def look_at_subject(position: Vector) -> Quaternion:
    x, y, z = (SUBJECT[i] - position[i] for i in range(3))
    yaw = math.atan2(-x, -z)
    pitch = math.atan2(y, math.hypot(x, z))
    return multiply(turn((0, 1, 0), yaw), turn((1, 0, 0), pitch))


def known_pose(seconds: float) -> tuple[Vector, Quaternion]:
    """The lens relative to its own pose at the start."""
    start = look_at_subject((0, 0, 0))
    position = known_position(seconds)
    return rotate(conjugate(start), position), multiply(conjugate(start), look_at_subject(position))


def shaken_pose(seconds: float) -> tuple[Vector, Quaternion]:
    position, rotation = known_pose(seconds)
    offset = [0.0, 0.0, 0.0]
    for index, (hertz, metres, radians) in enumerate(SHAKE):
        wave = math.sin(2 * math.pi * hertz * seconds)
        offset[index % 2] += metres * wave
        axis = (1, 0, 0) if index % 2 == 0 else (0, 1, 0)
        rotation = multiply(rotation, turn(axis, radians * wave))
    return add(position, (offset[0], offset[1], offset[2])), rotation


def rounded(values: tuple[float, ...]) -> list[float]:
    # Adding zero turns negative zero into zero.
    return [round(value, DIGITS) + 0.0 for value in values]


def pose_members(position: Vector, rotation: Quaternion) -> dict[str, list[float]]:
    return {"position": rounded(position), "rotation": rounded(rotation)}


def make_take() -> dict:
    # A portrait tablet with the tracked point below and behind the lens.
    lens_to_device = ((0.01, 0.06, 0.0), turn((0, 0, 1), math.radians(90)))
    frames = {1: ((3.2, 1.1, -0.7), turn((0, 1, 0), 2.3)), 2: ((-0.4, 1.0, 0.2), turn((0, 1, 0), -0.6))}
    device_to_lens = conjugate(lens_to_device[1])
    samples = []
    for index in range(RATE * SECONDS + 1):
        seconds = index / RATE
        sample: dict = {"capture_us": START_US + round(seconds * 1_000_000)}
        if LOST[0] <= seconds < LOST[1]:
            sample["lost"] = True
        else:
            origin = 2 if seconds >= RECENTRED else 1
            base, heading = frames[origin]
            position, rotation = shaken_pose(seconds)
            device_rotation = multiply(multiply(heading, rotation), device_to_lens)
            lens = add(base, rotate(heading, position))
            device = add(lens, scale(rotate(device_rotation, lens_to_device[0]), -1))
            sample["origin"] = origin
            sample |= pose_members(scale(device, TRACKED_SCALE), device_rotation)
        samples.append(sample)
    start = look_at_subject((0, 0, 0))
    return {
        "format": "ludus.camera-take",
        "version": 1,
        "device": {
            "name": "Synthetic tablet",
            "method": "Analytic walk with hand shake",
            "synthetic": True,
            "maximum_gap_us": 100000,
            "timing_uncertainty_us": 0,
        },
        "lens": {"policy": "device", "vertical_fov_radians": 0.9},
        "start_to_world": pose_members((-1.1, 1.5, 0.7), start),
        "subject": rounded(rotate(conjugate(start), SUBJECT)),
        "calibrations": [{"origin": origin, "lens_to_device": pose_members(*lens_to_device)} for origin in frames],
        "samples": samples,
        "marks": [
            {
                "label": chr(ord("A") + index),
                "capture_us": START_US + round(seconds * 1_000_000),
                **pose_members(*known_pose(seconds)),
            }
            for index, seconds in enumerate(MARK_SECONDS)
        ],
    }


def encode(take: dict) -> str:
    """One member or element per line, so a reader can scan samples and a diff stays small."""
    lines = []
    for key, value in take.items():
        if isinstance(value, list) and value and isinstance(value[0], dict):
            rows = ",\n".join("    " + json.dumps(row) for row in value)
            lines.append(f"  {json.dumps(key)}: [\n{rows}\n  ]")
        else:
            lines.append(f"  {json.dumps(key)}: {json.dumps(value)}")
    return "{\n" + ",\n".join(lines) + "\n}\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--check", action="store_true", help="fail when the file differs instead of writing it")
    arguments = parser.parse_args()
    text = encode(make_take())
    if arguments.check is False:
        arguments.output.write_text(text, encoding="utf-8")
        return 0
    if arguments.output.is_file() is False or arguments.output.read_text(encoding="utf-8") != text:
        print(f"{arguments.output} is stale. Build the ludus_generate_camera_take target.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
