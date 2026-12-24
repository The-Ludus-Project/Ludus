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
