#!/usr/bin/env python3
"""Play on Device deployment job: sign, install and launch a development app on one chosen Apple device.

``devices`` lists reachable devices and their readiness. ``deploy`` stages a
copy of a built ``.app``, stamps it with a build identity, signs it with a
local development profile, installs it on the explicitly selected device,
launches it and waits until the app's diagnostic record shows this launch and
this build, then its first presented frame. ``reinstall`` installs the last
verified signed package again. ``deploy --demo`` puts one verified Play on Device
package into the device player first, and passes only when the device reports
that package's identity with its first frame. The job never chooses a device by itself, never
uninstalls an app and never uploads anything.

Shared output (stdout, ``--json`` events and the report under the state
directory) is sanitized with the mobile probes' allowlist: device identifiers,
names, bundle IDs, team IDs, signing identities and machine paths are replaced.
A device is selected by a local handle such as ``ipad-1a2b3c4d``. The handle is
a keyed digest of the device identifier; its key stays in the state directory.

Exit statuses: 0 passed, 1 failed, 2 usage, 3 a required tool is missing,
4 blocked (device, pairing, lock or signing needs an action), 5 the installed
app on the device is unknown after an interrupted install, 130 cancelled.
Policy owner: docs/development/mobile-support-plan.md ("Deploy to a selected
device") and docs/architecture/playable-world-workflow.md ("Play on Device").
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import datetime
import hashlib
import hmac
import json
import os
from pathlib import Path
import plistlib
import secrets
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

import mobile_probe
from ludus_tools import device_package
from ludus_tools.errors import ToolingError
from mobile_probe import Result

ROOT = mobile_probe.ROOT
DEFAULT_STATE_DIRECTORY = ROOT / "out" / "mobile-deploy"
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

# The fixture writes one bounded record per launch (apps/mobile/ios/record.mm).
DEFAULT_RECORD = "Documents/ludus-m1.log"
MAX_RECORD_BYTES = 64 * 1024 * 1024
SHORT_IDENTITY_CHARACTERS = 16
HANDLE_DIGEST_CHARACTERS = 8
SELECTOR_KEY_BYTES = 32
LAUNCH_NONCE_BYTES = 8
HASH_CHUNK_BYTES = 1024 * 1024

BUILD_KEY = "LudusDeploymentBuild"
# The device player (apps/device_player) reads its package from this bundle directory and refuses one whose
# identity differs from this key.
DEMO_KEY = "LudusDemoIdentity"
DEMO_DIRECTORY = "demo"
PLAYER_EXECUTABLE = "ludus_device_player"
PLAYER_APP_NAME = "player.app"
EXPORT_FRAME_ENVIRONMENT = {"LUDUS_DEMO_EXPORT_FRAME": "1"}
# apps/device_player/device_frame.h; device_frame_compare.py compares two of them.
FRAME_FILES = ("ludus-demo-frame.rgba", "ludus-demo-frame.json")
LAUNCH_ENVIRONMENT_VARIABLE = "LUDUS_DEPLOY_LAUNCH"
SELECTOR_KEY_NAME = "device-selector.key"
REPORT_NAME = "last-report.json"
VERIFIED_DIRECTORY = "verified"
STAGING_DIRECTORY = "staging"
VERIFIED_APP_NAME = "Ludus.app"
VERIFIED_RECORD_NAME = "record.json"
SIGNATURE_ENTRIES = frozenset({"_CodeSignature", "embedded.mobileprovision"})

XCODE_REMEDY = mobile_probe.XCODE_REMEDY
REQUIRED_TOOLS = ("xcrun", "codesign", "security")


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


def run_json(host: DeployHost, command: list[str], timeout: float = QUERY_TIMEOUT_SECONDS,
             cancellation: Cancellation | None = None) -> tuple[Result, dict | None]:
    """Run a devicectl command with ``--json-output`` and return its result and parsed document."""
    with tempfile.TemporaryDirectory(prefix="ludus-mobile-deploy-") as work:
        output = Path(work) / "result.json"
        full = [*command, "--json-output", str(output)]
        result = host.run(full, timeout=int(timeout)) if cancellation is None else host.run_cancellable(full, timeout, cancellation)
        document = None
        if output.is_file():
            try:
                document = json.loads(output.read_text(encoding="utf-8"))
            except ValueError:
                document = None
    return result, document


def devicectl_error(document: dict | None, output: str) -> str:
    """Return the tool's own failure description, preferring the structured error."""
    error = (document or {}).get("error") or {}
    user_info = error.get("userInfo") or {}
    parts = [str(error.get("domain", "")), str(error.get("code", "")),
             str((user_info.get("NSLocalizedDescription") or {}).get("string", ""))]
    underlying = (user_info.get("NSUnderlyingError") or {}).get("error") or {}
    parts.append(str(((underlying.get("userInfo") or {}).get("NSLocalizedDescription") or {}).get("string", "")))
    return " ".join(part for part in parts if part) + " " + output


# ------------------------------------------------------------------------ devices


