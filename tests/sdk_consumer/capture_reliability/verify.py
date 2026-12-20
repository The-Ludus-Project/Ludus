"""Compare a saved World and a relocated reference_scene installation on macOS."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts/python"))
from capture_hdr import HEADER_BYTES, decode

SAMPLES = 16
DEPTH = 4
SEED = 871
MODES = {"cpu": "cpu_oracle", "gpu-compute": "gpu_compute"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def measure(command, directory, name, **environment):
    log = directory / f"{name}.log"
    start = time.monotonic()
    with log.open("wb") as stream:
        result = subprocess.run(["/usr/bin/time", "-l", *command], cwd=directory, stdout=stream,
                                stderr=subprocess.STDOUT, env={**os.environ, **environment}, timeout=600)
    seconds = time.monotonic() - start
    text = log.read_text(errors="replace")
    require(result.returncode == 0, f"{log}: exit {result.returncode}\n{text[-3000:]}")
    peak = re.search(r"(\d+)\s+maximum resident set size", text)
    require(peak, f"Missing peak RSS in {log}")
    metrics = {key: int(value) for line in text.splitlines() if "REF3 " in line
               for key, value in re.findall(r"(\w+)=(\d+)", line)}
    require("cancel_ns" in metrics, f"Missing cancellation evidence in {log}")
    device = re.search(r"REF3 .*?backend=([0-9]+) adapter=([^\r\n]+)", text)
    require(device, f"Missing device record in {log}")
    return dict(seconds=seconds, peak_rss_bytes=int(peak[1]), adapter=device[2].strip(), **metrics)


def check_capture(data, mode, side, revision):
    metadata, _ = decode(data, keep_pixels=False)
    expected = dict(width=side, height=side, seed=SEED, max_depth=DEPTH, roulette_depth=3,
                    minimum_samples=SAMPLES, maximum_samples=SAMPLES, target_samples=SAMPLES,
                    revision=revision, traversal=MODES[mode], center_rays=False, partial=False,
                    camera_position=[0, 0, -80], sampler=1, material_profile="single_scattering",
                    environment=[0, 0, 0], medium=None, optical_wavelength_world=0)
    for key, value in expected.items():
        require(metadata[key] == value, f"{mode} {key}: {metadata[key]} != {value}")
    metadata["records_sha256"] = hashlib.sha256(data[HEADER_BYTES:]).hexdigest()
    return metadata


def compare_tracers(cpu, gpu):
    oracle, reference = decode(cpu)
    compute, actual = decode(gpu)
    for field in ("world_to_clip", "environment", "scene_fingerprint", "profile", "texture_mip",
                  "secondary_distance", "light_count"):
        require(oracle[field] == compute[field], f"CPU/GPU {field} differs")
    largest = 0
    worst = 0
    total = 0
    count = 0
    require(any(max(pixel[:3]) > 0 for pixel in reference), "Black reference image")
    for index, (left, right) in enumerate(zip(reference, actual, strict=True)):
        error = max(abs(left[c] - right[c]) for c in range(3))
        if error > largest:
            largest = error
            worst = index
        total += error
        count += error > 0
    # The adjoint fixture's heaviest conditional branch is 9/4. Permit one changed
    # draw per pixel plus the existing rounding allowance, including edge pixels.
    if largest > (9 / 4) / SAMPLES + 0.002:
        raise ValueError(f"Pixel {worst}: CPU {reference[worst]}, GPU {actual[worst]}")
    return dict(max_channel_error=largest, mean_pixel_max_error=total / len(reference),
                different_pixels=count, pixels=len(reference))


def run_pair(editor, sdk, project, directory, mode, side):
    directory.mkdir(parents=True, exist_ok=False)
    world = measure([editor, "[.capture-reliability]"], directory, "editor", QT_QPA_PLATFORM="offscreen",
                    LUDUS_CAPTURE_TRIAL_OUTPUT=str(directory), LUDUS_CAPTURE_TRIAL_MODE=mode,
                    LUDUS_CAPTURE_TRIAL_SIDE=str(side), LUDUS_CAPTURE_TRIAL_PROJECT=str(project))
    installed = measure([sdk, directory, directory, str(side), str(SAMPLES), f"{mode}-trial",
                         str(DEPTH), str(SEED)], directory, "sdk")
    require((world["adapter"], world["backend"]) == (installed["adapter"], installed["backend"]),
            "Editor and SDK ran on different devices")
    require("service_ns" in world and "advance_ns" in installed, "Missing host timing evidence")
    if mode == "gpu-compute":
        require(world["bands"] == installed["bands"] > 0, "Band schedules differ")
        for label, run in (("Editor", world), ("SDK", installed)):
            require(run["outstanding_frames"] > 0, f"{label} no outstanding GPU submission at cancellation")
            require(run["dispatches"] == SAMPLES * run["bands"], f"{label} missing GPU transport timestamps")
            require(0 < run["transport_ns"] <= 250_000_000, f"{label} invalid or over-budget transport timing")
    baseline = (directory / "editor.luhdr").read_bytes()
    replay = (directory / "capture.luhdr").read_bytes()
    world["capture"] = check_capture(baseline, mode, side, 1)
    installed["capture"] = check_capture(replay, mode, side, 2)
    require(baseline[HEADER_BYTES:] == replay[HEADER_BYTES:], f"{mode} Editor/SDK pixels differ")
    for key, value in world["capture"].items():
        if key not in ("revision", "sha256"):
            require(value == installed["capture"][key], f"{mode} Editor/SDK {key} differs")
    if mode == "gpu-compute":
        # Public CLI admits 1024², but the renderer must reject it within this sample's 128 MiB budget.
        result = subprocess.run([sdk, directory, directory, "1024", "2", mode], cwd=directory,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        (directory / "budget.log").write_bytes(result.stdout)
        require(result.returncode == 9 and b"Reduce the extent" in result.stdout,
                "Expected actionable memory rejection at capture creation")
        require((directory / "capture.luhdr").read_bytes() == replay, "Budget rejection replaced the SDK export")
    return dict(editor=world, sdk=installed, scene_sha256=digest(directory / "scene.luscn"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor-tests", type=Path, required=True)
    parser.add_argument("--sdk-capture", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    editor = args.editor_tests.resolve(strict=True)
    sdk = args.sdk_capture.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    report = dict(started_utc=datetime.now(timezone.utc).isoformat(), fixture="adjoint-scattering.pbrt",
                  editor_sha256=digest(editor), sdk_sha256=digest(sdk), os=platform.platform(),
                  revision=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                  driver=subprocess.check_output(["sw_vers", "-buildVersion"], text=True).strip(), runs={})
    # Importing again allocates new asset IDs and can reorder materials in the cooked bundle.
    project = output / "project"
    project.mkdir(exist_ok=False)
    with (output / "setup.log").open("wb") as stream:
        subprocess.run([editor, "[.capture-reliability-setup]"], cwd=output, stdout=stream,
                       stderr=subprocess.STDOUT, timeout=180, check=True,
                       env={**os.environ, "QT_QPA_PLATFORM": "offscreen", "LUDUS_CAPTURE_TRIAL_PROJECT": str(project)})
    world = project / "adjoint-scattering.world.json"
    report["world_sha256"] = digest(world)
    exports = set()
    for side in (256, 640):
        root = output / str(side)
        runs = report["runs"][side] = {}
        for mode in MODES:
            runs[mode] = run_pair(editor, sdk, project, root / mode, mode, side)
            require(digest(world) == report["world_sha256"], "Saved World changed during capture")
            exports.add(runs[mode]["scene_sha256"])
            require(len(exports) == 1, "World export changed between runs")
            print(side, mode, runs[mode]["editor"]["capture"]["records_sha256"], flush=True)
        runs["comparison"] = compare_tracers(*((root / mode / "editor.luhdr").read_bytes() for mode in MODES))
        (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
