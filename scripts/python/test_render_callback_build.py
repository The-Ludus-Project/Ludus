"""Build & Apply for C++ render callbacks: requests, reuse, repairs and what survives a failed build.

Stand-in compiler stages replace CMake. tests/sdk_consumer/verify_render_callbacks.py runs the real ones."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock

import editor_project
import editor_tool
import render_callback_build as callback_build
from test_render_callbacks import SELECTION, edit, stage

GRAPH = "common"
PRESET = "linux-clang-development"


class OperationFixture(callback_build.RenderCallbackOperation):
    """The operation without a process supervisor. Each stage writes what the real program would."""

    def __init__(self, root: Path, sdk: Path):
        self._project_path = root / "ludus.project.json"
        self._options = {"kind": SELECTION["kind"], "target": SELECTION["path"], "graph": GRAPH,
                         "configuration": SELECTION["configuration"]}
        self._writer = Mock()
        self._stage = ""
        self.stages: list[str] = []
        self.failing = ""
        self.during_build = lambda: None
        self.is_cancelled = False
        self.plan = SimpleNamespace(env={"LUDUS_SDK_PREFIX": str(sdk)}, source_dir=root, runtime_identity="one",
                                    compiler=None, cmake=["cmake"])

    def _check_cancel(self):
        if self.is_cancelled:
            raise editor_project.ProjectError("Cancelled", "cancelled")

    def _run_stage(self, stage, argv, cwd, env, code_on_fail, *, timeout=None):
        self.stages.append(stage)
        if self.failing == stage:
            raise editor_tool._StageFailed(stage, code_on_fail, None, "stopped")
        work = self._project_path.parent / ".ludus/render-callbacks" / PRESET
        if stage == "configuring":
            (work / "build").mkdir(parents=True)
            (work / "build/CMakeCache.txt").write_text("cache")
            return
        (work / "build/bin").mkdir(exist_ok=True)
        source = (self._project_path.parent / "render/callbacks/meter.cpp").read_bytes()
        for name in callback_build.PROGRAMS:
            (work / f"build/bin/callbacks_{name}{callback_build.SUFFIX}").write_bytes(name.encode() + source)
        self.during_build()

    def build(self, preset=PRESET):
        self.stages.clear()
        self._writer.reset_mock()
        result = self._execute_locked(SimpleNamespace(preset=preset), self.plan)
        self.result = result
        return self._writer.control.call_args.args[0]


class RenderCallbackBuildTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        base = Path(temporary.name).resolve()
        self.root = stage(base / "project")
        self.sdk = base / "sdk"
        helper = self.sdk / callback_build.HELPER
        helper.parent.mkdir(parents=True)
        helper.write_text("")
        (self.root / "CMakePresets.json").write_text(json.dumps(
            {"version": 6, "configurePresets": [{"name": PRESET, "generator": "Ninja"}]}))
        edit(self.root, "create-callback", id="meter", example=True, **SELECTION)
        self.operation = OperationFixture(self.root, self.sdk)
        self.generations = self.root / ".ludus/render-callbacks" / PRESET / "generations"

    def reject(self, text, code="InvalidProject", **arguments):
        with self.assertRaises(editor_project.ProjectError) as caught:
            self.operation.build(**arguments)
        self.assertIn(text, caught.exception.message)
        self.assertEqual(caught.exception.code, code)

    def test_unchanged_builds_reuse_the_tree_and_the_generation(self):
        cold = self.operation.build()
        self.assertEqual((cold["cold"], cold["reused"]), (True, False))
        self.assertEqual({path.name for path in Path(cold["path"]).iterdir()},
                         {f"worker{callback_build.SUFFIX}", f"replay{callback_build.SUFFIX}", "manifest.json"})
        again = self.operation.build()
        self.assertEqual((again["cold"], again["reused"], again["path"]), (False, True, cold["path"]))
        self.assertEqual(self.operation.stages, ["building"])
        source = self.root / "render/callbacks/meter.cpp"
        source.write_text(source.read_text() + "// changed\n")
        changed = self.operation.build()
        self.assertEqual((changed["cold"], changed["reused"]), (False, False))
        self.assertNotEqual(changed["path"], cold["path"])
        self.assertTrue(Path(cold["path"]).is_dir())
        # Another toolchain cannot use the previous cache.
        self.operation.plan.runtime_identity = "two"
        self.assertTrue(self.operation.build()["cold"])
        self.assertEqual(self.operation.stages, ["configuring", "building"])

    def test_failed_cancelled_and_superseded_builds_publish_nothing(self):
        accepted = self.operation.build()["path"]
        source = self.root / "render/callbacks/meter.cpp"
        source.write_text(source.read_text() + "// changed\n")
        self.operation.failing = "building"
        with self.assertRaises(editor_tool._StageFailed) as caught:
            self.operation.build()
        self.assertEqual(caught.exception.code, "BuildFailed")
        self.operation.failing = ""
        self.operation.during_build = lambda: source.write_text(source.read_text() + "// newer\n")
        with self.assertRaises(editor_tool._StageFailed) as caught:
            self.operation.build()
        self.assertIn("Choose Build & Apply again", caught.exception.message)
        self.operation.during_build = lambda: setattr(self.operation, "is_cancelled", True)
        with self.assertRaises(editor_project.ProjectError):
            self.operation.build()
        self.operation._writer.control.assert_not_called()
        self.assertEqual([str(path) for path in self.generations.iterdir()], [accepted])

    def test_old_generations_are_pruned(self):
        source = self.root / "render/callbacks/meter.cpp"
        for index in range(callback_build.KEPT_GENERATIONS + 2):
            source.write_text(source.read_text() + f"// {index}\n")
            latest = self.operation.build()["path"]
        self.assertEqual(len(list(self.generations.iterdir())), callback_build.KEPT_GENERATIONS)
        self.assertTrue(Path(latest).is_dir())

    def test_unavailable_setups_name_a_repair(self):
        self.reject("Select a native Debug or Development preset", preset="web-release")
        self.operation.plan.env = {}
        self.reject("Choose Project > Set Up Project", "MissingTools")
        self.operation.plan.env = {"LUDUS_SDK_PREFIX": str(self.root)}
        self.reject("predates C++ render callbacks", "MissingTools")
        self.operation.plan.env = {"LUDUS_SDK_PREFIX": str(self.sdk)}
        outside = self.root.parent / "outside"
        outside.mkdir()
        try:
            (self.root / ".ludus").symlink_to(outside, target_is_directory=True)
        except OSError:
            self.skipTest("this host cannot create links")
        self.reject("is a link")
        self.assertEqual(list(outside.iterdir()), [])

    def test_requests_need_one_complete_target(self):
        request = {"type": "request", "protocol": editor_tool.PROTOCOL_VERSION, "job": "0" * 16,
                   "operation": "build_render_callbacks", "project": str(self.root / "ludus.project.json"),
                   "kind": "world", "target": "main.world.json", "graph": GRAPH, "configuration": "Default"}

        def parse(message):
            return editor_tool._validate_request(message)
        parse(request)
        for change in ({"kind": "mesh"}, {"target": ""}, {"target": "a\nb"}, {"graph": ""}, {"configuration": None}):
            with self.subTest(change), self.assertRaises(editor_tool.ProtocolError):
                parse(request | change)
        for name in ("kind", "target", "graph", "configuration"):
            with self.subTest(name), self.assertRaises(editor_tool.ProtocolError):
                parse({key: value for key, value in request.items() if key != name})


if __name__ == "__main__":
    unittest.main()