@dataclass
class Device:
    identifier: str
    udid: str
    name: str
    handle: str
    marketing_name: str
    model: str
    family: str
    os_version: str
    is_physical: bool
    connection: str
    pairing: str
    developer_mode: str

    def private_values(self) -> tuple[str, ...]:
        # A name that only repeats the model's public name ("iPad") identifies nothing and
        # would otherwise redact the marketing name itself.
        is_generic_name = self.name in self.marketing_name or self.name in self.model
        name = "" if is_generic_name else self.name
        return tuple(value for value in (self.identifier, self.udid, name) if value)

    def problems(self) -> list[tuple[str, str]]:
        """Reasons the device cannot take a development install now, each with its repair."""
        problems = []
        if self.pairing != "paired":
            problems.append(("not paired with this Mac",
                             "Connect the cable, unlock the device and tap Trust, then select it again."))
        if self.connection != "connected":
            problems.append(("not connected",
                             "Connect the device by cable and unlock it; Xcode's Devices window should list it as connected."))
        if self.developer_mode not in ("enabled", ""):
            problems.append(("Developer Mode is off",
                             "On the device open Settings > Privacy & Security > Developer Mode, turn it on and restart."))
        return problems

    def summary(self) -> dict:
        return {
            "handle": self.handle,
            "marketingName": self.marketing_name,
            "model": self.model,
            "osVersion": self.os_version,
            "ready": not self.problems(),
            "problems": [problem for problem, _ in self.problems()],
        }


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


def parse_device(entry: dict, key: bytes) -> Device | None:
    hardware = entry.get("hardwareProperties") or {}
    properties = entry.get("deviceProperties") or {}
    connection = entry.get("connectionProperties") or {}
    modern = entry.get("properties") or {}
    modern_hardware = modern.get("hardware") or {}
    modern_connection = modern.get("connection") or {}
    modern_state = modern.get("state") or {}
    identifier = str(entry.get("identifier") or "")
    if not identifier:
        return None
    reality = hardware.get("reality") or modern_hardware.get("fidelity") or modern_hardware.get("reality") or ""
    platform = hardware.get("platform") or modern_hardware.get("osPlatform") or ""
    if platform != "iOS":
        return None
    family = str(hardware.get("productFamily") or modern_hardware.get("productFamily") or "apple")
    state = str(modern_connection.get("state") or connection.get("tunnelState") or "unknown")
    developer_mode = properties.get("developerModeStatus")
    if developer_mode is None:
        status = modern_state.get("developerModeStatus")
        developer_mode = next(iter(status)) if isinstance(status, dict) and status else ""
    return Device(
        identifier=identifier,
        udid=str(hardware.get("udid") or modern_hardware.get("udid") or ""),
        name=str(properties.get("name") or ""),
        handle=make_handle(key, family, identifier),
        marketing_name=str(hardware.get("marketingName") or modern_hardware.get("marketingName") or family),
        model=str(hardware.get("productType") or modern_hardware.get("productType") or "unknown"),
        family=family,
        os_version=str(properties.get("osVersionNumber") or "unknown"),
        is_physical=reality == "physical",
        connection=state,
        pairing=str(connection.get("pairingState") or modern_connection.get("pairingState") or "unknown"),
        developer_mode=str(developer_mode),
    )


def list_devices(host: DeployHost, key: bytes) -> list[Device]:
    """Return the physical iOS and iPadOS devices that Xcode knows; simulators are never eligible."""
    result, document = run_json(host, ["xcrun", "devicectl", "list", "devices"])
    if result.returncode == COMMAND_MISSING:
        raise Stop(STATUS_NOT_INSTALLED, "tools", "Not installed: Xcode (devicectl).", XCODE_REMEDY)
    if result.returncode != 0 or document is None:
        raise Stop(STATUS_FAILED, "devices", "Xcode could not list devices.",
                   "Open Xcode once to finish installing its components, then retry.")
    devices = []
    for entry in (document.get("result") or {}).get("devices") or []:
        device = parse_device(entry, key)
        if device is not None and device.is_physical:
            devices.append(device)
    return devices


def select_device(devices: list[Device], selection: str | None) -> Device:
    """Return the explicitly selected device; never pick one by itself, even when only one is connected."""
    listing = ", ".join(f"{device.handle} ({device.marketing_name})" for device in devices) or "none connected"
    if not selection:
        raise Stop(STATUS_USAGE, "select", f"Select a device with --device. Devices: {listing}.",
                   "Run mobile-deploy devices and pass one handle with --device.")
    for device in devices:
        if selection in (device.handle, device.identifier, device.udid) or (device.name and selection == device.name):
            return device
    raise Stop(STATUS_BLOCKED, "select", f"The selected device is not available. Devices: {listing}.",
               "Connect and unlock the selected device, or select a listed handle. The job never switches devices.")


def require_ready(device: Device, stage: str) -> None:
    problems = device.problems()
    if problems:
        reason = f"The selected {device.marketing_name} is " + "; ".join(problem for problem, _ in problems) + "."
        raise Stop(STATUS_BLOCKED, stage, reason, " ".join(repair for _, repair in problems))


def recheck_device(host: DeployHost, key: bytes, selected: Device, stage: str) -> Device:
    """Confirm the same device is still connected and ready before touching it."""
    for device in list_devices(host, key):
        if device.identifier == selected.identifier and device.udid == selected.udid:
            require_ready(device, stage)
            return device
    raise Stop(STATUS_BLOCKED, stage, f"The selected {selected.marketing_name} is no longer connected.",
               "Reconnect and unlock it, then run the same command again. The job never switches to another device.")


