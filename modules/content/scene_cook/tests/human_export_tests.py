"""Headless H3 human and H4 hair export through `ludus_export_human`, and import with `ludus-cook scene import`.

CTest supplies LUDUS_COOK and LUDUS_EXPORT_HUMAN (the two executables) and LUDUS_CHARACTER_SCENES (the directory that
holds the neutral-human sources and the generated Worlds).
"""

import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

FACE = "faces/a.json"
TEXTURES = {"skin-color.png", "skin-roughness.png", "skin-normal.png", "eye-left.png", "eye-right.png"}
SLOTS = ["Skin", "Eye left", "Eye right", "Teeth", "Gums"]
HAIR_SLOTS = ["Hair", "Brows", "Lashes", "Facial hair"]
HAIR = ("--hair", "hairstyles/cropped-beard.json")
PROJECT = {
    "version": 1,
    "name": "Human Export",
    "provider": "cmake",
    "source_dir": ".",
    "preset": "linux-clang-development",
    "target": "human_export",
    "run": {"cwd": ".", "args": []},
}


def require_environment(name):
    value = os.environ.get(name)
    if not value:
        raise RuntimeError(f"{name} is not set; run this test through CTest")
    return value


class HumanExportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cook = require_environment("LUDUS_COOK")
        cls.exporter = require_environment("LUDUS_EXPORT_HUMAN")
        cls.scenes = pathlib.Path(require_environment("LUDUS_CHARACTER_SCENES"))
        cls.human = cls.scenes / "neutral-human"

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)

    def tearDown(self):
        self.directory.cleanup()

    def export(self, output, appearance, *extra, human=None):
        output.mkdir(exist_ok=True)
        return subprocess.run(
            [self.exporter, str(human or self.human), FACE, appearance, str(output), *extra],
            capture_output=True,
            text=True,
            timeout=60,
        )

    def require_export(self, output, appearance, *extra):
        result = self.export(output, appearance, *extra)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return {path.name: path.read_bytes() for path in output.iterdir() if not path.name.startswith(".")}

    def run_scene(self, command, project, *arguments):
        result = subprocess.run(
            [self.cook, "scene", command, str(project), "levels/human.lulevel", *arguments, "--json"],
            capture_output=True,
            text=True,
            timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def import_level(self, project, source):
        self.run_scene("import", project, str(source), "--entry", "human.gltf", "--source-lighting")
        return json.loads((project / "assets/catalog.json").read_text())["resources"]

    def test_a_pigment_edit_changes_one_texture_and_no_geometry(self):
        marked = self.require_export(self.root / "marked", "appearances/marked.json")
        self.assertEqual(
            set(marked), TEXTURES | {"human.gltf", "human.bin", "appearance.json", "LICENSE.txt"})
        self.assertEqual(marked, self.require_export(self.root / "again", "appearances/marked.json"))
        dark = self.require_export(self.root / "dark", "appearances/marked-dark.json")
        self.assertEqual(
            {name for name in marked if marked[name] != dark[name]}, {"skin-color.png", "appearance.json"})
        before, after = json.loads(marked["appearance.json"]), json.loads(dark["appearance.json"])
        self.assertEqual([slot["slot"] for slot in before["slots"]], SLOTS)
        for key in ("facePositionsSha256", "rigSha256", "geometrySha256", "eye", "details"):
            self.assertEqual(before[key], after[key], key)
        self.assertNotEqual(before["definitionSha256"], after["definitionSha256"])
        for index, (left, right) in enumerate(zip(before["slots"], after["slots"], strict=True)):
            changed = {key for key in left if left[key] != right[key]}
            self.assertEqual(
                changed, {"choice", "colorSha256", "scatteringDistanceMetres"} if index == 0 else set())

    def test_reimporting_a_pigment_edit_keeps_every_mesh(self):
        project = self.root / "project"
        for name in ("assets", "levels"):
            (project / name).mkdir(parents=True)
        (project / "ludus.project.json").write_text(json.dumps(PROJECT))
        self.run_scene("new", project)
        source = self.root / "art"
        self.require_export(source, "appearances/marked.json")
        before = self.import_level(project, source)
        self.require_export(source, "appearances/marked-dark.json")
        after = self.import_level(project, source)

        def select(resources, kind):
            return {name: record["sha256"] for name, record in resources.items() if record["kind"] == kind}

        self.assertEqual(len(select(before, "mesh")), len(SLOTS))
        self.assertEqual(select(before, "mesh"), select(after, "mesh"))
        textures = (select(before, "texture"), select(after, "texture"))
        self.assertEqual(set(textures[0]), set(textures[1]))
        self.assertEqual(sum(textures[0][name] != textures[1][name] for name in textures[0]), 1)

    def test_a_pose_changes_only_the_geometry_files(self):
        rest = self.require_export(self.root / "rest", "appearances/marked.json")
        posed = self.require_export(self.root / "posed", "appearances/marked.json", "--pose", "poses/jaw-open.json")
        self.assertEqual({name for name in rest if rest[name] != posed[name]}, {"human.bin", "human.gltf"})

    def test_a_failed_export_names_the_repair_and_keeps_the_previous_files(self):
        broken = self.root / "human"
        shutil.copytree(self.human, broken)
        output = self.root / "art"
        accepted = self.require_export(output, "appearances/marked.json")
        surface = (broken / "surface.json").read_text()

        def reject(*expected):
            result = self.export(output, "appearances/marked-dark.json", human=broken)
            text = result.stdout + result.stderr
            self.assertEqual(result.returncode, 1, text)
            for part in (*expected, "was not changed"):
                self.assertIn(part, text)
            files = {path.name: path.read_bytes() for path in output.iterdir() if not path.name.startswith(".")}
            self.assertEqual(files, accepted)

        freckles = broken / "maps/skin-freckles.pgm"
        freckles.rename(broken / "moved.pgm")
        reject("maps/skin-freckles.pgm is missing", "generate_surfaces.py", "skin.details.freckles to 0")
        (broken / "moved.pgm").rename(freckles)
        stale = '"file": "maps/skin-birthmarks.pgm", "uvRevision": "skin-atlas-v'
        self.assertIn(stale + "1", surface)
        (broken / "surface.json").write_text(surface.replace(stale + "1", stale + "0"))
        reject("'skin-atlas-v0'", "'skin-atlas-v1'", "Repaint map", "skin.details.birthmarks to 0")
        (broken / "surface.json").write_text(surface)
        (broken / FACE).write_text('{"schema": 1, "controls": {"smile": 1}}')
        reject("ludus_inspect_human", f"--face {FACE}")

    def test_hair_adds_parts_and_leaves_the_face_unchanged(self):
        bare = self.require_export(self.root / "bare", "appearances/marked.json")
        haired = self.require_export(self.root / "haired", "appearances/marked.json", *HAIR)
        self.assertEqual(set(haired) - set(bare), {"hair-strands.png"})
        self.assertEqual({name for name in bare if bare[name] != haired[name]},
                         {"human.bin", "human.gltf", "appearance.json"})
        self.assertTrue(haired["human.bin"].startswith(bare["human.bin"]))
        record = json.loads(haired["appearance.json"])
        hair = record.pop("hair")
        self.assertEqual(record, json.loads(bare["appearance.json"]))
        self.assertEqual([region["slot"] for region in hair["regions"]], HAIR_SLOTS)
        for region in hair["regions"]:
            self.assertEqual([fit["pose"] for fit in region["fits"]], ["neutral", "blink", "jaw-open"])
            for fit in region["fits"]:
                for name, limit in region["limits"].items():
                    reached = max(fit[name].values()) if name == "silhouetteMetres" else fit[name]
                    self.assertLessEqual(reached, limit, f"{region['region']} {fit['pose']} {name}")
        scene = json.loads(haired["human.gltf"])
        self.assertEqual([mesh["name"] for mesh in scene["meshes"]], SLOTS + HAIR_SLOTS)
        for material, region in zip(scene["materials"][len(SLOTS):], hair["regions"], strict=True):
            self.assertEqual(material["alphaMode"], "MASK")
            self.assertIs(material["doubleSided"], True)
            self.assertEqual(material["alphaCutoff"], hair["alphaCutoff"])
            shading = material["pbrMetallicRoughness"]
            self.assertEqual(shading["baseColorFactor"], [*region["baseColor"], 1])
            self.assertEqual(scene["images"][shading["baseColorTexture"]["index"]]["uri"], "hair-strands.png")

    def test_a_dye_edit_changes_factors_and_no_geometry(self):
        brown = self.require_export(self.root / "brown", "appearances/marked.json", *HAIR)
        grey = self.require_export(
            self.root / "grey", "appearances/marked.json", "--hair", "hairstyles/cropped-beard-grey.json")
        self.assertEqual({name for name in brown if brown[name] != grey[name]}, {"human.gltf", "appearance.json"})
        before, after = (json.loads(files["appearance.json"])["hair"] for files in (brown, grey))
        for left, right in zip(before["regions"], after["regions"], strict=True):
            changed = {key for key in left if left[key] != right[key]}
            self.assertLessEqual(changed, {"dye", "baseColor", "roughness"})
        self.assertNotEqual(before["regions"][0]["dye"], after["regions"][0]["dye"])

    def test_an_excluded_region_is_recorded_and_exports_no_part(self):
        files = self.require_export(self.root / "bob", "appearances/marked.json", "--hair", "hairstyles/bob.json")
        regions = json.loads(files["appearance.json"])["hair"]["regions"]
        self.assertEqual(regions[-1], {"region": "facial-hair", "excluded": True})
        self.assertIs(regions[0]["locked"], True)
        meshes = json.loads(files["human.gltf"])["meshes"]
        self.assertEqual([mesh["name"] for mesh in meshes], SLOTS + HAIR_SLOTS[:-1])

    def test_a_locked_style_that_does_not_fit_the_hairline_keeps_the_previous_files(self):
        output = self.root / "art"
        accepted = self.require_export(output, "appearances/marked.json", *HAIR)
        result = self.export(output, "appearances/marked.json", "--hair", "hairstyles/receding-bob.json")
        text = result.stdout + result.stderr
        self.assertEqual(result.returncode, 1, text)
        for part in ("'bob' covers the temples", "Set hairline to 'full'", "'bob' is locked", "was not changed"):
            self.assertIn(part, text)
        files = {path.name: path.read_bytes() for path in output.iterdir() if not path.name.startswith(".")}
        self.assertEqual(files, accepted)

    def test_a_blink_moves_the_lashes_and_not_the_scalp_hair(self):
        def read_parts(files):
            scene = json.loads(files["human.gltf"])
            parts = {}
            for node in scene["nodes"][:len(scene["meshes"])]:
                accessor = scene["meshes"][node["mesh"]]["primitives"][0]["attributes"]["POSITION"]
                view = scene["bufferViews"][scene["accessors"][accessor]["bufferView"]]
                start = view["byteOffset"]
                data = files["human.bin"][start:start + view["byteLength"]]
                parts[node["name"]] = (node["translation"], data)
            return parts

        rest = read_parts(self.require_export(self.root / "rest", "appearances/marked.json", *HAIR))
        blink = read_parts(self.require_export(
            self.root / "blink", "appearances/marked.json", *HAIR, "--pose", "poses/blink.json"))
        moved = {name for name in rest if rest[name] != blink[name]}
        self.assertIn("Lashes", moved)
        self.assertNotIn("Hair", moved)

    def test_usage(self):
        base = [self.exporter, str(self.human), FACE, "appearances/marked.json", str(self.root)]
        for arguments in ([self.exporter], [*base, "--hair"], [*base, "--wig", "x"], [*base, *HAIR, *HAIR]):
            result = subprocess.run(arguments, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 2, arguments)
            self.assertIn("usage: ludus_export_human", result.stdout + result.stderr)

    def assert_close(self, stored, fresh, path=""):
        """Compare records; digests identify the committed bytes, which may round differently on another platform."""
        if isinstance(stored, dict):
            self.assertEqual(set(stored), set(fresh), path)
            for key in stored:
                if not key.endswith("Sha256"):
                    self.assert_close(stored[key], fresh[key], f"{path}/{key}")
        elif isinstance(stored, list):
            self.assertEqual(len(stored), len(fresh), path)
            for index, pair in enumerate(zip(stored, fresh)):
                self.assert_close(*pair, f"{path}/{index}")
        elif isinstance(stored, (int, float)):
            self.assertAlmostEqual(stored, fresh, delta=1e-6, msg=path)
        else:
            self.assertEqual(stored, fresh, path)

    def check_committed_world(self, name, *extra):
        """Compare a committed World and its record with a fresh export; return the entities and the record."""
        fixture = self.scenes / name
        stored = json.loads((fixture / "art/appearance.json").read_text())
        fresh = json.loads(
            self.require_export(self.root / name, "appearances/marked.json", *extra)["appearance.json"])
        self.assert_close(stored, fresh)
        world = json.loads((fixture / f"authoring/{name}.world.json").read_text())
        entities = {entity["name"]: entity["components"]["renderable"] for entity in world["entities"]}
        # The inspector stores 32-bit distances, so compare them to one part in a million.
        distances = zip(entities["Skin"]["skin"]["scattering_distance"], stored["slots"][0]["scatteringDistanceMetres"])
        for authored, cooked in distances:
            self.assertAlmostEqual(authored / cooked, 1, places=6)
        eye = {"cornea_index": "corneaIndex", "iris_radius": "irisRadius", "limbus_radius": "limbusRadius",
               "iris_depth": "irisDepth", "wetness": "wetness"}
        for slot in ("Eye left", "Eye right"):
            self.assertEqual(entities[slot]["eye"], {key: stored["eye"][value] for key, value in eye.items()})
        for slot in ("Teeth", "Gums"):
            self.assertNotIn("skin", entities[slot])
            self.assertNotIn("eye", entities[slot])
        return entities, stored

    def test_the_committed_world_matches_the_exported_record(self):
        entities, _ = self.check_committed_world("generated-human")
        self.assertEqual(set(entities), set(SLOTS))

    def test_the_committed_hair_world_matches_the_exported_record(self):
        entities, record = self.check_committed_world("generated-human-hair", *HAIR)
        self.assertEqual(set(entities), set(SLOTS + HAIR_SLOTS))
        self.assertEqual([region["slot"] for region in record["hair"]["regions"]], HAIR_SLOTS)
        for slot in HAIR_SLOTS:
            self.assertEqual(entities[slot]["hair_card"]["strand_direction_degrees"], 90)


if __name__ == "__main__":
    unittest.main()
