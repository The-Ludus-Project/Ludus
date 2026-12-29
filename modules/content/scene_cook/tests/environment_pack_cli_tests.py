"""Headless LA4 environment pack workflow through `ludus-cook pack`.

CTest supplies LUDUS_COOK (the ludus-cook executable) and LUDUS_ENVIRONMENT_PACK_MODULE (the environment pack module,
whose packs directory is the library that ships with the engine).
"""

import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

SELECTION = {
    "schema": 1,
    "profile": "native-desktop-1080p60",
    "packs": [{"id": "ludus.meadow", "version": "1.0.0"}],
}


def require_environment(name):
    value = os.environ.get(name)
    if not value:
        raise RuntimeError(f"{name} is not set; run this test through CTest")
    return value


def hash_tree(root):
    """Relative path to digest for every file except the lock that coordinates writers."""
    return {
        path.relative_to(root).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
        for path in sorted(root.rglob("*"))
        if path.is_file() and path.name != ".scene-writer.lock"
    }


class EnvironmentPackCliTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cook = require_environment("LUDUS_COOK")
        cls.packs = pathlib.Path(require_environment("LUDUS_ENVIRONMENT_PACK_MODULE")) / "packs"

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = pathlib.Path(directory.name)
        self.library = self.root / "library"
        shutil.copytree(self.packs, self.library)

    def run_pack(self, *arguments, library=None):
        return subprocess.run(
            [self.cook, "pack", *map(str, arguments), "--library", str(library or self.library)],
            capture_output=True,
            text=True,
            timeout=60,
        )

    def make_project(self, name, selection=SELECTION):
        project = self.root / name
        project.mkdir()
        (project / "ludus.environment.json").write_text(json.dumps(selection), encoding="utf-8")
        return project

    def test_shipped_library_resolves_in_every_profile(self):
        # The source tree itself is read, so the checked-in pack artifacts are verified byte for byte.
        result = self.run_pack("check", library=self.packs)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("ludus.meadow 1.0.0 native-desktop-1080p60: ok", result.stdout)
        self.assertIn("ludus.village 1.0.0 native-desktop-1080p60: ok", result.stdout)
        self.assertNotIn("failed", result.stdout)

    def test_install_is_deterministic_and_resolve_writes_nothing(self):
        first = self.make_project("first")
        second = self.make_project("second")
        before = hash_tree(first)
        resolved = self.run_pack("resolve", first)
        self.assertEqual(resolved.returncode, 0, resolved.stderr)
        self.assertEqual(hash_tree(first), before)
        relocated = self.root / "relocated" / "environment_packs"
        shutil.copytree(self.library, relocated)
        installed = self.run_pack("install", first)
        moved = self.run_pack("install", second, library=relocated)
        self.assertEqual(installed.returncode, 0, installed.stderr)
        self.assertEqual(moved.returncode, 0, moved.stderr)
        self.assertEqual(installed.stdout, moved.stdout)
        self.assertEqual(hash_tree(first), hash_tree(second))
        self.assertEqual(resolved.stdout.split()[-1], installed.stdout.split()[-1])

    def test_preset_reproduces_classification_and_offline_credits(self):
        # Pin the actual shipped closure, then move only the project source to a second clean root.
        project = self.make_project("source")
        self.assertEqual(self.run_pack("install", project).returncode, 0)
        lock_path = pathlib.Path("environment-packs/environment.lock.json")
        pins = json.loads((project / lock_path).read_bytes())["packs"]
        recipe = json.loads((self.packs / "ludus.meadow/recipes/meadow.biomerecipe.json").read_bytes())
        recipe["constraints"] = [{
            "id": "meadow_lock", "kind": "lock", "biome": "biome.meadow", "priority": 0,
            "minimum_metres": [-1200.0, 300.0], "maximum_metres": [-1000.0, 500.0],
        }]
        seed = 2**64 - 1
        preset = dict(SELECTION, pins=pins, recipe_source=json.dumps(recipe), seed=seed)
        (project / "ludus.environment.json").write_text(json.dumps(preset), encoding="utf-8")
        moved = self.make_project("destination", preset)
        relocated = self.root / "offline"
        shutil.copytree(self.library, relocated)
        products = []
        for root, library in ((project, self.library), (moved, relocated)):
            installed = self.run_pack("install", root, library=library)
            self.assertEqual(installed.returncode, 0, installed.stderr)
            lock = json.loads((root / lock_path).read_bytes())
            self.assertEqual(lock["seed"], seed)
            self.assertEqual(lock["packs"], pins)
            for directory in ("terrain", "terrain_hill"):
                (root / directory).mkdir()
            subprocess.run([require_environment("LUDUS_BIOME_CLI_FIXTURES"), str(root)], check=True, timeout=60)
            result = subprocess.run(
                [self.cook, "biome", "classify", str(root),
                 "environment-packs/recipes/recipe.meadow.biomerecipe.json",
                 "environment-packs/biomes/biome.meadow.biome.json", "--terrain", "terrain"],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("locked samples: 121", result.stdout)
            products.append(result.stdout)
        self.assertEqual(products[0], products[1])
        self.assertEqual(hash_tree(project), hash_tree(moved))

        # Use the release packager with neither library present.
        shutil.rmtree(self.library)
        shutil.rmtree(relocated)
        sys.path.insert(0, str(self.packs.parents[3] / "scripts/python"))
        self.addCleanup(sys.path.pop, 0)
        from ludus_tools.environment_credits import stage_environment_credits

        payload = self.root / "game"
        self.assertTrue(stage_environment_credits(moved, payload))
        credits = payload / "licenses/Environment"
        self.assertEqual(hash_tree(credits), hash_tree(moved / "environment-packs/credits"))
        self.assertIn("The Ludus Project", (credits / "CREDITS.txt").read_text(encoding="utf-8"))

    def test_pins_reject_a_changed_dependency_without_writes(self):
        project = self.make_project("pinned")
        self.assertEqual(self.run_pack("install", project).returncode, 0)
        lock = json.loads((project / "environment-packs/environment.lock.json").read_bytes())
        source = project / "ludus.environment.json"
        source.write_text(json.dumps(dict(SELECTION, pins=lock["packs"])), encoding="utf-8")
        before = hash_tree(project)
        manifest = self.library / "ludus.ground/environment.pack.json"
        manifest.write_bytes(manifest.read_bytes() + b" ")
        result = self.run_pack("install", project)
        self.assertEqual(result.returncode, 1)
        self.assertIn("pins[ludus.ground]", result.stderr)
        self.assertEqual(hash_tree(project), before)

    def run_kit(self, *arguments):
        return subprocess.run(
            [self.cook, "kit", "world", *map(str, arguments)], capture_output=True, text=True, timeout=60)

    def make_village(self, name, **members):
        selection = dict(SELECTION, packs=[{"id": "ludus.village", "version": "1.0.0"}], **members)
        return self.make_project(name, selection)

    def test_kit_assembly_becomes_a_world_and_a_walk_plan(self):
        project = self.make_village("village")
        installed = self.run_pack("install", project)
        self.assertEqual(installed.returncode, 0, installed.stderr)
        # The library is not needed after the installation.
        shutil.rmtree(self.library)
        result = self.run_kit(project, "valley", "worlds/valley.world.json", "--sun", "--player",
                              "--walk", "worlds/valley.walk.json")
        self.assertEqual(result.returncode, 0, result.stderr)
        world_path = project / "worlds/valley.world.json"
        entities = json.loads(world_path.read_bytes())["entities"]
        kit = json.loads((project / "environment-packs/environment.kit.json").read_bytes())
        assembly = json.loads((project / "environment-packs/assemblies/valley.kitassembly.json").read_bytes())
        pieces = {piece["id"]: piece for piece in kit["pieces"]}
        parts = [part for placement in assembly["placements"] for part in pieces[placement["piece"]]["parts"]]
        self.assertEqual(sum("renderable" in entity["components"] for entity in entities), len(parts))
        self.assertEqual(sum("staticCollider" in entity["components"] for entity in entities),
                         sum(part["collision"] == "solid" for part in parts))
        self.assertEqual(sum("firstPersonPlayer" in entity["components"] for entity in entities), 1)
        self.assertEqual(len({entity["id"] for entity in entities}), len(entities))
        # Every referenced asset is in the project.
        resources = json.loads((project / "assets/catalog.json").read_bytes())["resources"]
        for entity in entities:
            renderable = entity["components"].get("renderable", {})
            for member in ("mesh", "material"):
                if member in renderable:
                    self.assertTrue((project / resources[renderable[member]]["path"]).is_file())
        steps = json.loads((project / "worlds/valley.walk.json").read_bytes())["steps"]
        self.assertGreater(len(steps), len(assembly["route"]))

        # An edited World is never replaced.
        world_path.write_text("{}", encoding="utf-8")
        kept = self.run_kit(project, "valley", "worlds/valley.world.json")
        self.assertEqual(kept.returncode, 1)
        self.assertIn("already exists", kept.stderr)
        self.assertEqual(world_path.read_text(encoding="utf-8"), "{}")

    def test_kit_command_names_the_installed_assemblies(self):
        project = self.make_village("names")
        missing = self.run_kit(project, "valley", "valley.world.json")
        self.assertEqual(missing.returncode, 1)
        self.assertIn("ludus.village", missing.stderr)
        self.assertEqual(self.run_pack("install", project).returncode, 0)
        unknown = self.run_kit(project, "hamlet", "hamlet.world.json")
        self.assertEqual(unknown.returncode, 1)
        self.assertIn("use one of valley valley.abandoned", unknown.stderr)
        self.assertEqual(self.run_kit(project).returncode, 2)

    def test_an_incompatible_connector_blocks_the_installation(self):
        project = self.make_village("street", kits=["own.kit.json"])
        (project / "own.kit.json").write_text(json.dumps({
            "schema": 1, "id": "own",
            "connectors": [{"id": "street", "width_metres": 5, "clear_height_metres": 4.5}],
        }), encoding="utf-8")
        before = hash_tree(project)
        result = self.run_pack("install", project)
        self.assertEqual(result.returncode, 1)
        self.assertIn("connectors[street]", result.stderr)
        self.assertIn("5 x 4.5 m", result.stderr)
        self.assertIn("repair: ", result.stderr)
        self.assertEqual(hash_tree(project), before)

    def test_findings_name_the_binding_and_a_repair(self):
        selection = dict(SELECTION, profile="handheld-720p30")
        project = self.make_project("handheld", selection)
        before = hash_tree(project)
        result = self.run_pack("install", project)
        self.assertEqual(result.returncode, 1)
        self.assertIn("ludus.meadow: profiles", result.stderr)
        self.assertIn("handheld-720p30", result.stderr)
        self.assertIn("repair: ", result.stderr)
        self.assertEqual(hash_tree(project), before)

    def test_a_project_without_a_selection_is_told_where_to_make_one(self):
        project = self.root / "empty"
        project.mkdir()
        result = self.run_pack("resolve", project)
        self.assertEqual(result.returncode, 1)
        self.assertIn("Environment Packs", result.stderr)

    def test_usage_errors(self):
        for arguments in ([], ["check"], ["resolve", "--library", "x"], ["check", "project", "--library", "x"]):
            result = subprocess.run([self.cook, "pack", *arguments], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 2, arguments)


if __name__ == "__main__":
    unittest.main()