def require_unlocked(host: DeployHost, device: Device, stage: str) -> None:
    result, document = run_json(host, ["xcrun", "devicectl", "device", "info", "lockState", "--device", device.identifier])
    state = (document or {}).get("result") or {}
    if result.returncode == 0 and state.get("passcodeRequired") is True:
        raise Stop(STATUS_BLOCKED, stage, f"The selected {device.marketing_name} is locked.",
                   "Unlock the device and keep it awake, then run the same command again.")


def installed_state(host: DeployHost, device: Device, bundle: str) -> str:
    """Return installed, absent or unknown for the bundle ID on the device; never changes the device."""
    result, document = run_json(host, ["xcrun", "devicectl", "device", "info", "apps", "--device", device.identifier,
                                       "--bundle-id", bundle])
    if result.returncode != 0 or document is None:
        return "unknown"
    apps = (document.get("result") or {}).get("apps") or []
    return "installed" if any(app.get("bundleIdentifier") == bundle for app in apps) else "absent"


# ------------------------------------------------------------------------ signing


@dataclass
class Profile:
    path: Path
    prefix: str
    allowed: str
    team: str
    certificates: list[str]
    expires: datetime.datetime | None
    devices: list[str]

    def private_values(self) -> tuple[str, ...]:
        return (str(self.path), self.prefix, self.team, *self.certificates)

    def resolve_bundle(self, requested: str | None, fallback: str) -> str:
        if "*" not in self.allowed:
            bundle = self.allowed
            if requested and requested != bundle:
                raise Stop(STATUS_BLOCKED, "sign", "The profile covers a different bundle ID than --bundle-id.",
                           "Pass the profile for that bundle ID, or omit --bundle-id to use the profile's ID.")
            return bundle
        bundle = requested or fallback
        if not bundle.startswith(self.allowed[:-1]):
            raise Stop(STATUS_BLOCKED, "sign", "The profile's wildcard does not cover the app's bundle ID.",
                       "Pass --bundle-id with an ID inside the profile's wildcard.")
        return bundle


def load_profile(host: DeployHost, path: Path, device: Device) -> Profile:
    """Validate a development profile for the selected device; signing material stays local and unlogged."""
    if not path.is_file():
        raise Stop(STATUS_BLOCKED, "sign", "The development profile does not exist.",
                   "Download a development profile in Xcode (Settings > Accounts) and pass it with --profile.")
    document = mobile_probe.decode_profile(host, path)
    if document is None:
        raise Stop(STATUS_BLOCKED, "sign", "The development profile cannot be read.",
                   "Pass an unmodified .mobileprovision file from Xcode.")
    grants = document.get("Entitlements") or {}
    application = str(grants.get("application-identifier", ""))
    team = str(grants.get("com.apple.developer.team-identifier", ""))
    if "." not in application or not team:
        raise Stop(STATUS_BLOCKED, "sign", "The profile has no application identifier or team.",
                   "Pass an iOS development profile from Xcode.")
    prefix, allowed = application.split(".", 1)
    certificates = [hashlib.sha1(certificate).hexdigest().upper() for certificate in document.get("DeveloperCertificates") or []]
    expires = document.get("ExpirationDate")
    profile = Profile(path, prefix, allowed, team, certificates, expires, [str(item) for item in document.get("ProvisionedDevices") or []])
    if not profile.devices or grants.get("get-task-allow") is not True:
        raise Stop(STATUS_BLOCKED, "sign", "The profile is not a development profile with debugging enabled.",
                   "Pass an iOS App Development profile; distribution profiles cannot install a development app.")
    if expires is not None and expires.replace(tzinfo=None) <= host.now():
        raise Stop(STATUS_BLOCKED, "sign", "The development profile has expired.",
                   "Open the project in Xcode to renew automatic signing, or download a current profile, and pass it with --profile.")
    if device.udid not in profile.devices:
        raise Stop(STATUS_BLOCKED, "sign", f"The profile does not include the selected {device.marketing_name}.",
                   "Register the device for your team in Xcode, download the updated profile and pass it with --profile.")
    return profile


def find_signing_identity(host: DeployHost, profile: Profile) -> str:
    identities = host.run(["security", "find-identity", "-v", "-p", "codesigning"])
    if identities.returncode == COMMAND_MISSING:
        raise Stop(STATUS_NOT_INSTALLED, "tools", "Not installed: security.", XCODE_REMEDY)
    identity = next((digest for digest in profile.certificates if digest in identities.output.upper()), None)
    if identity is None:
        raise Stop(STATUS_BLOCKED, "sign", "No development certificate in the keychain matches the profile.",
                   "Sign in to your team in Xcode (Settings > Accounts) and download its development certificate.")
    return identity


def read_info(app: Path) -> dict:
    try:
        return plistlib.loads((app / "Info.plist").read_bytes())
    except (OSError, ValueError, plistlib.InvalidFileException) as error:
        raise Stop(STATUS_FAILED, "stage", f"The app has no readable Info.plist ({error.__class__.__name__}).",
                   "Build the app again and pass its .app bundle.")


