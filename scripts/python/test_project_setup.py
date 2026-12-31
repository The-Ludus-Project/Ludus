"""Setup regressions use real CMake preset discovery, fake build execution."""
import argparse
import contextlib
import hashlib
import io
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import ANY, Mock, patch

import editor_tool
from ludus_tools import cli, lockfile
from ludus_tools.create import create_project
from ludus_tools.errors import BOOTSTRAP_STALE, MISSING_TOOLS, ToolingError
from ludus_tools import project_setup as setup
from ludus_tools.lockfile import parse_local_settings_file
from ludus_tools.sdkstore import ORIGIN_TOOLING, SdkStore
from ludus_tools.toolchain import PINNED_LLVM_MAJOR, pinned_llvm_tool
from test_ludus_tools import _add_cmake_package, _isolate_sdk_store, _make_sdk_tar, _manifest_json, _write_sdk_prefix


def write_translator(root: Path, sdk: Path, *, binary: Path | None = None) -> Path:
    """Independent verified-tool fixture; never invokes a downloaded executable."""
    binary = binary or root / "out/shader-tools/spirv-cross/bin/spirv-cross"
    binary.parent.mkdir(parents=True, exist_ok=True)
    binary.write_text("#!/bin/sh\nexit 0\n")
    binary.chmod(0o755)
    pin = Path(__file__).resolve().parents[2] / "config/spirv_cross_toolchain.json"
    destination = sdk / "lib/cmake/Ludus/shaders/spirv_cross_toolchain.json"
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(pin.read_bytes())
    record = json.loads(pin.read_text())["spirv_cross"]
    built = {key: record[key] for key in ("tag", "commit", "source_sha256")}
    built["binary_sha256"] = hashlib.sha256(binary.read_bytes()).hexdigest()
    Path(str(binary) + ".build.json").write_text(json.dumps(built))
    return binary


class EditorSampleTests(unittest.TestCase):
    def test_open_sample_projects_have_selectable_desktop_presets(self):
        from ludus_tools.native import default_profile

        root = Path(__file__).resolve().parents[2]
        cmake = os.environ.get("LUDUS_TEST_CMAKE", shutil.which("cmake"))
        profiles = {f"{system}-clang-{flavor}" for system in ("linux", "macos")
                    for flavor in ("debug", "development", "release")}
        for name in ("cornell-box", "live-edit-game", "scripted-game", "editor-sdk-project"):
            with self.subTest(sample=name), tempfile.TemporaryDirectory() as temp:
                source = Path(temp) / name
                shutil.copytree(root / "examples" / name, source,
                                ignore=shutil.ignore_patterns("out", ".ludus", "CMakeUserPresets.json"))
                paths, descriptor, _ = setup.supported_project(source)
                lockfile.validate_descriptor_lock_agreement(descriptor.engine.version,
                                                           lockfile.parse_lock_file(paths.lock_path))
                presets = setup.read_object(source / "CMakePresets.json")
                for key in ("configurePresets", "buildPresets", "testPresets"):
                    self.assertLessEqual(profiles, {item["name"] for item in presets[key] if not item.get("hidden")})
                if sys.platform in ("linux", "darwin"):
                    native = default_profile().rsplit("-", 1)[0]
                    records = {profile: {} for profile in profiles if profile.startswith(native)}
                    configured = {"cmake": cmake}
                    local, _ = setup.prepare_local_presets(source, configured, records, "RelWithDebInfo", keep_web=False)
                    setup.write_object(source / "CMakeUserPresets.json", local)
                    setup._list(source, configured, records, setup.run_command, os.environ.copy())


