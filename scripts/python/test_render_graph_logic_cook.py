"""RS6 shipping rules, cooked logic payloads and package checks, without shader or Luau tools."""
from copy import deepcopy
import json
from pathlib import Path
import struct
import tempfile
import unittest

from ludus_tools import render_callbacks as callbacks, render_graph, render_graph_binding_cook as bound
from ludus_tools import render_graph_bindings as bindings, render_graph_build as build
from ludus_tools import render_graph_execution as execution, render_graph_scripts as scripts
from ludus_tools import render_graph_strip as strip, render_logic_cook as logic, render_script_compiler as compiler
from ludus_tools.errors import ToolingError
from ludus_tools.package_verify import inventory
from test_render_graph_binding_cook import FakeRootCompiler
from test_render_graph_bindings import FIXTURE, WORLD, stage_project

TITLE = "title.world.json"
PROFILE = "ab" * logic.DIGEST_BYTES


def variable(identity, scope, readers, writer, default=0.0, **fields):
    return {"id": identity, "namespace": "Look", "name": identity, "type": "Float32", "scope": scope,
            "default": default, "readers": readers, "writer": writer, **fields}


def request(row, access):
    return {"id": row["id"], "type": row["type"], "scope": row["scope"], "unit": row.get("unit", ""), "access": access}


def stage(root):
    """One graph shared by two Worlds: a displayed image, and a diagnostic image that only a script reads."""
    fixture = json.loads(FIXTURE.read_text())
    config, night = fixture["root"]["configurations"]
    night.update(nodes=deepcopy(config["nodes"]), edges=deepcopy(config["edges"]))
    nodes = {node["id"]: node for node in config["nodes"]}
    config["nodes"] += [
        dict(nodes["color"], id="probe", extent=[4, 2]), dict(nodes["depth"], id="probe_depth", extent=[4, 2]),
        dict(nodes["camera"], id="probe_camera"), dict(nodes["draw"], id="probe_draw"),
        {"id": "diagnostic", "kind": "Export", "type": "ColorTexture"}]
    config["edges"] += [{"from": source, "to": target} for source, target in (
        ("probe.texture", "probe_camera.target"), ("probe_camera.view", "probe_draw.view"),
        ("scene.scene", "probe_draw.scene"), ("probe_depth.texture", "probe_draw.depth"),
        ("probe.texture", "probe_draw.color"), ("probe_draw.color", "diagnostic.texture"))]
    gain, image = config["script_endpoints"]["ports"]
    image["cadence"] = "EveryRender"
    probe = dict(image, id="probe", producer="Main/probe_draw", version=1, resource="Main/probe",
                 layout={"format": "RGBA8Unorm", "extent": [4, 2]})
    config["script_endpoints"]["ports"].append(probe)
    stage_project(root, fixture)
    policy = {"version": 1, "graphs": {"common": fixture["bindings"]["graphs"]["common"]},
              "shared": {"allowed": ["common"], "default": {"graph": "common", "configuration": "Default"}},
              "targets": []}
    bindings.save(root, json.dumps(policy).encode())
    render_graph.new_workspace(root.parent / "template", renderer_static=True, profiles=["metal"])
    (root / policy["graphs"]["common"]).with_name("main.lushader.json").write_bytes(
        (root.parent / "template/main.lushader.json").read_bytes())
    measured = variable("measured", "Render", ["meter"], "meter", default=None)
    history = variable("history", "Target", ["exposure"], None, 0.5, carry={"from": "measured", "missing": "Keep"})
    trail = variable("trail", "Target", ["debug"], "debug")
    base = {"targets": scripts.ALL_ELIGIBLE, "graph": "common", "root": policy["graphs"]["common"],
            "configuration": "Default"}
    for name in ("exposure", "meter", "debug"):
        (root / f"{name}.luau").write_text(f"--!strict\n-- {name}\n")
    return {"version": 2, "variables": [measured, history, trail], "sources": [], "attachments": [
        {**base, "id": "exposure", "source": "exposure.luau", "ports": [gain], "bindings": [request(history, "Read")]},
        {**base, "id": "meter", "source": "meter.luau", "ports": [image], "bindings": [request(measured, "Write")]},
        {**base, "id": "debug", "source": "debug.luau", "ports": [probe], "purpose": "Development",
         "bindings": [request(trail, "Previous"), request(trail, "Write")]}]}