def compute_build_identity(app: Path) -> str:
    """Digest the app's files without signatures, bundle ID or an earlier stamp; equal builds share it."""
    digest = hashlib.sha256()
    for path in sorted(app.rglob("*"), key=lambda item: item.relative_to(app).as_posix()):
        relative = path.relative_to(app)
        if relative.parts[0] in SIGNATURE_ENTRIES:
            continue
        digest.update(relative.as_posix().encode("utf-8") + b"\0")
        if path.is_symlink():
            digest.update(b"link\0" + os.readlink(path).encode("utf-8") + b"\0")
        elif relative.as_posix() == "Info.plist":
            info = read_info(app)
            info.pop(BUILD_KEY, None)
            info.pop("CFBundleIdentifier", None)
            digest.update(plistlib.dumps(info, fmt=plistlib.FMT_XML, sort_keys=True))
        elif path.is_file():
            with path.open("rb") as stream:
                while chunk := stream.read(HASH_CHUNK_BYTES):
                    digest.update(chunk)
        digest.update(b"\0")
    return digest.hexdigest()


def stage_demo(source: Path, package: Path, staging: Path) -> tuple[Path, str]:
    """Copy the built player and one verified Play on Device package into staging; neither input changes."""
    info = read_info(source)
    if info.get("CFBundleExecutable") != PLAYER_EXECUTABLE:
        raise Stop(STATUS_USAGE, "demo", "--demo needs the device player app.",
                   "Build it with the ios-device-player-development preset and pass ludus_device_player.app.")
    try:
        if (package / device_package.POINTER).is_file():
            package = package / device_package.GENERATIONS / device_package.current_package(package)["identity"]
        identity = device_package.verify_package(package)["identity"]
        app = staging / PLAYER_APP_NAME
        shutil.copytree(source, app, symlinks=True)
        shutil.rmtree(app / DEMO_DIRECTORY, ignore_errors=True)
        shutil.copytree(package, app / DEMO_DIRECTORY)
        # The project may change while the copy runs; the app must carry exactly the verified package.
        device_package.verify_package(app / DEMO_DIRECTORY, expected_identity=identity)
    except ToolingError as error:
        raise Stop(STATUS_FAILED, "demo", error.message,
                   "Prepare the demo again with `ludus device prepare` and pass its output directory.") from error
    info[DEMO_KEY] = identity
    (app / "Info.plist").write_bytes(plistlib.dumps(info))
    return app, identity


def stage_and_sign(host: DeployHost, source: Path, staging: Path, profile: Profile, identity: str, bundle: str,
                   build: str) -> Path:
    """Copy, stamp and development-sign the app in staging; the source build is never modified."""
    bundle_path = staging / VERIFIED_APP_NAME
    shutil.copytree(source, bundle_path, symlinks=True)
    for entry in SIGNATURE_ENTRIES:
        target = bundle_path / entry
        if target.is_dir():
            shutil.rmtree(target)
        elif target.exists():
            target.unlink()
    info = read_info(bundle_path)
    info["CFBundleIdentifier"] = bundle
    info[BUILD_KEY] = build
    (bundle_path / "Info.plist").write_bytes(plistlib.dumps(info))
    shutil.copyfile(profile.path, bundle_path / "embedded.mobileprovision")
    entitlements = staging / "entitlements.plist"
    entitlements.write_bytes(plistlib.dumps({
        "application-identifier": f"{profile.prefix}.{bundle}",
        "get-task-allow": True,
        "com.apple.developer.team-identifier": profile.team,
    }))
    signed = host.run(["codesign", "--force", "--sign", identity, "--entitlements", str(entitlements),
                       "--generate-entitlement-der", str(bundle_path)], timeout=SIGNING_TIMEOUT_SECONDS)
    if signed.returncode == COMMAND_MISSING:
        raise Stop(STATUS_NOT_INSTALLED, "tools", "Not installed: codesign.", XCODE_REMEDY)
    if signed.returncode == COMMAND_TIMED_OUT:
        raise Stop(STATUS_BLOCKED, "sign", "codesign is waiting for permission to use the development key.",
                   "Approve the macOS keychain prompt for codesign (Always Allow), then run the same command again.")
    if signed.returncode != 0:
        raise Stop(STATUS_BLOCKED, "sign", "codesign rejected the staged app: " + last_line(signed.output),
                   "Unlock the login keychain and allow codesign to use the development key, then retry.")
    verified = host.run(["codesign", "--verify", "--strict", str(bundle_path)], timeout=SIGNING_TIMEOUT_SECONDS)
    if verified.returncode != 0:
        raise Stop(STATUS_FAILED, "sign", "The signed app did not verify: " + last_line(verified.output),
                   "Build the app again and retry.")
    entitlements.unlink()
    return bundle_path


def last_line(text: str) -> str:
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    return lines[-1] if lines else "no output"


# ------------------------------------------------------------- install and launch

LOCKED_MARKERS = ("locked", "passcode")
DISCONNECT_MARKERS = ("disconnected", "not connected", "connection", "unreachable", "could not be found",
                      "no device", "timed out", "tunnel")
PROVISIONING_MARKERS = ("provision", "signature", "signing", "entitlement", "0xe8008015", "0xe8008016",
                        "0xe800801c", "untrusted developer", "not been verified")


