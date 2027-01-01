"""The Android steps of the Play on Device deployment job (scripts/python/mobile_deploy.py).

The job copies a built device player APK, adds one verified demo package, signs the copy with this user's Android debug
key and installs it through adb on the explicitly selected device. It replaces an earlier installation and never
uninstalls one: removing an app also removes its data, so the person decides that. It then launches the demo and waits
for the record of its first frame.

Policy owner: docs/architecture/playable-world-workflow.md ("Run a demo on an Android device").
Thanks to Google's "Android Debug Bridge (adb)", "apksigner" and "zipalign" references for the command contracts.
https://developer.android.com/tools/adb https://developer.android.com/tools/apksigner
https://developer.android.com/tools/zipalign
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import hashlib
from pathlib import Path
import re
import secrets
import shutil
import tempfile
import time
import zipfile

from android_tools import read_android_pins, resolve_sdk
from mobile_deploy_job import (
    COMMAND_CANCELLED, COMMAND_TIMED_OUT, HASH_CHUNK_BYTES, LAUNCH_NONCE_BYTES, MAX_RECORD_BYTES,
    SHORT_IDENTITY_CHARACTERS, SIGNING_TIMEOUT_SECONDS, STAGING_DIRECTORY, STATUS_BLOCKED, STATUS_CANCELLED,
    STATUS_FAILED, STATUS_NOT_INSTALLED, STATUS_PASSED, STATUS_UNKNOWN, STATUS_USAGE, VERIFIED_DIRECTORY, DeployHost,
    Job, Stop, await_first_frame, copy_demo, last_line, make_handle, parse_fields, read_selector_key, read_verified,
    require_ready,
    retain_verified, save_frame, select_device, verified_directory,
)
import mobile_probe

HANDLE_FAMILY = "android"
DEMO_TARGET = "android-vulkan"
ABI = "arm64-v8a"
MINIMUM_RELEASE = 10
MINIMUM_VULKAN = (1, 1)
PLAYER_LIBRARY = f"lib/{ABI}/libludus_device_player.so"
PLAYER_ACTIVITY = "org.ludus.player.PlayerActivity"
DEFAULT_APPLICATION = "org.ludus.device.player"
PLAYER_BUILD = ("Build it with the android-device-player-development preset and `gradle assembleDebug` in "
                "apps/device_player/android, then pass ludus-device-player-debug.apk.")
# PlayerActivity.java reads these assets and extras, and host.cpp writes the record and the frame.
DEMO_ASSETS = "assets/demo/"
DEMO_IDENTITY_ASSET = "assets/ludus/demo-identity"
BUILD_IDENTITY_ASSET = "assets/ludus/build-identity"
LAUNCH_EXTRA = "ludusDeployLaunch"
EXPORT_EXTRA = "ludusExportFrame"
RECORD = "files/ludus-player.log"
VERIFIED_NAME = "ludus-player.apk"
KEYSTORE_PASSWORD_VARIABLE = "LUDUS_ANDROID_KEYSTORE_PASSWORD"
DEBUG_KEY_ALIAS = "androiddebugkey"
DEBUG_KEY_PASSWORD = "android"
PAGE_KIBIBYTES = "16"
# The earliest time a zip entry can carry; equal inputs then give equal packages.
ENTRY_TIME = (1980, 1, 1, 0, 0, 0)
SIGNATURE_PATTERN = re.compile(r"META-INF/(?:MANIFEST\.MF|[^/]+\.(?:SF|RSA|DSA|EC))", re.IGNORECASE)
FAILURE_PATTERN = re.compile(r"Failure \[([A-Z_0-9]+)")
RECONNECT = "Reconnect the cable and unlock the device, then run the same command again. "
OTHER_APPLICATION = ("build the player with another application ID (`gradle assembleDebug "
                     "-PplayerApplicationId=org.example.player`)")


def is_handle(selection: str | None) -> bool:
    return selection is not None and selection.startswith(HANDLE_FAMILY + "-")


# ------------------------------------------------------------------------ devices

# adb's own states, each with its repair.
STATE_PROBLEMS = {
    "unauthorized": ("not authorized for USB debugging",
                     "Unlock the device and allow USB debugging for this computer. If no prompt appears, reconnect the "
                     "cable, or choose Revoke USB debugging authorizations in Developer options and reconnect. On a "
                     "Galaxy, turn off Auto Blocker first."),
    "authorizing": ("still authorizing", "Unlock the device, allow USB debugging and try again."),
    "offline": ("offline", "Reconnect the cable and unlock the device. If it stays offline, run `adb kill-server`, then "
                           "try again."),
    "no permissions": ("not accessible to this user",
                       "Add Android udev rules for the device on this computer (on Ubuntu, install "
                       "android-sdk-platform-tools-common and join the plugdev group), then reconnect it."),
}


@dataclass
class AndroidDevice:
    serial: str
    handle: str
    state: str
    manufacturer: str = ""
    marketing_name: str = "Android device"
    model: str = "unknown"
    os_version: str = "unknown"
    build: str = "unknown"
    abis: tuple[str, ...] = ()
    vulkan: dict | None = None
    adapter: dict = field(default_factory=dict)

    def matches(self, selection: str) -> bool:
        return selection in (self.handle, self.serial)

    def private_values(self) -> tuple[str, ...]:
        return (self.serial,)

    def problems(self) -> list[tuple[str, str]]:
        """Reasons the device cannot play a demo now, each with its repair."""
        if self.state != "device":
            return [STATE_PROBLEMS.get(self.state, (f"in adb state {self.state}",
                                                    "Restart the device normally, unlock it and try again."))]
        problems = []
        major = re.match(r"\d+", self.os_version)
        if major is not None and int(major.group()) < MINIMUM_RELEASE:
            problems.append((f"running Android {self.os_version}",
                             f"Update it to Android {MINIMUM_RELEASE} or later, or select another device."))
        if self.abis and ABI not in self.abis:
            problems.append(("not a 64-bit Arm device", f"Select a device that runs {ABI} apps."))
        if self.vulkan is not None:
            version = tuple(int(part) for part in self.vulkan["apiVersion"].split(".")[:2])
            if version < MINIMUM_VULKAN:
                problems.append((f"limited to Vulkan {self.vulkan['apiVersion']}",
                                 "Install the device's system updates, or select a device with Vulkan 1.1 or later."))
            elif self.vulkan["hasSwapchainMaintenance1"] is False:
                problems.append(("missing the Vulkan extension VK_EXT_swapchain_maintenance1",
                                 "Install the device's system updates, which carry its graphics driver, or select a "
                                 "device that supports the extension."))
        return problems

    def summary(self) -> dict:
        return {
            "handle": self.handle,
            "platform": "Android",
            "marketingName": self.marketing_name,
            "model": self.model,
            "osVersion": self.os_version,
            "ready": not self.problems(),
            "problems": [problem for problem, _ in self.problems()],
        }

    def identity(self) -> dict:
        """The device part of a report: what Vulkan evidence must name (docs/development/gpu-coverage-ledger.md)."""
        vulkan = self.vulkan or {}
        return {
            "handle": self.handle,
            "platform": "Android",
            "marketingName": self.marketing_name,
            "manufacturer": self.manufacturer,
            "model": self.model,
            "osVersion": self.os_version,
            "systemBuild": self.build,
            "gpu": self.adapter.get("gpu") or vulkan.get("gpu", "unknown"),
            "vulkanVersion": vulkan.get("apiVersion", "unknown"),
            **{name: value for name, value in self.adapter.items() if name != "gpu"},
        }


def find_adb(host: DeployHost) -> str:
    adb = mobile_probe.find_adb(host, resolve_sdk(host.root, host.home, host.environment))
    if adb is None:
        raise Stop(STATUS_NOT_INSTALLED, "tools", "Not installed: Android platform tools (adb).", mobile_probe.ANDROID_REMEDY)
    return adb


def parse_states(listing: str) -> list[tuple[str, str]]:
    """Return each physical device's serial and state from ``adb devices``. Emulators cannot prove a device."""
    states = []
    _, _, rows = listing.partition("List of devices attached")
    for line in rows.splitlines():
        serial, _, state = line.strip().partition("\t")
        if not state:
            serial, _, state = line.strip().partition(" ")
        state = state.strip()
        if serial and state and not serial.startswith("emulator-"):
            states.append((serial, "no permissions" if state.startswith("no permissions") else state.split()[0]))
    return states


