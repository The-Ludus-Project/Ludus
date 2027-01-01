"""Tests for the Play on Device deployment job against a scripted Apple device.

The fake host answers devicectl, security and codesign like Xcode 27 does, keeps
the installed build per bundle ID and writes the fixture's launch record, so
selection, signing, install, launch and first-frame correlation run without
hardware. Physical acceptance is recorded in docs/development/mobile-support-plan.md.
"""
from __future__ import annotations

import datetime
import hashlib
import io
import json
from pathlib import Path
import plistlib
import tempfile
import unittest

from ludus_tools import device_package, render_graph_build
import mobile_deploy
from mobile_probe import Result

IDENTIFIER = "49A3F8F2-F736-55DD-B98C-9BA3071DFB11"
OTHER_IDENTIFIER = "11111111-2222-3333-4444-555555555555"
UDID = "00008132-000C69DA3CB9001C"
OTHER_UDID = "00008140-00027C9C0CE8401C"
DEVICE_NAME = "Jane's iPad"
TEAM = "AB12CD34EF"
CERTIFICATE = b"development certificate"
SIGNING_HASH = hashlib.sha1(CERTIFICATE).hexdigest().upper()
BUNDLE = "org.example.jane.demo"
NOW = datetime.datetime(2026, 12, 15, 12, 0, 0)


def device_entry(identifier=IDENTIFIER, udid=UDID, family="iPad", connection="connected", pairing="paired",
                 developer="enabled", reality="physical", name=DEVICE_NAME):
    return {
        "identifier": identifier,
        "connectionProperties": {"pairingState": pairing, "tunnelState": connection},
        "deviceProperties": {"name": name, "osVersionNumber": "27.2.1", "developerModeStatus": developer},
        "hardwareProperties": {"udid": udid, "marketingName": f"{family} Pro 11-inch (M4)", "productType": f"{family}16,3",
                               "productFamily": family, "platform": "iOS", "reality": reality},
        "properties": {"connection": {"pairingState": pairing, "state": connection}},
    }


def make_profile(devices=(UDID,), application=f"{TEAM}.{BUNDLE}", expires=NOW + datetime.timedelta(days=3),
                 debuggable=True):
    return {
        "Entitlements": {"application-identifier": application, "get-task-allow": debuggable,
                         "com.apple.developer.team-identifier": TEAM},
        "ProvisionedDevices": list(devices),
        "DeveloperCertificates": [CERTIFICATE],
        "ExpirationDate": expires,
    }


class FakeDevice:
    """The device side: installed builds by bundle ID, its record file and scripted failures."""

    def __init__(self):
        self.installed: dict[str, str] = {}
        self.record = ""
        self.locked = False
        self.install_failure: str | None = None
        self.present_frame = True
        self.run_build_override: str | None = None
        self.pid = 400
        self.demo: str | None = None
        self.demo_override: str | None = None
        self.demo_problem: str | None = None
        self.exports_frame = False


