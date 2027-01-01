"""The parts of the Play on Device deployment job that every platform shares.

mobile_deploy.py owns the command line and the Apple steps, and mobile_deploy_android.py the Android steps. This module
owns the job's stages and report, device handles, the correlation of a launch with its first frame and the kept packages.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass, field
import datetime
import hashlib
import hmac
import json
import os
from pathlib import Path
import secrets
import shutil
import signal
import subprocess
import tempfile
import threading
import time
from typing import Protocol

import mobile_probe
from ludus_tools import device_package
from ludus_tools.errors import ToolingError
from mobile_probe import Result

SCHEMA_VERSION = 1

STATUS_PASSED = "passed"
STATUS_FAILED = "failed"
STATUS_USAGE = "usage"
STATUS_NOT_INSTALLED = "not-installed"
STATUS_BLOCKED = "blocked"
STATUS_UNKNOWN = "unknown"
STATUS_CANCELLED = "cancelled"
EXIT_CODES = {
    STATUS_PASSED: 0,
    STATUS_FAILED: 1,
    STATUS_USAGE: 2,
    STATUS_NOT_INSTALLED: 3,
    STATUS_BLOCKED: 4,
    STATUS_UNKNOWN: 5,
    STATUS_CANCELLED: 130,
}

# Command results that never come from the tools themselves.
COMMAND_MISSING = 127
COMMAND_TIMED_OUT = 124
COMMAND_CANCELLED = 130

QUERY_TIMEOUT_SECONDS = 60
SIGNING_TIMEOUT_SECONDS = 300
DEFAULT_INSTALL_TIMEOUT_SECONDS = 600
DEFAULT_LAUNCH_TIMEOUT_SECONDS = 120
DEFAULT_FRAME_TIMEOUT_SECONDS = 90
POLL_INTERVAL_SECONDS = 1.0
MINIMUM_POLL_SECONDS = 0.01
TERMINATE_GRACE_SECONDS = 5

MAX_RECORD_BYTES = 64 * 1024 * 1024
SHORT_IDENTITY_CHARACTERS = 16
HANDLE_DIGEST_CHARACTERS = 8
SELECTOR_KEY_BYTES = 32
LAUNCH_NONCE_BYTES = 8
HASH_CHUNK_BYTES = 1024 * 1024
SELECTOR_KEY_NAME = "device-selector.key"
REPORT_NAME = "last-report.json"
VERIFIED_DIRECTORY = "verified"
STAGING_DIRECTORY = "staging"
VERIFIED_RECORD_NAME = "record.json"
# apps/device_player/device_frame.h; device_frame_compare.py compares two of them.
FRAME_FILES = ("ludus-demo-frame.rgba", "ludus-demo-frame.json")


class Stop(Exception):
    """End the job at a stage with a status, a reason and the repair that leads to a fix."""

    def __init__(self, status: str, stage: str, reason: str, repair: str = ""):
        super().__init__(reason)
        self.status = status
        self.stage = stage
        self.reason = reason
        self.repair = repair


# --------------------------------------------------------------------------- host


class Cancellation:
    """Set by SIGINT or SIGTERM; long-running steps poll it and stop their child process."""

    def __init__(self) -> None:
        self.event = threading.Event()

    def request(self, *_unused) -> None:
        self.event.set()

    def is_requested(self) -> bool:
        return self.event.is_set()

    def wait(self, seconds: float) -> bool:
        return self.event.wait(seconds)


class DeployHost(mobile_probe.Host):
    """The machine running the job; tests replace it with a scripted host."""

    def run_cancellable(self, command: list[str], timeout: float, cancellation: Cancellation) -> Result:
        """Run a command that may take long; a timeout is 124 and a cancellation 130, never an exception."""
        try:
            process = subprocess.Popen(
                [str(part) for part in command],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                env=self.environment,
                start_new_session=True,
            )
        except FileNotFoundError:
            return Result(COMMAND_MISSING, "")
        deadline = time.monotonic() + timeout
        while True:
            wait = min(POLL_INTERVAL_SECONDS, max(deadline - time.monotonic(), MINIMUM_POLL_SECONDS))
            try:
                output, _ = process.communicate(timeout=wait)
                return Result(process.returncode, output or "")
            except subprocess.TimeoutExpired:
                if cancellation.is_requested():
                    return Result(COMMAND_CANCELLED, self.stop(process))
                if time.monotonic() >= deadline:
                    return Result(COMMAND_TIMED_OUT, self.stop(process))

    def run_to_file(self, command: list[str], destination: Path, timeout: float = QUERY_TIMEOUT_SECONDS) -> Result:
        """Run a command that prints a file's bytes, and keep them exactly; its messages are the result's output."""
        try:
            with destination.open("wb") as stream:
                completed = subprocess.run([str(part) for part in command], stdout=stream, stderr=subprocess.PIPE,
                                           timeout=timeout, check=False, env=self.environment)
        except FileNotFoundError:
            return Result(COMMAND_MISSING, "")
        except subprocess.TimeoutExpired:
            return Result(COMMAND_TIMED_OUT, "")
        return Result(completed.returncode, completed.stderr.decode("utf-8", errors="replace"))

    @staticmethod
    def stop(process: subprocess.Popen) -> str:
        process.terminate()
        try:
            output, _ = process.communicate(timeout=TERMINATE_GRACE_SECONDS)
        except subprocess.TimeoutExpired:
            process.kill()
            output, _ = process.communicate()
        return output or ""

    def now(self) -> datetime.datetime:
        return datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)


# ------------------------------------------------------------------------ devices


def read_selector_key(state: Path) -> bytes:
    """Return the machine-local key that turns device identifiers into handles, creating it once."""
    path = state / SELECTOR_KEY_NAME
    if path.is_file():
        return bytes.fromhex(path.read_text(encoding="ascii").strip())
    state.mkdir(parents=True, exist_ok=True)
    key = secrets.token_bytes(SELECTOR_KEY_BYTES)
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "w", encoding="ascii") as stream:
        stream.write(key.hex() + "\n")
    return key


def make_handle(key: bytes, family: str, identifier: str) -> str:
    digest = hmac.new(key, identifier.encode("utf-8"), hashlib.sha256).hexdigest()[:HANDLE_DIGEST_CHARACTERS]
    prefix = "".join(character for character in family.lower() if character.isalnum()) or "apple"
    return f"{prefix}-{digest}"


class SelectableDevice(Protocol):
    """What the shared steps need of a device; each platform's module has its own class."""

    handle: str
    marketing_name: str
    model: str

    def matches(self, selection: str) -> bool: ...

    def problems(self) -> list[tuple[str, str]]: ...