def parse_properties(text: str) -> dict[str, str]:
    return dict(re.findall(r"^\[([^\]]+)\]: \[(.*)\]\s*$", text, re.MULTILINE))


def describe(host: DeployHost, adb: str, device: AndroidDevice) -> None:
    """Read the connected device's model, system and Vulkan support; nothing on the device changes."""
    properties = parse_properties(host.run([adb, "-s", device.serial, "shell", "getprop"]).output)
    device.manufacturer = properties.get("ro.product.manufacturer", "")
    device.model = properties.get("ro.product.model") or "unknown"
    device.marketing_name = properties.get("ro.product.marketname") or " ".join(
        part for part in (device.manufacturer.capitalize(), device.model) if part)
    device.os_version = properties.get("ro.build.version.release") or "unknown"
    device.build = properties.get("ro.build.display.id") or "unknown"
    device.abis = tuple(abi for abi in properties.get("ro.product.cpu.abilist", "").split(",") if abi)
    # An unreadable answer stays unknown: the player itself then reports what the device lacks.
    device.vulkan = mobile_probe.parse_vkjson(host.run([adb, "-s", device.serial, "shell", "cmd", "gpu", "vkjson"]).output)


def query_states(host: DeployHost, adb: str) -> list[tuple[str, str]]:
    listing = host.run([adb, "devices"])
    if listing.returncode != 0 or "List of devices attached" not in listing.output:
        raise Stop(STATUS_FAILED, "devices", "adb could not list devices: " + last_line(listing.output),
                   "Run `adb kill-server`, then try again.")
    return parse_states(listing.output)


