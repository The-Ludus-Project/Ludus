"""Tests for the Android steps of the Play on Device deployment job against a scripted adb.

The fake host answers adb, aapt2, zipalign and apksigner, keeps the installed package with its signing key and writes the
player's launch record. Selection, staging, signing, installation, launch and recovery therefore run without hardware.
``AndroidToolTests`` runs the real build tools when the environment names an SDK and a player APK. Physical evidence
belongs in docs/development/gpu-coverage-ledger.md.
"""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
import zipfile

from ludus_tools import device_package, render_graph_build
import mobile_deploy
import mobile_deploy_android as android
from mobile_deploy_job import VERIFIED_DIRECTORY
from mobile_probe import Result

SERIAL = "R5CW70ABCDE"
OTHER_SERIAL = "R5CW70FGHIJ"
GPU = "Adreno (TM) 740"
VULKAN_1_3 = (1 << 22) | (3 << 12) | 128
VULKAN_1_0 = 1 << 22
GENERATION = "c" * 64


def make_properties(**changes) -> str:
    properties = {"ro.product.manufacturer": "samsung", "ro.product.model": "SM-F731N", "ro.product.marketname": "",
                  "ro.build.version.release": "17", "ro.build.display.id": "CP1A.260305.018.F731NKSU9",
                  "ro.product.cpu.abilist": "arm64-v8a,armeabi-v7a", **changes}
    return "".join(f"[{name}]: [{value}]\n" for name, value in properties.items())


def make_vkjson(api=VULKAN_1_3, extensions=("VK_KHR_swapchain", "VK_EXT_swapchain_maintenance1")) -> str:
    return json.dumps({"extensions": [{"extensionName": "VK_KHR_android_surface"}], "devices": [
        {"properties": {"apiVersion": api, "deviceName": GPU},
         "extensions": [{"extensionName": name} for name in extensions]}]})