class ProjectSetupTests(unittest.TestCase):
    profile = "linux-clang-development"

    def manifest(self):
        from ludus_tools.identity import _detect_compiler
        return _manifest_json(compiler_version=_detect_compiler(str(self.tools / "out/host-tools/bin/clang++"))[1])

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.tools = self.root / "tools"
        cmake = os.environ.get("LUDUS_TEST_CMAKE", shutil.which("cmake"))
        for name in ("cmake", "ctest", "ninja"):
            path = self.tools / "out/host-tools/venv/bin" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.symlink_to(cmake if name == "cmake" else shutil.which(name) or cmake)
        path = self.tools / "out/host-tools/bin/clang++"
        path.parent.mkdir(parents=True)
        path.symlink_to(shutil.which(pinned_llvm_tool("clang++")) or shutil.which("clang++"))
        self.sdk = _write_sdk_prefix(self.root / "sdk", self.manifest())
        self.project = self.root / "Game"
        create_project(self.project, name="Game", template_id="minimal", engine_version="", local_sdk_prefix=self.sdk, preset=self.profile)
        self.calls = []

    def runner(self, argv, *, cwd, env):
        self.calls.append(list(argv))
        if "--version" in argv or any(arg.startswith("--list-presets=") for arg in argv):
            result = subprocess.run(argv, cwd=cwd, env=env, capture_output=True, text=True)
            if result.returncode:
                raise ToolingError("InvalidProject", result.stderr)
            return result.stdout
        return ""

    def repair(self):
        return setup.repair_project(self.project, tooling_root=self.tools, sdk=self.sdk, runner=self.runner)

    def snapshot(self):
        return {str(p.relative_to(self.project)): p.read_bytes() for p in self.project.rglob("*") if p.is_file()}

    def test_automatic_repair_reuses_selection_without_preparing(self):
        prepared = []
        selected = setup.select_repair_sdk(self.project, tooling_root=self.tools,
                                          prepare=lambda p: prepared.append(p))
        self.assertEqual(selected, self.sdk)
        self.assertEqual(prepared, [])

    def test_automatic_repair_prepares_only_unresolved_projects(self):
        with patch.object(setup, "resolve_project", side_effect=ToolingError("UnresolvedLock", "new project")), \
             patch("ludus_tools.creation_engine.select_creation_sdk", return_value=self.sdk) as select:
            callback = lambda p: p
            self.assertEqual(setup.select_repair_sdk(self.project, tooling_root=self.tools, prepare=callback), self.sdk)
            select.assert_called_once_with(self.tools, profile=self.profile, prepare=callback, store=ANY,
                                           required_version="0.1.0")
        for code in ("SdkNotFound", "SdkCorrupt", "SdkIncompatible", "LockMismatch"):
            with patch.object(setup, "resolve_project", side_effect=ToolingError(code, "selected engine failed")), \
                 patch("ludus_tools.creation_engine.select_creation_sdk") as select:
                with self.assertRaises(ToolingError):
                    setup.select_repair_sdk(self.project, tooling_root=self.tools)
                select.assert_not_called()

    def test_missing_base_preset_names_the_file_and_repair(self):
        (self.project / "CMakePresets.json").write_text('{"version":6}')
        with self.assertRaises(ToolingError) as failure:
            self.repair()
        for detail in (self.profile, "CMakePresets.json", "configurePresets", "Ninja", "RelWithDebInfo", "Repair Project Setup"):
            self.assertIn(detail, failure.exception.message)
        self.assertFalse((self.project / "CMakeUserPresets.json").exists())

    def test_repair_builds_and_tests_a_migrated_project(self):
        from ludus_tools.create import migrate_v1_to_v2

        _isolate_sdk_store(self)
        _add_cmake_package(self.sdk)
        path = self.project / "ludus.project.json"
        legacy = json.loads(path.read_text())
        del legacy["engine"], legacy["template"]
        legacy["version"] = 1
        # Version 1 only admitted Linux profiles, even for projects opened on a Mac.
        legacy["preset"] = "linux-clang-development"
        path.write_text(json.dumps(legacy))
        (self.project / "ludus.lock.json").unlink()
        migrate_v1_to_v2(self.project, engine_version="0.1.0", preset=self.profile)
        self.assertEqual(self.profile, json.loads(path.read_text())["preset"])

        # Only the native Linux fixture has a real compiler and SDK headers for the target.
        is_native_linux = sys.platform.startswith("linux") and self.profile.startswith("linux-")
        runner = setup.run_command if is_native_linux else self.runner
        for _ in range(2):
            setup.repair_project(self.project, tooling_root=self.tools, sdk=self.sdk, runner=runner)
            setup.check_project(self.project, tooling_root=self.tools, runner=runner)
        if is_native_linux:
            self.assertTrue((self.project / "out/build" / self.profile / legacy["target"]).is_file())
        else:
            self.assertTrue(any("--build" in command for command in self.calls))
            self.assertTrue(any(Path(command[0]).name == "ctest" for command in self.calls))

    def test_fresh_clone_missing_local_setup_and_open_are_read_only(self):
        before = self.snapshot()
        with self.assertRaisesRegex(ToolingError, "setup is missing") as missing:
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        # Repair prepares a missing setup, so the Editor must offer it rather than the settings file.
        self.assertEqual(MISSING_TOOLS, missing.exception.code)
        self.assertEqual(before, self.snapshot())
        self.assertEqual([], self.calls)
        self.repair()
        before = self.snapshot()
        self.calls.clear()
        setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        self.assertEqual(before, self.snapshot())
        self.assertEqual(6, len(self.calls))
        self.assertTrue(all("--list-presets=" in a[-1] or a[-1] == "--version" for a in self.calls))

    def test_checked_identity_is_visible_and_read_only(self):
        self.repair()
        before = self.snapshot()
        self.calls.clear()
        result = setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        self.assertIn("Selected engine: Ludus " + self.manifest()["version"], result)
        self.assertIn(self.manifest()["source_revision"], result)
        self.assertIn("Installation: " + str(self.sdk.resolve()), result)
        self.assertIn("(local override)", result)
        self.assertEqual(before, self.snapshot())
        self.assertTrue(all("--list-presets=" in a[-1] or a[-1] == "--version" for a in self.calls))

    def test_repeated_repair_preserves_custom_presets_and_editor_settings(self):
        custom = {"name": "my-build", "configurePreset": self.profile}
        setup.write_object(self.project / "CMakeUserPresets.json", {"version": 6, "buildPresets": [custom]})
        setup.write_object(self.project / ".vscode/settings.json", {"editor.tabSize": 8})
        self.repair()
        before = self.snapshot()
        self.repair()
        self.assertEqual(before, self.snapshot())
        self.assertIn(custom, setup.read_object(self.project / "CMakeUserPresets.json")["buildPresets"])
        settings = setup.read_object(self.project / ".vscode/settings.json")
        self.assertEqual(8, settings["editor.tabSize"])
        self.assertEqual("ms-vscode.cmake-tools", settings["C_Cpp.default.configurationProvider"])
        # A user's own IntelliSense provider survives repair.
        setup.write_object(self.project / ".vscode/settings.json",
                           dict(settings, **{"C_Cpp.default.configurationProvider": "llvm-vs-code-extensions.clangd"}))
        self.repair()
        self.assertEqual("llvm-vs-code-extensions.clangd",
                         setup.read_object(self.project / ".vscode/settings.json")["C_Cpp.default.configurationProvider"])
        self.assertTrue(any("--fresh" in a for a in self.calls))
        self.assertTrue(any(Path(a[0]).name == "ctest" for a in self.calls))

    def test_repair_ignores_runtime_files_and_keeps_project_rules(self):
        runtime = ["/.ludus-trash/", "/assets/.scene-writer.lock", ".DS_Store"]
        created = (self.project / ".gitignore").read_text()
        self.assertTrue(set(runtime) <= set(created.splitlines()))
        self.repair()
        self.assertEqual(created, (self.project / ".gitignore").read_text())
        # Projects created before these rules gain them once, after custom rules.
        ignore = self.project / ".gitignore"
        ignore.write_text("/out/\n/CMakeUserPresets.json\n/.ludus/\n/custom/\n")
        self.repair()
        self.assertEqual(ignore.read_text(), "/out/\n/CMakeUserPresets.json\n/.ludus/\n/custom/\n"
                         "\n/.ludus-trash/\n\n/assets/.scene-writer.lock\n\n.DS_Store\n")
        before = ignore.read_bytes()
        self.repair()
        self.assertEqual(ignore.read_bytes(), before)

    def test_repair_preserves_custom_ignore_bytes_and_ignores_only_root_removals(self):
        ignore = self.project / ".gitignore"
        custom = b"# local rules\r\n/other/\r\n!/other/keep"
        ignore.write_bytes(custom)
        self.repair()
        repaired = ignore.read_bytes()
        self.assertTrue(repaired.startswith(custom + b"\r\n"))
        self.assertEqual(repaired.splitlines().count(b"/.ludus-trash/"), 1)
        self.repair()
        self.assertEqual(ignore.read_bytes(), repaired)

    def test_setup_leaves_the_ignore_files_of_checked_in_examples_unchanged(self):
        # Development CI sets up the Cornell box example and rejects any edit of its tracked files.
        examples = Path(__file__).resolve().parents[2] / "examples"
        checked = 0
        for ignore in sorted(examples.glob("*/.gitignore")):
            lines = ignore.read_bytes().splitlines()
            if b"/.ludus/" in lines:
                checked += 1
                self.assertEqual([rule for rule in setup.IGNORE_RULES if rule not in lines], [], ignore)
        self.assertGreater(checked, 0)

    def test_a_refreshed_engine_install_does_not_make_the_recorded_setup_stale(self):
        # ./init.sh rebuilds this editor's engine whenever the checkout moved; its install keeps its path and
        # identity but its libraries and revision change. That must not report "inputs changed; run repair".
        self.repair()
        library = self.sdk / "lib" / "libludus_foundation_base.a"
        library.write_bytes(b"\x00ar rebuilt from a newer checkout")
        manifest_path = self.sdk / "share" / "Ludus" / "LudusSdkManifest.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["source_revision"] = "0123456789abcdef0123456789abcdef01234567"
        manifest_path.write_text(json.dumps(manifest, indent=2))
        setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)

    def test_moved_sdk_tools_and_changed_cache_require_repair(self):
        self.repair()
        moved = self.root / "new-sdk"
        self.sdk.rename(moved)
        before = self.snapshot()
        with self.assertRaises(ToolingError):
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        self.assertEqual(before, self.snapshot())
        self.sdk = moved
        self.repair()
        moved_tools = self.root / "new-tools"
        self.tools.rename(moved_tools)
        self.tools = moved_tools
        with self.assertRaisesRegex(ToolingError, "inputs changed") as changed:
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        # Stale setup is repairable: it must not read as an unreadable project settings file.
        self.assertEqual(BOOTSTRAP_STALE, changed.exception.code)
        self.repair()
        cache = self.project / "out/build" / self.profile / "CMakeCache.txt"
        cache.parent.mkdir(parents=True, exist_ok=True)
        cache.write_text("CMAKE_PREFIX_PATH:STRING=/gone/sdk\n")
        with self.assertRaisesRegex(ToolingError, "Stale CMake cache") as stale_cache:
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        self.assertEqual(BOOTSTRAP_STALE, stale_cache.exception.code)

    def test_hidden_condition_and_missing_test_are_checked_by_cmake(self):
        self.repair()
        path = self.project / "CMakeUserPresets.json"
        local = setup.read_object(path)
        local["testPresets"] = []
        setup.write_object(path, local)
        with self.assertRaisesRegex(ToolingError, "selectable test"):
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        self.repair()
        local = setup.read_object(path)
        local["configurePresets"][0]["condition"] = False
        setup.write_object(path, local)
        with self.assertRaisesRegex(ToolingError, "selectable configure"):
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)

    def test_play_builds_select_the_repaired_owned_presets_and_cmake(self):
        from ludus_tools.cmake_setup import validate_project_presets
        self.repair()
        chosen = setup.cmake_for(self.project, self.profile, "/missing/system-cmake")
        self.assertEqual(str(self.tools / "out/host-tools/venv/bin/cmake"), chosen)
        validate_project_presets(chosen, self.project, setup.environment(self.tools), self.profile)
        local = setup.read_object(self.project / "CMakeUserPresets.json")
        local["buildPresets"] = []
        setup.write_object(self.project / "CMakeUserPresets.json", local)
        with self.assertRaisesRegex(ValueError, "selectable build preset.*ludus-local-"):
            validate_project_presets(chosen, self.project, setup.environment(self.tools), self.profile)

    def prepare_web_sdk(self):
        web = _write_sdk_prefix(self.root / "web-sdk", _manifest_json(target_triple="wasm32-unknown-emscripten"))
        toolchain = self.tools / "out/host-tools/emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"
        toolchain.parent.mkdir(parents=True)
        toolchain.write_text("# prepared toolchain\n")
        write_translator(self.tools, self.sdk)
        path = self.project / "CMakePresets.json"
        base = setup.read_object(path)
        base["configurePresets"].extend([
            {"name": name + "-base", "hidden": True, "generator": "Ninja"}
            for name in ("web-emscripten-development", "web-emscripten-release")])
        setup.write_object(path, base)
        return web

    def test_web_profiles_use_the_sdk_target_and_real_selectable_presets(self):
        web = self.prepare_web_sdk()
        setup.repair_project(self.project, tooling_root=self.tools, sdk=self.sdk, web_sdk=web, runner=self.runner)
        self.assertTrue(any("ludus-local-web-emscripten-release" in a and "--build" in a for a in self.calls))
        self.assertFalse(any("ludus-local-web-emscripten-release" in a and Path(a[0]).name == "ctest" for a in self.calls))

    def test_stale_tool_version_is_reported_before_modifying_settings(self):
        path = self.tools / "out/host-tools/bin/clang++"
        path.unlink()
        path.write_text("#!/bin/sh\necho clang version 17.0.0\n")
        path.chmod(0o755)
        before = self.snapshot()
        with self.assertRaisesRegex(ToolingError, f"pinned version {PINNED_LLVM_MAJOR}"):
            self.repair()
        self.assertEqual(before, self.snapshot())

    def test_desktop_only_repair_clears_missing_saved_web_sdk_and_preserves_custom_presets(self):
        self.repair()
        saved = setup.read_object(self.project / ".ludus/setup.json")
        saved["web_sdk"] = str(self.root / "missing-browser-sdk")
        setup.write_object(self.project / ".ludus/setup.json", saved)
        path = self.project / "CMakeUserPresets.json"
        local = setup.read_object(path)
        web_profile = "web-emscripten-development"
        for key in ("configurePresets", "buildPresets"):
            local[key].append({"name": "ludus-local-" + web_profile, "vendor": {setup.OWNER: web_profile}})
        custom = {"name": "custom", "configurePreset": self.profile}
        local["buildPresets"].append(custom)
        setup.write_object(path, local)
        with self.assertRaises(ToolingError):
            setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)
        self.calls.clear()
        # The saved native override suffices: desktop-only repair needs no paths.
        setup.repair_project(self.project, tooling_root=self.tools, disable_web=True, runner=self.runner)
        self.assertEqual("", setup.read_object(self.project / ".ludus/setup.json")["web_sdk"])
        local = setup.read_object(path)
        self.assertIn(custom, local["buildPresets"])
        self.assertFalse(any("web-emscripten" in p["name"] for key in ("configurePresets", "buildPresets") for p in local[key]))
        self.assertTrue(any("--fresh" in argv for argv in self.calls))
        self.assertTrue(any(Path(argv[0]).name == "ctest" for argv in self.calls))
        self.calls.clear()
        setup.repair_project(self.project, tooling_root=self.tools, disable_web=True, runner=self.runner)
        setup.check_project(self.project, tooling_root=self.tools, runner=self.runner)

    def test_disabling_browser_and_selecting_web_sdk_is_rejected_without_writes(self):
        before = self.snapshot()
        with self.assertRaisesRegex(ToolingError, "desktop-only"):
            setup.repair_project(self.project, tooling_root=self.tools, sdk=self.sdk,
                                 web_sdk=self.sdk, disable_web=True, runner=self.runner)
        self.assertEqual(before, self.snapshot())
        self.assertEqual([], self.calls)

    def test_invalid_settings_and_custom_collision_are_preserved(self):
        path = self.project / ".vscode/settings.json"
        path.parent.mkdir(exist_ok=True)
        path.write_text("{broken")
        before = self.snapshot()
        with self.assertRaises(ToolingError):
            self.repair()
        self.assertEqual(before, self.snapshot())
        path.unlink()
        setup.write_object(self.project / "CMakeUserPresets.json", {"configurePresets": [{"name": "ludus-local-" + self.profile}]})
        before = self.snapshot()
        with self.assertRaisesRegex(ToolingError, "Custom preset"):
            self.repair()
        self.assertEqual(before, self.snapshot())

    def test_failed_and_cancelled_creation_leave_no_destination_or_stage(self):
        destination = self.root / "new"
        def fail(_):
            raise RuntimeError("configure failed")
        with self.assertRaises(RuntimeError):
            create_project(destination, name="New", template_id="minimal", engine_version="", local_sdk_prefix=self.sdk, verify_staged=fail)
        self.assertFalse(destination.exists())
        self.assertFalse(list(self.root.glob(".new.staging-*")))
        def cancel():
            raise ToolingError("Cancelled", "cancelled")
        with self.assertRaises(ToolingError):
            create_project(destination, name="New", template_id="minimal", engine_version="", local_sdk_prefix=self.sdk, cancel_check=cancel)
        self.assertFalse(destination.exists())