def classify(text: str) -> str:
    lowered = text.lower()
    for kind, markers in (("locked", LOCKED_MARKERS), ("provisioning", PROVISIONING_MARKERS),
                          ("disconnect", DISCONNECT_MARKERS)):
        if any(marker in lowered for marker in markers):
            return kind
    return "other"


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


def install_app(job: Job, device: Device, app: Path, bundle: str, timeout: float) -> None:
    job.check_cancelled("install")
    job.changes["beforeInstall"] = installed_state(job.host, device, bundle)
    started = time.monotonic()
    job.emit({"event": "stage", "stage": "install", "status": "running"})
    result, document = run_json(job.host, ["xcrun", "devicectl", "device", "install", "app", "--device",
                                           device.identifier, str(app)], timeout, job.cancellation)
    if result.returncode == 0:
        job.changes["install"] = "installed"
        job.stage("install", STATUS_PASSED, "replaced the earlier installation" if job.changes["beforeInstall"] == "installed"
                  else "installed", started)
        return
    after = installed_state(job.host, device, bundle)
    job.changes["afterInstall"] = after
    if result.returncode in (COMMAND_CANCELLED, COMMAND_TIMED_OUT):
        job.changes["install"] = "unknown"
        cause = "Cancelled" if result.returncode == COMMAND_CANCELLED else f"Timed out after {int(timeout)} s"
        job.stage("install", STATUS_UNKNOWN, cause, started)
        raise Stop(STATUS_CANCELLED if result.returncode == COMMAND_CANCELLED else STATUS_UNKNOWN, "install",
                   f"{cause} during install; the app on the device is unknown (bundle now {after}).",
                   "Reconnect and unlock the device, then retry the same command or run mobile-deploy reinstall. "
                   "Nothing was uninstalled.")
    detail = devicectl_error(document, result.output)
    kind = classify(detail)
    if kind == "locked":
        job.changes["install"] = "rejected"
        job.stage("install", STATUS_BLOCKED, "device locked", started)
        raise Stop(STATUS_BLOCKED, "install", f"The {device.marketing_name} refused the install because it is locked.",
                   "Unlock the device and keep it awake, then run the same command again.")
    if kind == "provisioning":
        job.changes["install"] = "rejected"
        job.stage("install", STATUS_BLOCKED, "provisioning rejected", started)
        raise Stop(STATUS_BLOCKED, "install", "The device rejected the app's signature or provisioning: " + last_line(detail),
                   "Pass a current development profile that includes this device, then run the same command again.")
    job.changes["install"] = "unknown"
    job.stage("install", STATUS_UNKNOWN, "transfer failed", started)
    raise Stop(STATUS_UNKNOWN, "install",
               f"The install did not complete ({last_line(detail)}); the app on the device is unknown (bundle now {after}).",
               "Reconnect and unlock the device, then retry the same command or run mobile-deploy reinstall. "
               "Nothing was uninstalled.")


def launch_app(job: Job, device: Device, bundle: str, nonce: str, timeout: float,
               environment: dict | None = None) -> int | None:
    job.check_cancelled("launch")
    started = time.monotonic()
    variables = json.dumps({LAUNCH_ENVIRONMENT_VARIABLE: nonce, **(environment or {})})
    result, document = run_json(job.host, ["xcrun", "devicectl", "device", "process", "launch", "--device",
                                           device.identifier, "--terminate-existing", "--environment-variables",
                                           variables, bundle], timeout, job.cancellation)
    if result.returncode == COMMAND_CANCELLED:
        job.check_cancelled("launch")
    if result.returncode != 0:
        detail = devicectl_error(document, result.output)
        kind = classify(detail)
        job.stage("launch", STATUS_BLOCKED if kind in ("locked", "provisioning") else STATUS_FAILED, kind, started)
        if kind == "locked":
            raise Stop(STATUS_BLOCKED, "launch", "The device is locked, so the installed app could not start.",
                       "Unlock the device, then open the app from the Home Screen or run mobile-deploy reinstall.")
        if kind == "provisioning":
            raise Stop(STATUS_BLOCKED, "launch", "The device did not trust the app's developer: " + last_line(detail),
                       "On the device open Settings > General > VPN & Device Management, trust the developer, then retry.")
        raise Stop(STATUS_FAILED, "launch", "The installed app did not start: " + last_line(detail),
                   "Unlock the device, then run the same command again.")
    job.changes["launch"] = "started"
    process = ((document or {}).get("result") or {}).get("process") or {}
    pid = process.get("processIdentifier")
    job.stage("launch", STATUS_PASSED, f"process {pid}" if isinstance(pid, int) else "process started", started)
    return pid if isinstance(pid, int) else None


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


def read_device_record(job: Job, device: Device, bundle: str, record: str) -> str | None:
    with tempfile.TemporaryDirectory(prefix="ludus-mobile-deploy-") as work:
        destination = Path(work) / "record.log"
        result = job.host.run(["xcrun", "devicectl", "device", "copy", "from", "--device", device.identifier,
                               "--domain-type", "appDataContainer", "--domain-identifier", bundle,
                               "--source", record, "--destination", str(destination)])
        if result.returncode != 0 or not destination.is_file():
            return None
        with destination.open("rb") as stream:
            return stream.read(MAX_RECORD_BYTES).decode("utf-8", errors="replace")