def write_demo(directory: Path, scene=b"scene", target="android-vulkan") -> str:
    """A minimal package that the desktop verifier accepts."""
    payloads = {"world/scene.luscn": scene, "graph/runtime.lurgrt": b"graph" * 1000}
    for name, data in payloads.items():
        (directory / name).parent.mkdir(parents=True, exist_ok=True)
        (directory / name).write_bytes(data)
    shader = {"msl_sha256": "a" * 64, "library": "world/scene.luscn"} if target == "ipados-metal" else {
        "spirv_sha256": "a" * 64}
    data = device_package.encode_manifest({
        "format": device_package.FORMAT, "version": device_package.VERSION, "target": {"id": target},
        "world": {"scene": "world/scene.luscn"}, "graph": {"runtime": "graph/runtime.lurgrt"}, "shaders": [shader],
        "camera": {name: 0 for name in ("eye", "target", "up", "vertical_fov", "drawable", "aspect_policy")},
        "payloads": [{"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
                     for name, data in payloads.items()]})
    (directory / device_package.MANIFEST).write_bytes(data)
    return render_graph_build.digest(data)


class FakeDevice:
    """One connected device: its adb state, the installed app and scripted failures."""

    def __init__(self, serial=SERIAL, state="device"):
        self.serial = serial
        self.state = state
        self.properties = make_properties()
        self.vkjson = make_vkjson()
        self.is_locked = False
        self.is_asleep = False
        self.installed: dict[str, dict] = {}
        self.install_failure: str | None = None
        self.launch_error: str | None = None
        self.demo_problem: str | None = None
        self.demo_override: str | None = None
        self.stops_at_launch = False
        self.is_running = False
        self.should_export = False
        self.record = ""


class FakeHost(mobile_deploy.DeployHost):
    def __init__(self, home: Path, cancellation: mobile_deploy.Cancellation):
        super().__init__(environment={"PATH": "", "ANDROID_HOME": str(home / "sdk"), "JAVA_HOME": str(home / "jdk")},
                         home=home, root=home)
        self.cancellation = cancellation
        self.devices = [FakeDevice()]
        self.devices_after: dict[int, list] = {}  # adb devices call number -> the devices from then on
        self.commands: list[list[str]] = []
        self.list_calls = 0
        self.is_debuggable = True
        self.application = android.DEFAULT_APPLICATION
        for name in ("sdk/platform-tools/adb", "sdk/build-tools/36.0.0/lib/apksigner.jar", "jdk/bin/java"):
            (home / name).parent.mkdir(parents=True, exist_ok=True)
            (home / name).write_text("")

    def which(self, name):
        return None

    def run_cancellable(self, command, timeout, cancellation):
        return self.run(command, timeout)

    def run_to_file(self, command, destination, timeout=60):
        self.commands.append([str(part) for part in command])
        device = self.find(command[2])
        source = command[-1]
        if device is None:
            return Result(1, "error: device not found")
        if source == android.RECORD:
            destination.write_text(device.record or "cat: files/ludus-player.log: No such file or directory\n")
        elif device.should_export and source.endswith(".json"):
            destination.write_text(json.dumps({"demo": self.read_demo(device)}))
        elif device.should_export:
            destination.write_bytes(b"\x00\xffrgba\r\n")
        else:
            destination.write_text("cat: No such file or directory\n")
        return Result(0, "")

    def find(self, serial):
        return next((device for device in self.devices if device.serial == serial), None)

    def read_demo(self, device):
        return device.installed[self.application]["demo"]

    def run(self, command, timeout=60, input_text=None):
        command = [str(part) for part in command]
        self.commands.append(command)
        name = Path(command[0]).name
        if name == "aapt2":
            return Result(0, f"package: name='{self.application}' versionCode='1'\n"
                          + ("application-debuggable\n" if self.is_debuggable else ""))
        if name == "zipalign":
            Path(command[-1]).write_bytes(Path(command[-2]).read_bytes())
            return Result(0, "")
        if name == "java":
            if "sign" in command:
                keystore = Path(command[command.index("--ks") + 1])
                with zipfile.ZipFile(command[-1], "a") as package:
                    package.writestr("META-INF/KEY.RSA", keystore.read_bytes())
            return Result(0, "")
        return self.adb(command[1:])

    def adb(self, arguments):
        if arguments == ["devices"]:
            self.list_calls += 1
            self.devices = self.devices_after.get(self.list_calls, self.devices)
            rows = "".join(f"{device.serial}\t{device.state}\n" for device in self.devices)
            return Result(0, "* daemon started successfully\nList of devices attached\n" + rows + "\n")
        device = self.find(arguments[1])
        if device is None or device.state != "device":
            return Result(1, f"adb: device '{arguments[1]}' not found")
        rest = arguments[2:]
        if rest[0] == "install":
            return self.install(device, rest)
        answers = {
            ("shell", "getprop"): device.properties,
            ("shell", "cmd", "gpu", "vkjson"): device.vkjson,
            ("shell", "dumpsys", "activity", "activities"): f"  KeyguardShowing={str(device.is_locked).lower()} AodShowing=false\n",
            ("shell", "dumpsys", "power"): f"  mWakefulness={'Asleep' if device.is_asleep else 'Awake'}\n",
        }
        if tuple(rest) in answers:
            return Result(0, answers[tuple(rest)])
        if rest[1:4] == ["pm", "list", "packages"]:
            return Result(0, "".join(f"package:{name}\n" for name in device.installed))
        if rest[1] == "pidof":
            return Result(0, "4242\n") if device.is_running else Result(1, "")
        if rest[1:3] == ["am", "start"]:
            return self.start(device, rest)
        return Result(1, "unknown adb command")

    def install(self, device, arguments):
        if device.install_failure == "timeout":
            return Result(mobile_deploy.COMMAND_TIMED_OUT, "")
        if device.install_failure == "disconnect":
            self.devices = []
            return Result(1, f"adb: failed to read copy response: EOF from {device.serial}")
        if device.install_failure is not None:
            return Result(1, f"Performing Streamed Install\nadb: failed to install: Failure [{device.install_failure}: text]")
        with zipfile.ZipFile(arguments[-1]) as package:
            app = {"key": package.read("META-INF/KEY.RSA"), "demo": package.read(android.DEMO_IDENTITY_ASSET).decode(),
                   "build": package.read(android.BUILD_IDENTITY_ASSET).decode()}
        before = device.installed.get(self.application)
        if before is not None and before["key"] != app["key"]:
            return Result(1, "adb: failed to install: Failure [INSTALL_FAILED_UPDATE_INCOMPATIBLE: Existing package "
                          f"{self.application} signatures do not match newer version; ignoring!]")
        device.installed[self.application] = app
        return Result(0, "Performing Streamed Install\nSuccess\n")

    def start(self, device, arguments):
        if device.launch_error is not None:
            return Result(0, f"Starting: Intent {{ }}\n{device.launch_error}\n")
        app = device.installed[self.application]
        nonce = arguments[arguments.index(android.LAUNCH_EXTRA) + 1]
        device.is_running = not device.stops_at_launch
        device.should_export = android.EXPORT_EXTRA in arguments
        device.record = f"LudusDeploy event=launch pid=7 ms=1 build={app['build']} launch={nonce} revision=abc\n"
        if device.stops_at_launch:
            return Result(0, "Status: ok\n")
        if device.demo_problem is not None:
            device.record += f"LudusDemo event=stopped pid=7 status=graphics-failed detail={device.demo_problem}\n"
            return Result(0, "Status: ok\n")
        device.record += ("LudusDemo event=adapter pid=7 vendor=20803 device=1124409856 driver-id=8 "
                          f"driver-version=2150109184 name={GPU}\n"
                          "LudusDemo event=driver pid=7 info=Driver Build: 5f2e, Date: 10/23/26\n"
                          f"LudusM2 event=first-present pid=7 ms=2 demo={device.demo_override or app['demo']} "
                          f"graph={GENERATION}\n")
        return Result(0, "Status: ok\n")


class AndroidDeployTestCase(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.state = self.root / "state"
        self.cancellation = mobile_deploy.Cancellation()
        self.host = FakeHost(self.root, self.cancellation)
        self.device = self.host.devices[0]
        self.apk = self.root / "ludus-device-player-debug.apk"
        with zipfile.ZipFile(self.apk, "w") as package:
            package.writestr("AndroidManifest.xml", b"manifest")
            package.writestr(android.PLAYER_LIBRARY, b"\x7fELF" * 64)
            package.writestr("classes.dex", b"dex" * 64, compress_type=zipfile.ZIP_DEFLATED)
            package.writestr("META-INF/CERT.RSA", b"gradle")
            package.writestr("META-INF/androidx.version", b"1")
        self.keystore = self.root / ".android/debug.keystore"
        self.keystore.parent.mkdir()
        self.keystore.write_bytes(b"debug key")
        self.demo = self.root / "demo"
        self.identity = write_demo(self.demo)
        self.handle = self.make_handle(SERIAL)

    def tearDown(self):
        for command in self.host.commands:
            self.assertNotIn("uninstall", command, "the job must never uninstall to recover")
            self.assertNotIn("clear", command, "the job must never clear an app's data")

    def make_handle(self, serial):
        return mobile_deploy.make_handle(mobile_deploy.read_selector_key(self.state), "android", serial)

    def run_job(self, *arguments, json_output=False):
        stream = io.StringIO()
        prefix = ["--state-dir", str(self.state)] + (["--json"] if json_output else [])
        status = mobile_deploy.main([*prefix, *arguments], host=self.host, cancellation=self.cancellation, stream=stream)
        report = json.loads((self.state / mobile_deploy.REPORT_NAME).read_text())
        for secret in (SERIAL, OTHER_SERIAL, str(self.root)):
            self.assertNotIn(secret, stream.getvalue() + json.dumps(report))
        return status, stream.getvalue(), report

    def deploy(self, *extra, device=None, json_output=False):
        return self.run_job("deploy", str(self.apk), "--device", device or self.handle, "--demo", str(self.demo),
                            "--frame-timeout", "0", *extra, json_output=json_output)

    def assert_stopped(self, result, status, stage, *texts):
        self.assertEqual((result[0], result[2]["stage"]), (mobile_deploy.EXIT_CODES[status], stage), result[1])
        for text in texts:
            self.assertIn(text, result[2]["reason"] + " " + result[2]["repair"])

    def installs(self):
        return [command for command in self.host.commands if "install" in command]


class SelectionTests(AndroidDeployTestCase):
    def test_lists_every_state_with_its_problem_and_no_serial(self):
        self.host.devices = [self.device, FakeDevice(OTHER_SERIAL, "unauthorized"), FakeDevice("emulator-5554")]
        status, output, report = self.run_job("devices")
        self.assertEqual(status, 0)
        self.assertEqual([(device["platform"], device["ready"]) for device in report["devices"]],
                         [("Android", True), ("Android", False)])
        self.assertEqual(report["devices"][0]["marketingName"], "Samsung SM-F731N")
        self.assertEqual(report["devices"][1]["problems"], ["not authorized for USB debugging"])
        # This computer has no Xcode. Its absence is reported without hiding the Android devices.
        self.assertEqual([entry["platform"] for entry in report["unavailable"]], ["iOS"])
        self.assertIn(self.handle, output)

    def test_no_device_names_both_connections(self):
        self.host.devices = []
        status, _, report = self.run_job("devices")
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("USB debugging", report["repair"])

    def test_several_devices_always_need_a_selection(self):
        self.host.devices.append(FakeDevice(OTHER_SERIAL))
        result = self.run_job("deploy", str(self.apk), "--demo", str(self.demo))
        self.assert_stopped(result, "usage", "select", self.handle, self.make_handle(OTHER_SERIAL))
        self.assertEqual(self.installs(), [])
        self.assertEqual(self.deploy(device=self.make_handle(OTHER_SERIAL))[0], 0)
        self.assertTrue(all(command[2] == OTHER_SERIAL for command in self.installs()))
        self.assertEqual(self.device.installed, {})

    def test_one_device_still_needs_a_selection(self):
        self.assert_stopped(self.run_job("deploy", str(self.apk), "--demo", str(self.demo)), "usage", "select", "--device")

    def test_an_absent_selection_never_falls_back(self):
        self.assert_stopped(self.deploy(device=self.make_handle(OTHER_SERIAL)), "blocked", "select", "never switches")
        self.assertEqual(self.installs(), [])

    def test_each_unready_state_has_its_own_repair(self):
        for state, text in (("unauthorized", "allow USB debugging"), ("offline", "adb kill-server"),
                            ("no permissions (user in plugdev group; are your udev rules wrong?)", "udev"),
                            ("recovery", "Restart the device")):
            with self.subTest(state=state):
                self.device.state = state
                self.assert_stopped(self.deploy(), "blocked", "select", text)
        self.assertEqual(self.installs(), [])

    def test_a_device_without_the_required_vulkan_is_refused_before_signing(self):
        cases = (({"vkjson": make_vkjson(VULKAN_1_0)}, "Vulkan 1.0"),
                 ({"vkjson": make_vkjson(extensions=("VK_KHR_swapchain",))}, "VK_EXT_swapchain_maintenance1"),
                 ({"properties": make_properties(**{"ro.build.version.release": "9"})}, "Android 10"),
                 ({"properties": make_properties(**{"ro.product.cpu.abilist": "x86_64"})}, "64-bit Arm"))
        for changes, text in cases:
            with self.subTest(text=text):
                self.host.devices = [FakeDevice()]
                vars(self.host.devices[0]).update(changes)
                self.assert_stopped(self.deploy(), "blocked", "select", text)
        self.assertEqual(self.installs(), [])

    def test_an_unreadable_vulkan_answer_does_not_block(self):
        self.device.vkjson = "cmd: Can't find service: gpu"
        self.assertEqual(self.deploy()[0], 0)

    def test_locked_or_sleeping_device_blocks_before_install(self):
        for name in ("is_locked", "is_asleep"):
            with self.subTest(name=name):
                setattr(self.device, name, True)
                self.assert_stopped(self.deploy(), "blocked", "install", "Unlock")
                setattr(self.device, name, False)
        self.assertEqual(self.installs(), [])

    def test_the_app_and_the_device_must_be_of_one_platform(self):
        app = self.root / "ludus_device_player.app"
        app.mkdir()
        result = self.run_job("deploy", str(app), "--device", self.handle)
        self.assert_stopped(result, "usage", "select", "Android", ".apk")

    def test_missing_tools_name_the_setup(self):
        (self.root / "sdk/platform-tools/adb").unlink()
        self.assert_stopped(self.deploy(), "not-installed", "tools", "adb", "--android-only")
        status, _, report = self.run_job("devices")
        self.assertEqual(status, mobile_deploy.EXIT_CODES["not-installed"])
        self.assertEqual([entry["platform"] for entry in report["unavailable"]], ["iOS", "Android"])


class DeployTests(AndroidDeployTestCase):
    def test_deploys_and_reports_the_device_gpu_and_demo(self):
        status, output, report = self.deploy()
        self.assertEqual(status, 0, output)
        self.assertEqual(report["demo"], {"package": self.identity[:16], "graph": GENERATION[:16]})
        device = report["device"]
        self.assertEqual((device["model"], device["osVersion"], device["systemBuild"]),
                         ("SM-F731N", "17", "CP1A.260305.018.F731NKSU9"))
        self.assertEqual((device["gpu"], device["vulkanVersion"]), (GPU, "1.3.128"))
        self.assertEqual((device["driverVersion"], device["driver"]), ("2150109184", "Driver Build: 5f2e, Date: 10/23/26"))
        self.assertEqual(report["deviceChanges"], {"beforeInstall": "absent", "install": "installed", "launch": "started"})
        self.assertEqual(self.device.installed[android.DEFAULT_APPLICATION]["build"][:16], report["build"])

    def test_the_staged_app_carries_the_demo_and_leaves_its_source_alone(self):
        before = self.apk.read_bytes()
        unsigned, demo, build = android.stage_demo(self.apk, self.demo, self.make_staging("first"))
        self.assertEqual(self.apk.read_bytes(), before)
        with zipfile.ZipFile(unsigned) as package:
            names = package.namelist()
            self.assertEqual(len(names), len(set(names)))
            self.assertNotIn("META-INF/CERT.RSA", names)
            self.assertIn("META-INF/androidx.version", names)
            self.assertEqual(package.getinfo(android.PLAYER_LIBRARY).compress_type, zipfile.ZIP_STORED)
            self.assertEqual(package.read(android.DEMO_IDENTITY_ASSET).decode(), demo)
            self.assertEqual(package.read(android.BUILD_IDENTITY_ASSET).decode(), build)
            copied = self.root / "copied"
            for name in names:
                if name.startswith(android.DEMO_ASSETS):
                    path = copied / name.removeprefix(android.DEMO_ASSETS)
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(package.read(name))
        device_package.verify_package(copied, expected_identity=demo)
        # A player that already carries a demo gives the same app, and another demo another build.
        again, _, same = android.stage_demo(unsigned, self.demo, self.make_staging("again"))
        self.assertEqual(same, build)
        write_demo(self.demo, b"another scene")
        self.assertNotEqual(android.stage_demo(again, self.demo, self.make_staging("other"))[2], build)

    def make_staging(self, name):
        path = self.root / "staging" / name
        path.mkdir(parents=True)
        return path

    def test_a_second_demo_replaces_the_first(self):
        self.assertEqual(self.deploy()[0], 0)
        write_demo(self.demo, b"second scene")
        status, output, report = self.deploy(json_output=True)
        self.assertEqual((status, report["deviceChanges"]["beforeInstall"]), (0, "installed"))
        events = [json.loads(line) for line in output.splitlines()]
        self.assertEqual(events[-1]["event"], "result")
        self.assertEqual([event["stage"] for event in events if event.get("status") == "passed" and "stage" in event],
                         ["tools", "select", "demo", "sign", "install", "launch", "process", "first-frame"])

    def test_wrong_inputs_name_what_to_build_or_prepare(self):
        self.assert_stopped(self.run_job("deploy", str(self.apk), "--device", self.handle), "usage", "demo", "--demo")
        self.assert_stopped(self.deploy("--profile", "x.mobileprovision"), "usage", "sign", "Omit it")
        write_demo(self.demo, target="ipados-metal")
        self.assert_stopped(self.deploy(), "usage", "demo", "ipados-metal", "--target android-vulkan")
        self.identity = write_demo(self.demo)
        (self.demo / "world/scene.luscn").write_bytes(b"other")
        self.assert_stopped(self.deploy(), "failed", "demo", "damaged")
        self.host.is_debuggable = False
        self.assert_stopped(self.deploy(), "usage", "stage", "debug build")
        with zipfile.ZipFile(self.apk, "w") as package:
            package.writestr("AndroidManifest.xml", b"manifest")
        self.assert_stopped(self.deploy(), "usage", "stage", "not the Ludus device player")
        self.apk.write_bytes(b"text")
        self.assert_stopped(self.deploy(), "failed", "stage", "cannot be read")
        self.assertEqual(self.installs(), [])
        self.assertEqual(list((self.state / mobile_deploy.STAGING_DIRECTORY).iterdir()), [])

    def test_saved_frame_keeps_its_bytes(self):
        frame = self.root / "frame"
        self.assertEqual(self.deploy("--save-frame", str(frame))[0], 0)
        self.assertEqual((frame / mobile_deploy.FRAME_FILES[0]).read_bytes(), b"\x00\xffrgba\r\n")

    def test_refused_demo_reports_the_message_the_device_shows(self):
        self.device.demo_problem = "This device's graphics driver lacks a feature that the demo needs."
        self.assert_stopped(self.deploy(), "failed", "first-frame", "lacks a feature")

    def test_an_app_that_stops_is_reported_without_waiting(self):
        self.device.stops_at_launch = True
        self.assert_stopped(self.deploy("--frame-timeout", "600"), "failed", "first-frame", "stopped before")

    def test_another_demo_on_the_device_fails(self):
        self.device.demo_override = "d" * 64
        self.assert_stopped(self.deploy(), "failed", "first-frame", "different demo")

    def test_an_activity_error_fails_the_launch(self):
        self.device.launch_error = "Error type 3"
        self.assert_stopped(self.deploy(), "failed", "launch", "Error type 3")


class RecoveryTests(AndroidDeployTestCase):
    def test_signing_mismatch_keeps_the_installed_app_and_offers_repairs(self):
        self.device.installed[self.host.application] = {"key": b"another key", "demo": "", "build": "theirs"}
        result = self.deploy()
        self.assert_stopped(result, "blocked", "install", "another key", "--keystore", "playerApplicationId", "deletes its data")
        self.assertEqual(result[2]["deviceChanges"]["install"], "rejected")
        self.assertEqual(self.device.installed[self.host.application]["build"], "theirs")
        # The original key repairs it. Its path, alias and password stay out of every report.
        keystore = self.root / "team.keystore"
        keystore.write_bytes(b"another key")
        arguments = ("--keystore", str(keystore), "--key-alias", "upload-alias")
        self.assert_stopped(self.deploy(*arguments), "blocked", "sign", android.KEYSTORE_PASSWORD_VARIABLE)
        self.host.environment[android.KEYSTORE_PASSWORD_VARIABLE] = "top-secret"
        status, output, report = self.deploy(*arguments)
        self.assertEqual(status, 0, output)
        for secret in ("top-secret", "upload-alias"):
            self.assertNotIn(secret, output + json.dumps(report))
        self.assertTrue(all("top-secret" not in part for command in self.host.commands for part in command))

    def test_another_application_id_keeps_both_apps(self):
        self.device.installed[self.host.application] = {"key": b"another key", "demo": "", "build": "theirs"}
        self.host.application = "org.example.player"
        status, output, report = self.deploy()
        self.assertEqual(status, 0, output)
        self.assertNotIn("org.example.player", output + json.dumps(report))
        self.assertEqual(len(self.device.installed), 2)
        # Reinstall finds the last verified app, so nobody has to repeat its ID.
        self.assertEqual(self.run_job("reinstall", "--device", self.handle, "--frame-timeout", "0")[0], 0)

    def test_each_refusal_keeps_the_installed_app(self):
        for code, text in (("INSTALL_FAILED_INSUFFICIENT_STORAGE", "Free up storage"),
                           ("INSTALL_FAILED_USER_RESTRICTED", "Install via USB"),
                           ("INSTALL_FAILED_VERSION_DOWNGRADE", "never uninstalls"),
                           ("INSTALL_FAILED_SOMETHING_NEW", "INSTALL_FAILED_SOMETHING_NEW")):
            with self.subTest(code=code):
                self.device.install_failure = code
                result = self.deploy()
                self.assert_stopped(result, "blocked", "install", text)
                self.assertEqual(result[2]["deviceChanges"]["install"], "rejected")

    def test_missing_debug_key_names_the_command_that_creates_it(self):
        self.keystore.unlink()
        self.assert_stopped(self.deploy(), "blocked", "sign", "gradle assembleDebug")

    def test_debug_key_under_the_configuration_directory_signs(self):
        directory = self.root / "config/.android"
        directory.mkdir(parents=True)
        self.keystore.rename(directory / "debug.keystore")
        self.host.environment["XDG_CONFIG_HOME"] = str(self.root / "config")
        self.assertEqual(self.deploy()[0], 0)

    def test_disconnect_during_transfer_reports_unknown_state_then_recovers(self):
        self.device.install_failure = "disconnect"
        result = self.deploy()
        self.assert_stopped(result, "unknown", "install", "Reconnect", "Nothing was uninstalled")
        self.assertEqual(result[2]["deviceChanges"]["install"], "unknown")
        self.device.install_failure = None
        self.host.devices = [self.device]
        self.assertEqual(self.deploy()[0], 0)

    def test_disconnect_before_install_never_uses_another_device(self):
        self.host.devices_after[2] = [FakeDevice(OTHER_SERIAL)]
        self.assert_stopped(self.deploy(), "blocked", "install", "no longer connected")
        self.assertEqual(self.installs(), [])

    def test_disconnect_after_install_is_reported_at_launch(self):
        self.host.devices_after[3] = []
        result = self.deploy()
        self.assert_stopped(result, "blocked", "launch", "no longer connected")
        self.assertEqual(result[2]["deviceChanges"]["install"], "installed")

    def test_authorization_lost_before_install_has_its_repair(self):
        self.host.devices_after[2] = [FakeDevice(SERIAL, "unauthorized")]
        self.assert_stopped(self.deploy(), "blocked", "install", "allow USB debugging")

    def test_install_timeout_reports_unknown_state(self):
        self.device.install_failure = "timeout"
        self.assert_stopped(self.deploy(), "unknown", "install", "Timed out")

    def test_reinstall_restores_the_verified_app_after_a_failed_demo(self):
        self.assertEqual(self.deploy()[0], 0)
        first = self.device.installed[self.host.application]["build"]
        write_demo(self.demo, b"second scene")
        self.device.demo_problem = "stopped"
        self.assertNotEqual(self.deploy()[0], 0)
        self.assertNotEqual(self.device.installed[self.host.application]["build"], first)
        self.device.demo_problem = None
        signing = len([command for command in self.host.commands if "sign" in command])
        status, output, _ = self.run_job("reinstall", "--device", self.handle, "--frame-timeout", "0")
        self.assertEqual(status, 0, output)
        self.assertEqual(self.device.installed[self.host.application]["build"], first)
        self.assertEqual(len([command for command in self.host.commands if "sign" in command]), signing)

    def test_reinstall_needs_an_intact_verified_app(self):
        arguments = ("reinstall", "--device", self.handle, "--frame-timeout", "0")
        self.assert_stopped(self.run_job(*arguments), "blocked", "reinstall", "No verified Android app")
        self.assertEqual(self.deploy()[0], 0)
        kept = self.state / VERIFIED_DIRECTORY / android.retained_name(self.host.application) / android.VERIFIED_NAME
        with zipfile.ZipFile(kept, "a") as package:
            package.writestr("assets/extra", b"changed")
        self.assert_stopped(self.run_job(*arguments), "failed", "reinstall", "does not match")


@unittest.skipUnless(os.environ.get("LUDUS_ANDROID_PLAYER_APK"), "set LUDUS_ANDROID_PLAYER_APK to a built device player APK")
class AndroidToolTests(unittest.TestCase):
    """The real aapt2, zipalign and apksigner on the built player. No device takes part."""

    def test_the_built_player_takes_a_demo_and_a_verifiable_signature(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            identity = write_demo(root / "demo")
            job = mobile_deploy.Job(mobile_deploy.DeployHost(), root / "state", mobile_deploy.Cancellation(), lambda event: None)
            tools = android.find_tools(job)
            source = Path(os.environ["LUDUS_ANDROID_PLAYER_APK"])
            self.assertEqual(android.read_application(job.host, tools, source), android.DEFAULT_APPLICATION)
            staging = root / "staging"
            staging.mkdir()
            unsigned, demo, build = android.stage_demo(source, root / "demo", staging)
            self.assertEqual(demo, identity)
            options = mobile_deploy.build_parser().parse_args(["deploy", str(source)])
            signed = android.sign(job.host, tools, unsigned, staging, android.find_signing_key(job, options))
            self.assertEqual(android.compute_build_identity(signed), build)
            self.assertEqual(android.read_application(job.host, tools, signed), android.DEFAULT_APPLICATION)
            aligned = job.host.run([tools.zipalign, "-c", "-P", android.PAGE_KIBIBYTES, "4", str(signed)])
            self.assertEqual(aligned.returncode, 0, aligned.output)


if __name__ == "__main__":
    unittest.main()
