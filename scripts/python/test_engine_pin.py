"""Engine pin drift: detection, automatic refresh, validated selection and init refresh.

Covers ludus_tools.engine_pin and its callers (project setup, SDK resolution,
the ``ludus project engine`` CLI, the Editor adapter frame and init's refresh of
this checkout's own installs). No engine is built; preparation is faked.
"""
import contextlib
import io
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from ludus_tools import engine_pin
from ludus_tools import project_setup as setup
from ludus_tools.cli import main as cli_main
from ludus_tools.create import create_project
from ludus_tools.errors import ToolingError
from ludus_tools.lockfile import parse_local_settings_file
from test_ludus_tools import _isolate_sdk_store, _manifest_json, _write_sdk_prefix

OLD = "0361c59" + "1" * 33
NEW = "5c74c12" + "2" * 33
PROFILE = "linux-clang-development"


def write_install(prefix: Path, revision: str, **fields) -> Path:
    return _write_sdk_prefix(prefix, _manifest_json(source_revision=revision, **fields))


def write_build_tree(folder: Path) -> Path:
    (folder / "cmake").mkdir(parents=True)
    (folder / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=RelWithDebInfo\n")
    (folder / "cmake/LudusSdkManifest.json").write_text(json.dumps(_manifest_json()))
    return folder


class EnginePinTestCase(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.store = _isolate_sdk_store(self)
        self.tools = self.root / "tools"
        (self.tools / "out/install").mkdir(parents=True)
        (self.tools / "CMakeLists.txt").write_text("project(Ludus VERSION 0.1.0 LANGUAGES CXX)\n")
        self.owned = write_install(self.tools / "out/install" / f"{PROFILE}-0123456789abcdef", OLD)
        self.external = write_install(self.root / "external-sdk", OLD)

    def make_project(self, prefix: Path, name: str = "Game") -> Path:
        project = self.root / name
        create_project(project, name=name, template_id="minimal", engine_version="",
                       local_sdk_prefix=prefix, preset=PROFILE)
        return project

    def write_override(self, project: Path, prefix: str) -> None:
        (project / ".ludus/local.json").write_text(json.dumps({
            "schema_version": 1,
            "sdk_overrides": [{"target": "x86_64-linux-gnu", "flavor": "Development", "prefix": prefix}],
        }))


class RevisionAndPrefixTests(EnginePinTestCase):
    def test_revisions_match_by_prefix_and_unknown_never_matches(self):
        self.assertTrue(engine_pin.are_revisions_equal(NEW, NEW[:7]))
        self.assertTrue(engine_pin.are_revisions_equal(NEW.upper(), NEW))
        self.assertFalse(engine_pin.are_revisions_equal(NEW, OLD))
        self.assertFalse(engine_pin.are_revisions_equal(NEW, NEW[:4]))
        for unknown in ("", "unknown", None):
            self.assertFalse(engine_pin.are_revisions_equal(unknown, unknown))

    def test_build_folder_and_empty_folder_are_named(self):
        build = write_build_tree(self.tools / "out/build" / PROFILE)
        self.assertIn("CMake build folder", engine_pin.describe_prefix_problem(build))
        (self.root / "empty").mkdir()
        self.assertIn("LudusSdkManifest.json is missing", engine_pin.describe_prefix_problem(self.root / "empty"))
        self.assertIn("does not exist", engine_pin.describe_prefix_problem(self.root / "absent"))
        self.assertEqual("", engine_pin.describe_prefix_problem(self.owned))
        with self.assertRaises(ToolingError) as raised:
            engine_pin.validate_install_prefix(build)
        self.assertEqual(engine_pin.NOT_AN_INSTALL, raised.exception.code)

    def test_ownership_is_limited_to_direct_children_of_out_install(self):
        self.assertTrue(engine_pin.is_editor_owned(self.owned, self.tools))
        self.assertFalse(engine_pin.is_editor_owned(self.external, self.tools))
        self.assertFalse(engine_pin.is_editor_owned(self.tools / "out/install", self.tools))


    def test_tooling_store_entries_are_managed_and_checkout_installs_are_named(self):
        from ludus_tools.sdkstore import ORIGIN_TOOLING, SdkStore
        tooling = SdkStore().publish_prefix(self.owned, origin={"kind": ORIGIN_TOOLING}).prefix
        (self.external / "lib/libother.a").write_bytes(b"other")  # Distinct contents, distinct entry.
        selected = SdkStore().publish_prefix(self.external).prefix
        self.assertTrue(engine_pin.is_editor_owned(tooling, self.tools))
        self.assertFalse(engine_pin.is_editor_owned(selected, self.tools))
        self.assertEqual(self.tools, engine_pin.checkout_of_install(self.owned))
        self.assertIsNone(engine_pin.checkout_of_install(self.external))
        self.assertIsNone(engine_pin.checkout_of_install(tooling))


class DiagnosisTests(EnginePinTestCase):
    def diagnose(self, project: Path, revision: str = NEW):
        return engine_pin.diagnose_engine_pin(project, tooling_root=self.tools, editor_revision=revision)

    def test_current_stale_and_unknown_pins(self):
        project = self.make_project(self.owned)
        before = {p: p.read_bytes() for p in project.rglob("*") if p.is_file()}
        self.assertEqual(engine_pin.PIN_CURRENT, self.diagnose(project, OLD).state)
        stale = self.diagnose(project)
        self.assertEqual(engine_pin.PIN_STALE, stale.state)
        self.assertTrue(stale.is_editor_owned)
        self.assertIn("built from 0361c59", stale.message)
        self.assertIn("this editor runs 5c74c12", stale.message)
        self.assertTrue(engine_pin.should_refresh_automatically(stale))
        self.assertEqual(engine_pin.PIN_UNKNOWN, self.diagnose(project, "").state)
        # Diagnosis is read-only.
        self.assertEqual(before, {p: p.read_bytes() for p in project.rglob("*") if p.is_file()})

    def test_explicit_external_install_is_reported_but_not_refreshed(self):
        stale = self.diagnose(self.make_project(self.external))
        self.assertEqual(engine_pin.PIN_STALE, stale.state)
        self.assertFalse(stale.is_editor_owned)
        self.assertIn("left unchanged", stale.message)
        self.assertFalse(engine_pin.should_refresh_automatically(stale))

    def test_hand_edited_build_folder_override_is_invalid_with_a_fix(self):
        project = self.make_project(self.owned)
        build = write_build_tree(self.tools / "out/build" / PROFILE)
        self.write_override(project, str(build))
        pin = self.diagnose(project)
        self.assertEqual(engine_pin.PIN_INVALID, pin.state)
        self.assertIn("CMake build folder", pin.message)
        self.assertIn("Use this editor's engine", pin.message)
        # Saved resolution names the mistake instead of "no SDK manifest".
        from ludus_tools.operations import resolve_project
        from ludus_tools.sdkstore import SdkStore
        with self.assertRaisesRegex(ToolingError, "build folder, not an engine install"):
            resolve_project(project, store=SdkStore(self.root / "store"), enforce_host_toolchain=False)

    def test_deleted_install_is_invalid_and_repaired_automatically(self):
        project = self.make_project(self.external)
        import shutil
        shutil.rmtree(self.external)
        pin = self.diagnose(project)
        self.assertEqual(engine_pin.PIN_INVALID, pin.state)
        self.assertIn("does not exist", pin.message)
        self.assertIn("ludus project repair", pin.message)
        self.assertTrue(engine_pin.should_refresh_automatically(pin))
        from ludus_tools.operations import resolve_project
        from ludus_tools.sdkstore import SdkStore
        with self.assertRaisesRegex(ToolingError, "Automatic repair selects this editor's engine"):
            resolve_project(project, store=SdkStore(), enforce_host_toolchain=False)

    def test_no_local_selection_reports_nothing(self):
        project = self.make_project(self.owned)
        (project / ".ludus/local.json").unlink()
        self.assertIsNone(self.diagnose(project))
        self.assertIsNone(self.diagnose(self.root / "missing-project"))

    def test_legacy_alias_target_override_is_still_found(self):
        project = self.make_project(self.owned)
        (project / ".ludus/local.json").write_text(json.dumps({
            "schema_version": 1,
            "sdk_overrides": [{"target": "linux-x64", "flavor": "Development", "prefix": str(self.owned)}],
        }))
        self.assertEqual(self.owned, engine_pin.selected_override_prefix(project))

    def test_adapter_frame_is_typed_and_bounded(self):
        import editor_tool
        frames = []
        writer = editor_tool.ProtocolWriter("0000000000000001", frames.append)
        pin = self.diagnose(self.make_project(self.owned)).to_json()
        writer.engine_pin(pin)
        frame = json.loads(frames[0])
        self.assertEqual("engine_pin", frame["type"])
        self.assertEqual("stale", frame["state"])
        self.assertTrue(frame["editor_owned"])
        with self.assertRaises(editor_tool.ProtocolError):
            writer.engine_pin(dict(pin, state="drifted"))
        with self.assertRaises(editor_tool.ProtocolError):
            writer.engine_pin(dict(pin, message="m" * editor_tool.ENGINE_PIN_MAX_BYTES))


class AutomaticRepairTests(EnginePinTestCase):
    def assert_tooling_entry(self, selected: Path, source: Path):
        from ludus_tools.sdkstore import ORIGIN_TOOLING, origin_of, tree_digest
        self.assertEqual(self.store / "sdks", selected.parent)
        self.assertEqual(tree_digest(source), tree_digest(selected))
        self.assertEqual(ORIGIN_TOOLING, origin_of(selected)["kind"])

    def select(self, project: Path, prepared: list):
        def prepare(prefix):
            prepared.append(prefix)
            return write_install(prefix, NEW)
        with patch("ludus_tools.engine_pin.checkout_revision", return_value=NEW), \
             patch("ludus_tools.creation_engine.source_revision", return_value=NEW), \
             contextlib.redirect_stdout(io.StringIO()):
            return setup.select_repair_sdk(project, tooling_root=self.tools, prepare=prepare)

    def test_stale_editor_install_is_rebuilt_and_selected(self):
        prepared = []
        selected = self.select(self.make_project(self.owned), prepared)
        self.assertEqual([self.tools / "out/install" / PROFILE], prepared)
        self.assert_tooling_entry(selected, self.tools / "out/install" / PROFILE)

    def test_current_editor_install_is_reused_without_preparation(self):
        write_install(self.owned, NEW)
        prepared = []
        self.assertEqual(self.owned, self.select(self.make_project(self.owned), prepared))
        self.assertEqual([], prepared)

    def test_explicit_external_install_keeps_precedence(self):
        prepared = []
        self.assertEqual(self.external, self.select(self.make_project(self.external), prepared))
        self.assertEqual([], prepared)

    def test_broken_editor_owned_selection_is_replaced(self):
        project = self.make_project(self.owned)
        self.write_override(project, str(write_build_tree(self.tools / "out/build" / PROFILE)))
        prepared = []
        self.assert_tooling_entry(self.select(project, prepared), self.tools / "out/install" / PROFILE)
        self.assertEqual(1, len(prepared))

    def test_deleted_external_install_is_replaced_with_this_editors_engine(self):
        project = self.make_project(self.external)
        import shutil
        shutil.rmtree(self.external)
        prepared = []
        self.assert_tooling_entry(self.select(project, prepared), self.tools / "out/install" / PROFILE)
        self.assertEqual(1, len(prepared))

    def test_stale_store_entry_is_replaced_by_a_new_entry_and_kept(self):
        from ludus_tools.creation_engine import publish_tooling_sdk
        old_entry = publish_tooling_sdk(self.tools, self.owned)
        project = self.make_project(old_entry)
        before = (old_entry / "share/Ludus/LudusSdkManifest.json").read_bytes()
        prepared = []
        selected = self.select(project, prepared)
        self.assertEqual(1, len(prepared))
        self.assertNotEqual(old_entry, selected)
        self.assert_tooling_entry(selected, self.tools / "out/install" / PROFILE)
        self.assertEqual(before, (old_entry / "share/Ludus/LudusSdkManifest.json").read_bytes())

    def test_project_resolves_after_the_checkout_install_is_removed(self):
        # Creation selects this editor's engine automatically, as New Project does.
        from ludus_tools.creation_engine import select_creation_sdk
        from ludus_tools.operations import resolve_project
        from ludus_tools.sdkstore import SdkStore
        write_install(self.tools / "out/install" / PROFILE, NEW)
        with patch("ludus_tools.creation_engine.source_revision", return_value=NEW):
            engine = select_creation_sdk(self.tools, profile=PROFILE, environ={},
                                         prepare=lambda prefix: self.fail("must reuse the current install"))
        project = self.make_project(engine)
        override = parse_local_settings_file(project / ".ludus/local.json").find("x86_64-linux-gnu", "Development")
        self.assertEqual(str(engine), override.prefix)
        self.assertNotIn(str(self.tools), override.prefix)
        self.assertEqual([project], SdkStore().projects_using(SdkStore().entry_for_prefix(engine)))
        import shutil
        shutil.rmtree(self.tools / "out")
        resolved = resolve_project(project, store=SdkStore(), enforce_host_toolchain=False)
        self.assertEqual(engine, resolved.resolution.prefix)
        self.assertEqual(NEW, resolved.resolution.identity.source_revision)
        pin = engine_pin.diagnose_engine_pin(project, tooling_root=self.tools, editor_revision=NEW)
        self.assertEqual(engine_pin.PIN_CURRENT, pin.state)
        self.assertEqual("", setup.checkout_install_warning(engine, project))

    def test_repair_rejects_an_explicit_build_folder_before_writing(self):
        project = self.make_project(self.owned)
        before = {p: p.read_bytes() for p in project.rglob("*") if p.is_file()}
        with self.assertRaisesRegex(ToolingError, "build folder"):
            setup.repair_project(project, tooling_root=self.tools,
                                 sdk=write_build_tree(self.root / "build"), runner=lambda *a, **k: "")
        self.assertEqual(before, {p: p.read_bytes() for p in project.rglob("*") if p.is_file()})

    def test_check_warning_names_the_matching_action(self):
        with patch("ludus_tools.engine_pin.checkout_revision", return_value=NEW):
            owned = setup.stale_revision_warning(self.tools, OLD, self.owned)
            external = setup.stale_revision_warning(self.tools, OLD, self.external)
            current = setup.stale_revision_warning(self.tools, NEW[:7], self.owned)
        self.assertIn("Automatic repair also refreshes it", owned)
        self.assertIn("selected explicitly", external)
        self.assertEqual("", current)


class EngineCommandTests(EnginePinTestCase):
    def run_cli(self, *argv):
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
            code = cli_main(["--json", *argv])
        lines = [line for line in output.getvalue().splitlines() if line.startswith("{")]
        return code, json.loads(lines[-1]) if lines else {}

    def test_engine_command_rejects_build_folders_and_keeps_the_selection(self):
        project = self.make_project(self.owned)
        before = (project / ".ludus/local.json").read_bytes()
        code, _ = self.run_cli("project", "engine", str(project), "--sdk",
                               str(write_build_tree(self.root / "build")))
        self.assertNotEqual(0, code)
        self.assertEqual(before, (project / ".ludus/local.json").read_bytes())
        code, _ = self.run_cli("project", "engine", str(project), "--sdk", str(self.external))
        self.assertEqual(0, code)
        override = parse_local_settings_file(project / ".ludus/local.json").find("x86_64-linux-gnu", "Development")
        self.assertEqual(str(self.external), override.prefix)

    def test_to_store_copies_the_selected_engine_and_selects_the_copy(self):
        from ludus_tools.sdkstore import SdkStore, tree_digest
        project = self.make_project(self.owned)
        warning = setup.checkout_install_warning(self.owned, project)
        self.assertIn(f"build output of the Ludus checkout {self.tools}", warning)
        self.assertIn(f'ludus project engine "{project}" --to-store', warning)
        code, result = self.run_cli("project", "engine", str(project), "--to-store")
        self.assertEqual(0, code)
        copy = Path(result["override"])
        self.assertEqual(self.store / "sdks", copy.parent)
        self.assertEqual(tree_digest(self.owned), tree_digest(copy))
        override = parse_local_settings_file(project / ".ludus/local.json").find("x86_64-linux-gnu", "Development")
        self.assertEqual(str(copy), override.prefix)
        self.assertEqual("", setup.checkout_install_warning(copy, project))
        # The project's store entry cannot be removed while the project selects it.
        digest = SdkStore().entry_for_prefix(copy).digest
        code, _ = self.run_cli("sdk", "remove", "--digest", digest)
        self.assertNotEqual(0, code)
        self.assertTrue(copy.is_dir())

    def test_to_store_without_a_selection_names_the_fix(self):
        project = self.make_project(self.owned)
        (project / ".ludus/local.json").unlink()
        code, _ = self.run_cli("project", "engine", str(project), "--to-store")
        self.assertNotEqual(0, code)

    def test_status_and_list_report_drift_without_writing(self):
        project = self.make_project(self.owned)
        write_install(self.tools / "out/install" / PROFILE, NEW)
        write_install(self.tools / "out/install" / "linux-clang-release", NEW, build_flavor="Release")
        before = (project / ".ludus/local.json").read_bytes()
        with patch("ludus_tools.engine_pin.checkout_revision", return_value=NEW):
            code, status = self.run_cli("project", "engine", str(project), "--status", "--tools", str(self.tools))
            self.assertEqual(0, code)
            self.assertEqual("stale", status["engine_pin"]["state"])
            code, listing = self.run_cli("project", "engine", str(project), "--list", "--tools", str(self.tools))
        self.assertEqual(0, code)
        self.assertEqual({str(self.owned): False, str(self.tools / "out/install" / PROFILE): True},
                         {item["prefix"]: item["current"] for item in listing["installs"]})
        self.assertEqual(before, (project / ".ludus/local.json").read_bytes())
        code, _ = self.run_cli("project", "engine", str(project), "--status")
        self.assertNotEqual(0, code)

    def test_list_includes_compatible_store_entries_with_origin_and_revision(self):
        from ludus_tools.sdkstore import ORIGIN_TOOLING, SdkStore
        project = self.make_project(self.owned)
        store = SdkStore()
        tooling = store.publish_prefix(self.owned, origin={"kind": ORIGIN_TOOLING}).prefix
        selected = store.publish_prefix(write_install(self.root / "picked", NEW, features=["text"])).prefix
        store.publish_prefix(write_install(self.root / "release-flavor", NEW, build_flavor="Release"))
        store.publish_prefix(write_install(self.root / "other-version", NEW, version="0.2.0"))
        store.publish_prefix(write_install(self.root / "other-target", NEW, target_triple="arm64-apple-darwin"))
        with patch("ludus_tools.engine_pin.checkout_revision", return_value=NEW):
            code, listing = self.run_cli("project", "engine", str(project), "--list", "--tools", str(self.tools))
        self.assertEqual(0, code)
        entries = {item["prefix"]: item for item in listing["installs"] if item["source"] == "store"}
        self.assertEqual({str(tooling), str(selected)}, set(entries))
        self.assertEqual(("tooling-checkout", OLD, False),
                         tuple(entries[str(tooling)][key] for key in ("origin", "revision", "current")))
        self.assertEqual(("selected-install", NEW, True),
                         tuple(entries[str(selected)][key] for key in ("origin", "revision", "current")))
        self.assertEqual(["checkout"], [item["source"] for item in listing["installs"] if item["source"] != "store"])

    def test_sdk_prune_is_a_dry_run_unless_applied(self):
        from ludus_tools.sdkstore import ORIGIN_TOOLING, SdkStore
        store = SdkStore()
        unused = store.publish_prefix(self.owned, origin={"kind": ORIGIN_TOOLING}).prefix
        (self.external / "lib/libother.a").write_bytes(b"other")  # Distinct contents, distinct entry.
        project = self.make_project(self.external)
        selected = store.publish_prefix(self.external).prefix
        code, _ = self.run_cli("project", "engine", str(project), "--sdk", str(selected))
        self.assertEqual(0, code)
        code, plan = self.run_cli("sdk", "prune")
        self.assertEqual(0, code)
        self.assertFalse(plan["prune"]["applied"])
        self.assertEqual([str(unused)], [item["prefix"] for item in plan["prune"]["removed"]])
        self.assertEqual(plan["prune"]["removed"][0]["bytes"], plan["prune"]["freed_bytes"])
        self.assertEqual([str(selected)], [item["prefix"] for item in plan["prune"]["kept"]])
        self.assertTrue(unused.is_dir())
        code, applied = self.run_cli("sdk", "prune", "--apply")
        self.assertEqual(0, code)
        self.assertTrue(applied["prune"]["applied"])
        self.assertFalse(unused.exists())
        self.assertTrue(selected.is_dir())
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(0, cli_main(["sdk", "prune"]))
        self.assertIn("No unused SDKs", output.getvalue())
        self.assertIn(f"Kept {selected}", output.getvalue())


class InitRefreshTests(EnginePinTestCase):
    def fake_engine(self, calls: list):
        build = self.tools / "out/build" / PROFILE
        (build / "cmake").mkdir(parents=True, exist_ok=True)
        (build / "cmake/LudusSdkManifest.json").write_text(json.dumps(_manifest_json(source_revision=NEW)))
        return SimpleNamespace(
            repo_root=lambda: self.tools,
            build_dir_for_preset=lambda root, preset: root / "out/build" / preset,
            cmake_build=lambda root, preset, extra=(): calls.append(("build", preset)),
            cmake=lambda root: Path("cmake"),
            tool_env=lambda root: {},
            run=lambda argv, **kwargs: calls.append(("run", [str(a) for a in argv])),
            bundle_sdk_dependencies=lambda root, preset, prefix: calls.append(("bundle", prefix)),
        )

    def refresh(self, calls: list, **options):
        import init_editor
        args = SimpleNamespace(preset=PROFILE, **options)
        with contextlib.redirect_stdout(io.StringIO()):
            return init_editor.refresh_editor_engine_installs(args, self.fake_engine(calls))

    def setup_editor(self, revision, *, skip=False, after_build=None):
        import init_editor
        calls = []
        engine = self.fake_engine(calls)

        def build(root, preset, extra=()):
            calls.append(("build", list(extra)))
            if after_build:
                after_build()

        engine.cmake_build = build
        args = SimpleNamespace(preset=PROFILE, with_editor=True, skip_engine_refresh=skip)
        with patch.object(init_editor, "configure_editor"), \
                patch("ludus_tools.engine_pin.checkout_revision", return_value=revision), \
                contextlib.redirect_stdout(io.StringIO()):
            init_editor.setup_editor(args, engine)
        return calls

    def test_stale_install_builds_editor_and_sdk_together(self):
        calls = self.setup_editor(NEW)
        self.assertEqual([("build", [])], [call for call in calls if call[0] == "build"])
        self.assertEqual(("bundle", self.owned), calls[-1])
        editor_only = [("build", ["--target", "ludus_editor"])]
        self.assertEqual(editor_only, self.setup_editor(NEW, skip=True))
        write_install(self.owned, NEW)
        self.assertEqual(editor_only, self.setup_editor(NEW))

    def test_build_manifest_decides_refresh_even_if_prediction_changes(self):
        calls = self.setup_editor(OLD)
        self.assertEqual([("build", ["--target", "ludus_editor"]), ("build", [])], calls[:2])
        self.assertEqual(("bundle", self.owned), calls[-1])
        calls = self.setup_editor(NEW, after_build=lambda: write_install(self.owned, OLD, sdk_variant="other"))
        self.assertEqual([("build", [])], calls)

    def test_init_reinstalls_only_stale_matching_installs_of_this_checkout(self):
        current = write_install(self.tools / "out/install" / PROFILE, NEW)
        other_flavor = write_install(self.tools / "out/install" / "linux-clang-release", OLD, build_flavor="Release")
        other_variant = write_install(self.tools / "out/install" / f"{PROFILE}-variant", OLD, sdk_variant="other")
        calls = []
        refreshed = self.refresh(calls)
        self.assertEqual([self.owned], refreshed)
        self.assertEqual(("build", PROFILE), calls[0])
        installs = [call[1] for call in calls if call[0] == "run"]
        self.assertEqual([["cmake", "--install", str(self.tools / "out/build" / PROFILE), "--prefix", str(self.owned)]],
                         installs)
        self.assertEqual([("bundle", self.owned)], [call for call in calls if call[0] == "bundle"])
        self.assertNotIn(str(self.external), json.dumps(calls, default=str))
        for untouched in (current, other_flavor, other_variant):
            self.assertNotIn(str(untouched), [install[-1] for install in installs])

    def test_init_skips_refresh_when_current_or_opted_out(self):
        calls = []
        self.assertEqual([], self.refresh(calls, skip_engine_refresh=True))
        write_install(self.owned, NEW)
        self.assertEqual([], self.refresh(calls))
        self.assertEqual([], calls)


REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
CMAKE_TIMEOUT_SECONDS = 60


def sdk_function(name: str) -> str:
    """Return one helper's ``if(NOT COMMAND name) ... endif()`` block from the SDK package config."""
    text = (REPOSITORY_ROOT / "cmake/LudusConfig.cmake.in").read_text()
    start = text.index(f"if(NOT COMMAND {name})")
    end = text.index("\nendif()\n", start) + len("\nendif()\n")
    return text[start:end]


@unittest.skipIf(shutil.which("cmake") is None, "needs cmake")
class EnginePinCheckHelperTests(unittest.TestCase):
    """The SDK's ludus_check_engine_pin() compares the selected engine with the project's CI pin."""

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.project = Path(self.temp.name) / "game"
        (self.project / "config").mkdir(parents=True)
        (self.project / "ludus_check.cmake").write_text(sdk_function("ludus_check_engine_pin"))

    def configure(self, engine_revision: str, call: str = "ludus_check_engine_pin()") -> subprocess.CompletedProcess:
        (self.project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.29)\nproject(Game NONE)\n"
            f'set(Ludus_SOURCE_REVISION "{engine_revision}")\ninclude(ludus_check.cmake)\n{call}\n')
        build = Path(self.temp.name) / "build"
        shutil.rmtree(build, ignore_errors=True)
        return subprocess.run(["cmake", "-S", str(self.project), "-B", str(build)], capture_output=True, text=True,
                              check=False, timeout=CMAKE_TIMEOUT_SECONDS)

    def test_passes_for_the_pinned_engine_and_names_both_repairs_otherwise(self) -> None:
        (self.project / "config/ludus-tools-revision.txt").write_text(OLD + "\n")
        self.assertEqual(self.configure(OLD).returncode, 0)
        failed = self.configure(NEW)
        self.assertNotEqual(failed.returncode, 0)
        message = " ".join(failed.stderr.split())
        self.assertIn(f"This project pins Ludus {OLD}", message)
        self.assertIn(f"built from {NEW}", message)
        self.assertIn("Move CI pin and repair", message)
        self.assertIn(f"--tools-ref {NEW}", message)
        self.assertIn("ludus project engine", message)
        # Another pin file can be named relative to the project.
        (self.project / "config/engine.txt").write_text(NEW + "\n")
        self.assertEqual(self.configure(NEW, "ludus_check_engine_pin(PIN_FILE config/engine.txt)").returncode, 0)

    def test_a_missing_or_malformed_pin_names_the_pin_command(self) -> None:
        missing = self.configure(OLD)
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn("does not exist", missing.stderr)
        for text in ("main\n", OLD[:12] + "\n", OLD.upper() + "\n"):
            with self.subTest(text=text):
                (self.project / "config/ludus-tools-revision.txt").write_text(text)
                failed = self.configure(OLD)
                self.assertNotEqual(failed.returncode, 0)
                self.assertIn("40-character Ludus commit", " ".join(failed.stderr.split()))


if __name__ == "__main__":
    unittest.main()