def list_devices(job: Job, key: bytes) -> list[AndroidDevice]:
    """Return the physical Android devices that adb sees, in every state, so each can name its repair."""
    adb = find_adb(job.host)
    devices = []
    for serial, state in query_states(job.host, adb):
        job.private.append(serial)
        device = AndroidDevice(serial, make_handle(key, HANDLE_FAMILY, serial), state)
        if state == "device":
            describe(job.host, adb, device)
        devices.append(device)
    return devices


def recheck_device(job: Job, adb: str, device: AndroidDevice, stage: str) -> None:
    """Confirm that the same device is still connected, authorized and awake before touching it."""
    device.state = dict(query_states(job.host, adb)).get(device.serial, "")
    if not device.state:
        raise Stop(STATUS_BLOCKED, stage, f"The selected {device.marketing_name} is no longer connected.",
                   RECONNECT + "The job never switches to another device.")
    require_ready(device, stage)
    # Only a clear answer blocks, because these dumps differ between Android releases.
    activities = job.host.run([adb, "-s", device.serial, "shell", "dumpsys", "activity", "activities"]).output
    power = job.host.run([adb, "-s", device.serial, "shell", "dumpsys", "power"]).output
    is_locked = re.search(r"[kK]eyguardShowing=true", activities) is not None
    is_asleep = re.search(r"mWakefulness=(?:Asleep|Dozing)", power) is not None
    if is_locked or is_asleep:
        raise Stop(STATUS_BLOCKED, stage, f"The selected {device.marketing_name} is locked or its screen is off.",
                   "Unlock the device and keep it awake, then run the same command again.")


# ------------------------------------------------------------------------ signing


@dataclass
class Tools:
    adb: str
    aapt2: str
    zipalign: str
    apksigner: list[str]