class StaleRevisionWarningTests(unittest.TestCase):
    def test_matching_or_unknown_revision_is_silent(self):
        root = Path(__file__).resolve().parents[2]
        head = subprocess.run(["git", "-C", str(root), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        self.assertEqual(setup.stale_revision_warning(root, head[:7], root), "")
        self.assertEqual(setup.stale_revision_warning(root, None, root), "")

    def test_different_revision_warns(self):
        root = Path(__file__).resolve().parents[2]
        text = setup.stale_revision_warning(root, "0000000", Path("/sdk"))
        self.assertIn("built from 0000000", text)


class SdkStoreSelectionTests(unittest.TestCase):
    """One SDK store per project operation (#4253), driven through the ``ludus`` CLI.

    ``LUDUS_SDK_STORE`` names store A and commands pass ``--store B``. A step that
    falls back to the default store leaves files in A or no project record in B,
    and prune then offers a selected engine for removal.
    """

    # Reuse the tooling checkout and command fixtures, not the test cases.
    manifest = ProjectSetupTests.manifest
    runner = ProjectSetupTests.runner
    profile = ProjectSetupTests.profile

    def setUp(self):
        self.default = _isolate_sdk_store(self)
        ProjectSetupTests.setUp(self)
        self.store = SdkStore(self.root / "B")
        self.engine = self.publish("engine")
        self.other = self.publish("other")

    def publish(self, name: str) -> Path:
        install = _write_sdk_prefix(self.root / name, self.manifest())
        (install / "lib/name.a").write_text(name)
        return self.store.publish_prefix(install, origin={"kind": ORIGIN_TOOLING}).prefix

    def run_cli(self, *argv, store="B", is_json=True):
        options = (["--json"] if is_json else []) + (["--store", str(self.root / store)] if store else [])
        output, errors = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors), \
                patch("ludus_tools.project_setup.run_command", self.runner), \
                patch.object(setup.repair_project, "__kwdefaults__",
                             dict(setup.repair_project.__kwdefaults__, runner=self.runner)), \
                patch.object(setup.check_project, "__kwdefaults__",
                             dict(setup.check_project.__kwdefaults__, runner=self.runner)):
            code = cli.main([*options, *map(str, argv)])
        self.output = output.getvalue()
        lines = [line for line in output.getvalue().splitlines() if line.startswith("{")]
        return code, json.loads(lines[-1]) if lines else {}, errors.getvalue()

    def create(self, name: str, *options, sdk: Path | None = None, store="B"):
        project = self.root / name
        code, result, errors = self.run_cli("project", "create", project, "--name", name, "--sdk", sdk or self.engine,
                                            "--profile", self.profile, *options, store=store)
        self.assertEqual(0, code, result)
        return project, result, errors

    def records(self, store: SdkStore | None = None) -> list[str]:
        folder = (store or self.store).root / "references"
        return sorted(json.loads(p.read_text())["project"] for p in folder.rglob("*.json"))

    def selected(self, project: Path) -> str:
        return parse_local_settings_file(project / ".ludus/local.json").overrides[0].prefix

    def removable(self, *options) -> set[str]:
        code, result, _ = self.run_cli("sdk", "prune", *options)
        self.assertEqual(0, code)
        return {item["prefix"] for item in result["prune"]["removed"]}

    def assert_default_store_untouched(self):
        self.assertFalse(self.default.exists(), "an operation with --store B wrote to the default store")

    def test_creation_records_the_published_project_in_the_explicit_store(self):
        for name, options in (("Plain", ()), ("Verified", ("--tools", self.tools))):
            with self.subTest(name=name):
                project, result, _ = self.create(name, *options)
                self.assertNotIn("warning", result)
                self.assertEqual(str(self.engine), self.selected(project))
                self.assertIn(str(project), self.records())
        # No staging path is left behind, in either store.
        self.assertEqual([str(self.root / "Plain"), str(self.root / "Verified")], self.records())
        self.assertEqual({str(self.other)}, self.removable())
        self.assert_default_store_untouched()

    def test_the_engine_is_protected_while_a_staged_project_is_verified(self):
        seen = []
        original = self.runner

        def runner(argv, *, cwd, env):
            if "--build" in argv:
                seen.append(self.store.prune().removed)
            return original(argv, cwd=cwd, env=env)

        self.runner = runner
        self.create("Game2", "--tools", self.tools)
        self.assertEqual([[str(self.other)]], [[str(entry.sdk.prefix) for entry in removed] for removed in seen])

    def test_failed_verification_leaves_no_project_and_no_record(self):
        original = self.runner

        def runner(argv, *, cwd, env):
            if "--build" in argv:
                raise setup.ToolingError("BuildFailed", "build failed")
            return original(argv, cwd=cwd, env=env)

        self.runner = runner
        project = self.root / "Broken"
        code, _, _ = self.run_cli("project", "create", project, "--name", "Broken", "--sdk", self.engine,
                                  "--profile", self.profile, "--tools", self.tools)
        self.assertNotEqual(0, code)
        self.assertFalse(project.exists())
        self.assertEqual([], self.records())
        self.assert_default_store_untouched()

    def test_two_projects_keep_the_engine_until_both_switch(self):
        first, _, _ = self.create("First", "--tools", self.tools)
        second, _, _ = self.create("Second")
        for command in ("check", "repair", "update"):
            code, result, _ = self.run_cli("project", command, first, "--tools", self.tools)
            self.assertEqual(0, code, result)
            self.assertNotIn("Warning: the SDK store", result["setup"])
        digest = next(sdk.digest for sdk in self.store.list_installed() if sdk.prefix == self.engine)
        code, result, _ = self.run_cli("sdk", "remove", "--digest", digest)
        self.assertEqual("SdkInUse", result["error"]["code"])
        self.assertNotIn(str(self.engine), self.removable())
        # One project moves with repair, the other with the engine command.
        code, result, _ = self.run_cli("project", "repair", first, "--tools", self.tools, "--sdk", self.other)
        self.assertEqual(0, code, result)
        self.assertEqual(set(), self.removable("--apply"))
        self.assertTrue(self.engine.is_dir())
        code, _, _ = self.run_cli("project", "engine", second, "--sdk", self.other)
        self.assertEqual(0, code)
        self.assertEqual({str(self.engine)}, self.removable("--apply"))
        self.assertFalse(self.engine.exists())
        self.assertTrue(self.other.is_dir())
        code, result, _ = self.run_cli("project", "check", first, "--tools", self.tools)
        self.assertEqual(0, code, result)
        self.assert_default_store_untouched()

    def test_an_unrecorded_engine_is_reported_and_repair_records_it(self):
        # Projects that earlier versions created with --store have no record in that store.
        project, _, _ = self.create("Game2", "--tools", self.tools)
        for record in (self.store.root / "references").rglob("*.json"):
            record.unlink()
        code, result, _ = self.run_cli("project", "check", project, "--tools", self.tools)
        self.assertEqual(0, code, result)
        self.assertIn(f'ludus --store "{self.store.root}" project engine "{project}" --sdk "{self.engine}" '
                      f"--profile {self.profile}", result["setup"])
        self.assertEqual([], self.records())  # Check is read-only.
        code, result, _ = self.run_cli("project", "repair", project, "--tools", self.tools)
        self.assertEqual(0, code, result)
        self.assertNotIn("Warning: the SDK store", result["setup"])
        self.assertEqual([str(project)], self.records())

    def test_a_store_that_cannot_record_the_project_is_reported_with_the_recovery(self):
        references = self.store.root / "references"
        references.write_text("not a folder")  # Fails for every user, including root.
        project, result, errors = self.create("Game2")
        self.assertIn("has no record", result["warning"])
        self.assertIn(result["warning"], errors)
        self.assertEqual(str(self.engine), self.selected(project))
        code, result, _ = self.run_cli("project", "engine", project, "--sdk", self.engine)
        self.assertEqual(0, code)
        self.assertIn("has no record", result["warning"])
        # The command the warning names records the project once the store is writable.
        references.unlink()
        command = shlex.split(result["warning"].partition("record it: ")[2])
        self.assertEqual("ludus", command[0])
        code, result, errors = self.run_cli(*command[1:], store=None)
        self.assertEqual((0, ""), (code, errors))
        self.assertNotIn("warning", result)
        self.assertEqual({str(self.other)}, self.removable())

    def test_an_unwritable_lock_folder_does_not_fail_the_selection_or_prune(self):
        shutil.rmtree(self.store.lock_root)
        self.store.lock_root.write_text("not a folder")
        project, result, _ = self.create("Game2")
        self.assertEqual(str(self.engine), self.selected(project))
        self.assertEqual(set(), self.removable("--apply"))
        self.assertTrue(self.engine.is_dir())

    def test_creation_fails_cleanly_when_the_engine_was_removed_meanwhile(self):
        from ludus_tools import create
        original = create.stage_project

        def stage(*args, **kwargs):
            staged = original(*args, **kwargs)
            self.store.prune(apply=True)
            return staged

        with patch.object(create, "stage_project", stage):
            code, result, _ = self.run_cli("project", "create", self.root / "Late", "--name", "Late",
                                           "--sdk", self.engine, "--profile", self.profile)
        self.assertNotEqual(0, code)
        self.assertEqual("SdkNotFound", result["error"]["code"])
        self.assertFalse((self.root / "Late").exists())
        self.assertEqual([], [p.name for p in self.root.iterdir() if "Late" in p.name])

    def test_engine_status_uses_the_explicit_store_for_ownership(self):
        project, _, _ = self.create("Game2")
        status = ("project", "engine", project, "--status", "--tools", self.tools)
        with patch("ludus_tools.engine_pin.checkout_revision", return_value="f" * 40):
            self.assertTrue(self.run_cli(*status)[1]["engine_pin"]["editor_owned"])
            self.assertFalse(self.run_cli(*status, store=None)[1]["engine_pin"]["editor_owned"])

    def test_environment_and_default_stores_still_record_projects(self):
        with patch.dict(os.environ, {"LUDUS_SDK_STORE": str(self.store.root)}):
            project, _, _ = self.create("FromEnvironment", "--tools", self.tools, store=None)
        self.assertEqual([str(project)], self.records())
        user = SdkStore(self.root / "data/ludus")
        engine = user.publish_prefix(self.engine, origin={"kind": ORIGIN_TOOLING}).prefix
        with patch.dict(os.environ, {"XDG_DATA_HOME": str(self.root / "data")}), \
                patch("platform.system", return_value="Linux"):
            del os.environ["LUDUS_SDK_STORE"]
            project, _, _ = self.create("FromUserData", sdk=engine, store=None)
        self.assertEqual([str(project)], self.records(user))

    def test_release_entries_stay_protected(self):
        archive = self.root / "release.tar.gz"
        _make_sdk_tar(archive, self.manifest())
        release = self.store.install_archive(archive)
        self.assertNotIn(str(release.prefix), self.removable("--apply"))
        self.assertTrue(release.prefix.is_dir())

    def test_every_command_keeps_the_global_store_option(self):
        def subcommands(parser):
            for action in parser._actions:
                if isinstance(action, argparse._SubParsersAction):
                    for child in action.choices.values():
                        yield child
                        yield from subcommands(child)

        # argparse copies a subcommand's defaults over the values the global options already set.
        own = [action for parser in subcommands(cli.build_parser()) for action in parser._actions
               if "--store" in action.option_strings]
        self.assertTrue(own)
        self.assertEqual({argparse.SUPPRESS}, {action.default for action in own})
        parse = cli.build_parser().parse_args
        command = ["render-graph", "build", "graph.json", "out"]
        self.assertEqual("/B", cli._store(parse(["--store", "/B", *command])).root.as_posix())
        self.assertEqual("/C", cli._store(parse(["--store", "/B", *command, "--store", "/C"])).root.as_posix())
        self.assertEqual(self.default, cli._store(parse(command)).root)


class AutomaticCliRepairTests(unittest.TestCase):
    """``ludus project repair`` without ``--sdk`` selects engines like the Editor's Automatic repair (#4255).

    The tooling checkout is a real Git repository; engine preparation and the
    project's configure/build/test are recorded instead of run.
    """

    manifest = ProjectSetupTests.manifest
    runner = ProjectSetupTests.runner
    snapshot = ProjectSetupTests.snapshot
    profile = ProjectSetupTests.profile
    run_cli = SdkStoreSelectionTests.run_cli
    selected = SdkStoreSelectionTests.selected
    debug = "linux-clang-debug"

    def setUp(self):
        self.default = _isolate_sdk_store(self)
        ProjectSetupTests.setUp(self)
        self.store = SdkStore(self.root / "B")
        self.set_checkout_version("0.1.0")
        for command in (("init", "-q"), ("add", "CMakeLists.txt"),
                        ("-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-q", "-m", "engine")):
            subprocess.run(["git", "-C", str(self.tools), *command], check=True, capture_output=True)
        self.revision = subprocess.run(["git", "-C", str(self.tools), "rev-parse", "HEAD"], check=True,
                                       capture_output=True, text=True).stdout.strip()
        # An engine that another, disposable checkout owns.
        self.disposable = self.root / "disposable"
        self.owned = self.install(self.disposable / "out/install" / self.profile, "a" * 40)
        self.prepared = []
        preparation = patch("ludus_tools.creation_engine.prepare_creation_sdk", self.prepare)
        preparation.start()
        self.addCleanup(preparation.stop)

    def set_checkout_version(self, version: str):
        (self.tools / "CMakeLists.txt").write_text(f"project(Ludus VERSION {version} LANGUAGES CXX)\n")

    def install(self, prefix: Path, revision: str, **fields) -> Path:
        return _write_sdk_prefix(prefix, dict(self.manifest(), source_revision=revision, **fields))

    def prepare(self, root, prefix, *, runner, profile, **_):
        self.assertIs(setup.run_preparation, runner)  # An engine build outlasts run_command's time limit.
        self.prepared.append(profile)
        fields = dict(build_flavor="Debug") if profile == self.debug else {}
        return self.install(root / "out/install" / profile, self.revision, **fields)

    def select(self, prefix: Path, profile: str | None = None):
        code, result, _ = self.run_cli("project", "engine", self.project, "--sdk", prefix,
                                       *(["--profile", profile] if profile else []))
        self.assertEqual(0, code, result)

    def setup_command(self, action: str, *options, **kwargs):
        return self.run_cli("project", action, self.project, "--tools", self.tools, *options, **kwargs)

    def repair_from_check(self, *options) -> list[str]:
        """Check a broken setup, prove that it wrote nothing, and return the repair command it prints."""
        before = self.snapshot()
        stored = self.store_files()
        code, result, _ = self.setup_command("check", *options)
        self.assertNotEqual(0, code)
        self.assertEqual(1, len(self.output.splitlines()))
        self.assertEqual((before, stored, []), (self.snapshot(), self.store_files(), self.prepared))
        message = result["error"]["message"]
        self.assertIn("Repair it with: ", message)
        command = shlex.split(message.rpartition("Repair it with: ")[2])
        self.assertEqual("ludus", command[0])
        return command[1:]

    def store_files(self) -> set[str]:
        return {str(path) for root in (self.store.root, self.default) for path in root.rglob("*")}

    def assert_selects_this_checkouts_engine(self):
        prefix = Path(self.selected(self.project))
        self.assertEqual(self.store.sdk_root, prefix.parent)
        self.assertEqual(self.revision, setup.load_prefix_manifest(prefix).source_revision)
        self.assertFalse(self.default.exists(), "an operation with --store B wrote to the default store")

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("ludus"),
                         "CI installs the Linux host tools on PATH")
    def test_installed_cli_repairs_a_generated_game_and_runs_ctest(self):
        # Exercise the wheel from outside the checkout, without the in-process runner or preparation mocks.
        environment = os.environ.copy()
        environment.pop("PYTHONPATH", None)
        environment.pop("LUDUS_SDK_PREFIX", None)

        def run(*arguments, should_succeed=True):
            result = subprocess.run(arguments, cwd=self.root, env=environment, capture_output=True, text=True)
            self.assertEqual(should_succeed, result.returncode == 0, result.stdout + result.stderr)
            return result

        self.project = self.root / "My Game"
        _add_cmake_package(self.owned)
        current = self.install(self.tools / "out/install" / self.profile, self.revision)
        _add_cmake_package(current)
        command = ["ludus", "--store", self.store.root, "project"]
        run(*command, "create", self.project, "--name", "Game", "--sdk", self.owned, "--tools", self.tools)
        self.disposable.rename(self.root / "moved")
        before = self.snapshot()
        check = run(*command, "check", self.project, "--tools", self.tools, should_succeed=False)
        self.assertEqual(before, self.snapshot())
        self.assertIn("Repair it with: ", check.stderr)
        repair = shlex.split(check.stderr.rpartition("Repair it with: ")[2])
        for _ in range(2):
            result = run(*repair)
            self.assertIn("version_query", result.stdout)
            self.assertIn("100% tests passed", result.stdout)
            self.assert_selects_this_checkouts_engine()
        run(*command, "check", self.project, "--tools", self.tools)

    def test_check_names_a_repair_that_recovers_a_moved_engine(self):
        self.select(self.owned)
        self.assertEqual(0, self.setup_command("repair", "--sdk", self.owned)[0])
        self.disposable.rename(self.root / "moved")
        command = self.repair_from_check()
        self.assertEqual(["--store", str(self.store.root)], command[:2])
        code, result, errors = self.run_cli(*command, store=None)
        self.assertEqual(0, code, result)
        self.assertEqual([self.profile], self.prepared)
        self.assert_selects_this_checkouts_engine()
        # The result alone is on stdout; the reason and progress are on stderr.
        self.assertEqual(1, len(self.output.splitlines()))
        self.assertIn("Refreshing this editor's engine", errors)
        for option in ("--fresh", "--build"):
            self.assertTrue(any(option in argv for argv in self.calls), option)
        self.assertTrue(any(Path(argv[0]).name == "ctest" for argv in self.calls))
        self.assertEqual(0, self.setup_command("check")[0])
        # A second repair keeps the engine without preparing it again.
        before = self.snapshot()
        self.assertEqual(0, self.run_cli(*command, store=None)[0])
        self.assertEqual((before, [self.profile]), (self.snapshot(), self.prepared))

    def test_the_editors_automatic_repair_makes_the_same_selection(self):
        self.select(self.owned)
        self.disposable.rename(self.root / "moved")
        frames = []
        operation = editor_tool.Operation(
            editor_tool.ToolContext(tooling_root=self.tools, engine=Mock(), cmake_targets=Mock()),
            editor_tool.ProtocolWriter("0" * 16, frames.append), "0" * 16, "project_setup",
            self.project / "ludus.project.json", "", -1,
            {"sdk": None, "web_sdk": None, "prepare_engine": False, "disable_web": False})

        def run_stage(stage, argv, cwd, env, failure):
            operation._supervisor.captured_stdout = self.runner(argv, cwd=cwd, env=env)

        def prepare(root, prefix, *, runner, profile, **_):
            self.prepared.append(profile)
            return self.install(root / "out/install" / profile, self.revision)

        with patch.object(operation, "_run_stage", run_stage), patch.object(operation, "_check_release_cancel"), \
                patch("editor_tool.engine_setup_environment", return_value={}), \
                patch("ludus_tools.creation_engine.prepare_creation_sdk", prepare), \
                patch.dict(os.environ, {"LUDUS_SDK_STORE": str(self.store.root)}), \
                contextlib.redirect_stdout(io.StringIO()) as stray_output:
            result = operation.execute()
        self.assertEqual("Ok", result.code, result.message)
        self.assertEqual("", stray_output.getvalue())
        self.assertTrue(any("Refreshing this editor's engine" in json.loads(frame).get("text", "") for frame in frames))
        self.assertEqual([self.profile], self.prepared)
        self.assert_selects_this_checkouts_engine()
        # The CLI accepts the setup that the Editor repaired, and repairs it without another build.
        self.assertEqual(0, self.setup_command("check")[0])
        self.assertEqual(0, self.setup_command("repair")[0])
        self.assertEqual([self.profile], self.prepared)

    def test_update_recovers_a_missing_engine_and_reuses_this_checkouts_install(self):
        self.select(self.owned)
        shutil.rmtree(self.disposable)
        self.install(self.tools / "out/install" / self.profile, self.revision)
        code, result, _ = self.setup_command("update")
        self.assertEqual(0, code, result)
        self.assertEqual([], self.prepared)
        self.assert_selects_this_checkouts_engine()

    def test_a_requested_profile_is_repaired_without_changing_the_projects_profile(self):
        self.select(self.owned)
        debug = self.install(self.disposable / "out/install" / self.debug, "a" * 40, build_flavor="Debug")
        self.select(debug, self.debug)
        shutil.rmtree(debug)
        command = self.repair_from_check("--profile", self.debug)
        self.assertEqual(["--profile", self.debug], command[-2:])
        code, result, _ = self.run_cli(*command, store=None)
        self.assertEqual(0, code, result)
        self.assertEqual([self.debug], self.prepared)
        overrides = {item.flavor: Path(item.prefix)
                     for item in parse_local_settings_file(self.project / ".ludus/local.json").overrides}
        self.assertEqual(self.owned, overrides["Development"])
        self.assertEqual("Debug", setup.load_prefix_manifest(overrides["Debug"]).flavor)

    def test_a_valid_external_engine_is_kept(self):
        self.assertEqual(0, self.setup_command("repair")[0])
        self.assertEqual(str(self.sdk), self.selected(self.project))
        self.assertEqual([], self.prepared)
        # A stale setup around the same engine is repaired by the printed command.
        (self.project / "CMakeUserPresets.json").unlink()
        code, result, _ = self.run_cli(*self.repair_from_check(), store=None)
        self.assertEqual(0, code, result)
        self.assertEqual(str(self.sdk), self.selected(self.project))

    def test_a_stale_managed_engine_is_replaced(self):
        entry = self.store.publish_prefix(self.owned, origin={"kind": ORIGIN_TOOLING}).prefix
        self.select(entry)
        code, result, _ = self.setup_command("repair")
        self.assertEqual(0, code, result)
        self.assertEqual([self.profile], self.prepared)
        self.assert_selects_this_checkouts_engine()
        self.assertTrue(entry.is_dir())

    def test_a_project_without_a_selection_gets_this_checkouts_engine(self):
        # A fresh clone has neither .ludus nor local presets.
        shutil.rmtree(self.project / ".ludus")
        code, result, _ = self.run_cli(*self.repair_from_check(), store=None)
        self.assertEqual(0, code, result)
        self.assert_selects_this_checkouts_engine()

    def test_an_explicit_replacement_wins_over_automatic_selection(self):
        self.select(self.owned)
        shutil.rmtree(self.disposable)
        code, result, _ = self.setup_command("repair", "--sdk", self.sdk)
        self.assertEqual(0, code, result)
        self.assertEqual(str(self.sdk), self.selected(self.project))
        self.assertEqual([], self.prepared)

    def test_an_incompatible_external_engine_needs_an_explicit_replacement(self):
        self.assertEqual(0, self.setup_command("repair")[0])
        for fields in (dict(version="0.2.0"), dict(components=[])):
            with self.subTest(fields=fields):
                self.install(self.sdk, "b" * 40, **fields)
                before = self.snapshot()
                code, result, _ = self.setup_command("check")
                self.assertNotEqual(0, code)
                self.assertNotIn("Repair it with", result["error"]["message"])
                code, result, _ = self.setup_command("repair")
                self.assertNotEqual(0, code)
                self.assertIn(f"The engine {self.sdk} was selected explicitly", result["error"]["message"])
                self.assertIn("--sdk <install>", result["error"]["message"])
                self.assertEqual((before, []), (self.snapshot(), self.prepared))

    def test_a_checkout_of_another_version_is_rejected_before_it_is_built(self):
        self.select(self.owned)
        shutil.rmtree(self.disposable)
        self.set_checkout_version("0.2.0")
        before = self.snapshot()
        self.assertNotIn("Repair it with", self.setup_command("check")[1]["error"]["message"])
        code, result, _ = self.setup_command("repair")
        self.assertNotEqual(0, code)
        self.assertEqual("SdkIncompatible", result["error"]["code"])
        self.assertIn("requires Ludus 0.1.0", result["error"]["message"])
        self.assertEqual((before, []), (self.snapshot(), self.prepared))

    def test_a_release_lock_is_used_and_never_edited(self):
        archive = self.root / "release.tar.gz"
        _make_sdk_tar(archive, self.manifest())
        release = self.store.install_archive(archive)
        (self.project / ".ludus/local.json").unlink()
        path = self.project / "ludus.lock.json"
        lock = lockfile.parse_lock_file(path)
        lock.resolved, lock.engine_revision = True, release.identity.source_revision
        lock.packages = [lockfile.PackageEntry("linux-x64", "Development",
                                               release.identity.sdk_variant, release.digest, 1)]
        path.write_bytes(lock.serialize())
        committed = path.read_bytes()
        code, result, _ = self.setup_command("repair")
        self.assertEqual(0, code, result)
        self.assertIn(str(release.prefix), result["setup"])
        self.assertIn("locked release", result["setup"])
        self.assertFalse((self.project / ".ludus/local.json").exists())
        self.assertEqual(0, self.setup_command("update")[0])
        self.assertEqual(([], committed), (self.prepared, path.read_bytes()))
        # A missing folder for another platform must not trigger a Linux refresh.
        settings = lockfile.LocalSettings()
        settings.set_override("arm64-apple-darwin", "Development", str(self.root / "missing-mac"))
        local = self.project / ".ludus/local.json"
        local.write_bytes(settings.serialize())
        self.assertEqual(0, self.setup_command("repair")[0])
        self.assertEqual(settings.serialize(), local.read_bytes())
        # A locked release that is not installed is installed by its own command, never replaced.
        self.store.remove(release.digest, force=True)
        for action in ("check", "repair"):
            code, result, _ = self.setup_command(action)
            self.assertNotEqual(0, code)
            self.assertIn("ludus sdk install", result["error"]["message"])
            self.assertNotIn("Repair it with", result["error"]["message"])
        self.assertEqual(([], committed), (self.prepared, path.read_bytes()))
        # An explicit replacement uses the same target key as the lock and project engine.
        self.assertEqual(0, self.setup_command("repair", "--sdk", self.sdk)[0])
        self.assertEqual(str(self.sdk), parse_local_settings_file(local).find("linux-x64", "Development").prefix)
        self.assertEqual(committed, path.read_bytes())

    def test_custom_presets_editor_settings_and_ci_pins_are_kept(self):
        custom = {"name": "mine", "configurePreset": self.profile}
        setup.write_object(self.project / "CMakeUserPresets.json", {"version": 6, "buildPresets": [custom]})
        setup.write_object(self.project / ".vscode/settings.json", {"editor.tabSize": 8})
        pin = self.project / "config/ludus-tools-revision.txt"
        pin.parent.mkdir(exist_ok=True)
        pin.write_text("a" * 40 + "\n")
        self.select(self.owned)
        shutil.rmtree(self.disposable)
        code, result, _ = self.setup_command("repair")
        self.assertEqual(0, code, result)
        self.assertIn(custom, setup.read_object(self.project / "CMakeUserPresets.json")["buildPresets"])
        self.assertEqual(8, setup.read_object(self.project / ".vscode/settings.json")["editor.tabSize"])
        self.assertEqual("a" * 40 + "\n", pin.read_text())

    def test_a_failed_preparation_or_build_never_claims_verification(self):
        self.assertEqual(0, self.setup_command("repair", "--sdk", self.owned)[0])
        shutil.rmtree(self.disposable)
        before = self.snapshot()
        with patch("ludus_tools.creation_engine.prepare_creation_sdk",
                   side_effect=ToolingError("BuildFailed", "engine build failed")):
            self.assertNotEqual(0, self.setup_command("repair")[0])
        self.assertEqual(before, self.snapshot())
        original = self.runner

        def runner(argv, *, cwd, env):
            if "--build" in argv:
                raise ToolingError("BuildFailed", "project build failed")
            return original(argv, cwd=cwd, env=env)

        self.runner = runner
        self.assertNotEqual(0, self.setup_command("repair")[0])
        self.runner = original
        self.assertFalse((self.project / ".ludus/setup.json").exists())
        code, result, _ = self.run_cli(*self.repair_from_failed_build(), store=None)
        self.assertEqual(0, code, result)
        self.assertEqual(0, self.setup_command("check")[0])

    def repair_from_failed_build(self) -> list[str]:
        self.prepared.clear()
        return self.repair_from_check()

    def test_environment_store_is_retained_when_running_the_printed_command_elsewhere(self):
        with patch.dict(os.environ, {"LUDUS_SDK_STORE": str(self.store.root)}):
            code, result, _ = self.setup_command("check", store=None)
        self.assertNotEqual(0, code)
        command = shlex.split(result["error"]["message"].rpartition("Repair it with: ")[2])
        self.assertEqual(["--store", str(self.store.root)], command[1:3])

    def test_debug_repair_and_failed_reverification_keep_browser_setup(self):
        web = ProjectSetupTests.prepare_web_sdk(self)
        self.assertEqual(0, self.setup_command("repair", "--web-sdk", web)[0])
        self.assertEqual(0, self.setup_command("repair", "--profile", self.debug)[0])
        self.assertEqual(0, self.setup_command("check")[0])

        # The last preset listing is part of verification. Failure invalidates
        # only this profile's signature and must leave the web SDK for a retry.
        original = self.runner
        listings = []

        def fail_final_check(argv, *, cwd, env):
            if "--list-presets=test" in argv:
                listings.append(argv)
                if len(listings) == 2:
                    raise ToolingError(BOOTSTRAP_STALE, "test preset disappeared")
            return original(argv, cwd=cwd, env=env)

        self.runner = fail_final_check
        self.assertNotEqual(0, self.setup_command("update")[0])
        self.runner = original
        self.assertNotEqual(0, self.setup_command("check")[0])
        self.assertEqual(0, self.setup_command("check", "--profile", self.debug)[0])
        self.calls.clear()
        self.assertEqual(0, self.setup_command("repair")[0])
        self.assertTrue(any("--build" in call and "ludus-local-web-emscripten-release" in call for call in self.calls))
        self.assertEqual(str(web), setup.read_object(self.project / ".ludus/setup.json")["web_sdk"])

    def test_a_missing_saved_browser_sdk_offers_both_choices(self):
        self.assertEqual(0, self.setup_command("repair", "--sdk", self.owned)[0])
        saved = setup.read_object(self.project / ".ludus/setup.json")
        missing = str(self.disposable / "out/install/web")
        setup.write_object(self.project / ".ludus/setup.json", dict(saved, web_sdk=missing))
        self.assertIn("--no-web", self.setup_command("check")[1]["error"]["message"])
        shutil.rmtree(self.disposable)
        code, result, _ = self.setup_command("check")
        self.assertNotEqual(0, code)
        self.assertIn(f"The saved browser SDK {missing} no longer exists", result["error"]["message"])
        self.assertIn("--web-sdk <install>", result["error"]["message"])
        # Automatic repair does not discard the browser setup by itself.
        code, failed, _ = self.setup_command("repair")
        self.assertNotEqual(0, code)
        self.assertIn("--no-web", failed["error"]["message"])
        self.assertEqual(missing, setup.read_object(self.project / ".ludus/setup.json")["web_sdk"])
        command = shlex.split(result["error"]["message"].rpartition("desktop setup only: ")[2])
        code, result, _ = self.run_cli(*command[1:], store=None)
        self.assertEqual(0, code, result)

    def test_missing_tooling_is_not_reported_as_repairable(self):
        self.assertEqual(0, self.setup_command("repair")[0])
        (self.tools / "out/host-tools/venv/bin/ctest").unlink()
        code, result, _ = self.setup_command("check")
        self.assertNotEqual(0, code)
        self.assertNotIn("Repair it with", result["error"]["message"])

    def test_human_output_quotes_paths_with_spaces(self):
        spaced = self.root / "My Game"
        self.project.rename(spaced)
        self.project = spaced
        code = self.setup_command("check", is_json=False)[0]
        self.assertNotEqual(0, code)
        code, _, errors = self.setup_command("check", is_json=False)
        self.assertIn(f"'{spaced}'", errors)


