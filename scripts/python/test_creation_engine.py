"""Creation engine precedence, freshness and cancellation boundaries."""
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from ludus_tools import creation_engine as engines
from ludus_tools.creation_engine import select_creation_sdk, prepare_creation_sdk
from ludus_tools.errors import ToolingError
from ludus_tools.sdkstore import ORIGIN_TOOLING, SdkStore, origin_of, tree_digest
from test_ludus_tools import _isolate_sdk_store, _manifest_json, _write_sdk_prefix


class CreationEngineTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        self.store = _isolate_sdk_store(self)
        (self.root / "CMakeLists.txt").write_text("project(Ludus VERSION 0.1.0 LANGUAGES CXX)\n")
        self.prefix = self.root / "out/install/linux-clang-development"
        self.calls = []
        profile = patch("ludus_tools.creation_engine.PROFILE", "linux-clang-development")
        profile.start()
        self.addCleanup(profile.stop)
        revision = patch("ludus_tools.creation_engine.source_revision", return_value="current")
        revision.start()
        self.addCleanup(revision.stop)

    def select(self, **kwargs):
        return select_creation_sdk(self.root, environ={}, **kwargs)

    def assert_published(self, selected, source):
        """``selected`` is a tooling-published store entry with ``source``'s exact contents."""
        self.assertEqual(selected.parent, self.store / "sdks")
        self.assertEqual(tree_digest(selected), tree_digest(source))
        self.assertEqual(origin_of(selected)["kind"], ORIGIN_TOOLING)
        self.assertEqual(origin_of(selected)["checkout"], str(self.root))

    def prepare(self, prefix):
        self.calls.append(prefix)
        _write_sdk_prefix(prefix, _manifest_json(source_revision=engines.source_revision(self.root)))

    def test_editor_install_is_reused_only_at_current_source_revision(self):
        _write_sdk_prefix(self.prefix, _manifest_json(source_revision="current"))
        with patch("ludus_tools.creation_engine.source_revision", return_value="current"):
            current = self.select(prepare=self.prepare)
            self.assert_published(current, self.prefix)
            self.assertEqual(self.calls, [])
        with patch("ludus_tools.creation_engine.source_revision", return_value="next"):
            following = self.select(prepare=self.prepare)
            self.assert_published(following, self.prefix)
            self.assertEqual(self.calls, [self.prefix])
        # A newer revision is a new entry; the entry earlier projects selected is unchanged.
        self.assertNotEqual(current, following)
        self.assertIn("current", (current / "share/Ludus/LudusSdkManifest.json").read_text())

    def test_missing_or_invalid_editor_install_is_prepared(self):
        import shutil
        for manifest in (None, _manifest_json(build_flavor="Release")):
            shutil.rmtree(self.store, ignore_errors=True)  # No engine published at this revision yet.
            if manifest:
                _write_sdk_prefix(self.prefix, manifest)
            self.assert_published(self.select(prepare=self.prepare), self.prefix)
        self.assertEqual(self.calls, [self.prefix, self.prefix])

    def test_explicit_selection_precedes_environment_and_does_not_prepare(self):
        custom = _write_sdk_prefix(self.root / "custom", _manifest_json())
        self.assertEqual(select_creation_sdk(self.root, explicit=custom, prepare=self.prepare,
                                            environ={"LUDUS_SDK_PREFIX": "/missing"}), custom)
        self.assertEqual(select_creation_sdk(self.root, prepare=self.prepare,
                                            environ={"LUDUS_SDK_PREFIX": str(custom)}), custom)
        self.assertEqual(self.calls, [])

    def test_invalid_overrides_never_fall_back_or_create_files(self):
        for value in ("relative", str(self.root / "missing")):
            with self.assertRaises(ToolingError):
                select_creation_sdk(self.root, prepare=self.prepare,
                                    environ={"LUDUS_SDK_PREFIX": value})
        self.assertEqual(self.calls, [])
        self.assertFalse(self.prefix.exists())

    def test_preparation_cannot_publish_a_different_engine_identity(self):
        def wrong(prefix):
            _write_sdk_prefix(prefix, _manifest_json(version="0.0.1"))
        with self.assertRaisesRegex(ToolingError, "does not match"):
            self.select(prepare=wrong)

    def test_discovery_without_preparation_is_read_only(self):
        with self.assertRaises(ToolingError):
            self.select()
        self.assertEqual(list(self.root.iterdir()), [self.root / "CMakeLists.txt"])

    def test_preparation_preserves_legacy_sdk_and_reuses_separate_install(self):
        legacy = _manifest_json(sdk_variant="assert-v1", source_revision="old")
        _write_sdk_prefix(self.prefix, legacy)
        manifest = self.prefix / "share/Ludus/LudusSdkManifest.json"
        original = manifest.read_bytes()
        current = _manifest_json(source_revision="current")

        def runner(argv, **kwargs):
            self.calls.append(argv)
            if Path(argv[0]).name == "build":
                generated = self.root / "out/build" / engines.PROFILE / "cmake/LudusSdkManifest.json"
                generated.parent.mkdir(parents=True)
                generated.write_text(json.dumps(current))
            if "--install" in argv:
                destination = Path(argv[argv.index("--prefix") + 1])
                self.assertNotEqual(destination, self.prefix)
                _write_sdk_prefix(destination, current)

        selected = self.select(prepare=lambda prefix: prepare_creation_sdk(self.root, prefix, runner=runner))
        self.assert_published(selected, engines.prepared_sdk_prefix(self.root))
        self.assertEqual(manifest.read_bytes(), original)
        self.assertEqual(len(self.calls), 4)
        self.calls.clear()
        self.assertEqual(self.select(prepare=self.prepare), selected)
        self.assertEqual(self.calls, [])

    def test_macos_release_engine_is_prepared_with_the_world_player(self):
        profile = "macos-clang-release"
        has_player = False

        def manifest():
            return _manifest_json(source_revision="current", target_triple="arm64-apple-darwin", build_flavor="Release",
                                  cxx_runtime_abi="libc++", distro_baseline="macos-14.0",
                                  features=["rhi", "PlayableWorldRaster"] if has_player else ["rhi"])

        def runner(argv, **kwargs):
            nonlocal has_player
            self.calls.append(argv)
            if "--preset" in argv:
                has_player = "-DLUDUS_BUILD_SHADER_WORKER=ON" in argv
                self.assertIn(f"-DLUDUS_SLANG_COMPILER={self.root / 'out/shader-tools/slang/bin/slangc'}", argv)
            if Path(argv[0]).name == "build":
                generated = self.root / "out/build" / profile / "cmake/LudusSdkManifest.json"
                generated.parent.mkdir(parents=True, exist_ok=True)
                generated.write_text(json.dumps(manifest()))
            if "--install" in argv:
                _write_sdk_prefix(Path(argv[argv.index("--prefix") + 1]), manifest())

        machine = patch("ludus_tools.native.platform.machine", return_value="arm64")
        machine.start()
        self.addCleanup(machine.stop)
        # An engine prepared at this revision before the player was included, installed and published.
        old = _write_sdk_prefix(self.root / "out/install" / profile, manifest())
        engines.publish_tooling_sdk(self.root, old)
        selected = self.select(profile=profile, prepare=lambda prefix: prepare_creation_sdk(
            self.root, prefix, runner=runner, profile=profile))
        self.assertIn("PlayableWorldRaster", engines.validate_creation_sdk(selected, profile).features)
        names = [Path(argv[1]).name if Path(argv[0]).name.startswith("python") else Path(argv[0]).name for argv in self.calls]
        self.assertLess(names.index("shader-probe"), names.index("cmake"))
        self.assertLess(names.index("cmake"), names.index("build"))
        # The prepared engine is current, so the next project reuses it.
        self.calls.clear()
        self.assertEqual(self.select(profile=profile, prepare=self.prepare), selected)
        self.assertEqual(self.calls, [])

    def test_other_engines_are_not_configured_for_the_world_player(self):
        for profile in ("macos-clang-development", "linux-clang-release"):
            commands = []
            def runner(argv, **kwargs):
                commands.append(argv)
                if Path(argv[0]).name == "build":
                    raise ToolingError("Cancelled", "cancelled")
            with self.subTest(profile), self.assertRaisesRegex(ToolingError, "cancelled"):
                prepare_creation_sdk(self.root, self.prefix, runner=runner, profile=profile)
            self.assertFalse(any("-DLUDUS_BUILD_SHADER_WORKER=ON" in argv for argv in commands))

    def test_identical_engine_reuses_one_store_entry(self):
        _write_sdk_prefix(self.prefix, _manifest_json(source_revision="current"))
        first = self.select(prepare=self.prepare)
        self.assertEqual(self.select(prepare=self.prepare), first)
        self.assertEqual(len(list((self.store / "sdks").iterdir())), 1)

    def test_project_engine_survives_removal_of_the_checkout_install(self):
        _write_sdk_prefix(self.prefix, _manifest_json(source_revision="current"))
        selected = self.select(prepare=self.prepare)
        import shutil
        shutil.rmtree(self.root / "out")
        # The published entry still validates, and the same revision is reused without rebuilding.
        engines.validate_creation_sdk(selected)
        self.assertEqual(self.select(prepare=self.prepare), selected)
        self.assertEqual(self.calls, [])

    def test_explicit_checkout_install_is_not_published(self):
        _write_sdk_prefix(self.prefix, _manifest_json(source_revision="current"))
        self.assertEqual(self.select(explicit=self.prefix, prepare=self.prepare), self.prefix)
        self.assertFalse((self.store / "sdks").exists())

    def test_release_and_selected_entries_are_not_reused_as_this_editors_engine(self):
        _write_sdk_prefix(self.root / "copy", _manifest_json(source_revision="current"))
        (self.root / "copy/lib/libextra.a").write_bytes(b"other")
        SdkStore().publish_prefix(self.root / "copy")
        selected = self.select(prepare=self.prepare)
        self.assertEqual(self.calls, [self.prefix])
        self.assertEqual(origin_of(selected)["kind"], ORIGIN_TOOLING)

    def test_cancel_after_build_prevents_install(self):
        def runner(argv, **kwargs):
            self.calls.append(argv)
        def cancel():
            if len(self.calls) == 2:
                raise ToolingError("Cancelled", "cancelled")
        with self.assertRaisesRegex(ToolingError, "cancelled"):
            prepare_creation_sdk(self.root, self.prefix, runner=runner, cancel_check=cancel)
        self.assertEqual(len(self.calls), 2)
        self.assertFalse(self.prefix.exists())

    def test_preparation_preserves_cli_sdkroot_and_copies_editor_environment(self):
        for supplied in (None, {"SDKROOT": "/prepared/sdk", "PATH": "/managed/tools"}):
            environments = []
            def runner(argv, *, cwd, env):
                environments.append(env.copy())
            def cancel():
                if len(environments) == 2:
                    raise ToolingError("Cancelled", "cancelled")
            original = dict(supplied) if supplied is not None else None
            with patch.dict(os.environ, {"SDKROOT": "/explicit/cli/sdk"}), \
                 self.assertRaisesRegex(ToolingError, "cancelled"):
                prepare_creation_sdk(self.root, self.prefix, runner=runner,
                                     cancel_check=cancel, environ=supplied)
            self.assertEqual(len(environments), 2)
            for env in environments:
                self.assertEqual(env["SDKROOT"], "/explicit/cli/sdk" if supplied is None else "/prepared/sdk")
                self.assertEqual(env["CI"], "true")
            self.assertEqual(supplied, original)

    def test_cancelled_preparation_stops_before_next_command(self):
        def runner(argv, **kwargs):
            self.calls.append(argv)
        def cancel():
            if self.calls:
                raise ToolingError("Cancelled", "cancelled")
        with self.assertRaisesRegex(ToolingError, "cancelled"):
            prepare_creation_sdk(self.root, self.prefix, runner=runner, cancel_check=cancel)
        self.assertEqual(len(self.calls), 1)
        self.assertIn("--no-system-install", self.calls[0])
        self.assertFalse(self.prefix.exists())


if __name__ == "__main__":
    unittest.main()