def find_tools(job: Job) -> Tools:
    started = time.monotonic()
    adb = find_adb(job.host)
    sdk = resolve_sdk(job.host.root, job.host.home, job.host.environment)
    versions = sdk / "build-tools" if sdk is not None else None
    directory = versions / read_android_pins(mobile_probe.ROOT)["buildTools"] if versions is not None else None
    if directory is not None and not directory.is_dir():
        directory = mobile_probe.newest_child(versions)
    java = mobile_probe.android_java_tool(job.host, "java")
    missing = []
    if directory is None or not (directory / "lib/apksigner.jar").is_file():
        missing.append("Android SDK build tools")
    if java is None:
        missing.append("a JDK (java)")
    if missing:
        names = ", ".join(missing)
        job.stage("tools", STATUS_NOT_INSTALLED, names, started)
        raise Stop(STATUS_NOT_INSTALLED, "tools", f"Not installed: {names}.", mobile_probe.ANDROID_REMEDY)
    job.stage("tools", STATUS_PASSED, started=started)
    return Tools(adb, str(directory / "aapt2"), str(directory / "zipalign"),
                 [java, "-jar", str(directory / "lib/apksigner.jar")])


@dataclass
class SigningKey:
    keystore: Path
    alias: str
    password_argument: str


def find_signing_key(job: Job, options: argparse.Namespace) -> SigningKey:
    """The key stays on this computer. Android's debug key has a published password, so it needs no secret."""
    environment = job.host.environment
    if options.keystore is None:
        if options.key_alias is not None:
            raise Stop(STATUS_USAGE, "sign", "--key-alias needs --keystore.", "Pass the key store that holds the key.")
        directory = environment.get("ANDROID_USER_HOME")
        keystore = (Path(directory) if directory else job.host.home / ".android") / "debug.keystore"
        if not keystore.is_file():
            raise Stop(STATUS_BLOCKED, "sign", "This user has no Android debug key.",
                       "Run `gradle assembleDebug` once in apps/device_player/android, which creates it, or pass a key "
                       "store with --keystore.")
        return SigningKey(keystore, DEBUG_KEY_ALIAS, "pass:" + DEBUG_KEY_PASSWORD)
    job.private.extend((str(options.keystore.resolve()), str(options.keystore)))
    if not options.keystore.is_file():
        raise Stop(STATUS_BLOCKED, "sign", "The key store does not exist.", "Pass an existing key store with --keystore.")
    if not options.key_alias:
        raise Stop(STATUS_USAGE, "sign", "--keystore needs --key-alias.", "Pass the alias of the key that signs the app.")
    job.private.append(options.key_alias)
    password = environment.get(KEYSTORE_PASSWORD_VARIABLE)
    if not password:
        raise Stop(STATUS_BLOCKED, "sign", "The key store's password is not set.",
                   f"Set {KEYSTORE_PASSWORD_VARIABLE} in the environment of this command. It is never written down.")
    job.private.append(password)
    return SigningKey(options.keystore, options.key_alias, "env:" + KEYSTORE_PASSWORD_VARIABLE)


def read_application(host: DeployHost, tools: Tools, apk: Path) -> str:
    """Return the APK's application ID after checking that it is a debuggable device player."""
    try:
        with zipfile.ZipFile(apk) as package:
            has_player = PLAYER_LIBRARY in package.namelist()
    except (OSError, zipfile.BadZipFile) as error:
        raise Stop(STATUS_FAILED, "stage", f"The APK cannot be read ({error.__class__.__name__}).", PLAYER_BUILD) from error
    if not has_player:
        raise Stop(STATUS_USAGE, "stage", "The APK is not the Ludus device player.", PLAYER_BUILD)
    badging = host.run([tools.aapt2, "dump", "badging", str(apk)])
    name = re.search(r"^package: name='([A-Za-z0-9_.]+)'", badging.output, re.MULTILINE)
    if badging.returncode != 0 or name is None:
        raise Stop(STATUS_FAILED, "stage", "The APK's manifest cannot be read: " + last_line(badging.output), PLAYER_BUILD)
    if "application-debuggable" not in badging.output:
        # Only a debuggable app lets this computer read its launch record (run-as).
        raise Stop(STATUS_USAGE, "stage", "The device player APK is not a debug build.", PLAYER_BUILD)
    return name.group(1)


def compute_build_identity(apk: Path) -> str:
    """Digest the APK's entries without signatures or an earlier stamp; equal content has one identity."""
    digest = hashlib.sha256()
    with zipfile.ZipFile(apk) as package:
        for name in sorted(package.namelist()):
            if SIGNATURE_PATTERN.fullmatch(name) or name == BUILD_IDENTITY_ASSET:
                continue
            digest.update(name.encode("utf-8") + b"\0")
            with package.open(name) as stream:
                while chunk := stream.read(HASH_CHUNK_BYTES):
                    digest.update(chunk)
            digest.update(b"\0")
    return digest.hexdigest()