def await_first_frame(job: Job, device: Device, bundle: str, record: str, nonce: str, build: str, pid: int | None,
                      timeout: float, demo: str | None = None) -> None:
    """Correlate the app's record with this launch and build, then wait for its first presented frame."""
    started = time.monotonic()
    deadline = started + timeout
    has_started = False
    while True:
        job.check_cancelled("first-frame")
        text = read_device_record(job, device, bundle, record)
        launch, first, failure = scan_record(text or "", nonce)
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
            return
        if time.monotonic() >= deadline:
            stage = "first-frame" if has_started else "process"
            reason = ("The app started but presented no frame" if has_started
                      else "The app's record never showed this launch") + f" within {int(timeout)} s."
            job.stage(stage, STATUS_FAILED, "timed out", started)
            raise Stop(STATUS_FAILED, stage, reason,
                       "Keep the device unlocked with the app in front, then run the same command again.")
        job.cancellation.wait(POLL_INTERVAL_SECONDS)


def save_frame(job: Job, device: Device, bundle: str, destination: Path, demo: str, timeout: float) -> None:
    """Copy the image the player exported at its captured view."""
    started = time.monotonic()
    destination.mkdir(parents=True, exist_ok=True)
    deadline = started + timeout
    with tempfile.TemporaryDirectory(prefix="ludus-mobile-deploy-") as work:
        while True:
            job.check_cancelled("save-frame")
            # The description is written last, so copy it first: its image is then complete.
            for name in reversed(FRAME_FILES):
                job.host.run(["xcrun", "devicectl", "device", "copy", "from", "--device", device.identifier,
                              "--domain-type", "appDataContainer", "--domain-identifier", bundle,
                              "--source", "Documents/" + name, "--destination", str(Path(work) / name)])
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


def read_verified(state: Path, bundle: str) -> dict | None:
    path = verified_directory(state, bundle) / VERIFIED_RECORD_NAME
    try:
        record = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return record if (verified_directory(state, bundle) / VERIFIED_APP_NAME).is_dir() else None


def retain_verified(job: Job, app: Path, bundle: str, build: str, device: Device) -> None:
    """Keep this signed package as the last verified one; publish by rename so a crash keeps the old one."""
    target = verified_directory(job.state, bundle)
    target.parent.mkdir(parents=True, exist_ok=True)
    incoming = Path(tempfile.mkdtemp(prefix=f".{bundle}.", dir=target.parent))
    shutil.copytree(app, incoming / VERIFIED_APP_NAME, symlinks=True)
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


# ------------------------------------------------------------------------- actions


def check_tools(job: Job) -> None:
    started = time.monotonic()
    missing = [tool for tool in REQUIRED_TOOLS if job.host.which(tool) is None]
    if not missing:
        found = job.host.run(["xcrun", "--find", "devicectl"])
        if found.returncode != 0:
            missing.append("devicectl")
    if missing:
        job.stage("tools", STATUS_NOT_INSTALLED, ", ".join(missing), started)
        raise Stop(STATUS_NOT_INSTALLED, "tools", "Not installed: " + ", ".join(missing) + ".", XCODE_REMEDY)
    job.stage("tools", STATUS_PASSED, started=started)


def choose_device(job: Job, key: bytes, selection: str | None) -> Device:
    started = time.monotonic()
    device = select_device(list_devices(job.host, key), selection)
    job.private.extend(device.private_values())
    job.report["device"] = {"handle": device.handle, "marketingName": device.marketing_name, "model": device.model,
                            "osVersion": device.os_version}
    require_ready(device, "select")
    job.stage("select", STATUS_PASSED, f"{device.handle} ({device.marketing_name}, iOS {device.os_version})", started)
    return device