class FakeHost(mobile_deploy.DeployHost):
    def __init__(self, home: Path, cancellation: mobile_deploy.Cancellation):
        super().__init__(environment={"PATH": ""}, home=home, root=home)
        self.tools = {name: f"/usr/bin/{name}" for name in mobile_deploy.REQUIRED_TOOLS}
        self.entries = [device_entry()]
        self.entries_after_select: list | None = None
        self.device = FakeDevice()
        self.profiles: dict[str, dict] = {}
        self.keychain = SIGNING_HASH
        self.cancellation = cancellation
        self.commands: list[list[str]] = []
        self.list_calls = 0

    def which(self, name):
        return self.tools.get(name)

    def now(self):
        return NOW

    def run_cancellable(self, command, timeout, cancellation):
        return self.run(command, timeout)

    def run(self, command, timeout=60, input_text=None):
        command = [str(part) for part in command]
        self.commands.append(command)
        if command[0] in self.tools and self.tools.get(command[0]) is None:
            return Result(127, "")
        if command[:2] == ["xcrun", "--find"]:
            return Result(0, "/usr/bin/devicectl\n")
        if command[:2] == ["security", "find-identity"]:
            return Result(0, f'  1) {self.keychain} "Apple Development: Jane Doe ({TEAM})"\n')
        if command[:3] == ["security", "cms", "-D"]:
            # An embedded copy decodes like the profile file it was copied from.
            profile = self.profiles.get(command[-1]) or next(
                (value for path, value in self.profiles.items()
                 if Path(path).is_file() and Path(path).read_bytes() == Path(command[-1]).read_bytes()), None)
            return Result(0, plistlib.dumps(profile).decode()) if profile else Result(1, "")
        if command[0] == "codesign":
            return Result(0, "")
        if command[:2] == ["xcrun", "devicectl"]:
            return self.devicectl(command[2:])
        return Result(127, "")

    def devicectl(self, arguments):
        output = Path(arguments[arguments.index("--json-output") + 1]) if "--json-output" in arguments else None

        def answer(document, status=0, text=""):
            if output is not None and document is not None:
                output.write_text(json.dumps(document))
            return Result(status, text)

        if arguments[:2] == ["list", "devices"]:
            self.list_calls += 1
            entries = self.entries if self.list_calls == 1 or self.entries_after_select is None else self.entries_after_select
            return answer({"result": {"devices": entries}})
        if arguments[:3] == ["device", "info", "lockState"]:
            return answer({"result": {"passcodeRequired": self.device.locked}})
        if arguments[:3] == ["device", "info", "apps"]:
            bundle = arguments[arguments.index("--bundle-id") + 1]
            apps = [{"bundleIdentifier": bundle}] if bundle in self.device.installed else []
            return answer({"result": {"apps": apps}})
        if arguments[:3] == ["device", "install", "app"]:
            app = Path(arguments[arguments.index("--json-output") - 1])
            info = plistlib.loads((app / "Info.plist").read_bytes())
            failure = self.device.install_failure
            if failure == "timeout":
                return Result(mobile_deploy.COMMAND_TIMED_OUT, "")
            if failure == "cancel":
                self.cancellation.request()
                return Result(mobile_deploy.COMMAND_CANCELLED, "")
            if failure == "disconnect":
                self.device.installed[info["CFBundleIdentifier"]] = "partial"
                return answer({"error": {"domain": "com.apple.dt.CoreDeviceError", "code": 4,
                                         "userInfo": {"NSLocalizedDescription": {"string": "The device was disconnected."}}}},
                              1, f"ERROR: lost connection to {UDID}")
            if failure == "provisioning":
                return answer({"error": {"code": 3002, "userInfo": {"NSLocalizedDescription": {
                    "string": "The application could not be verified: profile has not been explicitly trusted (0xe8008015)"}}}}, 1)
            self.device.installed[info["CFBundleIdentifier"]] = info.get(mobile_deploy.BUILD_KEY, "none")
            self.device.demo = info.get(mobile_deploy.DEMO_KEY)
            if self.device.demo is not None:
                device_package.verify_package(app / mobile_deploy.DEMO_DIRECTORY, expected_identity=self.device.demo)
            return answer({"result": {"installedApplications": [{"bundleID": info["CFBundleIdentifier"]}]}})
        if arguments[:3] == ["device", "process", "launch"]:
            environment = json.loads(arguments[arguments.index("--environment-variables") + 1])
            bundle = arguments[arguments.index("--json-output") - 1]
            if self.device.locked:
                return answer({"error": {"userInfo": {"NSLocalizedDescription": {"string": "The device is locked."}}}}, 1)
            self.device.pid += 1
            build = self.device.run_build_override or self.device.installed.get(bundle, "none")
            nonce = environment[mobile_deploy.LAUNCH_ENVIRONMENT_VARIABLE]
            self.device.record = (f"LudusM1 event=shell pid={self.device.pid} ms=1 seq=0 generation=0 ticks=0 target=ios build=abc\n"
                                  f"LudusDeploy event=launch pid={self.device.pid} ms=1 build={build} launch={nonce} revision=abc\n")
            self.device.exports_frame = environment.get("LUDUS_DEMO_EXPORT_FRAME") == "1"
            if self.device.demo is not None:
                if self.device.demo_problem is not None:
                    self.device.record += (f"LudusDemo event=stopped pid={self.device.pid} status=damaged "
                                           f"detail={self.device.demo_problem}\n")
                else:
                    self.device.record += (f"LudusM2 event=first-present pid={self.device.pid} ms=2 "
                                           f"demo={self.device.demo_override or self.device.demo} graph={'c' * 64}\n")
            elif self.device.present_frame:
                self.device.record += (f"LudusM2 event=first-present pid={self.device.pid} ms=2 host=1 window=1 swapchain=1 "
                                       "first=0 second=0 third=0 fourth=0 status=0 build=abc detail=clear\n")
            return answer({"result": {"process": {"processIdentifier": self.device.pid}}})
        if arguments[:3] == ["device", "copy", "from"]:
            destination = Path(arguments[arguments.index("--destination") + 1])
            if destination.name in mobile_deploy.FRAME_FILES:
                if not self.device.exports_frame:
                    return Result(1, "no such file")
                destination.write_bytes(json.dumps({"demo": self.device.demo}).encode()
                                        if destination.suffix == ".json" else b"rgba")
                return Result(0, "")
            if not self.device.record:
                return Result(1, "no such file")
            destination.write_text(self.device.record)
            return Result(0, "")
        return Result(1, "unknown devicectl command")