def copy_entry(source: zipfile.ZipFile, item: zipfile.ZipInfo, destination: zipfile.ZipFile) -> None:
    """Copy one entry with its compression: Android maps native libraries and resources.arsc from stored entries."""
    copied = zipfile.ZipInfo(item.filename, ENTRY_TIME)
    copied.compress_type = item.compress_type
    copied.external_attr = item.external_attr
    with source.open(item) as reader, destination.open(copied, "w", force_zip64=False) as writer:
        shutil.copyfileobj(reader, writer, HASH_CHUNK_BYTES)


def add_entry(destination: zipfile.ZipFile, name: str, data: bytes) -> None:
    item = zipfile.ZipInfo(name, ENTRY_TIME)
    item.compress_type = zipfile.ZIP_DEFLATED
    destination.writestr(item, data)


def stage_demo(source: Path, package: Path, staging: Path) -> tuple[Path, str, str]:
    """Write an unsigned copy of the player that carries one verified demo; return it, the demo and the build."""
    demo = staging / "demo"
    identity = copy_demo(package, demo, DEMO_TARGET)
    staged = staging / "unsigned.apk"
    with zipfile.ZipFile(source) as player, zipfile.ZipFile(staged, "w") as output:
        for item in player.infolist():
            name = item.filename
            if not (SIGNATURE_PATTERN.fullmatch(name) or name.startswith((DEMO_ASSETS, "assets/ludus/")) or item.is_dir()):
                copy_entry(player, item, output)
        for path in sorted(path for path in demo.rglob("*") if path.is_file()):
            add_entry(output, DEMO_ASSETS + path.relative_to(demo).as_posix(), path.read_bytes())
        add_entry(output, DEMO_IDENTITY_ASSET, identity.encode("ascii"))
    build = compute_build_identity(staged)
    with zipfile.ZipFile(staged, "a") as output:
        add_entry(output, BUILD_IDENTITY_ASSET, build.encode("ascii"))
    return staged, identity, build


def sign(host: DeployHost, tools: Tools, unsigned: Path, staging: Path, key: SigningKey) -> Path:
    """Align and sign the staged copy; the source build is never modified."""
    signed = staging / VERIFIED_NAME
    aligned = host.run([tools.zipalign, "-f", "-P", PAGE_KIBIBYTES, "4", str(unsigned), str(signed)],
                       timeout=SIGNING_TIMEOUT_SECONDS)
    if aligned.returncode != 0:
        raise Stop(STATUS_FAILED, "sign", "zipalign rejected the staged app: " + last_line(aligned.output),
                   "Install the pinned build tools with ./init.sh --cli --android-only, then retry.")
    result = host.run([*tools.apksigner, "sign", "--ks", str(key.keystore), "--ks-key-alias", key.alias,
                       "--ks-pass", key.password_argument, str(signed)], timeout=SIGNING_TIMEOUT_SECONDS)
    if result.returncode != 0:
        raise Stop(STATUS_BLOCKED, "sign", "apksigner could not sign the staged app: " + last_line(result.output),
                   f"Check --keystore, --key-alias and {KEYSTORE_PASSWORD_VARIABLE}. Without them the job uses this "
                   "user's Android debug key.")
    verified = host.run([*tools.apksigner, "verify", "--min-sdk-version", "29", str(signed)], timeout=SIGNING_TIMEOUT_SECONDS)
    if verified.returncode != 0:
        raise Stop(STATUS_FAILED, "sign", "The signed app did not verify: " + last_line(verified.output), PLAYER_BUILD)
    return signed


# ------------------------------------------------------------- install and launch

