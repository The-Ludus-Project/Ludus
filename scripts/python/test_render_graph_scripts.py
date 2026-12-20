"""RS1 admission tests against real expanded graph outputs and WB1 project selection."""
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph, render_graph_bindings as bindings
from ludus_tools import render_graph_endpoints as endpoints, render_graph_scripts as scripts
from ludus_tools.errors import ToolingError
from test_render_graph_bindings import FIXTURE, ROOT, WORLD, stage_project


class RenderScriptTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.project = Path(temporary.name).resolve() / "project"
        fixture = json.loads(FIXTURE.read_text())
        stage_project(self.project, fixture)
        self.policy = fixture["bindings"]
        bindings.save(self.project, json.dumps(self.policy).encode())
        self.document = fixture["scripts"]
        self.attachments = self.document["attachments"]
        self.item = self.attachments[0]
        self.port = self.item["ports"][0]
        self.root = self.project / self.item["root"]
        self.asset = fixture["root"]
        self.sidecar = self.project / scripts.FILE_NAME
        self.source = self.project / self.item["source"]
        self.source.write_bytes(b"error('never evaluate metadata')")

    def resolve(self, **options):
        self.sidecar.write_text(json.dumps(self.document))
        return scripts.resolve(self.project, "world", WORLD, configuration="Default", **options)["scripts"]

    def reject(self, field, function=None):
        with self.assertRaises(ToolingError) as caught:
            (function or self.resolve)()
        error = caught.exception
        self.assertEqual(error.code, "RenderGraphScript", error)
        self.assertEqual(error.location["field"], field, error)
        self.assertIn(field, error.message)
        self.assertTrue(error.message.endswith("."), error.message)

    def compile(self):
        self.root.write_text(json.dumps(self.asset))
        return graph.compile_graph(self.root)

    def test_metadata_only_and_legacy_discovery(self):
        self.assertEqual(scripts.resolve(self.project, "world", WORLD)["scripts"]["invocations"], [])
        (self.project / bindings.FILE_NAME).unlink()
        self.attachments.pop()
        self.item["graph"] = self.item["root"]
        original = Path.open

        def checked_open(path, *args, **kwargs):
            self.assertNotEqual(path, self.source)
            return original(path, *args, **kwargs)

        with patch.object(Path, "open", checked_open), patch("subprocess.Popen", side_effect=AssertionError):
            answer = self.resolve(graph=self.item["root"])
            self.assertEqual(answer["invocations"][0]["id"], self.item["id"])
            self.assertEqual(answer, self.resolve(graph=self.item["root"]))
            self.assertEqual(self.resolve()["invocations"], [])
            self.assertNotIn("scripts", bindings.resolve(self.project, "world", WORLD))

    def test_explicit_targets_and_order(self):
        self.item["targets"] = scripts.ALL_ELIGIBLE
        second = self.attachments[1]
        second.update(graph=self.item["graph"], root=self.item["root"], targets=[{"world": WORLD}])
        self.assertEqual([row["id"] for row in self.resolve()["invocations"]], ["gallery", "direct"])
        other = scripts.resolve(self.project, "world", "third.world.json")
        self.assertEqual([row["id"] for row in other["scripts"]["invocations"]], ["gallery"])
        self.item["targets"] = [{"scene": "source/single-slit.luscene.json"}]
        self.reject("attachments[0].targets[0]")

    def test_invalid_metadata_never_widens_grants(self):
        for field, wrong in (("targets", []), ("targets", "*"), ("root", "../escape"),
                             ("source", "../meter.luau"), ("source", "Meter.luau"),
                             ("configuration", "bad config"), ("ports", [])):
            with self.subTest(field=field), patch.dict(self.item, {field: wrong}):
                self.reject("attachments[0]." + field)
        with patch.dict(self.document, version=True):
            self.reject("version")
        with patch.dict(self.item, id="Direct"):
            self.reject("attachments[1].id")
        for data in (b'{"version":1,"version":1,"attachments":[]}', b" " * (scripts.MAX_BYTES + 1)):
            self.sidecar.write_bytes(data)
            self.reject("document", lambda: scripts.resolve(self.project, "world", WORLD))

    def test_implicit_grants_and_unknown_graphs_are_rejected(self):
        self.item["targets"] = scripts.ALL_ELIGIBLE
        with patch.dict(self.item, graph="missing"):
            self.reject("attachments[0].graph")
        with patch.dict(self.item, configuration="missing"):
            self.reject("attachments[0].configuration")
        del self.asset["configurations"][0]["script_endpoints"]
        self.assertNotIn("script_endpoints", self.compile())
        self.reject("attachments[0].ports[0].id")

    def test_aggregate_transfer_budget_and_scalar_alias(self):
        self.attachments.append(dict(self.item, id="second"))
        self.reject("attachments[2].ports[0]")
        self.attachments.pop()
        image = self.attachments[1]["ports"][0]
        self.attachments[1] = dict(self.item, id="snapshot", ports=[image])
        with patch.object(endpoints, "MAX_TRANSFER_BYTES", 128):
            self.reject("attachments[1].ports")

    def test_script_and_sidecar_cannot_escape(self):
        outside = self.source.rename(self.project.parent / "meter.luau")
        try:
            self.source.symlink_to(outside)
        except OSError as error:
            self.skipTest(str(error))
        self.reject("attachments[0].source")
        self.sidecar.unlink()
        self.sidecar.symlink_to(outside)
        self.reject("document", lambda: scripts.resolve(self.project, "world", WORLD))

    def test_request_pins_each_field_and_rejects_mixed_phases(self):
        for field, wrong in (("id", "other"), ("access", "Read"), ("producer", "Main/other"),
                             ("cadence", "HostFrame"), ("port", "samples"), ("layout", "UInt32"),
                             ("version", True)):
            with self.subTest(field=field), patch.dict(self.port, {field: wrong}):
                self.reject("attachments[0].ports[0]." + field)
        self.item["ports"].append(self.attachments[1]["ports"][0])
        self.reject("attachments[0].ports[1].cadence")

    def test_only_retained_exact_producers_and_final_export(self):
        config = self.asset["configurations"][0]
        declaration = config["script_endpoints"]
        gain, image = declaration["ports"]
        with patch.dict(declaration, version=2):
            self.reject("script_endpoints.version", self.compile)
        with patch.dict(image, id="Gain"):
            self.reject("script_endpoints.ports[1].id", self.compile)
        with patch.dict(gain, layout="UInt32"):
            self.reject("script_endpoints.ports[0].port", self.compile)
        for changes, field in (({"producer": "Main/absent"}, "producer"),
                               ({"version": 1}, "version"),
                               ({"cadence": "AfterAccumulation"}, "cadence"),
                               ({"producer": "Main/draw", "version": 1}, "resource"),
                               ({"layout": {"format": "RGBA16Float", "extent": [8, 4]}}, "layout"),
                               ({"layout": {"format": "RGBA8Unorm", "extent": [16384, 16384]}}, "layout.extent")):
            with self.subTest(changes=changes), patch.dict(image, changes):
                self.reject("script_endpoints.ports[1]." + field, self.compile)
        with patch.dict(config["edges"][-2], {"from": "map.color"}):
            with self.assertRaisesRegex(ToolingError, "[Cc]ycle"):
                self.compile()

    def test_nested_instance_path_is_not_a_library_id_or_short_name(self):
        self.asset = graph._root_asset("offscreen")
        (self.root.parent / "rasterize.lurender.json").write_bytes(graph.canonical_asset(graph._raster_asset()))
        port = self.attachments[1]["ports"][0]
        port.update(producer="Main/raster/draw", version=1, layout={"format": "RGBA8Unorm", "extent": [640, 480]})
        self.asset["configurations"][0]["script_endpoints"] = {"version": 1, "ports": [port]}
        self.assertEqual(self.compile()["script_endpoints"]["ports"], [port])
        for wrong in ("Main/draw", "Main/other/draw", "RasterizeGraph/draw"):
            with self.subTest(wrong=wrong), patch.dict(port, producer=wrong):
                self.reject("script_endpoints.ports[0].producer", self.compile)

    def test_persistent_ranges_and_writer_aliases(self):
        self.policy["targets"][1]["default"]["configuration"] = "Default"
        bindings.save(self.project, json.dumps(self.policy).encode())
        self.asset = json.loads((ROOT / "tests/sdk_consumer/rg2/ordered_ray/main.lurender.json").read_text())
        layout = {"stride": 8, "fields": [{"id": "value", "type": "Float32"}, {"id": "index", "type": "UInt32"}]}
        write = dict(id="seed", kind="Buffer", producer="Main/history", port="buffer", resource="Main/history",
                     version=0, offset=8, count=4, access="Write", layout=layout, cadence="BeforeRender")
        read = dict(write, id="result", producer="Main/shade", port="history", access="Read", version=3, cadence={"every": 4})
        ports = [write, read, dict(write, id="alias")]
        self.asset["configurations"][0]["script_endpoints"] = {"version": 1, "ports": ports}
        self.compile()
        self.item["ports"] = [dict(write, count=2)]
        self.attachments[1:] = [dict(self.item, id="other", ports=[dict(ports[2], offset=24, count=2)]),
                                dict(self.item, id="snapshot", ports=[read])]
        self.assertEqual([entry["bytes"] for entry in self.resolve()["invocations"]], [16, 16, 32])
        for changes, field in (({"offset": 16}, "ports[0]"), ({"offset": 0}, "ports[0].offset"),
                               ({"offset": 25}, "ports[0].offset"), ({"count": 3}, "ports[0].offset"),
                               ({"count": 0}, "ports[0].count"), ({"count": 2**64}, "ports[0].count")):
            with self.subTest(changes=changes), patch.dict(self.attachments[1]["ports"][0], changes):
                self.reject("attachments[1]." + field)
        with patch.dict(read, count=12288):
            self.reject("script_endpoints.ports[1].count", self.compile)
        with patch.dict(read, version=2):
            self.reject("script_endpoints.ports[1].version", self.compile)
        incompatible = deepcopy(layout)
        incompatible["fields"][0]["type"] = "Int32"
        with patch.dict(read, layout=incompatible):
            self.reject("script_endpoints.ports[1].layout", self.compile)
        with patch.dict(read, cadence={"every": endpoints.MAX_INTERVAL + 1}):
            self.reject("script_endpoints.ports[1].cadence.every", self.compile)


if __name__ == "__main__":
    unittest.main()