def deploy(job: Job, options: argparse.Namespace) -> None:
    source = Path(options.app)
    if source.suffix != ".app" or not source.is_dir():
        raise Stop(STATUS_USAGE, "stage", "Pass a built .app bundle.", "Build the app with its iOS device preset first.")
    job.private.extend((str(source.resolve()), str(source)))
    check_tools(job)
    key = read_selector_key(job.state)
    device = choose_device(job, key, options.device)
    started = time.monotonic()
    profile = load_profile(job.host, Path(options.profile), device) if options.profile else None
    if profile is None:
        raise Stop(STATUS_USAGE, "sign", "Pass a development profile with --profile.",
                   "Use the .mobileprovision that Xcode downloaded for your team; it stays on this Mac.")
    job.private.extend(profile.private_values())
    identity = find_signing_identity(job.host, profile)
    job.private.append(identity)
    info = read_info(source)
    bundle = profile.resolve_bundle(options.bundle_id, str(info.get("CFBundleIdentifier", "")))
    job.private.append(bundle)
    if options.save_frame is not None and options.demo is None:
        raise Stop(STATUS_USAGE, "demo", "--save-frame needs --demo.", "Pass the prepared package with --demo.")
    job.check_cancelled("sign")
    staging_root = job.state / STAGING_DIRECTORY
    staging_root.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix="deploy-", dir=staging_root))
    try:
        demo = None
        if options.demo is not None:
            job.private.extend((str(options.demo.resolve()), str(options.demo)))
            demo_started = time.monotonic()
            source, demo = stage_demo(source, options.demo, staging)
            job.stage("demo", STATUS_PASSED, f"demo {demo[:SHORT_IDENTITY_CHARACTERS]}", demo_started)
        build = compute_build_identity(source)
        job.report["build"] = build[:SHORT_IDENTITY_CHARACTERS]
        app = stage_and_sign(job.host, source, staging, profile, identity, bundle, build)
        job.stage("sign", STATUS_PASSED, f"build {build[:SHORT_IDENTITY_CHARACTERS]}", started)
        run_on_device(job, key, device, app, bundle, build, options, keep=True, demo=demo)
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def reinstall(job: Job, options: argparse.Namespace) -> None:
    check_tools(job)
    key = read_selector_key(job.state)
    device = choose_device(job, key, options.device)
    started = time.monotonic()
    profile = load_profile(job.host, Path(options.profile), device) if options.profile else None
    if profile is not None:
        job.private.extend(profile.private_values())
    bundle = options.bundle_id or (profile.allowed if profile is not None and "*" not in profile.allowed else None)
    if not bundle:
        raise Stop(STATUS_USAGE, "select", "Pass --bundle-id, or a profile for one exact bundle ID.",
                   "Use the bundle ID of the earlier deployment.")
    job.private.append(bundle)
    record = read_verified(job.state, bundle)
    if record is None:
        raise Stop(STATUS_BLOCKED, "reinstall", "No verified package is kept for this bundle ID.",
                   "Run mobile-deploy deploy; a package is kept once its first frame is verified.")
    build = str(record["build"])
    job.report["build"] = build[:SHORT_IDENTITY_CHARACTERS]
    retained = verified_directory(job.state, bundle) / VERIFIED_APP_NAME
    if read_info(retained).get(BUILD_KEY) != build:
        raise Stop(STATUS_FAILED, "reinstall", "The kept package does not carry the build its record names.",
                   "Run mobile-deploy deploy to verify a new package.")
    if profile is None:
        embedded = retained / "embedded.mobileprovision"
        profile = load_profile(job.host, embedded, device)
        job.private.extend(profile.private_values())
    identity = find_signing_identity(job.host, profile)
    job.private.append(identity)
    staging_root = job.state / STAGING_DIRECTORY
    staging_root.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix="reinstall-", dir=staging_root))
    try:
        app = stage_and_sign(job.host, retained, staging, profile, identity, bundle, build)
        job.stage("sign", STATUS_PASSED, f"kept build {build[:SHORT_IDENTITY_CHARACTERS]}", started)
        run_on_device(job, key, device, app, bundle, build, options, keep=True)
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def run_on_device(job: Job, key: bytes, device: Device, app: Path, bundle: str, build: str,
                  options: argparse.Namespace, keep: bool, demo: str | None = None) -> None:
    job.check_cancelled("install")
    device = recheck_device(job.host, key, device, "install")
    require_unlocked(job.host, device, "install")
    install_app(job, device, app, bundle, options.install_timeout)
    device = recheck_device(job.host, key, device, "launch")
    require_unlocked(job.host, device, "launch")
    nonce = secrets.token_hex(LAUNCH_NONCE_BYTES)
    job.report["launch"] = nonce
    frame_directory = getattr(options, "save_frame", None)
    pid = launch_app(job, device, bundle, nonce, options.launch_timeout,
                     EXPORT_FRAME_ENVIRONMENT if frame_directory is not None else None)
    await_first_frame(job, device, bundle, options.record, nonce, build, pid, options.frame_timeout, demo)
    if frame_directory is not None:
        save_frame(job, device, bundle, frame_directory, demo, options.frame_timeout)
    if keep:
        retain_verified(job, app, bundle, build, device)
        job.report["retained"] = build[:SHORT_IDENTITY_CHARACTERS]


def list_action(job: Job, options: argparse.Namespace) -> None:
    check_tools(job)
    devices = list_devices(job.host, read_selector_key(job.state))
    for device in devices:
        job.private.extend(device.private_values())
    job.report["devices"] = [device.summary() for device in devices]
    if not devices:
        raise Stop(STATUS_BLOCKED, "devices", "No physical iPhone or iPad is paired with this Mac.",
                   "Connect the device by cable, unlock it and tap Trust.")
    job.stage("devices", STATUS_PASSED, f"{sum(1 for device in devices if not device.problems())} ready of {len(devices)}")


ACTIONS = {"devices": list_action, "deploy": deploy, "reinstall": reinstall}


