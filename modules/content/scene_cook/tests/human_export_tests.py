"""Headless H3 human export through `ludus_export_human`, and its import with `ludus-cook scene import`.

CTest supplies LUDUS_COOK and LUDUS_EXPORT_HUMAN (the two executables) and LUDUS_CHARACTER_SCENES (the directory that
holds the neutral-human sources and the generated-human World).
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

    def test_usage(self):
        result = subprocess.run([self.exporter], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 2)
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

    def test_the_committed_world_matches_the_exported_record(self):
        fixture = self.scenes / "generated-human"
        stored = json.loads((fixture / "art/appearance.json").read_text())
        fresh = json.loads(self.require_export(self.root / "fresh", "appearances/marked.json")["appearance.json"])
        self.assert_close(stored, fresh)
        world = json.loads((fixture / "authoring/generated-human.world.json").read_text())
        entities = {entity["name"]: entity["components"]["renderable"] for entity in world["entities"]}
        self.assertEqual(set(entities), set(SLOTS))
        # The inspector stores 32-bit distances, so compare them to one part in a million.
        distances = zip(entities["Skin"]["skin"]["scattering_distance"], stored["slots"][0]["scatteringDistanceMetres"])
        for authored, cooked in distances:
            self.assertAlmostEqual(authored / cooked, 1, places=6)
        eye = {"cornea_index": "corneaIndex", "iris_radius": "irisRadius", "limbus_radius": "limbusRadius",
               "iris_depth": "irisDepth", "wetness": "wetness"}
        for name in ("Eye left", "Eye right"):
            self.assertEqual(entities[name]["eye"], {key: stored["eye"][value] for key, value in eye.items()})
        for name in ("Teeth", "Gums"):
            self.assertNotIn("skin", entities[name])
            self.assertNotIn("eye", entities[name])

if __name__ == "__main__":
    unittest.main()
