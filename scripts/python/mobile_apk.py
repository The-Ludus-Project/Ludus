"""Inspect the installed Android Release fixture and its adjacent build provenance."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

from android_tools import read_android_pins, resolve_sdk
from mobile_probe import Host, check_page_alignment, ndk_prebuilt

ROOT = Path(__file__).resolve().parents[2]
GAME = "libludus_mobile.so"
RUNTIME = "libc++_shared.so"
ABI = "arm64-v8a"
MANAGED = "Lcom/google/androidgamesdk/GameActivity;"
STATIC = "libgame-activity_static.a(GameActivity.cpp.o)"
REPAIR = "Rebuild ludus_mobile with the playable Android Release preset and rerun recordGameActivity."


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def require(condition: bool, discrepancy: str) -> None:
    if not condition:
        raise ValueError(f"{discrepancy}. {REPAIR}")


def provenance(build: Path, resolved: dict, pins: dict, apk_digest: str) -> dict:
    """Bind the actual linker inputs to the unstripped JNI bytes retained in the fixture."""
    manifest = json.loads((build / "cmake/LudusSdkManifest.json").read_text())
    require(manifest["target_os"] == "Android" and manifest["build_flavor"] == "Release",
            "Expected the Android Release SDK")
    mobile = build / "apps/mobile"
    prefab = "prefab/modules/game-activity_static/libs/android.arm64-v8a/libgame-activity_static.a"
    archive = (mobile / "game-activity" / prefab).read_bytes()
    cache = (build / "CMakeCache.txt").read_text()
    override = re.search(r"^LUDUS_GAME_ACTIVITY_AAR:FILEPATH=(.+)$", cache, re.MULTILINE)
    source = Path(override[1]) if override else mobile / f"games-activity-{pins['gameActivity']}.aar"
    require(digest(source.read_bytes()) == pins["gameActivitySha256"], "Native GameActivity AAR checksum mismatch")
    with zipfile.ZipFile(source) as aar:
        require(archive == aar.read(prefab), "GameActivity prefab differs from the pinned archive")
    link = (mobile / "ludus_mobile.map").read_text()
    require(any(STATIC + ":(.text" in line and int(line.split()[2], 16) > 0
                for line in link.splitlines()), "No GameActivity code in the Release link map")
    return {"apkSha256": apk_digest, "revision": manifest["source_revision"], "resolved": resolved, "static": STATIC,
            "archiveSha256": digest(archive),
            "nativeSha256": digest((mobile / "jniLibs" / ABI / GAME).read_bytes()),
            "packSha256": digest((mobile / "assets/mobile-play.lupak").read_bytes())}


def run(*command: str | Path) -> str:
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=90)
    require(result.returncode == 0, f"{Path(command[0]).name} failed: {result.stderr.decode(errors='replace')[:200]}")
    return result.stdout.decode(errors="replace")


# Thanks to Mojica Ruiz et al., "A Large-Scale Empirical Study on Software Reuse in Mobile Apps"
# https://sail.cs.queensu.ca/data/pdfs/IEEESoftware_ALargeScaleEmpiricalStudyOnSoftwareReuseInMobileApps.pdf
# for comparing managed and native inventories. Use build evidence for static linkage and versions.
def inspect(apk: Path, abi: str, expected_pin: str, pins: dict, evidence: dict, sdk: Path) -> dict:
    tools = sdk / "build-tools" / pins["buildTools"]
    prebuilt = ndk_prebuilt(sdk / "ndk" / pins["ndk"])
    if not prebuilt or not tools.is_dir():
        raise ValueError("Missing pinned NDK or build tools. Run ./init.sh --cli --android-only.")
    readelf = prebuilt / "bin/llvm-readelf"
    with zipfile.ZipFile(apk) as package, tempfile.TemporaryDirectory() as scratch:
        names = package.namelist()
        libraries = sorted(name for name in names if name.startswith("lib/") and name.endswith(".so"))
        require(f"lib/{abi}/{GAME}" in libraries, f"Missing lib/{abi}/{GAME}; found {libraries}")
        require(abi == ABI and libraries == [f"lib/{abi}/{name}" for name in (RUNTIME, GAME)],
                f"Unexpected shared library inventory {libraries}")
        resolved = evidence["resolved"]
        require(expected_pin == pins["gameActivity"] == resolved["version"],
                f"GameActivity expected {expected_pin}, declared {pins['gameActivity']}, resolved {resolved['version']}")
        require(resolved["sha256"] == pins["gameActivitySha256"], "GameActivity Release AAR checksum mismatch")
        require(evidence["static"] == STATIC, "Missing GameActivity static link evidence")
        pack = "assets/mobile-play.lupak"
        require(names.count(pack) == 1 and digest(package.read(pack)) == evidence["packSha256"],
                "Missing or changed playable route")
        alignment = {}
        for entry in libraries:
            path = Path(scratch) / Path(entry).name
            path.write_bytes(package.read(entry))
            details = run(readelf, "-h", "-d", path)
            require(re.search(r"Machine:\s+AArch64", details) is not None, f"{entry} is not AArch64")
            alignment[path.name] = check_page_alignment(Host(), str(readelf), path)
            require(alignment[path.name]["isSixteenKilobyteAligned"], f"Unaligned LOAD segment in {entry}")
            if path.name == GAME:
                require(digest(path.read_bytes()) == evidence["nativeSha256"], "APK JNI bytes differ from link evidence")
                needed = sorted(re.findall(r"NEEDED.*?\[([^\]]+)\]", details))
        require(RUNTIME in needed, "Missing GameActivity C++ runtime dependency")
        platform = [name for name in needed if name != RUNTIME]
        system = prebuilt / "sysroot/usr/lib/aarch64-linux-android/29"
        require(all(Path(name).name == name and (system / name).is_file() for name in platform),
                f"Unaccounted native dependencies among {platform}")
    run(tools / "zipalign", "-c", "-P", "16", "4", apk)
    classes = re.findall(r"Class descriptor\s*:\s*'([^']+)'", run(tools / "dexdump", apk))
    require(classes.count(MANAGED) == 1, f"Expected one managed definition of {MANAGED}")
    return {**evidence, "abi": abi, "declared": pins["gameActivity"], "managed": MANAGED,
            "shared": libraries, "platform": platform, "alignment": alignment}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", required=True, type=Path)
    parser.add_argument("--abi", required=True)
    parser.add_argument("--expected-pin")
    parser.add_argument("--build", type=Path, help="Capture provenance from the producing Release build")
    args = parser.parse_args()
    report = {"result": "fail"}
    try:
        pins = read_android_pins(ROOT)
        report["apkSha256"] = digest(args.apk.read_bytes())
        sidecar = args.apk.with_suffix(".provenance.json")
        if args.build:
            resolved = json.loads(args.apk.with_name("game-activity.json").read_text())
            evidence = provenance(args.build, resolved, pins, report["apkSha256"])
        else:
            if not sidecar.is_file():
                raise ValueError("Missing .provenance.json. Download it with the APK or supply --build on the producing host.")
            evidence = json.loads(sidecar.read_text())
            require(isinstance(evidence, dict) and set(evidence) == {
                "apkSha256", "revision", "resolved", "static", "archiveSha256", "nativeSha256", "packSha256"
            }, "Invalid APK provenance fields")
        require(evidence["apkSha256"] == report["apkSha256"], "APK digest differs from the supplied provenance")
        require(re.fullmatch("[0-9a-f]{40}", evidence["revision"]) is not None, "Unknown SDK revision")
        report["revision"] = evidence["revision"]
        sdk = resolve_sdk(ROOT, Path.home(), os.environ)
        if sdk is None:
            raise ValueError("Set ANDROID_HOME to the installed SDK or run ./init.sh --cli --android-only.")
        report.update(inspect(args.apk, args.abi, args.expected_pin or pins["gameActivity"], pins, evidence, sdk))
        if args.build:
            sidecar.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
        report["result"] = "pass"
    except (OSError, KeyError, TypeError, ValueError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        report["reason"] = str(error)
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["result"] == "pass" else 1


if __name__ == "__main__":
    sys.exit(main())
