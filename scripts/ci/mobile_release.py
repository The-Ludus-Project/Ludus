"""Build or replay the same Release APK and its two offline negative controls."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
PRESET = "android-clang-release"
BUILD = ROOT / "out/build" / PRESET
PACKAGE = "LudusMobileSmoke-release.apk"


def run(*args):
    subprocess.run(args, cwd=ROOT, check=True)


def build(output):
    run("cmake", "--preset", PRESET, "-DLUDUS_MOBILE_PLAYABLE=ON")
    run("cmake", "--build", "--preset", PRESET, "--parallel", "4")
    run("cmake", "--install", BUILD)
    run("scripts/mobile-sdk", PRESET, "--repair")
    mobile = BUILD / "apps/mobile"
    run("gradle", "-p", "apps/mobile/android", "-Pqualification=true",
        "-PsmokeApplicationId=org.ludus.mobile.smoke.m5.ci",
        f"-PnativeLibs={mobile / 'jniLibs'}", f"-PplayAssets={mobile / 'assets'}", "recordGameActivity")
    for name in (PACKAGE, "game-activity.json"):
        shutil.copyfile(ROOT / "apps/mobile/android/build/outputs/apk/release" / name, output / name)


def check(directory: Path, capture: bool):
    apk = directory / PACKAGE
    for name, arguments, reason in (
        ("release", ["--abi", "arm64-v8a"], ""),
        ("wrong-abi", ["--abi", "x86_64"], "Missing lib/x86_64/libludus_mobile.so"),
        ("wrong-pin", ["--abi", "arm64-v8a", "--expected-pin", "0.0.0"], "GameActivity expected 0.0.0"),
    ):
        if capture and not reason:
            arguments.extend(["--build", str(BUILD)])
        result = subprocess.run([sys.executable, "-O", ROOT / "scripts/python/mobile_apk.py", "--apk", apk, *arguments],
                                capture_output=True, text=True)
        print(result.stdout, result.stderr)
        record = json.loads(result.stdout)
        if result.returncode != int(bool(reason)) or (reason and reason not in record.get("reason", "")):
            raise ValueError(f"Unexpected result for {name}. Inspect the package check above.")
        report = directory / (name + ".json")
        if capture:
            report.write_text(result.stdout)
        elif json.loads(report.read_text()) != record:
            raise ValueError(f"{name} differs from CI. Download the APK and all reports from one run.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--replay", type=Path, help="Directory downloaded from the mobile Release job")
    options = parser.parse_args()
    directory = options.replay or ROOT / "out/mobile-release"
    if not options.replay:
        directory.mkdir(parents=True, exist_ok=True)
        build(directory)
    check(directory, not options.replay)
