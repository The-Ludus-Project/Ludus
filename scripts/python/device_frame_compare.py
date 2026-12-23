#!/usr/bin/env python3
"""Compare two images saved by the Play on Device player (apps/device_player/device_frame.h).

``same`` checks that an iPad drew what this Mac draws from the same package: both files must name one demo and one
graph. ``different`` checks that two demos with one World, camera and size show a visibly different algorithm.

The measure is the absolute difference of 8-bit sRGB channels, over the red, green and blue of every pixel. Alpha is
ignored because the iPad's screen ignores it. The limits and their reasons are in
docs/architecture/playable-world-workflow.md, "Compare a demo's images".
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

PIXELS_FILE = "ludus-demo-frame.rgba"
DESCRIPTION_FILE = "ludus-demo-frame.json"
FORMAT = "LudusDeviceFrame"
VERSION = 1
PIXEL_BYTES = 4
MAX_EXTENT = 16384
MAX_DESCRIPTION_BYTES = 4096

# One GPU family's filtering, interpolation and rounding against another's: a few code values, and larger
# differences only along edges.
SAME_MAX_MEAN = 1.0
SAME_CHANNEL_TOLERANCE = 8
SAME_MAX_OUTLIERS = 0.01
# A visible change of algorithm: many pixels move by more than any rounding.
DIFFERENT_CHANNEL_CHANGE = 32
DIFFERENT_MIN_CHANGED = 0.05


class FrameError(Exception):
    """An unreadable or unrelated image, with its repair."""


def read_frame(directory: Path) -> tuple[dict, bytes]:
    try:
        with (directory / DESCRIPTION_FILE).open("rb") as stream:
            description = json.loads(stream.read(MAX_DESCRIPTION_BYTES))
        width, height = description["width"], description["height"]
        if description["format"] != FORMAT or description["version"] != VERSION:
            raise FrameError(f"{directory} holds another image format or version. Save the image again.")
        if not all(type(extent) is int and 0 < extent <= MAX_EXTENT for extent in (width, height)):
            raise FrameError(f"{directory} names an invalid image size. Save the image again.")
        size = width * height * PIXEL_BYTES
        with (directory / PIXELS_FILE).open("rb") as stream:
            pixels = stream.read(size + 1)
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise FrameError(f"{directory} holds no complete image ({error.__class__.__name__}). Save it again.") from error
    if len(pixels) != size:
        raise FrameError(f"{directory} holds a truncated or oversized image. Save it again.")
    return description, pixels


def measure(first: bytes, second: bytes) -> dict:
    """Mean channel difference and the fractions of pixels beyond each limit."""
    total = 0
    pixels = len(first) // PIXEL_BYTES
    largest = bytearray(pixels)
    for channel in range(PIXEL_BYTES - 1):
        differences = [abs(a - b) for a, b in zip(first[channel::PIXEL_BYTES], second[channel::PIXEL_BYTES])]
        total += sum(differences)
        largest = bytearray(map(max, largest, differences))
    return {"mean": total / (pixels * (PIXEL_BYTES - 1)),
            "outliers": sum(value > SAME_CHANNEL_TOLERANCE for value in largest) / pixels,
            "changed": sum(value > DIFFERENT_CHANNEL_CHANGE for value in largest) / pixels}


def compare(kind: str, first: Path, second: Path) -> dict:
    first_description, first_pixels = read_frame(first)
    second_description, second_pixels = read_frame(second)
    if any(first_description[name] != second_description[name] for name in ("width", "height")):
        raise FrameError("The images have different sizes. Save both at one drawable size.")
    is_same_demo = first_description["demo"] == second_description["demo"]
    if kind == "same" and not is_same_demo:
        raise FrameError("The images come from different demos. Save both from one prepared package.")
    if kind == "different" and is_same_demo:
        raise FrameError("The images come from one demo. Save them from two prepared packages.")
    result = measure(first_pixels, second_pixels)
    passed = (result["mean"] <= SAME_MAX_MEAN and result["outliers"] <= SAME_MAX_OUTLIERS if kind == "same"
              else result["changed"] >= DIFFERENT_MIN_CHANGED)
    return {"comparison": kind, "passed": passed, "width": first_description["width"],
            "height": first_description["height"], "demos": [first_description["demo"], second_description["demo"]],
            "graphs": [first_description["graph"], second_description["graph"]], **result}


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("comparison", choices=("same", "different"))
    parser.add_argument("first", type=Path, help="directory holding the first saved image")
    parser.add_argument("second", type=Path, help="directory holding the second saved image")
    options = parser.parse_args(argv)
    try:
        result = compare(options.comparison, options.first, options.second)
    except FrameError as error:
        print(f"device-frame-compare: {error}", file=sys.stderr)
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