class WorldPlayerSelectionTests(unittest.TestCase):
    """Automatic repair keeps a working engine, except a managed one that cannot package Worlds."""

    def kept(self, *, profile="macos-clang-release", features=(), is_editor_owned=True):
        pin = SimpleNamespace(state="current", installation="/store/engine", is_editor_owned=is_editor_owned, message="")
        resolution = SimpleNamespace(identity=SimpleNamespace(features=list(features)))
        with patch("ludus_tools.engine_pin.diagnose_engine_pin", return_value=pin), \
             patch.object(setup, "resolve_project", return_value=SimpleNamespace(resolution=resolution)):
            selected, reason = setup._resolve_automatic_selection(Path("game"), tooling_root=Path("tools"),
                                                                  profile=profile, store=None)
        self.assertEqual(selected is None, reason != "")
        return selected is resolution

    def test_a_managed_release_engine_without_the_player_is_replaced(self):
        self.assertFalse(self.kept())
        self.assertTrue(self.kept(features=["PlayableWorldRaster"]))

    def test_other_selections_are_kept(self):
        self.assertTrue(self.kept(is_editor_owned=False))  # The user chose this install.
        self.assertTrue(self.kept(profile="macos-clang-development"))
        self.assertTrue(self.kept(profile="linux-clang-release"))


class PreparationRunnerTests(unittest.TestCase):
    def test_output_is_live_and_a_failure_names_the_step(self):
        program = "import sys; print('step output'); sys.exit(int(sys.argv[1]))"
        with tempfile.TemporaryFile("w+") as stream, patch("sys.stderr", stream):
            self.assertEqual("", setup.run_preparation([sys.executable, "-c", program, "0"], cwd=None, env=None))
            with self.assertRaisesRegex(ToolingError, "exited with 3") as failed:
                setup.run_preparation([sys.executable, "-c", program, "3"], cwd=None, env=None)
            stream.seek(0)
            self.assertEqual(2, stream.read().count("step output"))
        self.assertEqual("BuildFailed", failed.exception.code)


if __name__ == "__main__":
    unittest.main()
