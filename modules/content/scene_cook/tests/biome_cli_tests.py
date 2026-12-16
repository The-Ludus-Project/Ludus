"""Headless EG1 biome workflow through `ludus-cook biome` (issue 3459).

CTest supplies LUDUS_COOK (the ludus-cook executable) and LUDUS_BIOME_MODULE (the biome module directory, whose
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
PALETTE = "environment.biomepalette.json"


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
        result = self.run_biome("format", str(self.root), *DEFINITIONS, f"project_a/{PALETTE}", "--check")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.count("unchanged"), 3)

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
