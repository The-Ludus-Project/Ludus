"""Prepare the pinned Emscripten SDK manager and notice when a build directory predates the pin."""
from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import time

from pinned_download import fetch

RELEASES = "emscripten-releases-tags.json"
STAMP = "ludus-web-sdk.txt"


def knows_release(sdk: Path, lock: dict) -> bool:
    """Whether the SDK manager's own release list maps the pinned version to the pinned revision."""
    try:
        releases = json.loads((sdk / RELEASES).read_text())["releases"]
    except (OSError, ValueError, KeyError):
        return False
    return releases.get(lock["emscripten"]) == lock["sdk_revision"]


def ensure_manager(sdk: Path, lock: dict, archive: Path, *, sleep=time.sleep) -> None:
    """Extract the pinned SDK manager when it is missing or too old to install the pinned release.

    A manager installs only the releases in the list it ships with, so a checkout prepared for an
    older pin needs the new manager first. Installed tools stay in place; the manager replaces them.
    A manager that already knows the release is kept, so a rollback downloads no archive.
    """
    if (sdk / "emsdk").is_file():
        if knows_release(sdk, lock):
            return
    elif sdk.exists() and any(sdk.iterdir()):
        raise RuntimeError(f"Incomplete SDK directory {sdk}; move it aside or delete it, then retry")
    archive.parent.mkdir(parents=True, exist_ok=True)
    fetch("Emscripten SDK manager", {"url": lock["emsdk_archive"], "sha256": lock["emsdk_archive_sha256"]},
          archive, sleep=sleep)
    sdk.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=sdk.parent, prefix="emsdk-") as directory:
        with tarfile.open(archive) as source:
            source.extractall(directory, filter="data")
        roots = list(Path(directory).iterdir())
        if len(roots) != 1 or not knows_release(roots[0], lock):
            raise RuntimeError(f"The pinned SDK archive does not list Emscripten {lock['emscripten']} "
                               f"at revision {lock['sdk_revision']}; check config/web_toolchain.json")
        shutil.copytree(roots[0], sdk, symlinks=True, dirs_exist_ok=True)


def install(sdk: Path, lock: dict, archive: Path, *, run=subprocess.check_call) -> None:
    """Install and activate the pinned release; run executes one argument list."""
    ensure_manager(sdk, lock, archive)
    run([sdk / "emsdk", "install", lock["emscripten"]])
    run([sdk / "emsdk", "activate", lock["emscripten"]])


def get_configure_arguments(build: Path, lock: dict) -> list[str]:
    """--fresh when build was configured with another SDK, whose compiler results its cache keeps."""
    if not (build / "CMakeCache.txt").is_file():
        return []
    stamp = build / STAMP
    return [] if stamp.is_file() and stamp.read_text().strip() == lock["sdk_revision"] else ["--fresh"]


def record_configured_sdk(build: Path, lock: dict) -> None:
    """Remember the SDK that build was configured with."""
    (build / STAMP).write_text(lock["sdk_revision"] + "\n")
