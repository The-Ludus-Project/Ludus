"""RS5: describe one graph draft's script endpoints, attachments and repairs."""

import copy
import json
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest import mock

from ludus_tools import render_graph, render_graph_script_session as session
from ludus_tools.errors import ToolingError
from test_render_graph_bindings import FIXTURE, SCENE, WORLD, stage_project

COMMON = "graphs/Common 共用/main.lurender.json"


class ScriptSessionTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.project = Path(directory.name).resolve() / "project"
        self.fixture = json.loads(FIXTURE.read_text())
        stage_project(self.project, self.fixture)
        (self.project / "meter.luau").write_text("--!strict\napi.WriteFloat32(1, 2)\n")
        self.sidecar = self.fixture["scripts"]
        self.package = self.project / COMMON

    def describe(self, *, target=WORLD, graph="common", root=COMMON, sources=None, compile=False,
                 configuration="Default"):
        request = {"version": 1, "sidecar": json.dumps(self.sidecar), "sources": sources or {}, "graph": graph,
                   "root": root, "target": {"world": target} if target else None, "compile": compile}
        return session.describe(self.project, self.project / root, json.dumps(request).encode(),
                                configuration=configuration)

    def edit_graph(self, change):
        document = copy.deepcopy(self.fixture["root"])
        change(document["configurations"][0])
        self.package.write_bytes(render_graph.canonical_asset(document))

    def test_lists_every_bindable_endpoint_with_its_cost(self):
        result = self.describe()
        rows = {(row["producer"], row["port"], row["version"]): row for row in result["candidates"]}
        exposure = rows["Main/map", "exposure", 0]
        self.assertEqual((exposure["kind"], exposure["layout"], exposure["bytes"], exposure["authored"], exposure["pass"]),
                         ("Input", "Float32", 4, 1, "Main/draw"))
        self.assertEqual(exposure["cadences"], ["Activated", "HostFrame", "BeforeRender"])
        image = rows["Main/map", "color", 2]
        self.assertEqual((image["kind"], image["resource"], image["bytes"]), ("Export", "Main/color", 128))
        # No Accumulate node, so nothing can wait for one.
        self.assertEqual(image["cadences"], ["OnDemand", "EveryRender"])
        self.assertNotIn("unsupported", image)
        # A superseded color version is not exported and cannot be read.
        self.assertNotIn(("Main/draw", "color", 1), rows)

    def test_candidate_becomes_a_grant_the_compiler_accepts(self):
        self.edit_graph(lambda config: config.pop("script_endpoints"))
        found = next(row for row in self.describe()["candidates"] if row["port"] == "color")
        port = {key: found[key] for key in ("kind", "producer", "port", "resource", "version", "layout")}
        port.update(id="picture", access="Read", cadence="EveryRender")
        self.edit_graph(lambda config: config.update(script_endpoints={"version": 1, "ports": [port]}))
        plan = render_graph.compile_graph(self.package, configuration="Default")
        self.assertEqual(plan["script_endpoints"]["ports"], [port])

    def test_target_selects_the_active_attachment(self):
        rows = self.describe()["attachments"]
        self.assertEqual([(row["id"], row["active"]) for row in rows], [("gallery", True), ("direct", False)])
        self.assertEqual((rows[0]["bytes"], rows[0]["cadence"]), (4, "BeforeRender"))
        other = self.describe(target="title.world.json")["attachments"]
        self.assertFalse(any(row["active"] for row in other))
        self.assertEqual(other[0]["bytes"], 4)  # Still checked, so its card can show the cost.

    def test_renamed_producer_reports_a_repair_and_keeps_other_rows(self):
        def rename(config):
            next(node for node in config["nodes"] if node["id"] == "map")["id"] = "display"
            for edge in config["edges"]:
                for end in ("from", "to"):
                    edge[end] = edge[end].replace("map.", "display.")
        self.edit_graph(rename)
        with self.assertRaises(ToolingError):
            render_graph.compile_graph(self.package, configuration="Default")
        result = self.describe()
        self.assertEqual([row["port"] for row in result["endpoint_problems"]], ["gain", "image"])
        self.assertIn("Main/display", [row["producer"] for row in result["candidates"]])
        problem = result["attachments"][0]["problem"]
        self.assertEqual(problem["action"], "Rebind")
        self.assertIn("gain", problem["message"])

    def test_disabled_producer_is_named_and_returns_when_enabled(self):
        def disable(config):
            next(node for node in config["nodes"] if node["id"] == "map")["enabled"] = False
        self.edit_graph(disable)
        result = self.describe()
        self.assertEqual(result["attachments"][0]["problem"]["action"], "Rebind")
        self.assertEqual({row["port"] for row in result["endpoint_problems"]}, {"gain", "image"})
        for row in result["endpoint_problems"]:
            self.assertIn("Main/map is disabled", row["message"])
            self.assertIn("Enable the node", row["message"])
        self.edit_graph(lambda config: None)
        self.assertNotIn("problem", self.describe()["attachments"][0])

    def test_one_bad_attachment_does_not_hide_another(self):
        second = copy.deepcopy(self.sidecar["attachments"][0])
        second.update(id="missing", source="absent.luau")
        self.sidecar["attachments"].insert(0, second)
        rows = self.describe()["attachments"]
        self.assertEqual(rows[0]["problem"]["action"], "ChooseSource")
        # The first row already owns the exposure, so the second names the conflict.
        self.assertIn("overlaps", rows[1]["problem"]["message"])
        self.sidecar["attachments"][0]["targets"] = [{"scene": SCENE}]
        self.assertNotIn("problem", self.describe()["attachments"][1])

    def test_draft_source_is_used_before_the_file_exists(self):
        self.sidecar["attachments"][0]["source"] = "scripts/new.luau"
        tools = types.SimpleNamespace(paired_tools=lambda: "tools",
                                      compile_body=lambda text, tools: f"{tools}:{text}".encode())
        with mock.patch.dict(sys.modules, {"render_script_cook": tools}):
            result = self.describe(sources={"scripts/new.luau": "--!strict\r\n"}, compile=True)
        self.assertEqual(result["provider"], {"available": True})
        self.assertEqual(result["attachments"][0]["bytecode"], "dG9vbHM6LS0hc3RyaWN0Cg==")
        self.assertFalse((self.project / "scripts").exists())

    def test_type_errors_name_the_authored_line(self):
        def fail(text, tools):
            raise ValueError("Fix the callback type errors. callback.luau(4,24): TypeError: Expected number\n"
                             "callback.luau(5,1): SyntaxError: Expected 'end'")
        tools = types.SimpleNamespace(paired_tools=lambda: "tools", compile_body=fail)
        with mock.patch.dict(sys.modules, {"render_script_cook": tools}):
            source = self.sidecar["attachments"][0]["source"]
            problem = self.describe(sources={source: "--!strict\n\nlocal x"}, compile=True)["attachments"][0]["problem"]
        self.assertEqual(problem["action"], "GoToCode")
        # The compiler's second line is the wrapper's end, one past the author's last line.
        self.assertEqual(problem["sites"], [{"line": 3, "column": 24, "message": "TypeError: Expected number"},
                                            {"line": 3, "column": 1, "message": "SyntaxError: Expected 'end'"}])

    def test_missing_provider_lists_setup_commands(self):
        def missing():
            raise RuntimeError("Stale or modified S1 host tools; bootstrap again")
        with mock.patch.dict(sys.modules, {"render_script_cook": types.SimpleNamespace(paired_tools=missing)}):
            result = self.describe(compile=True)
        self.assertFalse(result["provider"]["available"])
        self.assertEqual(result["provider"]["setup"], session.SETUP)
        self.assertNotIn("problem", result["attachments"][0])

    def test_rejects_malformed_requests(self):
        for data in (b"[]", b"{}", b'{"version":2}'):
            with self.subTest(data=data), self.assertRaises(ToolingError):
                session.describe(self.project, self.package, data)


if __name__ == "__main__":
    unittest.main()
