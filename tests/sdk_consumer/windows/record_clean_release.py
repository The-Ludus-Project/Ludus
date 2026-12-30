"""Record D8 observations on a disposable Windows clone with standard Python only.

Use independently authenticated SHA256SUMS from the release workstation.
Never install, launch, delete or extract anything on the operator's behalf.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import sys
import zipfile
from datetime import datetime, timezone
from pathlib import Path


def digest(path: Path) -> str:
    result = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def inventory(root: Path) -> dict:
    """Include relative names and lengths so renames and empty fixtures are visible."""
    def propagate(error):
        raise error

    files = {}
    if not root.is_dir() or getattr(root.lstat(), "st_file_attributes", 0) & 0x400 or root.is_symlink():
        raise ValueError(f"Use a regular local directory for {root}")
    for parent, directories, names in os.walk(root, onerror=propagate):
        for name in directories + names:
            path = Path(parent) / name
            status = path.lstat()
            if path.is_symlink() or getattr(status, "st_file_attributes", 0) & 0x400:
                raise ValueError(f"Remove links and reparse points from {root}")
            if path.is_file():
                files[path.relative_to(root).as_posix()] = [status.st_size, digest(path)]
    return files


def check_digest(archive: Path, expected: str) -> None:
    actual = digest(archive)
    if actual != expected:
        raise ValueError(f"Wrong archive {archive} ({actual}). Recheck the trusted SHA256SUMS.")


def check_install(archive: Path, expected: str, installed: Path) -> str:
    check_digest(archive, expected)
    with zipfile.ZipFile(archive) as package:
        raw = package.read("distribution.json")
    manifest = json.loads(raw)
    if manifest["channel"] != "public":
        raise ValueError("Use the public archive verified on the release workstation.")
    expected_files = {item["path"]: [item["size"], item["sha256"]] for item in manifest["files"]}
    expected_files["distribution.json"] = [len(raw), hashlib.sha256(raw).hexdigest()]
    files = inventory(installed)
    if files != expected_files:
        changed = sorted(name for name in files.keys() | expected_files.keys()
                         if files.get(name) != expected_files.get(name))
        raise ValueError(f"Extract the original package into a new directory. Differences: {changed[:5]}")
    return expected


def fixture_digests(root: Path) -> dict:
    result = {}
    for name in ("projects", "saves", "settings"):
        files = inventory(root / name)
        if not any(size for size, _ in files.values()):
            raise ValueError(f"Seed nonempty {name} in the external fixture before the upgrade.")
        result[name] = hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest()
    return result


def record(args, ask=input) -> dict:
    if sys.platform != "win32" or platform.machine().lower() != "amd64":
        raise ValueError("Restore a clean Windows x64 guest to collect D8 observations.")
    tools = [name for name in ("cl", "devenv", "qmake", "ludus", "slangc", "dxc", "ludus-shader-worker")
             if shutil.which(name)]
    if tools:
        raise ValueError(f"Restore the clean image. Found development tools on PATH: {tools}")
    check_digest(args.archive, args.sha256)
    if args.previous:
        check_digest(args.previous, args.previous_sha256)
        if args.sha256 == args.previous_sha256:
            raise ValueError("Select two distinct release archives.")
    current = args.root / "candidate"
    previous = args.root / "previous"
    if current.exists() or current.is_symlink() or previous.exists() or previous.is_symlink():
        raise ValueError("Start from the baseline with empty install locations.")
    if ask("Confirm no prior Ludus, Qt or development tools and no build shares. Type clean: ") != "clean":
        raise ValueError("Restore the isolated baseline and check installed software and shares.")
    run = {"snapshot": args.snapshot, "clone": args.clone, "windowsBuild": platform.version(),
           "startedUtc": datetime.now(timezone.utc).isoformat(), "runtime": args.runtime,
           "cleanBaselineConfirmed": True}
    if args.previous:
        fixture = args.fixture.resolve()
        if fixture.is_relative_to(args.root.resolve()) or args.root.resolve().is_relative_to(fixture):
            raise ValueError("Keep the fixture separate from both installations.")
        ask(f"Extract the previous archive into {previous} and press Enter: ")
        run["previousSha256"] = check_install(args.previous, args.previous_sha256, previous)
        ask("Seed the external fixture using the previous installation and close the app. Enter: ")
        run["before"] = fixture_digests(fixture)
    ask(f"Extract the exact candidate into {current} and press Enter: ")
    run["archiveSha256"] = check_install(args.archive, args.sha256, current)
    run["launch"] = ask("Install prerequisites and exercise the payload. Record result or pending reason: ").strip()
    if not run["launch"]:
        raise ValueError("Record the launch observation or explain why it remains pending.")
    if args.previous:
        ask("Close the upgraded app after checking the original project, save and settings. Enter: ")
        run["afterUpgrade"] = fixture_digests(fixture)
        check_install(args.previous, args.previous_sha256, previous)
        ask("Select the previous version, check the fixture again and close it. Enter: ")
        run["afterRollback"] = fixture_digests(fixture)
        ask(f"Remove only {current}, preserving authored data. Enter: ")
        if current.exists() or current.is_symlink():
            raise ValueError("Candidate still present. Check the removal step.")
        check_install(args.previous, args.previous_sha256, previous)
        run["afterRemoval"] = fixture_digests(fixture)
    return run


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("archive", "root", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("sha256", "snapshot", "clone", "runtime"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--previous", type=Path)
    parser.add_argument("--previous-sha256")
    parser.add_argument("--fixture", type=Path)
    args = parser.parse_args()
    upgrade = (args.previous, args.previous_sha256, args.fixture)
    if any(upgrade) and not all(upgrade):
        parser.error("supply --previous, --previous-sha256 and --fixture together")
    try:
        if args.output.exists():
            raise ValueError("Choose a new observation file for this clone.")
        run = record(args)
        with args.output.open("x", encoding="utf-8") as output:
            json.dump(run, output, indent=2)
    except (OSError, ValueError, KeyError, EOFError, zipfile.BadZipFile) as exc:
        print(f"Windows observation incomplete: {exc}", file=sys.stderr)
        return 1
    print("Recorded observations. Review against the signed archives on the release workstation.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