def select_device(devices: list[SelectableDevice], selection: str | None) -> SelectableDevice:
    """Return the explicitly selected device; never pick one by itself, even when only one is connected."""
    listing = ", ".join(f"{device.handle} ({device.marketing_name})" for device in devices) or "none connected"
    if not selection:
        raise Stop(STATUS_USAGE, "select", f"Select a device with --device. Devices: {listing}.",
                   "Run mobile-deploy devices and pass one handle with --device.")
    for device in devices:
        if device.matches(selection):
            return device
    raise Stop(STATUS_BLOCKED, "select", f"The selected device is not available. Devices: {listing}.",
               "Connect and unlock the selected device, or select a listed handle. The job never switches devices.")


def require_ready(device: SelectableDevice, stage: str) -> None:
    problems = device.problems()
    if problems:
        reason = f"The selected {device.marketing_name} is " + "; ".join(problem for problem, _ in problems) + "."
        raise Stop(STATUS_BLOCKED, stage, reason, " ".join(repair for _, repair in problems))


# ------------------------------------------------------------------------- job


@dataclass
class Job:
    host: DeployHost
    state: Path
    cancellation: Cancellation
    emit: callable
    private: list[str] = field(default_factory=list)
    stages: list[dict] = field(default_factory=list)
    changes: dict = field(default_factory=lambda: {"beforeInstall": "not-checked", "install": "none", "launch": "none"})
    report: dict = field(default_factory=dict)

    def stage(self, name: str, status: str, message: str = "", started: float | None = None) -> None:
        entry = {"stage": name, "status": status}
        if started is not None:
            entry["seconds"] = round(time.monotonic() - started, 1)
        if message:
            entry["message"] = message
        self.stages.append(entry)
        self.emit({"event": "stage", **entry})

    def check_cancelled(self, stage: str) -> None:
        if self.cancellation.is_requested():
            reason = "Cancelled before install; the device was not changed." if self.changes["install"] == "none" \
                else "Cancelled after install; the installed build was not launched or verified."
            raise Stop(STATUS_CANCELLED, stage, reason, "Run the same command again when ready.")


