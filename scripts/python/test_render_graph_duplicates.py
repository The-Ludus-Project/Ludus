"""Tests for the shared-shader gate (render_graph_duplicates.py) of template render graphs."""

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

from render_graph_duplicates import CONFIGURATION, TEMPLATES, check_duplicates, definitions, find_duplicates

ROOT = Path(__file__).resolve().parents[2]
HELPER = """// A helper both packages need.
float ComputeShared(float value)
{
    return value * 2; // comments and spacing do not matter
}
"""
MANIFEST = '{"programs": [{"id": "Shade", "function": "ShadeEntry", "source": "main_shaders/shade.slang"}]}\n'
ENTRY = "float3 ShadeEntry(SceneContext scene) { return float3(0); }\n"


class DefinitionTests(unittest.TestCase):
    def test_definitions_normalize_comments_and_find_every_kind(self):
        source = """#pragma once
#include "other.slang"
static const float3 TABLE[2] = { float3(0), float3(1) };
enum Mode : uint { First = 0, Second = 1 };
struct Record { uint Value; };
[noinline] bool TryRead<T : IReader>(T reader, out uint outValue) { outValue = 0; return true; }
[shader("compute")] void ComputeMain(uint3 id : SV_DispatchThreadID) { }
"""
        found = {(kind, name) for kind, name, _ in definitions(source)}
        self.assertEqual(found, {("enum", "Mode"), ("struct", "Record"), ("function", "TryRead"),
                                 ("function", "ComputeMain")})
        spaced = definitions(HELPER)
        compact = definitions("float ComputeShared(float value) { return value * 2; }")
        self.assertEqual(spaced, compact)

    def test_copies_are_grouped_and_manifest_entry_functions_are_exempt(self):
        files = {
            f"{TEMPLATES}/first/main_shaders/shade.slang": HELPER + ENTRY,
            f"{TEMPLATES}/second/main_shaders/common.slang": HELPER,
            f"{TEMPLATES}/second/main_shaders/shade.slang": ENTRY,
            f"{TEMPLATES}/first/main.lushader.json.in": MANIFEST,
            f"{TEMPLATES}/second/main.lushader.json.in": MANIFEST,
        }
        self.assertEqual(find_duplicates(files), {("function", "ComputeShared"): ["first", "second"]})
        # An edited copy is a different definition; review, not this gate, decides whether it should be shared.
        files[f"{TEMPLATES}/second/main_shaders/common.slang"] = HELPER.replace("* 2", "* 3")
        self.assertEqual(find_duplicates(files), {})


class GateTests(unittest.TestCase):
    def make_repository(self, directory, baseline):
        root = Path(directory)

        def git(*arguments):
            return subprocess.run(
                ["git", *arguments], cwd=root, check=True, text=True, capture_output=True
            ).stdout.strip()

        git("init", "-q")
        git("config", "user.name", "Policy test")
        git("config", "user.email", "policy@example.invalid")
        for package in ("first", "second"):
            shaders = root / TEMPLATES / package / "main_shaders"
            shaders.mkdir(parents=True)
            (shaders / "shade.slang").write_text(ENTRY + HELPER)
            (root / TEMPLATES / package / "main.lushader.json.in").write_text(MANIFEST)
        (root / "config").mkdir()
        (root / CONFIGURATION).write_text(json.dumps({"duplicates": baseline}), encoding="utf-8")
        git("add", ".")
        git("commit", "-qm", "fixture")
        return root, git

    LISTED = [{"kind": "function", "name": "ComputeShared", "packages": ["first", "second"]}]

    def test_listed_copies_pass_and_unlisted_copies_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            root, git = self.make_repository(directory, self.LISTED)
            self.assertEqual(check_duplicates(root), [])
            self.assertEqual(check_duplicates(root, git("rev-parse", "HEAD")), [])
        with tempfile.TemporaryDirectory() as directory:
            root, _ = self.make_repository(directory, [])
            failures = check_duplicates(root)
            self.assertEqual(len(failures), 1, failures)
            self.assertIn("function ComputeShared is copied in first, second", failures[0])
            self.assertIn("reuse-engine-shader-functions", failures[0])

    def test_a_new_copy_of_a_listed_definition_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _ = self.make_repository(directory, self.LISTED)
            third = root / TEMPLATES / "third/main_shaders"
            third.mkdir(parents=True)
            (third / "helpers.slang").write_text(HELPER)
            failures = check_duplicates(root)
            self.assertEqual(len(failures), 1, failures)
            self.assertIn("copied into third beyond", failures[0])

    def test_the_baseline_only_shrinks(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _ = self.make_repository(directory, self.LISTED)
            (root / TEMPLATES / "second/main_shaders/shade.slang").write_text(ENTRY)
            failures = check_duplicates(root)
            self.assertEqual(len(failures), 1, failures)
            self.assertIn("is no longer copied; remove the stale entry", failures[0])
        with tempfile.TemporaryDirectory() as directory:
            listed = [dict(self.LISTED[0], packages=["first", "second", "retired"])]
            root, _ = self.make_repository(directory, listed)
            failures = check_duplicates(root)
            self.assertEqual(len(failures), 1, failures)
            self.assertIn("lists packages that no longer copy it", failures[0])

    def test_malformed_baselines_are_reported(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _ = self.make_repository(directory, [{"kind": "function"}])
            self.assertIn("needs string 'kind' and 'name'", check_duplicates(root)[0])
            (root / CONFIGURATION).write_text("{", encoding="utf-8")
            self.assertIn("invalid JSON", check_duplicates(root)[0])

    def test_the_repository_templates_match_the_baseline(self):
        self.assertEqual(check_duplicates(ROOT), [])


if __name__ == "__main__":
    unittest.main()
