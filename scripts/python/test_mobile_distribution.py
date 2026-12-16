"""Portable controls for signed Release staging and the disposable Android upgrade."""
import datetime
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile

from mobile_distribution import apk_identity, main, release_metadata
from mobile_upgrade import FIXTURE, check_sequence, installed, rehearse
from sign_mobile_smoke import validate_profile


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.build = self.root / "out/build/ios-clang-release"
        (self.build / "cmake").mkdir(parents=True)
        self.manifest = dict(target_os="iOS", build_flavor="Release", build_type="Release", sanitizers={"asan": 0},
                             sdk_variant="arm64-playable-ON", target_triple="arm64-apple-ios17.0", source_revision="a"*40)
        self.write_manifest()

    def write_manifest(self, **overrides):
        (self.build / "cmake/LudusSdkManifest.json").write_text(json.dumps(self.manifest | overrides))

    def test_only_playable_device_releases(self):
        def inspect(version="1.2.3", number=1):
            return release_metadata(self.build, "iOS", "org.example.fixture", version, number)

        self.assertEqual(inspect()["storeAcceptance"], "pending")
        for version, number in (("1.2", 1), ("1.2.3", 0), ("1.2.3", 2100000001)):
            with self.assertRaises(ValueError):
                inspect(version, number)
        for change in (dict(target_os="Android"), dict(build_flavor="Development"), dict(build_type="Debug"),
                       dict(sanitizers={"asan": 1}), dict(sdk_variant="playable-OFF"),
                       dict(target_triple="arm64-apple-ios17.0-simulator"), dict(source_revision="unknown")):
            self.write_manifest(**change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                inspect()

    def test_signing_failure_never_publishes_or_replaces_an_archive(self):
        output = self.root / "candidate"

        def fail(options, mobile, stage, report):
            (stage / "partial").touch()
            raise ValueError("test signing failure")

        arguments = ["mobile_distribution", "ios", "--identifier", "org.example.fixture", "--version", "1.2.3",
                     "--number", "2", "--profile", "fixture", "--channel", "development", "--output", str(output)]
        with patch("mobile_distribution.ROOT", self.root), patch("sys.argv", arguments), \
                patch("mobile_distribution.archive_ios", side_effect=fail) as sign, patch("sys.stderr"):
            with self.assertRaises(SystemExit):
                main()
            self.assertEqual(list(self.root.iterdir()), [self.root / "out"])
            output.mkdir()
            (output / "prior").touch()
            with self.assertRaises(SystemExit):
                main()
            self.assertTrue((output / "prior").exists())
            sign.assert_called_once()

    def test_profile_channels_are_disjoint(self):
        channels = ("development", "ad-hoc", "app-store")
        for channel in channels:
            grants = {"get-task-allow": channel == "development", "application-identifier": "TEAM.org.test",
                      "beta-reports-active": channel == "app-store"}
            profile = {"Platform": ["iOS"], "ExpirationDate": datetime.datetime.max, "Entitlements": grants}
            if channel != "app-store":
                profile["ProvisionedDevices"] = ["test"]
            self.assertEqual(validate_profile(profile, channel), grants)
            for other in set(channels) - {channel}:
                with self.assertRaises(ValueError):
                    validate_profile(profile, other)
            for changes in ({"ExpirationDate": datetime.datetime.min}, {"ProvisionsAllDevices": True},
                            {"Platform": ["OSX"]}, {"Entitlements": {}}):
                with self.assertRaises(ValueError):
                    validate_profile(profile | changes, channel)

    def test_debug_and_unsigned_apks_cannot_qualify(self):
        fingerprint = "Signer #1 certificate SHA-256 digest: " + "a" * 64
        for output in ("", "CN=Android Debug\n" + fingerprint, fingerprint + "\n" + fingerprint):
            with patch("mobile_distribution.run", return_value=output), self.assertRaises(ValueError):
                apk_identity(self.root / "missing.apk", self.root)


class UpgradeTests(unittest.TestCase):
    def setUp(self):
        self.original = dict(applicationId=FIXTURE, build=1, signerSha256="first", version="1.0.0", apkSha256="abc")
        self.update = self.original | dict(build=2, version="1.0.1")
        self.rejected = self.update | dict(signerSha256="second")

    def test_only_the_wrong_signer_differs(self):
        check_sequence(self.original, self.rejected, self.update)
        for changes in (dict(build=1), dict(build=3), dict(version="1.0.2"), dict(applicationId="org.other"),
                        dict(signerSha256="first")):
            with self.assertRaises(ValueError):
                check_sequence(self.original, self.rejected | changes, self.update)
        with self.assertRaises(ValueError):
            check_sequence(self.original, self.rejected, self.update | dict(signerSha256="third"))

    def test_existing_data_wrong_version_and_wrong_digest_stop_the_run(self):
        row = f"package:{FIXTURE} versionCode:1\n"
        with patch("mobile_upgrade.run", return_value=row), self.assertRaisesRegex(ValueError, "Preserve"):
            installed([], None)
        with patch("mobile_upgrade.run", return_value=row), self.assertRaisesRegex(ValueError, "version"):
            installed([], self.update)
        with patch("mobile_upgrade.run", side_effect=[row, "package:/data/app/test/base.apk", "def  base.apk"]), \
                self.assertRaisesRegex(ValueError, "bytes"):
            installed([], self.original)

    def test_unrelated_failure_does_not_count_as_rejection_or_uninstall(self):
        with tempfile.TemporaryDirectory() as directory:
            apk = Path(directory) / "fixture.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.writestr("classes.dex", b"test")
            failed = subprocess.CompletedProcess([], 1, "", "INSTALL_FAILED_INSUFFICIENT_STORAGE")
            with patch("mobile_upgrade.apk_identity", side_effect=[self.original, self.rejected, self.update]), \
                    patch("mobile_upgrade.installed"), patch("mobile_upgrade.launch", return_value=5), \
                    patch("mobile_upgrade.run", return_value="") as adb, \
                    patch("mobile_upgrade.subprocess.run", return_value=failed), \
                    self.assertRaisesRegex(ValueError, "signer rejection"):
                rehearse("test", [apk] * 3, Path(directory) / "build-tools/version")
            self.assertFalse(any("uninstall" in call.args for call in adb.call_args_list))


if __name__ == "__main__":
    unittest.main()