class RootCompiler(FakeRootCompiler):
    """The shared fake build, with the real plan stripping and script interface."""

    def __init__(self, root):
        super().__init__()
        self.root = root
        self.plans = {}

    def __call__(self, *, manifest, configurations, dropped_exports=None, **options):
        answer = super().__call__(manifest=manifest, configurations=configurations, **options)
        source = Path(manifest).with_name("main.lurender.json")
        for item in configurations:
            plan = strip.strip_exports(render_graph.compile_graph(source, configuration=item),
                                       (dropped_exports or {}).get(item, ()))
            self.plans[item] = plan
            artifact = answer["artifacts"][item]
            artifact["script_interface"] = execution.script_interface(plan)
            artifact["runtime"].write_bytes(artifact["runtime"].read_bytes() + build.encoded(sorted(plan["resources"])))
        return answer


class RenderLogicTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name).resolve()
        self.root = self.base / "project"
        self.document = stage(self.root)
        self.rows = {item["id"]: item for item in self.document["attachments"]}
        self.compiler = RootCompiler(self.root)
        self.compiled = []

    def provider(self):
        def compile_source(text):
            self.compiled.append(text)
            return b"\x06" + text.encode()
        return compile_source, PROFILE

    def cook(self, *, is_shipping=False, output="cooked", worlds=(WORLD, TITLE), **options):
        (self.root / scripts.FILE_NAME).write_text(json.dumps(self.document))
        return bound.cook(project=self.root, output=self.base / output, worlds=worlds, root_compiler=self.compiler,
                          script_compiler=self.provider, is_shipping=is_shipping, **options)

    def reject(self, text, call, code=None):
        with self.assertRaises(ToolingError) as caught:
            call()
        self.assertIn(text, caught.exception.message)
        if code is not None:
            self.assertEqual(caught.exception.code, code)

    def payload(self, result):
        manifest = bound.verify_package(result["package"])
        name, record = next(iter(manifest["logic"].items()))
        return manifest, record, (Path(result["package"]) / record["path"]).read_bytes()

    def test_worlds_share_one_payload_and_bytes_are_deterministic(self):
        result = self.cook()
        manifest, record, data = self.payload(result)
        self.assertEqual((manifest["version"], manifest["flavor"], len(manifest["logic"])), (2, "development", 1))
        choices = {choice["logic"] for row in manifest["targets"] for choice in row["choices"]}
        self.assertEqual(choices, {None, build.digest(data)} if None in choices else {build.digest(data)})
        self.assertEqual(sorted(manifest["scripts"]),
                         ["debug.luau", "exposure.luau", scripts.FILE_NAME, "meter.luau"])
        self.assertEqual(self.cook(output="again")["identity"], result["identity"])
        header = logic.read_header(data)
        self.assertEqual((header["operations"], header["registry"], header["profile"]), (3, None, PROFILE))
        self.assertEqual(header["artifact"], record["artifact"])

    def test_shipping_removes_the_development_script_with_its_pass_variable_and_names(self):
        self.cook()
        development = self.compiler.plans["Default"]
        self.compiled.clear()
        result = self.cook(is_shipping=True, output="shipping")
        shipped = self.compiler.plans["Default"]
        self.assertEqual(result["stripped_exports"], 1)
        self.assertEqual(sorted(set(development["resources"]) - set(shipped["resources"])),
                         ["Main/probe", "Main/probe_depth"])
        self.assertEqual({item["id"] for item in development["passes"]} - {item["id"] for item in shipped["passes"]},
                         {"Main/probe_draw", "Main/diagnostic"})
        # Every remaining pass is unchanged, so the presented image is too.
        original = {item["id"]: item for item in development["passes"]}
        for item in shipped["passes"]:
            self.assertEqual(item, original[item["id"]])
        manifest, _, data = self.payload(result)
        self.assertEqual((manifest["flavor"], logic.read_header(data)["operations"]), ("shipping", 2))
        self.assertNotIn("debug.luau", manifest["scripts"])
        self.assertFalse(any("-- debug" in text for text in self.compiled))
        for text in (b"debug", b"trail", b"exposure.luau", b"meter.luau", b"history"):
            self.assertNotIn(text, data.replace(b"-- exposure", b"").replace(b"-- meter", b""))

    def test_a_required_script_cannot_depend_on_a_removed_one(self):
        self.rows["exposure"]["bindings"].append(request(self.document["variables"][2], "Previous"))
        self.document["variables"][2]["readers"].append("exposure")
        self.cook()
        self.reject("shipping removes debug, which produces trail", lambda: self.cook(is_shipping=True))
        # The same rule covers a value that reaches a retained script through a carry.
        self.rows["exposure"]["bindings"].pop()
        self.rows["meter"]["purpose"] = "Development"
        self.reject("shipping removes meter, which produces measured", lambda: self.cook(is_shipping=True))

    def test_undeclared_resources_and_unsupported_values_are_rejected(self):
        port = self.rows["meter"]["ports"][0]
        self.rows["meter"]["ports"] = [dict(port, id="hidden")]
        self.reject("undeclared endpoint hidden", self.cook)
        self.rows["meter"]["ports"] = [port]
        row = self.document["variables"][0]
        self.document["variables"][1]["type"] = row["type"] = "Float64"
        for item in ("exposure", "meter"):
            self.rows[item]["bindings"][0]["type"] = "Float64"
        self.reject("A Luau script writes Float32 or UInt32", self.cook, "RenderLogicUnsupported")
        self.rows["debug"]["cadence"] = "RunOnce"
        self.reject("missing or unknown fields", self.cook)

    def test_sources_and_payloads_that_changed_are_rejected(self):
        result = self.cook()
        identity = result["identity"]
        original = self.provider

        def changing():
            compile_source, profile = original()

            def change(text):
                if "-- meter" in text:
                    (self.root / "meter.luau").write_text("--!strict\n-- edited\n")
                return compile_source(text)
            return change, profile
        self.provider = changing
        self.reject("meter.luau changed", self.cook, "RenderGraphBindingCookStale")
        package = Path(result["package"])
        self.assertEqual(bound.current_package(self.base / "cooked")["identity"], identity)
        manifest = json.loads((package / bound.MANIFEST).read_bytes())
        record = next(iter(manifest["logic"].values()))
        path = package / record["path"]
        data = path.read_bytes()
        path.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
        self.reject("is damaged", lambda: bound.verify_package(package))
        # A payload of the other flavor is refused even when the inventory was edited to match it.
        other = bytearray(data)
        struct.pack_into("<I", other, 12, 1)
        path.unlink()
        name = build.digest(bytes(other))
        renamed = f"{bound.LOGIC}/{name}{logic.SUFFIX}"
        (package / renamed).write_bytes(other)
        text = json.dumps(manifest).replace(Path(record["path"]).stem, name)
        (package / bound.MANIFEST).write_text(text)
        self.reject("cooked for another graph or build", lambda: bound.verify_package(package))

    def test_projects_without_active_scripts_keep_the_first_table(self):
        self.document["attachments"] = []
        self.document["variables"] = []
        result = self.cook()
        manifest = bound.verify_package(result["package"])
        self.assertEqual((manifest["version"], result["logic"]), (1, 0))
        self.assertNotIn("logic", manifest["targets"][0]["choices"][0])

    def test_the_first_sidecar_version_gets_a_schedule(self):
        self.document = {"version": 1, "attachments": [
            {key: value for key, value in item.items() if key != "bindings"} for item in self.document["attachments"]]}
        manifest, record, _ = self.payload(self.cook())
        self.assertEqual((manifest["version"], record["operations"]), (2, 3))
        _, record, _ = self.payload(self.cook(is_shipping=True, output="shipping"))
        self.assertEqual(record["operations"], 2)

    def test_purpose_is_strict_and_leaves_existing_answers_unchanged(self):
        item = self.rows["debug"]
        item["purpose"] = "Sometimes"
        self.reject("unknown purpose", self.cook)
        del item["purpose"]
        (self.root / scripts.FILE_NAME).write_text(json.dumps(self.document))
        answer = scripts.resolve(self.root, "world", WORLD, configuration="Default")
        self.assertFalse(any("purpose" in row for row in answer["scripts"]["invocations"]))

    def test_a_world_field_starts_from_the_value_its_world_draws(self):
        light = variable("light", "Target", ["exposure"], None, 1.0,
                         field={"entity": "sun", "component": "light", "field": "intensity"})
        self.document["variables"].append(light)
        self.rows["exposure"]["bindings"].append(request(light, "Read"))
        world = json.loads((self.root / WORLD).read_text())
        sun = next(entity for entity in world["entities"] if entity["id"] == "sun")
        self.assertEqual(sun["components"]["light"]["intensity"], 3)
        manifest, _, data = self.payload(self.cook())
        self.assertIn(WORLD, manifest["scripts"])
        self.assertEqual(len(manifest["logic"]), 1)
        self.assertIn(struct.pack("<f", 3), data)
        # Another value in one World gives that World its own payload.
        sun["components"]["light"]["intensity"] = 7.5
        (self.root / WORLD).write_text(json.dumps(world))
        manifest = bound.verify_package(self.cook(output="edited")["package"])
        self.assertEqual(len(manifest["logic"]), 2)
        # An absent object keeps the declared default; an unusable value is an error.
        sun["id"] = "moon"
        (self.root / WORLD).write_text(json.dumps(world))
        self.assertEqual(len(bound.verify_package(self.cook(output="absent")["package"])["logic"]), 2)
        sun.update(id="sun")
        light["bounds"] = [0, 5]
        (self.root / WORLD).write_text(json.dumps(world))
        self.reject("outside the variable's bounds", lambda: self.cook(output="bounds"))
        for change in ({"writer": "debug"}, {"scope": "View"}, {"default": None}, {"type": "Int64", "default": 1}):
            with self.subTest(change=change):
                row = {**light, **change}
                self.document["variables"][-1] = row
                self.rows["exposure"]["bindings"][-1] = request(row, "Read")
                self.reject("variables[3].", self.cook)

    def test_the_native_registry_of_a_shipping_build_matches_the_cooked_plan(self):
        source = self.root / "render.cpp"
        source.write_text("// ludus_render::native::Evaluate\n")
        level = variable("level", "Target", [], "native")
        self.document["variables"].append(level)
        native = {**self.rows["meter"], "id": "native", "source": "render.cpp", "ports": [], "cadence": "HostFrame",
                  "bindings": [request(level, "Write")]}
        self.document["attachments"].append(native)
        digests = set()
        for is_shipping in (False, True):
            _, record, _ = self.payload(self.cook(is_shipping=is_shipping, output=str(is_shipping)))
            plan = callbacks.write(self.root, self.base / f"generated{is_shipping}", "world", WORLD, graph="common",
                                   configuration="Default", is_shipping=is_shipping)
            self.assertEqual(record["registry"], plan["digest"])
            digests.add(record["registry"])
        self.assertEqual(len(digests), 2)

    def test_a_world_release_ships_only_logic_its_player_runs(self):
        from ludus_tools import world_release as release
        (self.root / release.START_FILE).write_text(json.dumps(dict(
            version=1, world=TITLE, spawn="entry", controller="firstPerson", renderer="raster")))

        def package(name, *features):
            (self.root / scripts.FILE_NAME).write_text(json.dumps(self.document))
            scratch = self.base / f"{name}-scratch"
            scratch.mkdir()
            record = release.package_bound_graph(
                root=self.root, start=release.read_start(self.root), payload=self.base / name, scratch=scratch,
                features=[release.SDK_FEATURE, release.BOUND_GRAPH_FEATURE, *features],
                root_compiler=self.compiler, script_compiler=self.provider)
            return self.base / name / release.BOUND_GRAPHS, record

        self.reject(release.RENDER_LOGIC_FEATURE, lambda: package("old"), "SdkIncompatible")
        table, record = package("shipped", release.RENDER_LOGIC_FEATURE)
        manifest = bound.verify_package(table)
        self.assertEqual((manifest["flavor"], len(manifest["logic"])), ("shipping", 1))
        self.assertEqual([row["path"] for row in manifest["targets"]], [TITLE])
        self.assertFalse(list(table.rglob("*.luau")))
        for path in table.rglob("*"):
            if path.is_file() and path.name != bound.MANIFEST:
                self.assertNotIn(b"debug", path.read_bytes(), path)
        digests = {entry["path"]: entry["sha256"] for entry in inventory(self.base / "shipped")}
        release._verify_bound_graph(self.base / "shipped", TITLE, record, digests)

        # The prebuilt player links no project code.
        (self.root / "render.cpp").write_text("// ludus_render::native::Evaluate\n")
        level = variable("level", "Target", [], "native")
        self.document["variables"].append(level)
        self.document["attachments"].append({
            **self.rows["meter"], "id": "native", "source": "render.cpp", "ports": [], "cadence": "HostFrame",
            "bindings": [request(level, "Write")]})
        self.reject("LUDUS_PLAYER_CALLBACKS_PROJECT", lambda: package("native", release.RENDER_LOGIC_FEATURE),
                    "SdkIncompatible")
        # A Development callback is not part of the package.
        self.document["attachments"][-1]["purpose"] = "Development"
        package("diagnostic", release.RENDER_LOGIC_FEATURE)

    def test_exports_that_a_script_still_reads_or_the_player_presents_stay(self):
        path = self.root / self.rows["meter"]["root"]
        plan = render_graph.compile_graph(path)
        self.assertEqual(strip.presented_export(plan), "Main/color")
        self.assertEqual(strip.droppable_exports(plan, []), ["Main/probe"])
        self.assertEqual(strip.droppable_exports(plan, ["Main/probe"]), [])
        self.assertIs(strip.strip_exports(plan, []), plan)
        # Persistent contents feed the next frame. A writer that follows every reader still counts.
        kept = deepcopy(plan)
        draw = next(item for item in kept["passes"] if item["id"] == "Main/probe_draw")
        draw["persistent_buffers"] = [{"resource": "Main/color", "input_version": 2, "output_version": 3}]
        self.assertIn("Main/probe_draw", [item["id"] for item in strip.strip_exports(kept, ["Main/probe"])["passes"]])

    def test_stripping_the_last_pass_that_serves_a_declared_role_is_rejected(self):
        plan = deepcopy(render_graph.compile_graph(self.root / self.rows["meter"]["root"]))
        plan["scene_domains"] = {"id": "Main/scene", "source": "main.lurender.json", "configuration": "Default",
                                 "node": "scene", "domains": {"receiver": ["Opaque"]}}
        for operation in plan["passes"]:
            if operation["id"] == "Main/probe_draw":
                operation["scene_service"] = {"receiver": {"classes": ["Opaque"], "quality": "Exact"}}
        with self.assertRaisesRegex(ToolingError, "missing receiver coverage"):
            strip.strip_exports(plan, ["Main/probe"])
        self.assertIs(strip.strip_exports(plan, []), plan)

    def test_missing_or_damaged_compilers_name_the_repair(self):
        self.reject("Install an SDK with the Behavior component",
                    compiler.make_provider(self.base / "nowhere", is_shipping=True), "RenderLogicProvider")


if __name__ == "__main__":
    unittest.main()