class DeployTestCase(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        self.root = Path(self.work.name)
        self.state = self.root / "state"
        self.cancellation = mobile_deploy.Cancellation()
        self.host = FakeHost(self.root, self.cancellation)
        self.app = self.make_app("ludus_mobile.app", b"binary-a")
        self.profile_path = self.root / "profiles" / "demo.mobileprovision"
        self.profile_path.parent.mkdir()
        self.profile_path.write_bytes(b"cms")
        self.host.profiles[str(self.profile_path)] = make_profile()
        self.handle = mobile_deploy.make_handle(mobile_deploy.read_selector_key(self.state), "iPad", IDENTIFIER)

    def tearDown(self):
        for command in self.host.commands:
            self.assertNotIn("uninstall", " ".join(command), "the job must never uninstall to recover")
        self.work.cleanup()

    def make_app(self, name, executable):
        app = self.root / "build" / name
        app.mkdir(parents=True)
        (app / "Info.plist").write_bytes(plistlib.dumps({"CFBundleIdentifier": "org.ludus.mobile.smoke",
                                                         "CFBundleExecutable": "ludus_mobile"}))
        (app / "ludus_mobile").write_bytes(executable)
        return app

    def run_job(self, *arguments, json_output=False):
        stream = io.StringIO()
        prefix = ["--state-dir", str(self.state)] + (["--json"] if json_output else [])
        status = mobile_deploy.main([*prefix, *arguments], host=self.host, cancellation=self.cancellation, stream=stream)
        report = json.loads((self.state / mobile_deploy.REPORT_NAME).read_text())
        return status, stream.getvalue(), report

    def deploy(self, *extra, app=None, json_output=False):
        return self.run_job("deploy", str(app or self.app), "--device", self.handle, "--profile",
                            str(self.profile_path), "--frame-timeout", "0", *extra, json_output=json_output)

    def assert_private(self, text):
        for secret in (IDENTIFIER, UDID, DEVICE_NAME, TEAM, SIGNING_HASH, BUNDLE, str(self.root), str(self.profile_path)):
            self.assertNotIn(secret, text)

    def installs(self):
        return [command for command in self.host.commands if command[2:5] == ["device", "install", "app"]]


class SelectionTests(DeployTestCase):
    def test_lists_ready_devices_by_handle_without_identifiers(self):
        self.host.entries.append(device_entry(OTHER_IDENTIFIER, OTHER_UDID, "iPhone", connection="unavailable",
                                              name="Jane's iPhone"))
        status, output, report = self.run_job("devices")
        self.assertEqual(status, 0)
        self.assertIn(self.handle, output)
        self.assertEqual([device["ready"] for device in report["devices"]], [True, False])
        self.assertEqual(report["devices"][1]["problems"], ["not connected"])
        self.assert_private(output + json.dumps(report))

    def test_simulators_are_never_listed(self):
        self.host.entries = [device_entry(reality="simulated")]
        status, _, report = self.run_job("devices")
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertEqual(report["devices"], [])

    def test_generic_device_name_keeps_the_marketing_name(self):
        self.host.entries = [device_entry(name="iPad")]
        _, output, _ = self.run_job("devices")
        self.assertIn("iPad Pro 11-inch (M4)", output)

    def test_requires_explicit_selection_even_with_one_device(self):
        status, output, report = self.run_job("deploy", str(self.app), "--profile", str(self.profile_path))
        self.assertEqual(status, mobile_deploy.EXIT_CODES["usage"])
        self.assertEqual(report["stage"], "select")
        self.assertIn(self.handle, report["reason"])
        self.assertEqual(self.installs(), [])

    def test_unknown_selection_never_falls_back_to_another_device(self):
        status, _, report = self.run_job("deploy", str(self.app), "--device", "ipad-00000000",
                                         "--profile", str(self.profile_path))
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("never switches", report["repair"])
        self.assertEqual(self.installs(), [])

    def test_missing_tools_name_the_install(self):
        self.host.tools["xcrun"] = None
        status, _, report = self.run_job("deploy", str(self.app), "--device", self.handle)
        self.assertEqual(status, mobile_deploy.EXIT_CODES["not-installed"])
        self.assertIn("xcrun", report["reason"])
        self.assertFalse(any(command[:2] == ["xcrun", "devicectl"] for command in self.host.commands))

    def test_unpaired_device_and_developer_mode_have_repairs(self):
        self.host.entries = [device_entry(pairing="unpaired", developer="disabled")]
        status, _, report = self.run_job("deploy", str(self.app), "--device", self.handle, "--profile",
                                         str(self.profile_path))
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("Trust", report["repair"])
        self.assertIn("Developer Mode", report["repair"])
        self.assertEqual(self.installs(), [])

    def test_locked_device_blocks_before_install(self):
        self.host.device.locked = True
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertEqual((report["stage"], report["deviceChanges"]["install"]), ("install", "none"))
        self.assertIn("Unlock", report["repair"])
        self.assertEqual(self.installs(), [])

    def test_identity_is_confirmed_again_before_install(self):
        self.host.entries_after_select = [device_entry(OTHER_IDENTIFIER, OTHER_UDID)]
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("no longer connected", report["reason"])
        self.assertEqual(self.installs(), [])


class ProvisioningTests(DeployTestCase):
    def assert_blocked_at_sign(self, text):
        status, output, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"], output)
        self.assertEqual(report["stage"], "sign")
        self.assertIn(text, report["reason"])
        self.assertEqual(self.installs(), [])
        self.assertEqual(list((self.state / mobile_deploy.STAGING_DIRECTORY).glob("*")), [])
        self.assert_private(output + json.dumps(report))

    def test_expired_profile(self):
        self.host.profiles[str(self.profile_path)] = make_profile(expires=NOW - datetime.timedelta(days=1))
        self.assert_blocked_at_sign("expired")

    def test_profile_without_the_device(self):
        self.host.profiles[str(self.profile_path)] = make_profile(devices=(OTHER_UDID,))
        self.assert_blocked_at_sign("does not include")

    def test_distribution_profile(self):
        self.host.profiles[str(self.profile_path)] = make_profile(debuggable=False)
        self.assert_blocked_at_sign("not a development profile")

    def test_missing_keychain_certificate(self):
        self.host.keychain = "0" * 40
        self.assert_blocked_at_sign("No development certificate")

    def test_unreadable_profile(self):
        del self.host.profiles[str(self.profile_path)]
        self.assert_blocked_at_sign("cannot be read")

    def test_wrong_bundle_identifier(self):
        status, _, report = self.deploy("--bundle-id", "org.example.other")
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("different bundle ID", report["reason"])

    def test_device_rejects_provisioning_and_keeps_the_report_private(self):
        self.host.device.install_failure = "provisioning"
        status, output, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertEqual(report["deviceChanges"]["install"], "rejected")
        self.assert_private(output + json.dumps(report))


class DeployTests(DeployTestCase):
    def test_deploys_signs_launches_and_verifies_the_first_frame(self):
        status, output, report = self.deploy(json_output=False)
        self.assertEqual(status, 0, output)
        build = mobile_deploy.compute_build_identity(self.app)
        self.assertEqual(report["build"], build[:mobile_deploy.SHORT_IDENTITY_CHARACTERS])
        self.assertEqual([stage["stage"] for stage in report["stages"]],
                         ["tools", "select", "sign", "install", "launch", "process", "first-frame"])
        self.assertEqual(report["deviceChanges"], {"beforeInstall": "absent", "install": "installed", "launch": "started"})
        self.assertEqual(self.host.device.installed[BUNDLE], build)
        kept = mobile_deploy.read_verified(self.state, BUNDLE, mobile_deploy.VERIFIED_APP_NAME)
        self.assertEqual(kept["build"], build)
        stamped = plistlib.loads((mobile_deploy.verified_directory(self.state, BUNDLE) / "Ludus.app/Info.plist").read_bytes())
        self.assertEqual((stamped["CFBundleIdentifier"], stamped[mobile_deploy.BUILD_KEY]), (BUNDLE, build))
        self.assertNotIn(mobile_deploy.BUILD_KEY, plistlib.loads((self.app / "Info.plist").read_bytes()))
        self.assertEqual(list((self.state / mobile_deploy.STAGING_DIRECTORY).glob("*")), [])
        self.assert_private(output + json.dumps(report))

    def test_json_events_are_sanitized(self):
        status, output, _ = self.deploy(json_output=True)
        self.assertEqual(status, 0)
        events = [json.loads(line) for line in output.splitlines()]
        self.assertEqual(events[-1]["event"], "result")
        self.assert_private(output)

    def test_launch_without_a_frame_is_not_ready(self):
        self.host.device.present_frame = False
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["failed"])
        self.assertEqual(report["stage"], "first-frame")
        self.assertIn(("process", "passed"), [(stage["stage"], stage["status"]) for stage in report["stages"]])
        self.assertIsNone(mobile_deploy.read_verified(self.state, BUNDLE, mobile_deploy.VERIFIED_APP_NAME))

    def test_a_stale_record_never_establishes_readiness(self):
        self.host.device.record = ("LudusDeploy event=launch pid=7 ms=1 build=" + mobile_deploy.compute_build_identity(self.app)
                                   + " launch=0123456789abcdef revision=abc\nLudusM2 event=first-present pid=7 detail=clear\n")
        original = self.host.devicectl

        def launch_without_writing(arguments):
            if arguments[:3] == ["device", "process", "launch"]:
                return Result(0, "")
            return original(arguments)

        self.host.devicectl = launch_without_writing
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["failed"])
        self.assertEqual(report["stage"], "process")

    def test_replacement_after_launch_is_reported(self):
        self.host.device.present_frame = False
        original = self.host.devicectl
        reads = []

        def replaced_after_first_read(arguments):
            if arguments[:3] == ["device", "copy", "from"]:
                reads.append(arguments)
                if len(reads) > 1:
                    self.host.device.record = ""
            return original(arguments)

        self.host.devicectl = replaced_after_first_read
        status, _, report = self.run_job("deploy", str(self.app), "--device", self.handle, "--profile",
                                         str(self.profile_path), "--frame-timeout", "5")
        self.assertEqual(status, mobile_deploy.EXIT_CODES["failed"])
        self.assertIn("replaced the app", report["reason"])

    def test_a_different_running_build_is_reported(self):
        self.host.device.run_build_override = "f" * 64
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["failed"])
        self.assertIn("did not replace", report["reason"])

    def test_disconnect_during_transfer_reports_unknown_device_state(self):
        self.host.device.install_failure = "disconnect"
        status, output, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["unknown"])
        self.assertEqual(report["deviceChanges"]["install"], "unknown")
        self.assertEqual(report["deviceChanges"]["afterInstall"], "installed")
        self.assertIn("reinstall", report["repair"])
        self.assert_private(output + json.dumps(report))

    def test_timeout_then_retry(self):
        self.host.device.install_failure = "timeout"
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["unknown"])
        self.assertIn("Timed out", report["reason"])
        self.host.device.install_failure = None
        status, _, report = self.deploy()
        self.assertEqual(status, 0)
        self.assertEqual(report["deviceChanges"]["install"], "installed")

    def test_cancellation_before_install_discards_staging(self):
        self.cancellation.request()
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["cancelled"])
        self.assertEqual(report["deviceChanges"]["install"], "none")
        self.assertIn("not changed", report["reason"])
        self.assertEqual(self.installs(), [])
        self.assertEqual(list((self.state / mobile_deploy.STAGING_DIRECTORY).glob("*")), [])

    def test_cancellation_that_stops_codesign_is_a_cancellation(self):
        original = self.host.run

        def interrupted_codesign(command, timeout=60, input_text=None):
            if str(command[0]) == "codesign":
                self.cancellation.request()
                return Result(1, "interrupted")
            return original(command, timeout, input_text)

        self.host.run = interrupted_codesign
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["cancelled"])
        self.assertIn("not changed", report["reason"])
        self.assertEqual(self.installs(), [])

    def test_cancellation_during_install_reports_unknown(self):
        self.host.device.install_failure = "cancel"
        status, _, report = self.deploy()
        self.assertEqual(status, mobile_deploy.EXIT_CODES["cancelled"])
        self.assertEqual(report["deviceChanges"]["install"], "unknown")


