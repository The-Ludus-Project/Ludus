"""Track, validate and replay a private Take 1 revision. All outputs are immutable."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import time

from capture import read
from face_motion import calibrate, poses, rig_digest, solve
from face_provider import track
from recording import digest_file


def peak_mib():
    import resource

    return resource.getrusage(resource.RUSAGE_SELF).ru_maxrss / (
        1024**2 if sys.platform == "darwin" else 1024
    )


def fingerprint(data):
    return hashlib.sha256(json.dumps(data, sort_keys=True, allow_nan=False).encode()).hexdigest()


def stage_revision(output, inputs, produce, check):
    """Publish once on the same filesystem. Late completion cannot replace a newer result."""
    if output.exists():
        raise ValueError("Choose a new output name to keep the existing revision")
    check()
    before = [digest_file(path) for path in inputs]
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        candidate = Path(directory) / "candidate"
        report = produce(candidate)
        if before != [digest_file(path) for path in inputs]:
            raise ValueError("Inputs changed during processing. Retry with the current revision")
        check()
        os.link(candidate, output)
    return report


def process(options):
    start = time.perf_counter()

    def check():
        if options.cancel and options.cancel.exists():
            raise ValueError("Cancelled. Remove the cancellation file before retrying")
        if peak_mib() > options.memory_mib:
            raise ValueError("Peak memory exceeded the budget. Reduce the resolution or raise --memory-mib")

    def produce(candidate):
        if options.command == "track":
            data = track(options.video, options.model, read(options.settings), check)
            calibrate(data)
            data["observationSha256"] = fingerprint(data)
            report = {key: data[key] for key in ("rotation", "timeBase", "size", "trackingSeconds")}
            report.update(
                frames=len(data["frames"]), missing=sum(f["values"] is None for f in data["frames"])
            )
        elif options.command == "solve":
            take = read(options.take)
            observed = {k: v for k, v in take.items() if k not in ("profile", "observationSha256")}
            if fingerprint(observed) != take["observationSha256"]:
                raise ValueError("Observations changed. Restore the take or re-track before applying edits")
            if digest_file(options.video) != take["sourceSha256"]:
                raise ValueError("Source changed. Relink the original recording or track a new revision")
            data = solve(take, read(options.marks))
            data.update(takeSha256=fingerprint(take), sourceSha256=take["sourceSha256"])
            for name in ("raw", "corrected", "authored"):
                if name not in data["variants"]:
                    continue
                if name == "corrected" and data["variants"]["raw"] == data["variants"][name]:
                    continue
                for _ in poses(data["variants"][name], options.inspector, candidate.parent, check):
                    check()
            if data["rigSha256"] != rig_digest():
                raise ValueError("Rig changed during validation. Solve the take again")
            report = dict(flaggedFrames=data["flaggedFrames"], metrics=data["metrics"])
        else:
            from face_preview import render

            bake = read(options.bake)
            expected = bake.pop("bakeSha256")
            if expected != fingerprint(bake):
                raise ValueError("Baked tracks changed. Restore the accepted bake or solve again")
            if bake["rigSha256"] != rig_digest():
                raise ValueError("Select the saved target rig revision or solve again")
            if options.video and digest_file(options.video) != bake["sourceSha256"]:
                raise ValueError("Relink the original recording for comparison")
            if options.variant not in bake["variants"]:
                raise ValueError("Add authored control keys to the marks and solve again")
            render(bake, options.inspector, candidate, options.variant, options.video, check)
            if bake["rigSha256"] != rig_digest():
                raise ValueError("Rig changed during preview. Restore the matching rig and retry")
            return dict(variant=options.variant)
        profile = dict(
            host=platform.platform(),
            machine=platform.machine(),
            python=platform.python_version(),
            seconds=time.perf_counter() - start,
            peakMiB=peak_mib(),
        )
        data["profile"] = profile
        if options.command == "solve":
            data["bakeSha256"] = fingerprint(data)
        candidate.write_text(json.dumps(data, allow_nan=False, separators=(",", ":")), encoding="utf-8")
        # A large settings or edit document can fit on its own but exceed
        # the reader budget once combined with the samples.
        read(candidate)
        return dict(report, profile=profile)

    inputs = [
        path
        for key, path in vars(options).items()
        if isinstance(path, Path) and key not in ("output", "cancel")
    ]
    return stage_revision(options.output, inputs, produce, check)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for name, arguments in (
        ("track", ("video", "model", "settings")),
        ("solve", ("video", "take", "marks")),
        ("preview", ("bake",)),
    ):
        command = commands.add_parser(name)
        for argument in (*arguments, "output"):
            command.add_argument(argument, type=Path)
        if name != "track":
            command.add_argument("--inspector", type=Path, required=True)
        if name == "preview":
            command.add_argument(
                "--video", type=Path, help="add the private original, flags and control traces"
            )
            command.add_argument(
                "--variant", choices=("neutral", "jaw", "raw", "corrected", "authored"), default="corrected"
            )
        command.add_argument("--cancel", type=Path, help="stop if this file appears")
        command.add_argument("--memory-mib", type=int, default=1024)
    try:
        print(json.dumps(process(parser.parse_args()), indent=2))
    except (
        ArithmeticError,
        AttributeError,
        IndexError,
        KeyError,
        OSError,
        RuntimeError,
        TypeError,
        ImportError,
        ValueError,
        RecursionError,
        subprocess.SubprocessError,
    ) as error:
        parser.error(
            f"{error}. Check local inputs, dependencies and rig controls. Existing revisions preserved"
        )


if __name__ == "__main__":
    main()
