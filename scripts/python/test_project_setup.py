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
import tempfile
import unittest
from pathlib import Path
from unittest.mock import ANY, patch

from ludus_tools import cli
from ludus_tools.create import create_project
from ludus_tools.errors import BOOTSTRAP_STALE, MISSING_TOOLS, ToolingError
from ludus_tools import project_setup as setup
from ludus_tools.lockfile import parse_local_settings_file
from ludus_tools.sdkstore import ORIGIN_TOOLING, SdkStore
from ludus_tools.toolchain import PINNED_LLVM_MAJOR, pinned_llvm_tool
from test_ludus_tools import _isolate_sdk_store, _make_sdk_tar, _manifest_json, _write_sdk_prefix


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
            select.assert_called_once_with(self.tools, profile=self.profile, prepare=callback, store=ANY)
        for code in ("SdkNotFound", "SdkCorrupt", "SdkIncompatible", "LockMismatch"):
            with patch.object(setup, "resolve_project", side_effect=ToolingError(code, "selected engine failed")), \
                 patch("ludus_tools.creation_engine.select_creation_sdk") as select:
                with self.assertRaises(ToolingError):
                    setup.select_repair_sdk(self.project, tooling_root=self.tools)
                select.assert_not_called()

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
        runtime = ["/assets/.scene-writer.lock", ".DS_Store"]
        created = (self.project / ".gitignore").read_text()
        self.assertTrue(set(runtime) <= set(created.splitlines()))
        self.repair()
        self.assertEqual(created, (self.project / ".gitignore").read_text())
        # Projects created before these rules gain them once, after custom rules.
        ignore = self.project / ".gitignore"
        ignore.write_text("/out/\n/CMakeUserPresets.json\n/.ludus/\n/custom/\n")
        self.repair()
        self.assertEqual(ignore.read_text(), "/out/\n/CMakeUserPresets.json\n/.ludus/\n/custom/\n"
                         "\n/assets/.scene-writer.lock\n\n.DS_Store\n")
        before = ignore.read_bytes()
        self.repair()
        self.assertEqual(ignore.read_bytes(), before)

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

    def test_web_profiles_use_the_sdk_target_and_real_selectable_presets(self):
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

    def run_cli(self, *argv, store="B"):
        options = ["--store", str(self.root / store)] if store else []
        output, errors = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors), \
                patch("ludus_tools.project_setup.run_command", self.runner), \
                patch.object(setup.repair_project, "__kwdefaults__",
                             dict(setup.repair_project.__kwdefaults__, runner=self.runner)), \
                patch.object(setup.check_project, "__kwdefaults__",
                             dict(setup.check_project.__kwdefaults__, runner=self.runner)):
            code = cli.main(["--json", *options, *map(str, argv)])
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


if __name__ == "__main__":
    unittest.main()
