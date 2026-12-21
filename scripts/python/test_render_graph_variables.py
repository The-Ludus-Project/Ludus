"""Native-header fixture and project metadata acceptance at the RS1 boundary."""
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph_scripts as scripts
from ludus_tools import render_variable_header
from ludus_tools.errors import ToolingError
from test_render_graph_bindings import WORLD, SCENE
from test_render_variables import request, resolve, stage


class RenderVariableTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve() / "project"
        self.document = stage(self.root)
        self.rows = self.document["variables"]
        self.reader, self.writer, self.derived = self.document["attachments"]
        self.path = self.root / scripts.FILE_NAME

    def save(self, apply=True):
        return scripts.save(self.root, json.dumps(self.document).encode(), apply=apply)

    def reject(self, field):
        with self.assertRaises(ToolingError) as caught:
            self.save()
        error = caught.exception
        self.assertEqual(error.code, "RenderGraphScript", error)
        self.assertEqual(error.location["field"], field, error)
        self.assertTrue(error.details["repair"])

    def test_normalization_move_rename_and_grants(self):
        preview = self.save(False)
        self.assertFalse(self.path.exists())
        self.assertEqual(preview, self.save())
        self.document = preview
        original = self.path.read_bytes()
        self.assertEqual(self.save(), preview)
        self.assertEqual(original, self.path.read_bytes())
        expected = resolve(self.root)
        plan = expected["variables"]
        self.assertEqual(plan["order"], [1, 2, 0])
        self.assertEqual(next(row for row in plan["slots"] if row["id"] == "v8")["owner"], "owner.cpp")
        self.assertEqual(expected["invocations"][0]["bindings"][0], {"slot": 0, "access": "Read"})
        self.assertEqual(expected["invocations"][0]["bytes"], 4)
        self.root = self.root.rename(self.root.with_name("moved"))
        self.assertEqual(resolve(self.root), expected)
        self.document["variables"][0]["name"] = "New label"
        self.document["variables"].reverse()
        self.save()
        self.assertEqual(render_variable_header.generate(resolve(self.root)), render_variable_header.generate(expected))
        self.assertNotIn("variables", scripts.resolve(self.root, "world", "third.world.json")["scripts"])
        self.assertNotIn("variables", scripts.resolve(self.root, "world", WORLD)["scripts"])

    def test_shared_root_and_direct_scene_do_not_inherit_other_targets(self):
        for attachment in self.document["attachments"]:
            attachment["targets"] = [{"world": WORLD}, {"world": "third.world.json"}]
        self.save()
        shared = scripts.resolve(self.root, "world", "third.world.json")["scripts"]
        self.assertEqual(shared["variables"], resolve(self.root)["variables"])
        self.assertNotIn("variables", scripts.resolve(self.root, "scene", SCENE)["scripts"])
        for attachment in self.document["attachments"]:
            attachment.update(targets=[{"scene": SCENE}], graph="study", root="graphs/Alpha/main.lurender.json")
        self.save()
        direct = scripts.resolve(self.root, "scene", SCENE)["scripts"]
        self.assertEqual(direct["variables"]["slots"], shared["variables"]["slots"])
        self.assertNotIn("variables", resolve(self.root))

    def test_no_provider_open_and_atomic_rejection(self):
        self.save()
        original = self.path.read_bytes()
        source = self.root / "owner.cpp"
        source.write_text("// ludus-variable-v1 {invalid}")
        original_open = Path.open

        def checked_open(path, *args, **kwargs):
            self.assertNotIn(path, (source, self.root / "meter.luau"))
            return original_open(path, *args, **kwargs)

        with patch.object(Path, "open", checked_open), patch("subprocess.Popen", side_effect=AssertionError):
            self.assertIn("variables", resolve(self.root))
        self.reject("sources[0].path")
        source.write_text("// ludus-variable-v1 " + json.dumps(self.rows[0]))
        self.reject("sources[0].variables[0].id")
        self.assertEqual(original, self.path.read_bytes())

    def test_schema_identity_and_access(self):
        for changes, field in (({"id": "V1"}, "variables[1].id"), ({"name": "target"}, "variables[1].name"),
                               ({"default": True}, "variables[0].default"), ({"owner": "other"}, "variables[0]"),
                               ({"bounds": [2, 4]}, "variables[0].bounds"), ({"readers": []}, "attachments[0].bindings[0].access"),
                               ({"writer": "gallery"}, "attachments[1].bindings[0].access")):
            with self.subTest(changes=changes), patch.dict(self.rows[0], changes):
                self.reject(field)
        for key, value in (("unit", "m"), ("type", "Float64"), ("scope", "Target"), ("access", "Write"), ("id", "gone")):
            with self.subTest(key=key), patch.dict(self.reader["bindings"][0], {key: value}):
                self.reject("attachments[0].bindings[0]" + ("" if key == "id" else "." + key))
        with patch.dict(self.document, version=1):
            self.reject("document")
        with patch.dict(self.rows[7], carry={"from": "v2", "missing": "Keep"}):
            self.reject("v7.carry")

    def test_missing_producer_and_cycle(self):
        with patch.dict(self.reader, targets=scripts.ALL_ELIGIBLE):
            self.reject("v5")
        with patch.dict(self.writer, targets=[{"world": "third.world.json"}]):
            self.reject("v5")
        first = self.rows[0]
        first.update(writer="gallery", readers=["producer"])
        self.reader["bindings"][0]["access"] = "Write"
        self.writer["bindings"][0]["access"] = "Read"
        self.reject("bindings")

    def test_phase_and_scope_require_explicit_carry(self):
        with patch.dict(self.writer, cadence="OnDemand"):
            self.reject("v0")
        # The reader wants to publish a split-view result to the whole session.
        self.rows[0].update(writer="gallery", readers=[])
        self.reader["bindings"][0]["access"] = "Write"
        self.writer["bindings"].pop(0)
        self.reject("v0")

    def test_dependency_schedule_and_reverse_edges(self):
        self.save()
        plan = resolve(self.root)["variables"]
        channels = plan["channels"]
        self.assertEqual(channels, sorted(channels))
        self.assertIn("entity:lamp:Light.Wavelength", channels)
        self.assertIn("collection:AnyGeometry:Membership", channels)
        self.assertIn("setting:integral.samples", channels)
        number = {key: i for i, key in enumerate(channels)}
        position = {entry["invocation"]: p for p, entry in enumerate(plan["schedule"])}
        derived = plan["schedule"][position[2]]
        self.assertEqual(derived["trigger"], "InputsChanged")
        self.assertEqual(derived["previous"], [number["variable:w1"]])
        self.assertEqual(derived["outputs"], sorted([number["variable:w0"], number["variable:w1"]]))
        self.assertNotIn(number["variable:w1"], derived["inputs"])
        self.assertEqual(plan["schedule"][position[0]]["trigger"], "BeforeRender")
        # Only current-version reads create reverse edges: camera or history edits wake nobody else.
        self.assertEqual(plan["dependents"][number["entity:slit:Placement"]], [position[2]])
        self.assertEqual(plan["dependents"][number["variable:w0"]], [position[0]])
        self.assertEqual(plan["dependents"][number["variable:w1"]], [])
        header = render_variable_header.generate(resolve(self.root))
        self.derived["watch"].reverse()
        self.rows.reverse()
        self.rows[0]["name"] = "Renamed power"
        self.save()
        self.assertEqual(render_variable_header.generate(resolve(self.root)), header)
        self.assertIn("Trigger::InputsChanged", header)

    def test_backward_edges_cycles_and_feedback(self):
        integral = next(row for row in self.rows if row["id"] == "w0")
        history = next(row for row in self.rows if row["id"] == "w1")
        target = next(row for row in self.rows if row["id"] == "v1")
        # A derived value cannot read a render result: it would run first.
        with patch.dict(target, readers=["gallery", "integral"]):
            self.derived["bindings"].append(request(target, "Read"))
            self.reject("v1")
            self.derived["bindings"].pop()
        residual = dict(integral, id="w2", name="Residual", writer="residual", readers=["integral"])
        self.rows.append(residual)
        consumer = dict(self.derived, id="residual", watch=[{"host": "Seed"}],
                        bindings=[request(integral, "Read"), request(residual, "Write")])
        self.document["attachments"].append(consumer)
        integral["readers"].append("residual")
        self.save()
        self.derived["bindings"].append(request(residual, "Read"))
        with self.assertRaises(ToolingError) as caught:
            self.save()
        self.assertIn("integral -> residual -> integral", caught.exception.message)
        # Prior-version feedback breaks the cycle only with an initial value.
        self.derived["bindings"][-1]["access"] = "Previous"
        self.reject("attachments[2].bindings[3].access")
        residual["default"] = 0.0
        self.save()
        self.derived["bindings"].append(request(residual, "Read"))
        self.reject("attachments[2].bindings[4].access")
        self.derived["bindings"].pop()
        with patch.dict(history, default=None):
            self.reject("attachments[2].bindings[2].access")
        with patch.dict(history, readers=[]):
            self.reject("attachments[2].bindings[2].access")

    def test_watched_sources_are_closed(self):
        for source, field in (({"collection": "AnyCamera", "changes": ["Membership"]}, "watch[0].collection"),
                              ({"entity": "slit", "changes": ["Membership"]}, "watch[0].changes[0]"),
                              ({"entity": "slit", "changes": ["Topology", "Topology"]}, "watch[0].changes[1]"),
                              ({"collection": {"components": ["Mesh", "mesh"]}, "changes": ["Topology"]},
                               "watch[0].collection.components[1]"),
                              ({"entity": "lamp", "component": "Light", "fields": []}, "watch[0].fields"),
                              ({"host": "Clock"}, "watch[0].host"), ({"world": "slit"}, "watch[0]"),
                              ({"setting": "bad id"}, "watch[0].setting")):
            with self.subTest(source=source), patch.dict(self.derived, watch=[source]):
                self.reject("attachments[2]." + field)
        with patch.dict(self.derived, watch=[{"host": "Time"}, {"host": "Time"}]):
            self.reject("attachments[2].watch")
        with patch.dict(self.derived, watch=[]):
            self.reject("integral")
        with patch.dict(self.derived, cadence="Sometimes"):
            self.reject("attachments[2]")
        with patch.dict(self.reader, watch=[{"host": "Time"}]):
            self.reject("attachments[0]")
        with patch.dict(self.derived, cadence="RunOnce"):
            # The render cannot consume an explicit run's result in another phase.
            self.reject("w0")
            self.reader["bindings"].pop()
            self.save()
            entry = resolve(self.root)["variables"]["schedule"][1]
            self.assertEqual((entry["invocation"], entry["trigger"]), (2, "RunOnce"))

    def test_draft_write_failure_keeps_previous_file(self):
        self.save()
        original = self.path.read_bytes()
        self.rows[0]["name"] = "New name"
        with patch("os.replace", side_effect=OSError("read only")):
            self.reject("document")
        self.assertEqual(self.path.read_bytes(), original)

    def test_limits_and_closed_shapes(self):
        for kind, value, field in (("UInt64", 2**64, "default"), ("Int8", -129, "default"),
                                   ("Float32", 1e100, "default"), ("Boolean", 1, "default"),
                                   ({"array": "Float64", "capacity": 1}, [0, 1], "default"),
                                   ({"array": {"array": "UInt64", "capacity": 256}, "capacity": 256}, [], "type"),
                                   ({"vector": "Int32", "length": 3}, [0, 0], "default"),
                                   ({"record": [{"id": "a", "type": "Boolean"}]}, {"b": False}, "default")):
            with self.subTest(kind=kind):
                row = deepcopy(self.rows[0])
                row.pop("bounds", None)
                row.update(type=kind, default=value)
                self.rows[0] = row
                self.reject("variables[0]." + field)
        with patch.dict(self.document, variables=self.rows * 10):
            self.reject("variables")


if __name__ == "__main__":
    unittest.main()
