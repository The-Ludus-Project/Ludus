"""Build the Android device player APK and check the package that the deployment job extends.

Run it from a checkout that holds the pinned host tools and Android packages (.github/workflows/mobile-release.yml, or
./init.sh --with-android on a developer's computer). It needs no device: physical evidence belongs in
docs/development/gpu-coverage-ledger.md.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/python"))

import mobile_deploy_android as android  # noqa: E402
import mobile_probe  # noqa: E402

PRESET = "android-device-player-development"
LIBRARIES = ROOT / "out/build" / PRESET / "apps/device_player/jniLibs"
PROJECT = ROOT / "apps/device_player/android"
PACKAGE = "ludus-device-player-debug.apk"
OUTPUT = ROOT / "out/android-player"
# The player and the C++ runtime that the package carries. Android 10 provides everything else.
EXPECTED_LIBRARIES = {"libc++_shared.so", "libludus_device_player.so"}


def run(*arguments, **options) -> None:
    print("+ " + " ".join(str(argument) for argument in arguments), flush=True)
    subprocess.run([str(argument) for argument in arguments], cwd=ROOT, check=True, **options)


def build() -> Path:
    for bootstrap in (("scripts/shader-probe", "bootstrap"), ("scripts/bootstrap-luslc",),
                      ("scripts/bootstrap-vulkan-headers",)):
        run(ROOT / bootstrap[0], *bootstrap[1:])
    run("cmake", "--preset", PRESET, "-DLUDUS_WARNINGS_AS_ERRORS=ON")
    run("cmake", "--build", "--preset", PRESET, "--parallel", str(os.cpu_count() or 1))
    run("gradle", "-p", PROJECT, "assembleDebug")
    return PROJECT / "build/outputs/apk/debug" / PACKAGE


def check(apk: Path) -> dict:
    """The package's native code, its loader alignment and its requirements on the device."""
    host = mobile_probe.Host()
    ndk = mobile_probe.find_ndk(host, mobile_probe.android_sdk_root(host), None)
    prebuilt = mobile_probe.ndk_prebuilt(ndk) if ndk is not None else None
    if prebuilt is None:
        raise SystemExit("Missing the pinned NDK. " + mobile_probe.ANDROID_REMEDY)
    # A Mac has no other SPIR-V validator for the demo's shaders (ludus_tools.project_setup, spirv_validator).
    if not list(ndk.glob("shader-tools/*/spirv-val")):
        raise SystemExit("The pinned NDK no longer ships spirv-val, which Android demos prepared on a Mac need.")
    readelf = str(prebuilt / "bin/llvm-readelf")
    prefix = f"lib/{android.ABI}/"
    with zipfile.ZipFile(apk) as package:
        libraries = {name for name in package.namelist() if name.startswith("lib/")}
    if libraries != {prefix + name for name in EXPECTED_LIBRARIES}:
        raise SystemExit(f"Unexpected native libraries in the player: {sorted(libraries)}")
    library = LIBRARIES / android.ABI / "libludus_device_player.so"
    alignment = mobile_probe.check_page_alignment(host, readelf, library)
    if alignment["isSixteenKilobyteAligned"] is False:
        raise SystemExit(f"The player's library does not load on 16 KiB pages: {alignment}")
    dynamic = host.run([readelf, "-d", str(library)]).output
    needed = sorted(line.partition("[")[2].partition("]")[0] for line in dynamic.splitlines() if "(NEEDED)" in line)
    system = prebuilt / "sysroot/usr/lib/aarch64-linux-android/29"
    unknown = [name for name in needed if name not in EXPECTED_LIBRARIES and not (system / name).is_file()]
    if unknown:
        raise SystemExit(f"Android 10 does not provide {unknown}")
    with zipfile.ZipFile(apk) as package:
        packaged = package.getinfo(prefix + library.name).file_size
    if packaged >= library.stat().st_size:
        raise SystemExit("Gradle packaged the player's debug information. Check ndkVersion in "
                         "apps/device_player/android/build.gradle.")
    return {"libraries": sorted(libraries), "needed": needed, "apkBytes": apk.stat().st_size,
            "libraryBytes": packaged, **alignment}


def main() -> int:
    apk = build()
    report = check(apk)
    run(sys.executable, "-m", "unittest", "test_play_device_deploy_android.AndroidToolTests", "-v",
        env={**os.environ, "PYTHONPATH": str(ROOT / "scripts/python"), "LUDUS_ANDROID_PLAYER_APK": str(apk)})
    OUTPUT.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(apk, OUTPUT / PACKAGE)
    (OUTPUT / "player.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
