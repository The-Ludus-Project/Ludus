"""Headless EG1 biome workflow, EG2 classification and WB08 habitat plans through `ludus-cook`.

CTest supplies LUDUS_COOK (the ludus-cook executable), LUDUS_BIOME_CLI_FIXTURES (the tool that cooks the terrain and
climates to classify) and LUDUS_BIOME_MODULE (the biome module directory, whose
tests/data holds the fixtures and whose include and src directories hold the engine sources).
"""

import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

DEFINITIONS = ["dry_upland.biome.json", "temperate_lowland.biome.json"]
RECIPE = "highlands.biomerecipe.json"
PALETTE = "environment.biomepalette.json"
HABITAT = "valley.habitat.json"


def require_environment(name):
    value = os.environ.get(name)
    if not value:
        raise RuntimeError(f"{name} is not set; run this test through CTest")
    return value


class BiomeCliTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cook = require_environment("LUDUS_COOK")
        module = pathlib.Path(require_environment("LUDUS_BIOME_MODULE"))
        cls.fixtures = module / "tests" / "data"
        cls.cook_fixtures = require_environment("LUDUS_BIOME_CLI_FIXTURES")
        cls.sources = [module / "include", module / "src"]

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        shutil.copytree(self.fixtures, self.root, dirs_exist_ok=True)

    def tearDown(self):
        self.directory.cleanup()

    def run_biome(self, *arguments):
        return subprocess.run([self.cook, "biome", *arguments], capture_output=True, text=True, timeout=60)

    def check(self, project, *extra):
        return self.run_biome(
            "check",
            str(self.root),
            *DEFINITIONS,
            *extra,
            "--palette",
            f"{project}/{PALETTE}",
            "--catalog",
            f"{project}/assets/catalog.json",
        )

    def digests(self, *arguments):
        result = self.run_biome("digest", str(self.root), *arguments)
        self.assertEqual(result.returncode, 0, result.stderr)
        return {name: digest for digest, name in (line.split("  ", 1) for line in result.stdout.splitlines())}

    def cook_inputs(self):
        for directory in ("terrain", "terrain_hill"):
            (self.root / directory).mkdir()
        subprocess.run([self.cook_fixtures, str(self.root)], check=True, timeout=60)

    def classify(self, *arguments, definitions=DEFINITIONS, terrain="terrain", climate="mild.luwth"):
        result = self.run_biome(
            "classify", str(self.root), RECIPE, *definitions, "--terrain", terrain, "--climate", climate, *arguments
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def inspect(self, x, z, climate="mild.luwth"):
        result = self.run_biome(
            "inspect",
            str(self.root),
            RECIPE,
            *DEFINITIONS,
            "--terrain",
            "terrain",
            "--climate",
            climate,
            "--at",
            str(x),
            str(z),
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_one_library_binds_to_two_projects(self):
        for project in ("project_a", "project_b"):
            result = self.check(project)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("no findings", result.stdout)
        first = self.digests(*DEFINITIONS, "--palette", f"project_a/{PALETTE}")
        second = self.digests(*DEFINITIONS, "--palette", f"project_b/{PALETTE}")
        self.assertEqual(first["library"], second["library"])
        self.assertNotEqual(first[f"project_a/{PALETTE}"], second[f"project_b/{PALETTE}"])

    def test_digests_do_not_depend_on_authoring_order(self):
        forward = self.digests(*DEFINITIONS)
        backward = self.digests(*reversed(DEFINITIONS))
        self.assertEqual(forward, backward)
        before = self.digests(*DEFINITIONS, "--palette", f"project_b/{PALETTE}")
        # Project B lists its bindings in reverse; formatting orders them without changing the digest.
        formatted = self.run_biome("format", str(self.root), f"project_b/{PALETTE}")
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("formatted", formatted.stdout)
        self.assertEqual(before, self.digests(*DEFINITIONS, "--palette", f"project_b/{PALETTE}"))

    def test_definition_sources_are_canonical(self):
        result = self.run_biome("format", str(self.root), *DEFINITIONS, RECIPE, f"project_a/{PALETTE}", "--check")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.count("unchanged"), 4)

    def test_schema_one_upgrades_in_place(self):
        legacy = "legacy_meadow.biome.json"
        before = self.digests(legacy)[legacy]
        pending = self.run_biome("format", str(self.root), legacy, "--check")
        self.assertEqual(pending.returncode, 1)
        self.assertIn("would upgrade", pending.stdout)
        upgraded = self.run_biome("format", str(self.root), legacy)
        self.assertEqual(upgraded.returncode, 0, upgraded.stderr)
        self.assertIn("upgraded", upgraded.stdout)
        document = json.loads((self.root / legacy).read_text(encoding="utf-8"))
        self.assertEqual(document["schema"], 2)
        self.assertEqual(before, self.digests(legacy)[legacy])
        again = self.run_biome("format", str(self.root), legacy, "--check")
        self.assertEqual(again.returncode, 0, again.stdout + again.stderr)
        checked = self.run_biome("check", str(self.root), legacy, *DEFINITIONS)
        self.assertEqual(checked.returncode, 0, checked.stdout + checked.stderr)

    def test_findings_name_the_property_and_a_repair(self):
        path = self.root / DEFINITIONS[0]
        original = path.read_text(encoding="utf-8")
        document = json.loads(original)
        document["base"] = "biome.dry_uplands"
        document["suitability"][0]["units"] = "degrees_celsius"
        path.write_text(json.dumps(document), encoding="utf-8")
        result = self.run_biome("check", str(self.root), *DEFINITIONS)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(f"{DEFINITIONS[0]}: base:", result.stdout)
        self.assertIn(".units:", result.stdout)
        self.assertEqual(result.stdout.count("repair"), 2)

        # Palette findings follow once the library is valid again.
        path.write_text(original, encoding="utf-8")
        palette_path = self.root / "project_a" / PALETTE
        palette = json.loads(palette_path.read_text(encoding="utf-8"))
        palette["bindings"][0]["assets"][0]["resource"] = "material/missing"
        palette_path.write_text(json.dumps(palette), encoding="utf-8")
        result = self.check("project_a")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(f"project_a/{PALETTE}: bindings[", result.stdout)
        self.assertIn("repair (confirm)", result.stdout)

    def test_unreadable_source_names_the_property(self):
        path = self.root / DEFINITIONS[0]
        document = json.loads(path.read_text(encoding="utf-8"))
        document["colour"] = "green"
        path.write_text(json.dumps(document), encoding="utf-8")
        result = self.run_biome("check", str(self.root), DEFINITIONS[0])
        self.assertEqual(result.returncode, 1)
        self.assertIn("colour", result.stderr)

    def test_classification_separates_two_biomes_on_one_terrain(self):
        self.cook_inputs()
        output = self.classify()
        self.assertIn("region (-1280.0, -640.0) to (1280.0, 640.0) m, 8385 samples", output)
        self.assertIn("uncovered samples: 0", output)
        self.assertIn("locked samples: 121", output)
        self.assertEqual(output, self.classify(definitions=list(reversed(DEFINITIONS))))
        self.assertTrue(self.inspect(-800, 0).endswith("region biome.temperate_lowland\n"))
        self.assertTrue(self.inspect(1200, 0).endswith("region biome.dry_upland\n"))
        self.assertIn("locked by dry_mesa", self.inspect(-1100, 400))

    def test_inspection_prints_inputs_scores_and_shares(self):
        self.cook_inputs()
        output = self.inspect(205, 1)
        self.assertIn("sample at (200.0, 0.0) m", output)
        self.assertIn("input terrain.elevation: 800.0 m", output)
        self.assertIn("input climate.temperature_normal: 14.0 degrees C", output)
        # Elevation alone separates them here: 1 x 2/3 against 2 x 3/4.
        self.assertIn("biome biome.dry_upland: score 0.6666666666666666 = weight 1.0", output)
        self.assertIn("share 30.77%", output)
        self.assertIn("biome biome.temperate_lowland: score 1.5 = weight 2.0", output)
        self.assertIn("share 69.23%", output)

    def test_climate_change_names_the_affected_region(self):
        self.cook_inputs()
        output = self.classify("--baseline-climate", "mild.luwth", climate="cold.luwth")
        self.assertIn("changed inputs: climate.temperature_normal\n", output)
        self.assertIn("  over (-980.0, -180.0) to (-620.0, 180.0) m\n", output)
        self.assertIn("changed samples: 289\n", output)
        self.assertIn("uncovered samples: 289\n  first at (-960.0, -160.0) m", output)
        # The incremental result equals a clean cook of the changed climate.
        self.assertTrue(output.startswith(self.classify(climate="cold.luwth")))
        self.assertIn("region none", self.inspect(-800, 0, climate="cold.luwth"))

    def test_terrain_change_matches_a_clean_cook(self):
        self.cook_inputs()
        output = self.classify("--baseline-terrain", "terrain", terrain="terrain_hill")
        self.assertIn("changed inputs: terrain.elevation", output)
        self.assertTrue(output.startswith(self.classify(terrain="terrain_hill")))
        unchanged = self.classify("--baseline-climate", "mild.luwth")
        self.assertIn("changed inputs: none\n", unchanged)

    def test_classification_failures_name_a_next_step(self):
        self.cook_inputs()
        path = self.root / RECIPE
        document = json.loads(path.read_text(encoding="utf-8"))
        document["fallback"] = "biome.absent"
        path.write_text(json.dumps(document), encoding="utf-8")
        arguments = ["classify", str(self.root), RECIPE, *DEFINITIONS, "--terrain", "terrain"]
        result = self.run_biome(*arguments)
        self.assertEqual(result.returncode, 1)
        self.assertIn(f"{RECIPE}: fallback: No loaded definition is named 'biome.absent'.", result.stderr)
        self.assertIn("repair: ", result.stderr)
        (self.root / "terrain" / "pages.bin").write_bytes(b"short")
        path.write_text((self.fixtures / RECIPE).read_text(encoding="utf-8"), encoding="utf-8")
        result = self.run_biome(*arguments)
        self.assertEqual(result.returncode, 1)
        self.assertIn("cook the terrain again", result.stderr)
        # inspect needs a position and classify rejects one.
        self.assertEqual(self.run_biome(*arguments, "--at", "0", "0").returncode, 2)
        self.assertEqual(self.run_biome("inspect", *arguments[1:]).returncode, 2)

    def habitat(self, command, *arguments, biomes=True):
        inputs = ["--terrain", "terrain", "--climate", "mild.luwth"]
        inputs += ["--biome-recipe", RECIPE, *DEFINITIONS] if biomes else []
        return subprocess.run(
            [self.cook, "habitat", command, str(self.root), HABITAT, *(inputs if command != "check" else []), *arguments],
            capture_output=True,
            text=True,
            timeout=60,
        )

    def edit_habitat(self, edit):
        path = self.root / HABITAT
        document = json.loads(path.read_text(encoding="utf-8"))
        edit(document)
        path.write_text(json.dumps(document), encoding="utf-8")

    def test_habitat_recipe_is_canonical_and_checked(self):
        result = self.run_biome("format", str(self.root), HABITAT, "--check")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        result = self.habitat("check")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("no findings", result.stdout)

        def remove_refuge(document):
            document["species"][1]["sites"][0]["kind"] = "feeding"

        self.edit_habitat(remove_refuge)
        result = self.habitat("check")
        self.assertEqual(result.returncode, 1)
        self.assertIn(f"{HABITAT}: species[goat].sites: The species has no refuge rule", result.stdout)
        self.assertIn("repair: Add a site rule of kind refuge.", result.stdout)

    def test_habitat_plan_explains_sites_limits_and_corridors(self):
        self.cook_inputs()
        # Deer sites lie on the plain at 500 m and on the ramp above it.
        def adapt(document):
            thicket, meadow = document["species"][0]["sites"][1], document["species"][0]["sites"][0]
            thicket["suitability"][0]["points"] = [[600, 1], [700, 0]]
            meadow["suitability"][0]["points"] = [[700, 0], [800, 1]]
            document["species"][0]["suitability"] = [
                {"field": "terrain.slope", "units": "slope_degrees", "points": [[30, 1], [45, 0]]}
            ]
            document["barriers"][0]["points_metres"] = [[-100, -2000], [-100, 2000]]
            del document["drainage_water"]

        self.edit_habitat(adapt)
        result = self.habitat("plan")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("nodes  65 by 33, every 2 samples", result.stdout)
        self.assertIn("authored as old_oak", result.stdout)
        self.assertIn("cover.fraction (not bound, ignored)", result.stdout)
        self.assertRegex(result.stdout, r"score 87\.69% limited by biome, capacity 6")
        self.assertIn("; barrier motorway cuts it off", result.stdout)
        self.assertIn(": unresolved\n    barrier motorway crosses the ", result.stdout)
        self.assertIn("    barrier: leave a gap in the barrier", result.stdout)
        self.assertIn("removed site 00000000000000ff matches no proposal", result.stdout)
        self.assertEqual(result.stdout, self.habitat("plan").stdout)

        def open_barrier(document):
            document["barriers"] = []

        self.edit_habitat(open_barrier)
        self.assertIn(": open to ", self.habitat("plan").stdout)

        inspected = self.habitat("inspect", "--species", "goat", "--at", "-1000", "0")
        self.assertEqual(inspected.returncode, 0, inspected.stdout + inspected.stderr)
        self.assertIn("node at (-1000.0, 0.0) m\nspecies goat: score 0.0%, unsuitable (needs 50.0%)", inspected.stdout)
        self.assertIn("terrain.slope 0.0 rise/run: suitability 0.0, the limit", inspected.stdout)

    def test_habitat_failures_name_a_next_step(self):
        self.cook_inputs()
        result = self.habitat("plan", biomes=False)
        self.assertEqual(result.returncode, 1)
        self.assertIn("no biome classification is bound", result.stderr)
        self.assertIn("repair: ", result.stderr)
        self.assertEqual(self.habitat("inspect", "--species", "wolf", "--at", "0", "0").returncode, 1)
        self.assertEqual(self.habitat("inspect", "--species", "deer").returncode, 2)
        self.assertEqual(self.habitat("check", "--at", "0", "0").returncode, 2)

    def test_engine_sources_name_no_project_content(self):
        names = set()
        for definition in DEFINITIONS + ["legacy_meadow.biome.json"]:
            document = json.loads((self.fixtures / definition).read_text(encoding="utf-8"))
            names.add(document["id"])
            names.add(document["id"].split(".")[-1])
            slots = document["slots"]
            names.update(slots if isinstance(slots, dict) else (slot["id"] for slot in slots))
        for directory in self.sources:
            for source in directory.rglob("*"):
                if source.suffix not in (".h", ".hpp", ".cpp"):
                    continue
                text = source.read_text(encoding="utf-8")
                for name in names:
                    self.assertNotIn(f'"{name}', text, f"{source} embeds project content {name!r}")


if __name__ == "__main__":
    unittest.main()