# The package manager's refusals. Each leaves the earlier installation as it was.
REFUSALS = {
    "INSTALL_FAILED_UPDATE_INCOMPATIBLE": (
        "signing mismatch", "An app with the same application ID is installed, but another key signed it.",
        "Sign with the key of the installed app (--keystore and --key-alias, or deploy from the computer that installed "
        f"it), or {OTHER_APPLICATION}, which keeps both apps. You can also remove the installed app on the device "
        "yourself, which deletes its data. This job never uninstalls an app."),
    "INSTALL_FAILED_VERSION_DOWNGRADE": (
        "newer app installed", "The device holds a newer version of this app.",
        f"To keep it, {OTHER_APPLICATION}. This job never uninstalls an app."),
    "INSTALL_FAILED_INSUFFICIENT_STORAGE": (
        "storage full", "The device has too little free storage for the demo.", "Free up storage on the device, then retry."),
    "INSTALL_FAILED_USER_RESTRICTED": (
        "install not allowed", "The device did not allow an app installation over USB.",
        "Accept the prompt on the device. If none appears, turn on Install via USB in Developer options, then retry."),
    "INSTALL_FAILED_VERIFICATION_FAILURE": (
        "verification refused", "The device's app verification refused the demo.",
        "Accept the prompt on the device, or turn off Verify apps over USB in Developer options, then retry."),
    "INSTALL_FAILED_NO_MATCHING_ABIS": (
        "unsupported processor", "The device cannot run 64-bit Arm apps.", "Select another device."),
    "INSTALL_FAILED_OLDER_SDK": (
        "unsupported Android", "The device's Android version is too old for the player.",
        f"Update it to Android {MINIMUM_RELEASE} or later, or select another device."),
}


def installed_state(host: DeployHost, adb: str, device: AndroidDevice, application: str) -> str:
    """Return installed, absent or unknown; never changes the device."""
    result = host.run([adb, "-s", device.serial, "shell", "pm", "list", "packages", application])
    if result.returncode != 0:
        return "unknown"
    return "installed" if f"package:{application}" in result.output.split() else "absent"


def install(job: Job, adb: str, device: AndroidDevice, apk: Path, application: str, timeout: float) -> None:
    job.check_cancelled("install")
    job.changes["beforeInstall"] = installed_state(job.host, adb, device, application)
    started = time.monotonic()
    job.emit({"event": "stage", "stage": "install", "status": "running"})
    # -r keeps the app's data and refuses another signature.
    result = job.host.run_cancellable([adb, "-s", device.serial, "install", "-r", str(apk)], timeout, job.cancellation)
    failure = FAILURE_PATTERN.search(result.output)
    if result.returncode == 0 and failure is None:
        job.changes["install"] = "installed"
        job.stage("install", STATUS_PASSED, "replaced the earlier installation" if job.changes["beforeInstall"] == "installed"
                  else "installed", started)
        return
    after = installed_state(job.host, adb, device, application)
    job.changes["afterInstall"] = after
    if failure is not None:
        code = failure.group(1)
        job.changes["install"] = "rejected"
        summary, reason, repair = REFUSALS.get(code, (
            code, f"The device refused the app ({code}).", "Look up the code in Android's PackageInstaller reference, "
            "correct the cause on the device and retry. Nothing was uninstalled."))
        job.stage("install", STATUS_BLOCKED, summary, started)
        raise Stop(STATUS_BLOCKED, "install", reason, repair)
    job.changes["install"] = "unknown"
    causes = {COMMAND_CANCELLED: (STATUS_CANCELLED, "Cancelled"),
              COMMAND_TIMED_OUT: (STATUS_UNKNOWN, f"Timed out after {int(timeout)} s")}
    status, cause = causes.get(result.returncode, (STATUS_UNKNOWN, "The transfer failed: " + last_line(result.output)))
    job.stage("install", STATUS_UNKNOWN, cause, started)
    raise Stop(status, "install", f"{cause}. Whether the device holds the new app is unknown (app now {after}).",
               RECONNECT + "Or run mobile-deploy reinstall. Nothing was uninstalled.")