def copy_demo(package: Path, destination: Path, target: str) -> str:
    """Copy one verified Play on Device package for ``target`` and return its identity; the package never changes."""
    repair = f"Prepare the demo again with `ludus device prepare --target {target}` and pass its output directory."
    try:
        if (package / device_package.POINTER).is_file():
            package = package / device_package.GENERATIONS / device_package.current_package(package)["identity"]
        manifest = device_package.verify_package(package)
        identity = manifest["identity"]
        prepared = manifest["target"]["id"]
        if prepared != target:
            raise Stop(STATUS_USAGE, "demo", f"The demo was prepared for {prepared}, but the selected device needs "
                       f"{target}.", repair)
        shutil.copytree(package, destination)
        # The project may change while the copy runs; the app must carry exactly the verified package.
        device_package.verify_package(destination, expected_identity=identity)
    except ToolingError as error:
        raise Stop(STATUS_FAILED, "demo", error.message, repair) from error
    return identity


def last_line(text: str) -> str:
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    return lines[-1] if lines else "no output"


def parse_fields(line: str) -> dict:
    fields = {}
    for token in line.split():
        if "=" in token:
            name, value = token.split("=", 1)
            fields[name] = value
    return fields


def scan_record(text: str, nonce: str) -> tuple[dict | None, dict | None, dict | None]:
    """Return this launch's deploy record, its first presented frame and any Metal failure or refused demo after it."""
    launch = None
    first = None
    failure = None
    for line in text.splitlines():
        if line.startswith("LudusDeploy "):
            fields = parse_fields(line)
            if fields.get("event") == "launch" and fields.get("launch") == nonce:
                launch = fields
            continue
        if launch is None or not line.startswith(("LudusM2 ", "LudusDemo ")):
            continue
        fields = parse_fields(line)
        if fields.get("pid") != launch.get("pid"):
            continue
        if line.startswith("LudusDemo "):
            if fields.get("event") == "stopped" and failure is None:
                failure = {**fields, "message": line.partition(" detail=")[2]}
            continue
        if fields.get("event") == "first-present" and first is None:
            first = fields
        elif fields.get("event") == "metal-error" and failure is None:
            failure = fields
    return launch, first, failure


def await_first_frame(job: Job, read_record: Callable[[], str | None], nonce: str, build: str, pid: int | None,
                      timeout: float, demo: str | None = None, is_running: Callable[[], bool] | None = None) -> str:
    """Correlate the app's record with this launch and build, then wait for its first presented frame.

    Returns the record. ``is_running`` ends the wait early when the platform can tell that the app stopped.
    """
    started = time.monotonic()
    deadline = started + timeout
    has_started = False
    while True:
        job.check_cancelled("first-frame")
        # Ask before reading, so a record written just before the app stopped still counts.
        has_exited = is_running is not None and is_running() is False
        text = read_record() or ""
        launch, first, failure = scan_record(text, nonce)
        if launch is None and has_started is True:
            # The record was truncated or removed after it showed this launch: another
            # launch or install replaced the app while the job waited.
            job.stage("first-frame", STATUS_FAILED, "launch replaced", started)
            raise Stop(STATUS_FAILED, "first-frame",
                       "The app's record no longer shows this launch; another launch or install replaced the app.",
                       "Make sure no other tool or person installs or opens this app on the device, then run the same command again.")
        if launch is not None and has_started is False:
            if launch.get("build") != build:
                job.stage("process", STATUS_FAILED, "different build", started)
                raise Stop(STATUS_FAILED, "process",
                           f"This launch ran build {launch.get('build', 'none')[:SHORT_IDENTITY_CHARACTERS]}, "
                           f"not {build[:SHORT_IDENTITY_CHARACTERS]}; the install did not replace the app.",
                           "Run the same command again; if it repeats, check the device's free storage.")
            if pid is not None and launch.get("pid") != str(pid):
                job.stage("process", STATUS_FAILED, "different process", started)
                raise Stop(STATUS_FAILED, "process", "The record names a different process than the launch.",
                           "Run the same command again.")
            has_started = True
            job.stage("process", STATUS_PASSED, f"launch {nonce} running build {build[:SHORT_IDENTITY_CHARACTERS]}", started)
        if failure is not None and "message" in failure:
            job.stage("first-frame", STATUS_FAILED, f"demo stopped: {failure.get('status')}", started)
            raise Stop(STATUS_FAILED, "first-frame", f"The player did not draw the demo ({failure.get('status')}): "
                       f"{failure['message']}", "Follow the message, which the device also shows, then deploy again.")
        if failure is not None:
            job.stage("first-frame", STATUS_FAILED, "Metal command buffer error", started)
            raise Stop(STATUS_FAILED, "first-frame", f"The app started but its first frame failed (Metal status {failure.get('status')}).",
                       "Copy the app's record from the device and report the failure with the build identity.")
        if first is not None:
            if demo is not None and first.get("demo") != demo:
                job.stage("first-frame", STATUS_FAILED, "different demo", started)
                raise Stop(STATUS_FAILED, "first-frame", "The device drew a different demo than the one deployed.",
                           "Run the same command again.")
            if demo is not None:
                job.report["demo"] = {"package": demo[:SHORT_IDENTITY_CHARACTERS],
                                      "graph": first.get("graph", "none")[:SHORT_IDENTITY_CHARACTERS]}
            job.stage("first-frame", STATUS_PASSED, f"presented {first.get('detail', 'frame')}", started)
            return text
        if has_exited is True:
            stage = "first-frame" if has_started else "process"
            job.stage(stage, STATUS_FAILED, "app stopped", started)
            raise Stop(STATUS_FAILED, stage, "The app stopped before it drew its first frame.",
                       "Open the app on the device to see whether it stops again. If it does, build the player again from "
                       "this checkout and deploy; report a repeated stop with the build identity and the device's log.")
        if time.monotonic() >= deadline:
            stage = "first-frame" if has_started else "process"
            reason = ("The app started but presented no frame" if has_started
                      else "The app's record never showed this launch") + f" within {int(timeout)} s."
            job.stage(stage, STATUS_FAILED, "timed out", started)
            raise Stop(STATUS_FAILED, stage, reason,
                       "Keep the device unlocked with the app in front, then run the same command again.")
        job.cancellation.wait(POLL_INTERVAL_SECONDS)


