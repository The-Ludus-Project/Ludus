"""Track a fixed wide take, then stage and accept an H5 motion document."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

from body import RIG, bake, vector
from markers import track
from replay import measure

RIG_FILES = (
    "family.json",
    "mesh.json",
    "body.json",
    "targets.json",
    "builds/neutral.json",
    "rig.json",
    "rig-skin.json",
)


def read(path):
    with path.open("rb") as source:
        data = source.read(8 * 1024**2 + 1)
    if len(data) > 8 * 1024**2:
        raise ValueError("Trim the observations to 8 MiB or less")
    return json.loads(data)


def publish(path, data):
    """Never truncate the playable revision while staging the next one."""
    with tempfile.TemporaryDirectory(dir=path.parent) as directory:
        stage = Path(directory) / "candidate.json"
        stage.write_bytes(data)
        os.replace(stage, path)


def inspect_native(inspector, payload, parent):
    with tempfile.TemporaryDirectory(dir=parent) as directory:
        stage = Path(directory)
        (stage / "builds").mkdir()
        for name in RIG_FILES:
            shutil.copyfile(RIG / name, stage / name)
        (stage / "motion.json").write_bytes(payload)
        subprocess.run(
            [str(inspector.resolve()), str(stage.resolve()), "--rig", "builds/neutral.json", "motion.json"],
            check=True,
            timeout=60,
            stdout=sys.stderr,
        )


def solve(take, output, truth=None, inspector=None):
    report = {"depth": "uncertain across the entire take, check signs and floor plane"}
    for label in ("raw", "clean"):
        start = time.perf_counter()
        payload, flags = bake(take, label == "clean")
        result = {"solveMs": round(1000 * (time.perf_counter() - start), 3)}
        if truth is not None:
            result.update(measure(payload, truth))
        report[label] = result
    report["flags"] = flags
    if truth is not None:
        limits = truth["limits"]
        if set(limits) != set(report["clean"]) - {"solveMs"}:
            raise ValueError("Specify a tolerance for every motion metric")
        vector(list(limits.values()), len(limits), "metric tolerances")
        failed = [key for key, limit in limits.items() if report["clean"][key] > limit]
        if failed:
            raise ValueError(
                f"Outside tolerance for {failed}. Review path, supports and calibration. {report}"
            )
    if inspector is not None:
        inspect_native(inspector, payload, output.parent)
    digest = hashlib.sha256(json.dumps(take, sort_keys=True, allow_nan=False).encode())
    for name in RIG_FILES:
        digest.update((RIG / name).read_bytes())
    report.update(inputSha256=digest.hexdigest(), motionSha256=hashlib.sha256(payload).hexdigest())
    publish(output, payload)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    decode = commands.add_parser("track", help="create editable observations from a marked video")
    decode.add_argument("video", type=Path)
    decode.add_argument("setup", type=Path)
    decode.add_argument("output", type=Path)
    accept = commands.add_parser(
        "solve", help="fit and check a candidate before replacing the previous motion"
    )
    accept.add_argument("observations", type=Path)
    accept.add_argument("output", type=Path)
    accept.add_argument("--marks", type=Path)
    accept.add_argument("--inspector", type=Path)
    options = parser.parse_args()
    try:
        for name, value in vars(options).items():
            if name != "output" and isinstance(value, Path) and value.resolve() == options.output.resolve():
                raise ValueError("Choose a separate output path to preserve all inputs")
        if options.command == "track":
            start = time.perf_counter()
            take = track(options.video, read(options.setup))
            publish(options.output, json.dumps(take, allow_nan=False, indent=2).encode())
            report = dict(
                frames=len(take["frames"]),
                trackingSeconds=time.perf_counter() - start,
                size=take["size"],
                timeBase=take["timeBase"],
                sourceSha256=take["sourceSha256"],
            )
        else:
            truth = read(options.marks) if options.marks else None
            report = solve(read(options.observations), options.output, truth, options.inspector)
        print(json.dumps(report, indent=2))
    except (
        KeyError,
        IndexError,
        AttributeError,
        TypeError,
        ValueError,
        ArithmeticError,
        OSError,
        RecursionError,
        subprocess.SubprocessError,
    ) as error:
        parser.error(f"{error}. Check the take fields and marked intervals. Previous output preserved")


if __name__ == "__main__":
    main()