def launch(job: Job, adb: str, device: AndroidDevice, application: str, nonce: str, timeout: float,
           should_export: bool) -> None:
    job.check_cancelled("launch")
    started = time.monotonic()
    command = [adb, "-s", device.serial, "shell", "am", "start", "-W", "-S", "-n", f"{application}/{PLAYER_ACTIVITY}",
               "--es", LAUNCH_EXTRA, nonce]
    if should_export:
        command += ["--ez", EXPORT_EXTRA, "true"]
    result = job.host.run_cancellable(command, timeout, job.cancellation)
    if result.returncode == COMMAND_CANCELLED:
        job.check_cancelled("launch")
    # am reports some failures in its text and still exits with zero.
    error = next((line.strip() for line in result.output.splitlines() if line.strip().startswith("Error")), None)
    if result.returncode != 0 or error is not None:
        job.stage("launch", STATUS_FAILED, "not started", started)
        raise Stop(STATUS_FAILED, "launch", "The installed app did not start: " + (error or last_line(result.output)),
                   RECONNECT + "You can also open the app on the device.")
    job.changes["launch"] = "started"
    job.stage("launch", STATUS_PASSED, "activity started", started)


def copy_file(host: DeployHost, adb: str, device: AndroidDevice, application: str, source: str, destination: Path) -> bool:
    """Copy one of the app's private files. Android allows this for a debuggable app only."""
    result = host.run_to_file([adb, "-s", device.serial, "exec-out", "run-as", application, "cat", source], destination)
    # exec-out reports no remote status, so callers check what they received.
    return result.returncode == 0


def read_record(host: DeployHost, adb: str, device: AndroidDevice, application: str) -> str:
    with tempfile.TemporaryDirectory(prefix="ludus-mobile-deploy-") as work:
        destination = Path(work) / "record.log"
        if not copy_file(host, adb, device, application, RECORD, destination):
            return ""
        with destination.open("rb") as stream:
            return stream.read(MAX_RECORD_BYTES).decode("utf-8", errors="replace")


def is_running(host: DeployHost, adb: str, device: AndroidDevice, application: str) -> bool:
    """False only when the device answers that the app has no process."""
    result = host.run([adb, "-s", device.serial, "shell", "pidof", application])
    return not (result.returncode == 1 and not result.output.strip())


def read_adapter(record: str) -> dict:
    """The GPU and driver that drew the frame, as the player's device reported them."""
    adapter = {}
    for line in record.splitlines():
        if line.startswith("LudusDemo ") and parse_fields(line).get("event") == "adapter":
            fields = parse_fields(line.partition(" name=")[0])
            adapter.update(gpu=line.partition(" name=")[2], vendorId=fields.get("vendor", "unknown"),
                           deviceId=fields.get("device", "unknown"), driverVersion=fields.get("driver-version", "unknown"))
        elif line.startswith("LudusDemo ") and parse_fields(line).get("event") == "driver":
            adapter["driver"] = line.partition(" info=")[2] or "unknown"
    return adapter


def run_on_device(job: Job, adb: str, device: AndroidDevice, apk: Path, application: str, build: str,
                  options: argparse.Namespace, demo: str | None) -> None:
    job.check_cancelled("install")
    recheck_device(job, adb, device, "install")
    install(job, adb, device, apk, application, options.install_timeout)
    recheck_device(job, adb, device, "launch")
    nonce = secrets.token_hex(LAUNCH_NONCE_BYTES)
    job.report["launch"] = nonce
    frame_directory = getattr(options, "save_frame", None)
    launch(job, adb, device, application, nonce, options.launch_timeout, frame_directory is not None)
    record = await_first_frame(job, lambda: read_record(job.host, adb, device, application), nonce, build, None,
                               options.frame_timeout, demo, lambda: is_running(job.host, adb, device, application))
    device.adapter = read_adapter(record)
    job.report["device"] = device.identity()
    if frame_directory is not None:
        save_frame(job, lambda name, destination: copy_file(job.host, adb, device, application, "files/" + name, destination),
                   frame_directory, demo, options.frame_timeout)
    retain_verified(job, apk, retained_name(application), build, device)
    job.report["retained"] = build[:SHORT_IDENTITY_CHARACTERS]


# ------------------------------------------------------------------------- actions


def retained_name(application: str) -> str:
    """Keep Android packages apart from an iOS app with the same identifier."""
    return f"{HANDLE_FAMILY}-{application}"


