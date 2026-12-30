"""Run the installed consumer in an empty directory and check committed graph images."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys


def check_frames(directory: Path, ordinals: list[int]) -> list[dict]:
    manifest = json.loads((directory / "run.json").read_bytes())
    expected = "failed" if directory.name == "failed" else "complete"
    if manifest["state"] != expected:
        raise ValueError(f"{directory} ended in {manifest['state']}")
    if expected == "failed":
        if manifest["failure"]["ordinal"] != 1 or list(directory.glob("frame-000001.*")):
            raise ValueError("The rejected generation must fail at the cut without an image")
    frames = manifest["frames"]
    if [entry["ordinal"] for entry in frames] != ordinals:
        raise ValueError(f"Unexpected ordinals in {directory}")
    for entry in frames:
        ordinal = entry["ordinal"]
        if (entry["time"]["tick"] != ordinal or entry["time"]["numerator"] != 0
                or entry["camera"]["binding"] != ordinal + 1
                or entry["sampling_revision"] != manifest["renderer"]["seed"] + ordinal):
            raise ValueError(f"Wrong time, camera or stochastic identity at {directory}/{ordinal}")
        for field, digest in (("linear", "linear_sha256"), ("file", "sha256")):
            path = directory / entry[field]
            if hashlib.sha256(path.read_bytes()).hexdigest() != entry[digest]:
                raise ValueError(f"Committed hash mismatch for {path}")
    return frames


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path, help="Installed consumer prefix")
    parser.add_argument("output", type=Path, help="New directory for all five runs")
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True)
    runs = {"isolated": [1], "unlit": [1], "full": [0, 1], "delayed": [0, 1], "failed": [0]}
    for name in runs:
        (root / name).mkdir()
    shutil.copyfile(args.prefix / "graph.lurgrt", root / "graph.lurgrt")
    executable = "sequence_lighting.exe" if sys.platform == "win32" else "sequence_lighting"
    subprocess.run([args.prefix.resolve() / "bin" / executable], cwd=root, check=True, timeout=1560)
    frames = {name: check_frames(root / name, ordinals) for name, ordinals in runs.items()}
    if frames["full"] != frames["delayed"] or frames["full"][1:] != frames["isolated"]:
        raise ValueError("A delay or a direct seek changed a committed frame")
    if frames["failed"] != frames["full"][:1]:
        raise ValueError("A failed cut changed an earlier committed frame")
    print(f"Verified sequence lighting, exact ordinals, repeatability and failed cut in {root}")


if __name__ == "__main__":
    main()
