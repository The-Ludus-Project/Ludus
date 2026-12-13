"""Regression tests for tools/check_world_demo_closure.py."""

import contextlib
import importlib.util
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("check_world_demo_closure", ROOT / "tools" / "check_world_demo_closure.py")
closure = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(closure)


class WorldDemoClosureTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.source_root = Path(self.directory.name).resolve()
        self.build_root = self.source_root / "out" / "build" / "preset"
        self.build_root.mkdir(parents=True)
        self.targets = {}
        self.units = []
        self.ninja_inputs = {}
        self.ninja_deps = {}

    def tearDown(self) -> None:
        self.directory.cleanup()

    def add_target(self, name, directory, sources=(), includes=(), dependencies=()):
        self.targets[name] = {
            "name": name,
            "id": name + "::@1",
            "paths": {"source": directory},
            "sources": [{"path": source} for source in sources],
            "compileGroups": [{"includes": [{"path": str(self.source_root / path)} for path in includes]}],
            "dependencies": [{"id": dependency + "::@1"} for dependency in dependencies],
        }
        for source in sources:
            include_flags = [flag for path in includes for flag in ("-I", str(self.source_root / path))]
            self.units.append({
                "directory": str(self.build_root),
                "file": str(self.source_root / source),
                "output": f"{directory}/CMakeFiles/{name}.dir/{Path(source).name}.o",
                "arguments": ["clang++", *include_flags, "-c", str(self.source_root / source)],
            })

    def write_tree(self, is_world_demo_on=False):
        (self.build_root / "CMakeCache.txt").write_text(
            "CMAKE_GENERATOR:INTERNAL=Ninja\n"
            f"CMAKE_MAKE_PROGRAM:FILEPATH={self.write_fake_ninja()}\n"
            f"LUDUS_EDITOR_WORLD_DEMO:BOOL={'ON' if is_world_demo_on else 'OFF'}\n", encoding="utf-8")
        reply = self.build_root / ".cmake/api/v1/reply"
        reply.mkdir(parents=True, exist_ok=True)
        entries = []
        for name, target in self.targets.items():
            (reply / f"target-{name}.json").write_text(json.dumps(target), encoding="utf-8")
            entries.append({"name": name, "id": target["id"], "jsonFile": f"target-{name}.json"})
        (reply / "codemodel-v2.json").write_text(
            json.dumps({"configurations": [{"name": "Debug", "targets": entries}]}), encoding="utf-8")
        (reply / "index-1.json").write_text(json.dumps(
            {"reply": {closure.QUERY_CLIENT: {"codemodel-v2": {"jsonFile": "codemodel-v2.json"}}}}), encoding="utf-8")
        (self.build_root / "compile_commands.json").write_text(json.dumps(self.units), encoding="utf-8")

    def write_fake_ninja(self):
        """A Ninja stand-in answering `-t inputs <target>` and `-t deps` from the fixture."""
        state = self.source_root / "ninja-state.json"
        state.write_text(json.dumps({"inputs": self.ninja_inputs, "deps": self.ninja_deps}), encoding="utf-8")
        script = self.source_root / "ninja"
        script.write_text(
            f"#!{sys.executable}\n"
            "import json, sys\n"
            f"state = json.load(open({str(state)!r}))\n"
            "tool = sys.argv[sys.argv.index('-t') + 1]\n"
            "if tool == 'inputs':\n"
            "    print('\\n'.join(state['inputs'].get(sys.argv[-1], [])))\n"
            "else:\n"
            "    for output, deps in state['deps'].items():\n"
            "        print(f'{output}: #deps {len(deps)}, deps mtime 1 (VALID)')\n"
            "        print('\\n'.join('    ' + dep for dep in deps))\n"
            "        print()\n", encoding="utf-8")
        script.chmod(0o755)
        return script

    def run_check(self, *arguments, is_world_demo_on=False):
        self.write_tree(is_world_demo_on)
        report_path = self.source_root / "report.json"
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            status = closure.main([str(self.build_root), "--source-root", str(self.source_root),
                                   "--report", str(report_path), *arguments])
        report = json.loads(report_path.read_text(encoding="utf-8")) if report_path.is_file() else {}
        return status, report, output.getvalue()

    def production_graph(self):
        """A sample-free production closure beside the configured sample targets."""
        self.add_target("ludus_graphics_renderer", "modules/graphics/renderer", ["modules/graphics/renderer/a.cpp"],
                        ["modules/graphics/renderer/include"])
        self.add_target("ludus_runtime_game_host", "modules/runtime/game_host", ["modules/runtime/game_host/b.cpp"],
                        dependencies=["ludus_graphics_renderer"])
        self.add_target("ludus_editor_application", "apps/editor", ["apps/editor/src/c.cpp"], ["apps/editor/src"])
        self.add_target("ludus_editor", "apps/editor", ["apps/editor/main.cpp"], ["apps/editor/src"],
                        ["ludus_editor_application"])
        self.add_target("ludus_world_demo_model", "apps/world_demo", ["apps/world_demo/level.cpp"],
                        ["apps/world_demo"])
        self.add_target("ludus_world_demo", "apps/world_demo", ["apps/world_demo/main.cpp"], ["apps/world_demo"],
                        ["ludus_world_demo_model"])
        self.ninja_inputs = {"ludus_editor": ["../../../apps/editor/main.cpp"]}
        self.ninja_deps = {"apps/editor/CMakeFiles/ludus_editor.dir/main.cpp.o": ["../../../apps/editor/src/c.h"]}

    def test_a_sample_free_closure_passes_and_records_its_evidence(self):
        self.production_graph()
        status, report, output = self.run_check("--require-depfiles")
        self.assertEqual(status, 0, output)
        self.assertEqual(report["violations"], [])
        self.assertEqual(report["roots"], ["ludus_editor", "ludus_editor_application", "ludus_runtime_game_host",
                                           "ludus_graphics_renderer"])
        self.assertNotIn("ludus_world_demo_model", report["closure_targets"])
        self.assertIn(["ludus_runtime_game_host", "ludus_graphics_renderer"], report["edges"])
        self.assertEqual(report["inspected"]["depfile_objects_with_inputs"], 1)
        self.assertIn("World Demo closure: OK", output)

    def test_an_injected_link_edge_names_the_root_chain_and_the_sample_target(self):
        self.production_graph()
        self.targets["ludus_runtime_game_host"]["dependencies"].append({"id": "ludus_world_demo_model::@1"})
        status, report, output = self.run_check()
        self.assertEqual(status, 1)
        kinds = {(violation["kind"], violation["target"]) for violation in report["violations"]}
        self.assertIn(("target", "ludus_world_demo_model"), kinds)
        self.assertIn(("source", "ludus_world_demo_model"), kinds)
        self.assertIn("via ludus_runtime_game_host -> ludus_world_demo_model", output)

    def test_an_injected_sample_include_names_the_translation_unit_and_header(self):
        self.production_graph()
        object_path = "modules/graphics/renderer/CMakeFiles/ludus_graphics_renderer.dir/a.cpp.o"
        self.ninja_deps[object_path] = ["../../../apps/world_demo/internal/level.h"]
        self.units[0]["arguments"][1:1] = ["-I", str(self.source_root / "apps/world_demo")]
        status, report, output = self.run_check()
        self.assertEqual(status, 1)
        self.assertIn({"kind": "depfile", "target": "ludus_graphics_renderer", "translation_unit": object_path,
                       "input": "apps/world_demo/internal/level.h", "chain": ["ludus_graphics_renderer"]},
                      report["violations"])
        self.assertIn("include-flag: ludus_graphics_renderer: modules/graphics/renderer/a.cpp uses apps/world_demo",
                      output)

    def test_custom_command_inputs_of_a_root_fail(self):
        self.production_graph()
        self.ninja_inputs["ludus_editor"].append("../../../apps/world_demo/authoring/world.schema.json")
        status, report, _ = self.run_check()
        self.assertEqual(status, 1)
        self.assertEqual(report["violations"][0]["kind"], "ninja-input")
        self.assertEqual(report["violations"][0]["input"], "apps/world_demo/authoring/world.schema.json")

    def test_the_optional_library_leaves_its_linking_roots_out_and_says_so(self):
        self.production_graph()
        self.add_target("ludus_editor_world_demo", "apps/editor", ["apps/world_demo/editor/world_demo_editor.cpp"],
                        dependencies=["ludus_world_demo_model"])
        self.targets["ludus_editor"]["dependencies"].append({"id": "ludus_editor_world_demo::@1"})
        status, report, output = self.run_check(is_world_demo_on=True)
        self.assertEqual(status, 0, output)
        self.assertNotIn("ludus_editor", report["roots"])
        self.assertIn("ludus_editor links the optional World Demo library", output)
        # Naming the root explicitly is the positive control: the check sees the sample library.
        status, report, _ = self.run_check("--root", "ludus_editor", is_world_demo_on=True)
        self.assertEqual(status, 1)
        self.assertIn(("source", "ludus_editor_world_demo"),
                      {(violation["kind"], violation["target"]) for violation in report["violations"]})

    def test_unbuilt_trees_and_missing_replies_are_reported(self):
        self.production_graph()
        self.ninja_deps = {}
        status, report, _ = self.run_check("--require-depfiles")
        self.assertEqual(status, 1)
        self.assertEqual(report["violations"][-1]["kind"], "missing-depfiles")
        for path in (self.build_root / ".cmake/api/v1/reply").iterdir():
            path.unlink()
        (self.build_root / ".cmake/api/v1/reply").rmdir()
        (self.build_root / "CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=Ninja\n", encoding="utf-8")
        output = io.StringIO()
        with contextlib.redirect_stderr(output):
            status = closure.main([str(self.build_root), "--no-ninja"])
        self.assertEqual(status, 2)
        self.assertIn("configure the tree again", output.getvalue())
        self.assertTrue((self.build_root / ".cmake/api/v1/query" / closure.QUERY_CLIENT / "codemodel-v2").is_file())


if __name__ == "__main__":
    unittest.main()