class RecoveryTests(DeployTestCase):
    def test_failed_replacement_keeps_the_verified_package_for_reinstall(self):
        self.assertEqual(self.deploy()[0], 0)
        first = mobile_deploy.compute_build_identity(self.app)
        replacement = self.make_app("replacement.app", b"binary-b")
        self.host.device.install_failure = "disconnect"
        status, _, _ = self.deploy(app=replacement)
        self.assertEqual(status, mobile_deploy.EXIT_CODES["unknown"])
        self.assertEqual(mobile_deploy.read_verified(self.state, BUNDLE, mobile_deploy.VERIFIED_APP_NAME)["build"], first)
        self.host.device.install_failure = None
        status, output, report = self.run_job("reinstall", "--device", self.handle, "--bundle-id", BUNDLE,
                                              "--frame-timeout", "0")
        self.assertEqual(status, 0, output)
        self.assertEqual(self.host.device.installed[BUNDLE], first)
        self.assertEqual(report["build"], first[:mobile_deploy.SHORT_IDENTITY_CHARACTERS])
        self.assert_private(output + json.dumps(report))

    def test_reinstall_needs_a_verified_package(self):
        status, _, report = self.run_job("reinstall", "--device", self.handle, "--profile", str(self.profile_path))
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("No verified package", report["reason"])

    def test_reinstall_with_expired_signing_asks_for_a_current_profile(self):
        self.assertEqual(self.deploy()[0], 0)
        embedded = mobile_deploy.verified_directory(self.state, BUNDLE) / "Ludus.app/embedded.mobileprovision"
        self.host.profiles[str(embedded)] = make_profile(expires=NOW - datetime.timedelta(days=1))
        status, _, report = self.run_job("reinstall", "--device", self.handle, "--bundle-id", BUNDLE)
        self.assertEqual(status, mobile_deploy.EXIT_CODES["blocked"])
        self.assertIn("expired", report["reason"])
        status, _, _ = self.run_job("reinstall", "--device", self.handle, "--profile", str(self.profile_path),
                                    "--frame-timeout", "0")
        self.assertEqual(status, 0)