def find_last_verified(state: Path) -> str:
    """The application ID of the most recently verified Android app; the default one when none is kept."""
    kept = []
    for directory in (state / VERIFIED_DIRECTORY).glob(retained_name("*")):
        record = read_verified(state, directory.name, VERIFIED_NAME)
        if record is not None:
            kept.append((str(record.get("verifiedOn", "")), directory.name.removeprefix(retained_name(""))))
    return max(kept)[1] if kept else DEFAULT_APPLICATION


def keep_application_private(job: Job, application: str) -> None:
    if application != DEFAULT_APPLICATION:
        job.private.append(application)
    job.report["application"] = application


def choose_device(job: Job, key: bytes, selection: str | None) -> AndroidDevice:
    started = time.monotonic()
    device = select_device(list_devices(job, key), selection)
    job.report["device"] = device.identity()
    require_ready(device, "select")
    job.stage("select", STATUS_PASSED, f"{device.handle} ({device.marketing_name}, Android {device.os_version})", started)
    return device


def deploy(job: Job, options: argparse.Namespace) -> None:
    source = Path(options.app)
    if not source.is_file():
        raise Stop(STATUS_USAGE, "stage", "The device player APK does not exist.", PLAYER_BUILD)
    job.private.extend((str(source.resolve()), str(source)))
    if options.profile:
        raise Stop(STATUS_USAGE, "sign", "--profile is for iPad and iPhone.", "Omit it: Android uses the debug key.")
    if options.demo is None:
        raise Stop(STATUS_USAGE, "demo", "Pass a prepared demo with --demo.",
                   f"Prepare one with `ludus device prepare --target {DEMO_TARGET}`.")
    job.private.extend((str(options.demo.resolve()), str(options.demo)))
    tools = find_tools(job)
    device = choose_device(job, read_selector_key(job.state), options.device)
    started = time.monotonic()
    signing_key = find_signing_key(job, options)
    application = read_application(job.host, tools, source)
    keep_application_private(job, application)
    job.check_cancelled("sign")
    staging_root = job.state / STAGING_DIRECTORY
    staging_root.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix="deploy-", dir=staging_root))
    try:
        demo_started = time.monotonic()
        unsigned, demo, build = stage_demo(source, options.demo, staging)
        job.stage("demo", STATUS_PASSED, f"demo {demo[:SHORT_IDENTITY_CHARACTERS]}", demo_started)
        job.report["build"] = build[:SHORT_IDENTITY_CHARACTERS]
        apk = sign(job.host, tools, unsigned, staging, signing_key)
        job.stage("sign", STATUS_PASSED, f"build {build[:SHORT_IDENTITY_CHARACTERS]}", started)
        run_on_device(job, tools.adb, device, apk, application, build, options, demo)
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def reinstall(job: Job, options: argparse.Namespace) -> None:
    """Install the last verified APK again. It keeps its signature, so it needs no key."""
    application = options.bundle_id or find_last_verified(job.state)
    keep_application_private(job, application)
    tools = find_tools(job)
    device = choose_device(job, read_selector_key(job.state), options.device)
    record = read_verified(job.state, retained_name(application), VERIFIED_NAME)
    if record is None:
        raise Stop(STATUS_BLOCKED, "reinstall", "No verified Android app is kept for this application ID.",
                   "Run mobile-deploy deploy; an app is kept once its first frame is verified.")
    build = str(record["build"])
    job.report["build"] = build[:SHORT_IDENTITY_CHARACTERS]
    retained = verified_directory(job.state, retained_name(application)) / VERIFIED_NAME
    demo = None
    try:
        with zipfile.ZipFile(retained) as package:
            demo = package.read(DEMO_IDENTITY_ASSET).decode("ascii")
        is_intact = compute_build_identity(retained) == build
    except (OSError, KeyError, ValueError, zipfile.BadZipFile):
        is_intact = False
    if is_intact is False:
        raise Stop(STATUS_FAILED, "reinstall", "The kept app does not match the build its record names.",
                   "Run mobile-deploy deploy to verify a new app.")
    job.stage("sign", STATUS_PASSED, f"kept build {build[:SHORT_IDENTITY_CHARACTERS]}")
    run_on_device(job, tools.adb, device, retained, application, build, options, demo)
