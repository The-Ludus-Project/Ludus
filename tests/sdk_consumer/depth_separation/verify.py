#!/usr/bin/env python3
"""Replay the saved World and its presented camera through an installed Ludus SDK."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess


READBACK = re.compile(r"DEPTH_SAMPLE (\S+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)")
CONFIGURATIONS = ("Default", "ZPrepass")
CONVENTIONS = ("reverse-Z", "conventional")
DRAWS = ("front-only", "rear-only", "front-first", "rear-first")
AXIAL_DISTANCES = (119.999, 120.0)
SDK_BACKENDS = {0: "Vulkan", 3: "Metal", 4: "Direct3D 12"}


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def run(command: list[str], log: Path, cwd: Path, env: dict[str, str] | None = None) -> str:
    with log.open("w", encoding="utf-8") as output:
        result = subprocess.run(command, cwd=cwd, env=env, text=True, stdout=output,
                                stderr=subprocess.STDOUT, timeout=300, check=False)
    require(result.returncode == 0, f"{command[0]} exited {result.returncode}. See {log}")
    return log.read_text(encoding="utf-8")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def expected_depth(matrix: tuple[float, ...], axial: float, convention: str) -> float:
    clip_z = -axial * matrix[10] + matrix[14]
    clip_w = -axial * matrix[11] + matrix[15]
    value = clip_z / clip_w
    return value if convention == "reverse-Z" else 1 - value


def decode_capture(lines: str, package: str, convention: str, world: dict, matrix: tuple[float, ...]) -> dict:
    samples = []
    for match in READBACK.finditer(lines):
        name, *numbers = match.groups()
        draw, backend, width, height, red, green, blue, bits = map(int, numbers)
        require(name == package and draw == len(samples) and draw < len(DRAWS), "Unexpected draw identity or order")
        require(backend in SDK_BACKENDS and backend == world["backend"], "World and SDK used different backends")
        require((width, height) == (world["width"], world["height"]), "World and SDK extents differ")
        require(red != green and max(red, green) >= 32, f"{package} {DRAWS[draw]} is not a covered pixel")
        winner = "front" if red > green else "rear"
        depth = struct.unpack("<f", struct.pack("<I", bits))[0]
        axial = AXIAL_DISTANCES[0 if winner == "front" else 1]
        predicted = expected_depth(matrix, axial, convention)
        # The modes are close to opposite ends of the range. Check the actual stored value
        # against the captured projection even when the two conventional samples quantize together.
        require(0 < depth < 1 and abs(depth - predicted) < 1e-6,
                f"{package} {convention} {DRAWS[draw]} depth {depth} differs from {predicted}")
        samples.append({"draw": DRAWS[draw], "winner": winner, "rgb": [red, green, blue],
                        "rawDepth": depth, "rawDepthBits": f"0x{bits:08x}"})
    require(len(samples) == len(DRAWS), f"{package} {convention} did not emit all four samples")
    front, rear, *pairs = samples
    require(front["winner"] == "front" and rear["winner"] == "rear", "Isolated draw colors disagree with their identity")
    if convention == "reverse-Z":
        require(front["rawDepth"] > rear["rawDepth"], "Reverse-Z did not separate the two stored depths")
        for pair in pairs:
            require(pair["winner"] == "front" and pair["rawDepthBits"] == front["rawDepthBits"],
                    "Reverse-Z did not preserve the front depth and color in both orders")
    else:
        nearest = min((front, rear), key=lambda sample: sample["rawDepth"])
        for pair in pairs:
            require(pair["rawDepthBits"] == nearest["rawDepthBits"],
                    "Conventional capture did not retain the nearer depth code")
        if front["rawDepthBits"] == rear["rawDepthBits"]:
            require(pairs[0]["winner"] != pairs[1]["winner"], "Conventional depth tie did not follow the draw order")
        else:
            require(all(pair["winner"] == nearest["winner"] for pair in pairs),
                    "Conventional depth and color disagreed about the nearer surface")
    return {"graph": package, "depth": convention, "backend": SDK_BACKENDS[world["backend"]],
            "width": world["width"], "height": world["height"],
            "sampleCentre": [world["sampleX"] + 0.5, world["sampleY"] + 0.5],
            "hasStoredTie": front["rawDepthBits"] == rear["rawDepthBits"], "samples": samples}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor-tests", type=Path, required=True)
    parser.add_argument("--consumer", type=Path, required=True, help="Built ludus_sdk_depth_separation executable")
    parser.add_argument("--output", type=Path, required=True, help="New evidence directory")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    editor = args.editor_tests.resolve(strict=True)
    consumer = args.consumer.resolve(strict=True)
    environment = dict(os.environ, LUDUS_DEPTH_SEPARATION_EXPORT=str(output))
    environment.setdefault("QT_QPA_PLATFORM", "offscreen")
    run([str(editor), "[world-depth-separation]"], output / "world.log", output, environment)
    world = json.loads((output / "world-capture.json").read_text(encoding="utf-8"))
    require(world["graph"] == "default/Default" and world["depth"] == "reverse-Z" and world["winner"] == "front",
            "The selected World did not show the Default graph's reverse-Z front quad")
    scene = sha256(output / "scene.luscn")
    manifest = json.loads((output / "scene.manifest.json").read_text(encoding="utf-8"))
    require(manifest["sceneSha256"] == scene, "The cooked scene bytes differ from the World export manifest")
    matrix = struct.unpack("<22f", (output / "world-camera.bin").read_bytes())[:16]
    captures = []
    for configuration in CONFIGURATIONS:
        package = f"depth_{configuration}.lurgrt"
        shutil.copyfile(consumer.with_name(package), output / package)
        for convention in CONVENTIONS:
            log = output / f"{configuration}-{convention}.log"
            lines = run([str(consumer), package, convention], log, output)
            capture = decode_capture(lines, package, convention, world, matrix)
            capture["graphSha256"] = sha256(output / package)
            captures.append(capture)
    require(sha256(output / "scene.luscn") == scene, "The cooked scene changed during SDK replay")
    report = {"world": world, "savedWorldSha256": sha256(output / "depth-separation.world.json"),
              "sceneSha256": scene, "cameraSha256": sha256(output / "world-camera.bin"), "sdkCaptures": captures}
    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