# ------------------------------------------------------------------------- driver


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--state-dir", type=Path, default=DEFAULT_STATE_DIRECTORY,
                        help="local state: device handle key, staging, verified packages, last report (default: out/mobile-deploy)")
    parser.add_argument("--json", action="store_true", help="print one sanitized JSON object per event")
    actions = parser.add_subparsers(dest="action", required=True)
    actions.add_parser("devices", help="list paired iPhones and iPads with their readiness and handles")
    for name, text in (("deploy", "sign, install, launch and verify a built .app on the selected device"),
                       ("reinstall", "install, launch and verify the last verified package again")):
        action = actions.add_parser(name, help=text)
        if name == "deploy":
            action.add_argument("app", help="built .app bundle, for example out/build/ios-clang-development/apps/mobile/ludus_mobile.app")
            action.add_argument("--demo", type=Path, help="output of `ludus device prepare`, or one of its generations, "
                                "to play in ludus_device_player.app")
            action.add_argument("--save-frame", type=Path, help="with --demo: copy the captured view's image from the "
                                "device into this directory")
        action.add_argument("--device", help="device handle from `devices` (or its identifier, kept private)")
        action.add_argument("--profile", help="local iOS development .mobileprovision" + (
            "; default: the kept package's embedded profile" if name == "reinstall" else ""))
        action.add_argument("--bundle-id", help="bundle ID inside a wildcard profile (default: the profile's exact ID)")
        action.add_argument("--record", default=DEFAULT_RECORD, help="app data file holding the launch record")
        action.add_argument("--install-timeout", type=float, default=DEFAULT_INSTALL_TIMEOUT_SECONDS)
        action.add_argument("--launch-timeout", type=float, default=DEFAULT_LAUNCH_TIMEOUT_SECONDS)
        action.add_argument("--frame-timeout", type=float, default=DEFAULT_FRAME_TIMEOUT_SECONDS)
    return parser


def make_emitter(options: argparse.Namespace, job_private: list[str], stream):
    def emit(event: dict) -> None:
        clean = mobile_probe.sanitize(event, tuple(job_private))
        if options.json:
            stream.write(json.dumps(clean, sort_keys=True) + "\n")
        elif clean.get("event") == "stage":
            message = f" - {clean['message']}" if clean.get("message") else ""
            stream.write(f"mobile-deploy: {clean['stage']}: {clean['status']}{message}\n")
        stream.flush()
    return emit


def write_report(state: Path, report: dict) -> Path:
    state.mkdir(parents=True, exist_ok=True)
    path = state / REPORT_NAME
    temporary = Path(tempfile.mkstemp(dir=state, prefix=".report-")[1])
    try:
        temporary.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)
    return path


def main(argv: list[str], host: DeployHost | None = None, cancellation: Cancellation | None = None, stream=None) -> int:
    options = build_parser().parse_args(argv)
    stream = stream or sys.stdout
    cancellation = cancellation or Cancellation()
    private: list[str] = [str(options.state_dir.resolve()), str(Path.home())]
    job = Job(host or DeployHost(), options.state_dir, cancellation, make_emitter(options, private, stream), private)
    job.report.update({"schema": SCHEMA_VERSION, "tool": "mobile-deploy", "action": options.action,
                       "checkedOn": datetime.date.today().isoformat()})
    previous = {number: signal.getsignal(number) for number in (signal.SIGINT, signal.SIGTERM)}
    if threading.current_thread() is threading.main_thread():
        for number in previous:
            signal.signal(number, cancellation.request)
    status = STATUS_PASSED
    try:
        ACTIONS[options.action](job, options)
    except Stop as stop:
        status = stop.status
        reason = stop.reason
        # Ctrl-C also reaches a short foreground tool such as codesign, which then fails;
        # report the cancellation, not that tool's failure.
        if cancellation.is_requested() and status in (STATUS_FAILED, STATUS_BLOCKED) and job.changes["install"] == "none":
            status = STATUS_CANCELLED
            reason = "Cancelled before install; the device was not changed."
        job.report.update({"stage": stop.stage, "reason": reason, "repair": stop.repair})
    finally:
        if threading.current_thread() is threading.main_thread():
            for number, handler in previous.items():
                signal.signal(number, handler)
    job.report["status"] = status
    if options.action != "devices":
        job.report["stages"] = job.stages
        job.report["deviceChanges"] = job.changes
    try:
        report = mobile_probe.finalize_record(job.report, tuple(private))
    except mobile_probe.LeakError as error:
        stream.write(f"mobile-deploy: refused to write a report: {error}\n")
        return EXIT_CODES[STATUS_FAILED]
    path = write_report(options.state_dir, report)
    if options.json:
        stream.write(json.dumps({"event": "result", **report}, sort_keys=True) + "\n")
    else:
        for device in report.get("devices", []):
            readiness = "ready" if device["ready"] else "not ready: " + "; ".join(device["problems"])
            stream.write(f"  {device['handle']}  {device['marketingName']} ({device['model']}, iOS {device['osVersion']}) - {readiness}\n")
        if status == STATUS_PASSED and options.action != "devices":
            stream.write(f"mobile-deploy: build {report.get('build')} launch {report.get('launch')} "
                         "presented its first frame; kept as the verified package.\n")
        elif status != STATUS_PASSED:
            stream.write(f"mobile-deploy: {status} at {report['stage']}: {report['reason']}\n")
            if report.get("repair"):
                stream.write(f"  repair: {report['repair']}\n")
        if options.action != "devices":
            stream.write("  device changes: " + ", ".join(f"{name} {value}" for name, value in report["deviceChanges"].items()) + "\n")
        stream.write(f"  report: {path.relative_to(ROOT) if path.is_relative_to(ROOT) else path.name}\n")
    stream.flush()
    return EXIT_CODES[status]


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