def write_demo(directory: Path, scene=b"scene") -> str:
    """A minimal package that the desktop verifier accepts."""
    payloads = {"world/scene.luscn": scene, "graph/runtime.lurgrt": b"graph", "shaders/a.metallib": b"MTLB"}
    for name, data in payloads.items():
        (directory / name).parent.mkdir(parents=True, exist_ok=True)
        (directory / name).write_bytes(data)
    data = device_package.encode_manifest({
        "format": device_package.FORMAT, "version": device_package.VERSION, "target": {"id": "ipados-metal"},
        "world": {"scene": "world/scene.luscn"}, "graph": {"runtime": "graph/runtime.lurgrt"},
        "shaders": [{"library": "shaders/a.metallib", "msl_sha256": "a" * 64}],
        "camera": {name: 0 for name in ("eye", "target", "up", "vertical_fov", "drawable", "aspect_policy")},
        "payloads": [{"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
                     for name, data in payloads.items()]})
    (directory / device_package.MANIFEST).write_bytes(data)
    return render_graph_build.digest(data)


class DemoTests(DeployTestCase):
    def setUp(self):
        super().setUp()
        self.player = self.make_app("ludus_device_player.app", b"player")
        info = plistlib.loads((self.player / "Info.plist").read_bytes())
        info["CFBundleExecutable"] = mobile_deploy.PLAYER_EXECUTABLE
        (self.player / "Info.plist").write_bytes(plistlib.dumps(info))
        self.demo = self.root / "demo"
        self.identity = write_demo(self.demo)

    def test_player_receives_the_verified_package_and_reports_its_identity(self):
        saved = self.root / "frame"
        status, output, report = self.deploy("--demo", str(self.demo), "--save-frame", str(saved), app=self.player)
        self.assertEqual(status, 0, output)
        self.assertEqual(self.host.device.demo, self.identity)
        self.assertEqual(report["demo"], {"package": self.identity[:mobile_deploy.SHORT_IDENTITY_CHARACTERS],
                                          "graph": "c" * mobile_deploy.SHORT_IDENTITY_CHARACTERS})
        self.assertEqual({path.name for path in saved.iterdir()}, set(mobile_deploy.FRAME_FILES))
        self.assertFalse((self.player / mobile_deploy.DEMO_DIRECTORY).exists(), "the built app must stay unchanged")
        self.assertEqual(list((self.state / mobile_deploy.STAGING_DIRECTORY).glob("*")), [])
        self.assert_private(output + json.dumps(report))

    def test_each_demo_gives_the_app_its_own_build_identity(self):
        self.assertEqual(self.deploy("--demo", str(self.demo), app=self.player)[0], 0)
        first = self.host.device.installed[BUNDLE]
        write_demo(self.demo, scene=b"other scene")
        self.assertEqual(self.deploy("--demo", str(self.demo), app=self.player)[0], 0)
        self.assertNotEqual(self.host.device.installed[BUNDLE], first)

    def test_published_output_directory_selects_its_current_generation(self):
        output = self.root / "published"
        identity = write_demo(output / "staged")
        device_package.publish(output, output / "staged", identity, None)
        self.assertEqual(self.deploy("--demo", str(output), app=self.player)[0], 0)
        self.assertEqual(self.host.device.demo, identity)

    def test_damaged_package_is_rejected_before_signing(self):
        (self.demo / "world/scene.luscn").write_bytes(b"other")
        status, _, report = self.deploy("--demo", str(self.demo), app=self.player)
        self.assertEqual((status, report["stage"]), (mobile_deploy.EXIT_CODES["failed"], "demo"))
        self.assertIn("damaged", report["reason"])
        self.assertEqual(self.installs(), [])

    def test_only_the_device_player_takes_a_demo(self):
        status, _, report = self.deploy("--demo", str(self.demo))
        self.assertEqual((status, report["stage"]), (mobile_deploy.EXIT_CODES["usage"], "demo"))
        status, _, report = self.deploy("--save-frame", str(self.root / "frame"), app=self.player)
        self.assertEqual((status, report["stage"]), (mobile_deploy.EXIT_CODES["usage"], "demo"))
        self.assertEqual(self.installs(), [])

    def test_a_demo_for_another_platform_names_the_target_to_prepare(self):
        manifest = json.loads((self.demo / device_package.MANIFEST).read_bytes())
        manifest["target"]["id"] = "android-vulkan"
        manifest["shaders"] = [{"spirv_sha256": "a" * 64}]
        (self.demo / device_package.MANIFEST).write_bytes(device_package.encode_manifest(manifest))
        status, _, report = self.deploy("--demo", str(self.demo), app=self.player)
        self.assertEqual((status, report["stage"]), (mobile_deploy.EXIT_CODES["usage"], "demo"))
        self.assertIn("--target ipados-metal", report["repair"])
        self.assertEqual(self.installs(), [])

    def test_another_demo_on_the_device_fails(self):
        self.host.device.demo_override = "d" * 64
        status, _, report = self.deploy("--demo", str(self.demo), app=self.player)
        self.assertEqual((status, report["stage"]), (mobile_deploy.EXIT_CODES["failed"], "first-frame"))
        self.assertIn("different demo", report["reason"])

    def test_refused_demo_reports_the_message_the_device_shows(self):
        self.host.device.demo_problem = "The demo file world/scene.luscn is damaged. Prepare the demo again."
        status, _, report = self.deploy("--demo", str(self.demo), app=self.player)
        self.assertEqual((status, report["stage"]), (mobile_deploy.EXIT_CODES["failed"], "first-frame"))
        self.assertIn("damaged. Prepare the demo again.", report["reason"])


class RecordTests(unittest.TestCase):
    def test_scan_matches_launch_and_its_process_only(self):
        text = ("LudusDeploy event=launch pid=5 build=aa launch=0011 revision=x\n"
                "LudusM2 event=first-present pid=4 detail=clear\n"
                "LudusM2 event=first-present pid=5 detail=triangle\n")
        launch, first, failure = mobile_deploy.scan_record(text, "0011")
        self.assertEqual((launch["build"], first["detail"], failure), ("aa", "triangle", None))
        self.assertEqual(mobile_deploy.scan_record(text, "ffff"), (None, None, None))

    def test_build_identity_ignores_signature_stamp_and_bundle_identifier(self):
        with tempfile.TemporaryDirectory() as work:
            app = Path(work) / "a.app"
            app.mkdir()
            (app / "Info.plist").write_bytes(plistlib.dumps({"CFBundleIdentifier": "one"}))
            (app / "binary").write_bytes(b"x")
            before = mobile_deploy.compute_build_identity(app)
            (app / "Info.plist").write_bytes(plistlib.dumps({"CFBundleIdentifier": "two", mobile_deploy.BUILD_KEY: "ab"}))
            (app / "_CodeSignature").mkdir()
            (app / "embedded.mobileprovision").write_bytes(b"p")
            self.assertEqual(mobile_deploy.compute_build_identity(app), before)
            (app / "binary").write_bytes(b"y")
            self.assertNotEqual(mobile_deploy.compute_build_identity(app), before)


if __name__ == "__main__":
    unittest.main()
