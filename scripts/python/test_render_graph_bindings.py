"""World/scene graph binding policy, validated independently of the viewport."""
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph, render_graph_bindings as bindings
from ludus_tools.errors import ToolingError

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / "tests/fixtures/world_graph_bindings.json"
SCENE = "source/single-slit.luscene.json"
WORLD = "slit.world.json"


def stage_project(root, fixture):
    (root / "source").mkdir(parents=True)
    shutil.copyfile(ROOT / "tests/scenes/diffraction/single-slit.luscene.json", root / SCENE)
    for name in (WORLD, "title.world.json", "third.world.json"):
        shutil.copyfile(ROOT / "tests/fixtures/first_play/first-play.world.json", root / name)
    for relative in fixture["bindings"]["graphs"].values():
        file = root / relative
        file.parent.mkdir(parents=True)
        file.write_bytes(render_graph.canonical_asset(fixture["root"]))


class GraphBindingTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name) / "project"
        self.fixture = json.loads(FIXTURE.read_text())
        self.policy = self.fixture["bindings"]
        self.path = self.root / bindings.FILE_NAME
        stage_project(self.root, self.fixture)

    def publish(self):
        bindings.save(self.root, json.dumps(self.policy).encode())

    def reject(self, field, function, *args, **kwargs):
        with self.assertRaises(ToolingError) as caught:
            function(*args, **kwargs)
        error = caught.exception
        self.assertEqual(error.code, "RenderGraphBinding")
        self.assertEqual(error.location, {"source": bindings.FILE_NAME, "field": field})
        self.assertIn(field, error.message)
        self.assertTrue(error.message.endswith("."), error.message)
        return error.message

    def test_discovery_only_when_absent(self):
        self.assertIsNone(bindings.read(self.root))

        def discover():
            return bindings.resolve(self.root, "world", WORLD)
        self.assertEqual(discover()["root"], self.policy["graphs"]["menu"])
        shutil.rmtree(self.root / "graphs/Main")
        self.assertEqual(discover()["root"], self.policy["graphs"]["study"])
        shutil.rmtree(self.root / "graphs")
        self.assertEqual(discover()["graph"], bindings.RASTER)
        self.assertFalse(self.path.exists())
        self.path.write_bytes(b"")
        self.reject("document", discover)

    def test_round_trip_and_explicit_override(self):
        self.publish()
        saved = self.path.read_bytes()
        self.assertEqual(bindings.read(self.root), self.policy)
        self.assertEqual(bindings.save(self.root, saved), self.policy)
        self.assertEqual(self.path.read_bytes(), saved)
        answer = bindings.resolve(self.root, "world", WORLD, configuration="Default")
        self.assertEqual(answer["configuration"], "Default")
        self.assertEqual(answer["default"]["configuration"], "Night")
        self.assertEqual(answer["source"], "target")
        self.assertEqual(bindings.resolve(self.root, "world", "third.world.json")["source"], "shared")
        self.reject("request.graph", bindings.resolve, self.root, "world", "third.world.json", graph=bindings.RASTER)
        with patch("os.replace", side_effect=OSError("read only")):
            self.reject("document", bindings.save, self.root, saved)
        self.assertEqual(self.path.read_bytes(), saved)

    def test_invalid_drafts_preserve_file_and_never_reenable_discovery(self):
        self.publish()
        saved = self.path.read_bytes()
        cases = [
            ("document", {"version": 1, "unknown": True}),
            ("version", {"version": True}),
            ("version", {"version": 2}),
            ("graphs", {"graphs": dict(self.policy["graphs"], Menu=self.policy["graphs"]["menu"])}),
            ("graphs.alias", {"graphs": dict(self.policy["graphs"], alias=self.policy["graphs"]["menu"])}),
            ("graphs", {"graphs": {str(i): "" for i in range(bindings.MAX_ROOTS + 1)}}),
            ("targets", {"targets": [{}] * (bindings.MAX_TARGETS + 1)}),
            ("targets[3]", {"targets": self.policy["targets"] + self.policy["targets"][:1]}),
            ("targets[0]", {"targets": [dict(self.policy["targets"][0], scene=SCENE)]}),
            ("shared.allowed", {"shared": dict(self.policy["shared"], allowed=[])}),
            ("shared.allowed[1]", {"shared": dict(self.policy["shared"], allowed=["menu", "menu"])}),
            ("shared.allowed[0]", {"shared": dict(self.policy["shared"], allowed=["missing"])}),
            ("shared.default.graph", {"shared": dict(self.policy["shared"], allowed=["menu"])}),
            ("shared.default.configuration", {"shared": dict(self.policy["shared"],
                default={"graph": "common", "configuration": "missing"})}),
        ]
        drafts = [(field, json.dumps({**self.policy, **changes}).encode()) for field, changes in cases]
        drafts.extend(("document", data) for data in (
            saved.replace(b'"graph":"menu"', b'"graph":"common","graph":"menu"'),
            b'{"version":NaN}', b"\xff", b" " * (bindings.MAX_BYTES + 1)))
        for field, data in drafts:
            with self.subTest(field=field, data=data[:80]):
                self.path.write_bytes(saved)
                self.reject(field, bindings.save, self.root, data)
                self.assertEqual(self.path.read_bytes(), saved)
                self.path.write_bytes(data)
                self.reject(field, bindings.resolve, self.root, "world", WORLD)

    def test_missing_or_ambiguous_target_never_inherits(self):
        self.publish()
        self.reject("project", bindings.resolve, "", "world", WORLD)
        self.reject("target", bindings.resolve, self.root, "object", WORLD)
        self.reject("scene", bindings.resolve, self.root, "scene", WORLD)
        for name in ("SLIT.world.json", "missing.world.json", str(self.root / WORLD), "./" + WORLD,
                     "../" + WORLD, "a//" + WORLD, "a\\" + WORLD, SCENE, "x" * bindings.MAX_PATH_BYTES + WORLD):
            with self.subTest(name=name):
                self.reject("world", bindings.resolve, self.root, "world", name)
        (self.root / WORLD).rename(self.root / "moved.world.json")
        self.reject("targets[1].world", bindings.resolve, self.root, "world", "moved.world.json")

    def test_ambiguous_paths_and_unlisted_scene(self):
        self.publish()
        other = self.root / "other.luscene.json"
        shutil.copyfile(self.root / SCENE, other)
        self.assertEqual(bindings.resolve(self.root, "scene", other.name)["allowed"], ["common"])
        alternate = self.root / "Slit.world.json"
        if not alternate.exists():
            shutil.copyfile(self.root / WORLD, alternate)
            self.reject("world", bindings.resolve, self.root, "world", WORLD)
        self.reject("world", bindings.resolve, self.root, "world", alternate.name)

    def test_limits_and_builtin_only_project(self):
        draft = {"version": 1, "graphs": {}, "targets": [], "shared": {
            "allowed": [bindings.RASTER], "default": {"graph": bindings.RASTER, "configuration": "Default"}}}
        encoded = json.dumps(draft).encode()
        bindings.save(self.root, encoded.ljust(bindings.MAX_BYTES))
        self.assertIsNone(bindings.resolve(self.root, "world", WORLD)["root"])
        self.reject("request.configuration", bindings.resolve, self.root, "world", WORLD, configuration="Night")
        self.reject("request.graph", bindings.resolve, self.root, "world", WORLD, graph="menu")
        self.reject("document", bindings.save, self.root, encoded.ljust(bindings.MAX_BYTES + 1))
        self.assertEqual(bindings.read(self.root), draft)

    def test_library_and_invalid_root_references(self):
        folder = self.root / "graphs/real"
        root = render_graph.new_workspace(folder)
        self.policy["graphs"]["common"] = "graphs/real/main.lurender.json"
        self.reject("targets[1].default.configuration", self.publish)
        self.policy["targets"][1]["default"]["configuration"] = "Default"
        self.publish()
        self.assertEqual(bindings.resolve(self.root, "world", "third.world.json")["configuration"], "Default")
        library = folder / "rasterize.lurender.json"
        shutil.copyfile(library, root)
        self.assertIn("containing graph", self.reject("graphs.common", self.publish))
        for name in ("graphs/real/rasterize.lurender.json", "graphs/unknown/main.lurender.json",
                     "../main.lurender.json", "graphs/main/main.lurender.json"):
            with self.subTest(name=name):
                self.policy["graphs"]["common"] = name
                self.reject("graphs.common", self.publish)

    def test_reject_links_and_aliases(self):
        self.publish()
        outside = self.root.parent / "outside"
        (self.root / "graphs/Main").rename(outside)
        try:
            (self.root / "graphs/Main").symlink_to(outside, target_is_directory=True)
        except OSError as error:
            self.skipTest(f"host cannot create test symlinks: {error}")
        self.reject("graphs.menu", bindings.resolve, self.root, "world", WORLD)
        self.path.unlink()
        self.path.symlink_to(self.root.parent / "missing")
        self.reject("document", bindings.resolve, self.root, "world", WORLD)
        (self.root / "graphs/Main").unlink()
        outside.rename(self.root / "graphs/Main")
        self.reject("document", self.publish)
        self.assertTrue(self.path.is_symlink())
        os.link(self.root / WORLD, self.root / "alias.world.json")
        self.reject("world", bindings.resolve, self.root, "world", "alias.world.json")


    def test_describe_proposes_discovery_and_writes_nothing(self):
        before = sorted(str(path) for path in self.root.rglob("*"))
        description = bindings.describe(self.root)
        self.assertEqual(sorted(str(path) for path in self.root.rglob("*")), before)
        self.assertFalse(description["present"])
        self.assertIsNone(description["error"])
        self.assertEqual(description["worlds"], sorted([WORLD, "title.world.json", "third.world.json"]))
        self.assertEqual(description["scenes"], [SCENE])
        self.assertFalse(description["truncated"])
        roots = sorted(candidate["root"] for candidate in description["candidates"])
        self.assertEqual(roots, sorted(self.policy["graphs"].values()))
        keys = [candidate["key"] for candidate in description["candidates"]]
        self.assertEqual(len({key.lower() for key in keys}), len(keys))
        proposal = description["proposal"]
        self.assertEqual(sorted(proposal["graphs"].values()), roots)
        self.assertEqual(sorted(proposal["shared"]["allowed"]), sorted(keys))
        for candidate in description["candidates"]:
            self.assertEqual(candidate["configurations"], ["Default", "Night"])
        # The proposal is a valid file that keeps today's discovered default.
        bindings.save(self.root, json.dumps(proposal).encode())
        resolved = bindings.resolve(self.root, "world", WORLD)
        self.assertEqual(resolved["graph"], proposal["shared"]["default"]["graph"])
        self.assertEqual(sorted(resolved["allowed"]), sorted(keys))

    def test_describe_reports_the_saved_file_and_its_first_failure(self):
        self.publish()
        description = bindings.describe(self.root)
        self.assertTrue(description["present"])
        self.assertIsNone(description["error"])
        self.assertEqual(description["document"]["targets"], self.policy["targets"])
        self.assertEqual(description["roots"]["menu"]["configurations"], ["Default", "Night"])
        self.assertIn(bindings.RASTER, description["roots"])
        # A moved World keeps the readable draft beside the failing field, so an editor can offer the repair.
        (self.root / "title.world.json").rename(self.root / "moved.world.json")
        description = bindings.describe(self.root)
        self.assertEqual(description["error"]["field"], "targets[0].world")
        self.assertIn("title.world.json", description["error"]["message"])
        self.assertEqual(description["document"]["targets"][0]["world"], "title.world.json")
        self.assertIn("moved.world.json", description["worlds"])
        self.assertEqual(description["roots"]["menu"]["root"], self.policy["graphs"]["menu"])
        # Unparseable bytes still report the field and repair, without a draft.
        self.path.write_bytes(b"{")
        description = bindings.describe(self.root)
        self.assertEqual(description["error"]["field"], "document")
        self.assertIsNone(description["document"])


if __name__ == "__main__":
    unittest.main()