def save_frame(job: Job, copy_file: Callable[[str, Path], None], destination: Path, demo: str, timeout: float) -> None:
    """Copy the image the player exported at its captured view; ``copy_file`` takes a name and a local path."""
    started = time.monotonic()
    destination.mkdir(parents=True, exist_ok=True)
    deadline = started + timeout
    with tempfile.TemporaryDirectory(prefix="ludus-mobile-deploy-") as work:
        while True:
            job.check_cancelled("save-frame")
            # The description is written last, so copy it first: its image is then complete.
            for name in reversed(FRAME_FILES):
                copy_file(name, Path(work) / name)
            try:
                description = json.loads((Path(work) / FRAME_FILES[1]).read_text(encoding="utf-8"))
            except (OSError, ValueError):
                description = {}
            if description.get("demo") == demo and (Path(work) / FRAME_FILES[0]).is_file():
                for name in FRAME_FILES:
                    shutil.copyfile(Path(work) / name, destination / name)
                job.stage("save-frame", STATUS_PASSED, started=started)
                return
            if time.monotonic() >= deadline:
                job.stage("save-frame", STATUS_FAILED, "timed out", started)
                raise Stop(STATUS_FAILED, "save-frame", "The player saved no image of this demo.",
                           "Keep the device unlocked and do not touch the demo while it starts, then retry.")
            job.cancellation.wait(POLL_INTERVAL_SECONDS)


# ------------------------------------------------------------------ verified store


def verified_directory(state: Path, bundle: str) -> Path:
    return state / VERIFIED_DIRECTORY / bundle


def read_verified(state: Path, bundle: str, app_name: str) -> dict | None:
    path = verified_directory(state, bundle) / VERIFIED_RECORD_NAME
    try:
        record = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return record if (verified_directory(state, bundle) / app_name).exists() else None


def retain_verified(job: Job, app: Path, bundle: str, build: str, device: SelectableDevice) -> None:
    """Keep this signed package as the last verified one; publish by rename so a crash keeps the old one."""
    target = verified_directory(job.state, bundle)
    target.parent.mkdir(parents=True, exist_ok=True)
    incoming = Path(tempfile.mkdtemp(prefix=f".{bundle}.", dir=target.parent))
    if app.is_dir():
        shutil.copytree(app, incoming / app.name, symlinks=True)
    else:
        shutil.copyfile(app, incoming / app.name)
    (incoming / VERIFIED_RECORD_NAME).write_text(json.dumps({
        "schema": SCHEMA_VERSION,
        "build": build,
        "verifiedOn": job.host.now().isoformat(timespec="seconds") + "Z",
        "marketingName": device.marketing_name,
        "model": device.model,
    }, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    retired = None
    if target.exists():
        retired = target.parent / f".{bundle}.retired-{secrets.token_hex(LAUNCH_NONCE_BYTES)}"
        target.rename(retired)
    incoming.rename(target)
    if retired is not None:
        shutil.rmtree(retired, ignore_errors=True)
