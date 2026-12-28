"""Upgrade, rollback and cache contracts of the pinned browser SDK manager."""
import hashlib
import json
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/python"))
import web_sdk

OLD = {"4.0.23": "old-revision"}
NEW = {**OLD, "7.0.5": "new-revision"}


class WebSdkTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.sdk = self.root / "tools/emsdk"
        self.lock = self.pack("7.0.5", "new-revision", NEW)

    def write_manager(self, directory, releases):
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "emsdk").write_text("manager for " + max(releases))
        (directory / web_sdk.RELEASES).write_text(json.dumps({"aliases": {}, "releases": releases}))

    def pack(self, version, revision, releases):
        source = self.root / "source" / ("emsdk-" + version)
        self.write_manager(source, releases)
        archive = self.root / (version + ".tar.gz")
        with tarfile.open(archive, "w:gz") as output:
            output.add(source, arcname=source.name)
        return {"emscripten": version, "sdk_revision": revision, "emsdk_archive": archive.as_uri(),
                "emsdk_archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest()}

    def ensure(self, lock=None):
        web_sdk.ensure_manager(self.sdk, lock or self.lock, self.root / "tools/emsdk.tar.gz", sleep=lambda _: None)

    def test_missing_manager_is_extracted(self):
        self.ensure()
        self.assertTrue(web_sdk.knows_release(self.sdk, self.lock))

    def test_manager_of_an_older_pin_is_replaced_and_keeps_installed_tools(self):
        self.write_manager(self.sdk, OLD)
        (self.sdk / "upstream").mkdir()
        (self.sdk / "upstream/tool").write_text("installed")
        self.ensure()
        self.assertEqual((self.sdk / "emsdk").read_text(), "manager for 7.0.5")
        self.assertEqual((self.sdk / "upstream/tool").read_text(), "installed")
        self.assertEqual([path.name for path in self.sdk.parent.glob("emsdk-*")], [])

    def test_rollback_keeps_the_newer_manager_without_a_download(self):
        self.write_manager(self.sdk, NEW)
        self.ensure({"emscripten": "4.0.23", "sdk_revision": "old-revision",
                     "emsdk_archive": "file:///missing", "emsdk_archive_sha256": "0"})
        self.assertEqual((self.sdk / "emsdk").read_text(), "manager for 7.0.5")

    def test_unverified_archive_leaves_the_old_manager(self):
        self.write_manager(self.sdk, OLD)
        with self.assertRaises(RuntimeError):
            self.ensure({**self.lock, "emsdk_archive_sha256": "0" * 64})
        self.assertEqual((self.sdk / "emsdk").read_text(), "manager for 4.0.23")

    def test_archive_without_the_pinned_revision_is_refused(self):
        self.write_manager(self.sdk, OLD)
        with self.assertRaisesRegex(RuntimeError, "does not list Emscripten 7.0.5"):
            self.ensure({**self.lock, "sdk_revision": "another-revision"})
        self.assertEqual((self.sdk / "emsdk").read_text(), "manager for 4.0.23")

    def test_directory_without_a_manager_is_preserved(self):
        self.sdk.mkdir(parents=True)
        (self.sdk / "notes").write_text("mine")
        with self.assertRaisesRegex(RuntimeError, "Incomplete SDK directory"):
            self.ensure()
        self.assertEqual((self.sdk / "notes").read_text(), "mine")

    def test_install_refreshes_the_manager_before_running_it(self):
        self.write_manager(self.sdk, OLD)
        commands = []
        web_sdk.install(self.sdk, self.lock, self.root / "tools/emsdk.tar.gz",
                        run=lambda command: commands.append((command[1:], (self.sdk / "emsdk").read_text())))
        self.assertEqual(commands, [(["install", "7.0.5"], "manager for 7.0.5"),
                                    (["activate", "7.0.5"], "manager for 7.0.5")])

    def test_cache_of_another_sdk_is_configured_afresh(self):
        build = self.root / "build"
        build.mkdir()
        self.assertEqual(web_sdk.get_configure_arguments(build, self.lock), [])
        (build / "CMakeCache.txt").write_text("")
        self.assertEqual(web_sdk.get_configure_arguments(build, self.lock), ["--fresh"])
        web_sdk.record_configured_sdk(build, self.lock)
        self.assertEqual(web_sdk.get_configure_arguments(build, self.lock), [])
        self.assertEqual(web_sdk.get_configure_arguments(build, {**self.lock, "sdk_revision": "old-revision"}), ["--fresh"])


if __name__ == "__main__":
    unittest.main()
