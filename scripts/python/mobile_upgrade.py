"""Rehearse a rejected update, valid upgrade and uninstall on one disposable Android fixture."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import time
import zipfile

from android_tools import read_android_pins, resolve_sdk
from mobile_apk import ROOT, digest, run
from mobile_distribution import apk_identity, check

FIXTURE = "org.ludus.mobile.smoke.m6"
REJECTION = "INSTALL_FAILED_UPDATE_INCOMPATIBLE"


# Thanks to Android Developers, "How app updates work", https://developer.android.com/google/play/app-updates
# for the update identity rules. This fixture deliberately has no signer rotation lineage.
def check_sequence(original, rejected, update):
    check(all(item["applicationId"] == FIXTURE for item in (original, rejected, update)),
          f"Build all three APKs for the disposable {FIXTURE} application.")
    check(original["build"] < rejected["build"] == update["build"] and rejected["version"] == update["version"],
          "Use the same higher build and version for both updates.")
    check(original["signerSha256"] == update["signerSha256"] != rejected["signerSha256"],
          "Sign only the rejected update with a second unrelated fixture key.")


def payload(apk):
    with zipfile.ZipFile(apk) as package:
        return sorted((entry.filename, digest(package.read(entry))) for entry in package.infolist()
                      if not entry.filename.startswith("META-INF/"))


def installed(adb, release):
    inventory = run(*adb, "shell", "pm", "list", "packages", "-u", "--show-versioncode", FIXTURE)
    rows = [row for row in inventory.splitlines() if row.split(" ")[0] == "package:" + FIXTURE]
    if release is None:
        check(not rows, f"Found {FIXTURE}. Preserve existing data and select an unused test device.")
        return
    check(rows == [f"package:{FIXTURE} versionCode:{release['build']}"],
          "Unexpected installed version. Inspect the device before continuing.")
    path = run(*adb, "shell", "pm", "path", FIXTURE).strip().removeprefix("package:")
    check(re.fullmatch(r"/data/app/[A-Za-z0-9._~/=-]+/base\.apk", path),
          "Expected a single base APK. Use the standalone test packages.")
    check(run(*adb, "shell", "sha256sum", path).startswith(release["apkSha256"] + " "),
          "Installed bytes differ. Check the selected device and Release APK.")


def play_event(adb, pid, since, name, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        log = run(*adb, "logcat", "--pid=" + pid, "-T", since, "-d", "-s", "LudusM3:I")
        event = re.search(rf"event={name} pid={pid} .*? value=(\d+) ", log)
        if event:
            return int(event[1])
        time.sleep(1)
    raise ValueError(f"No {name} event from the current game. Inspect its LudusM3 log and save data.")


def launch(adb, release, score=None):
    installed(adb, release)
    run(*adb, "shell", "am", "force-stop", FIXTURE)
    # Limit reads to this cold launch even if Android reuses an old process ID.
    since = run(*adb, "shell", "date", "+%s.%3N").strip()
    result = run(*adb, "shell", "am", "start", "-W", "-n", FIXTURE + "/org.ludus.mobile.SmokeActivity")
    check("Status: ok" in result, "Unlock the test device and verify the fixture starts.")
    pid = run(*adb, "shell", "pidof", FIXTURE).strip()
    check(pid.isdecimal(), "Check the fixture process and the device log.")
    if score is None:
        check(play_event(adb, pid, since, "new-game") == 0, "Use an empty test device without restored saves.")
        print("Hold Move to the pad, tap Collect, then Save once within three minutes.", flush=True)
        saved = play_event(adb, pid, since, "saved", 180)
        check(saved > 0 and play_event(adb, pid, since, "collected") == saved,
              "Collect one marker and explicitly save it once.")
        return saved
    check(play_event(adb, pid, since, "loaded") == score, "Save changed. Preserve the installation for inspection.")
    return score


def rehearse(device, apks, tools):
    original, rejected, update = [apk_identity(apk, tools) for apk in apks]
    check_sequence(original, rejected, update)
    check(payload(apks[1]) == payload(apks[2]), "Build both updates from identical inputs.")
    adb = [tools.parents[1] / "platform-tools/adb", "-s", device]
    installed(adb, None)
    report = {"model": run(*adb, "shell", "getprop", "ro.product.model").strip(),
              "osBuild": run(*adb, "shell", "getprop", "ro.build.id").strip(),
              "emulator": run(*adb, "shell", "getprop", "ro.kernel.qemu").strip() == "1",
              "original": original, "rejected": rejected, "update": update}
    run(*adb, "install", "--no-incremental", apks[0])
    score = launch(adb, original)
    attempt = subprocess.run([*adb, "install", "--no-incremental", "-r", apks[1]],
                             capture_output=True, text=True, timeout=90)
    check(attempt.returncode != 0 and REJECTION in attempt.stdout + attempt.stderr,
          "Expected a signer rejection. Inspect the installed application and the two test certificates.")
    report.update(saved=score, rejection=REJECTION, afterRejection=launch(adb, original, score))
    run(*adb, "install", "--no-incremental", "-r", apks[2])
    report["afterUpgrade"] = launch(adb, update, score)
    installed(adb, update)
    run(*adb, "uninstall", FIXTURE)
    installed(adb, None)
    report["uninstalled"] = True
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", required=True, help="ADB serial of the selected test device")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("apks", nargs=3, type=Path, help="Original, wrong-key update, matching-key update")
    options = parser.parse_args()
    try:
        sdk = resolve_sdk(ROOT, Path.home(), os.environ)
        check(sdk, "Set ANDROID_HOME to the pinned SDK.")
        check(not options.output.exists() and options.output.parent.is_dir(), "Choose a new evidence file.")
        report = rehearse(options.device, options.apks, sdk / "build-tools" / read_android_pins(ROOT)["buildTools"])
        with options.output.open("x") as output:
            output.write(json.dumps(report, indent=2, sort_keys=True) + "\n")
    except (OSError, ValueError, subprocess.SubprocessError, zipfile.BadZipFile) as error:
        parser.exit(1, f"Upgrade rehearsal stopped ({error}). Inspect the fixture before retrying.\n")


if __name__ == "__main__":
    main()
