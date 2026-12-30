"""Unit tests for packaging regional terrain source credits and redistribution gating."""
from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from ludus_tools.release_model import ToolingError  # noqa: E402
from ludus_tools.terrain_credits import stage_terrain_credits  # noqa: E402


def _make_descriptor(redistribution: str | None = "with_notice", include_cliff: bool = False) -> dict:
    def entry(name: str, licence: str) -> dict:
        data = {
            "source": name,
            "licence": licence,
            "attribution": f"Provider for {name}",
            "sha256": "a" * 64,
        }
        if redistribution is not None:
            data["redistribution"] = redistribution
        return data

    descriptor = {
        "version": 1,
        "crs": "EPSG:25832",
        "datumOffsetMetres": 1500,
        "fine": entry("Bolzano DTM 0.5m", "CC0 1.0"),
        "surroundings": entry("TINITALY 1.1", "CC BY 4.0"),
    }
    if include_cliff:
        descriptor["cliffTexture"] = entry("Dolomite Rock Texture", "CC0 1.0")
    return descriptor


class TerrainCreditsTests(unittest.TestCase):
    def setUp(self) -> None:
        self._temp = tempfile.TemporaryDirectory()
        self.addCleanup(self._temp.cleanup)
        self.root = Path(self._temp.name)
        self.project = self.root / "project"
        self.payload = self.root / "payload"
        self.project.mkdir()
        self.payload.mkdir()

    def test_no_terrain_sources_is_a_noop(self) -> None:
        self.assertFalse(stage_terrain_credits(self.project, self.payload))
        self.assertFalse((self.payload / "licenses/Terrain").exists())

    def test_stages_region_credits_and_updates_notice(self) -> None:
        region_dir = self.project / "terrain-sources/corvara"
        region_dir.mkdir(parents=True)
        descriptor = _make_descriptor("with_notice", include_cliff=True)
        (region_dir / "terrain.source.json").write_text(json.dumps(descriptor), encoding="utf-8")
        (self.payload / "NOTICE.txt").write_text("Built with Ludus.\n", encoding="utf-8")

        self.assertTrue(stage_terrain_credits(self.project, self.payload))
        credits_path = self.payload / "licenses/Terrain/CREDITS.txt"
        self.assertTrue(credits_path.is_file())
        credits = credits_path.read_text(encoding="utf-8")
        self.assertIn("Region: corvara", credits)
        self.assertIn("EPSG:25832", credits)
        self.assertIn("Bolzano DTM 0.5m", credits)
        self.assertIn("TINITALY 1.1", credits)
        self.assertIn("Dolomite Rock Texture", credits)
        self.assertTrue((self.payload / "licenses/Terrain/corvara/LICENSE.txt").is_file())
        self.assertTrue((self.payload / "licenses/Terrain/corvara/terrain.source.json").is_file())
        notice = (self.payload / "NOTICE.txt").read_text(encoding="utf-8")
        self.assertIn("licenses/Terrain/CREDITS.txt", notice)

    def test_refuses_restricted_and_missing_credits(self) -> None:
        region_dir = self.project / "terrain-sources/restricted"
        region_dir.mkdir(parents=True)
        (region_dir / "terrain.source.json").write_text(
            json.dumps(_make_descriptor("restricted")),
            encoding="utf-8",
        )
        with self.assertRaises(ToolingError):
            stage_terrain_credits(self.project, self.payload)
        self.assertFalse((self.payload / "licenses/Terrain").exists())

        broken = _make_descriptor("permitted")
        del broken["surroundings"]["licence"]
        (region_dir / "terrain.source.json").write_text(json.dumps(broken), encoding="utf-8")
        with self.assertRaises(ToolingError):
            stage_terrain_credits(self.project, self.payload)

    def test_refuses_preexisting_destination_and_symlinks(self) -> None:
        region_dir = self.project / "terrain-sources"
        region_dir.mkdir()
        (region_dir / "terrain.source.json").write_text(json.dumps(_make_descriptor(None)), encoding="utf-8")
        existing = self.payload / "licenses/Terrain"
        existing.mkdir(parents=True)
        with self.assertRaises(ToolingError):
            stage_terrain_credits(self.project, self.payload)

        existing.rmdir()
        link_target = self.root / "outside.json"
        link_target.write_text(json.dumps(_make_descriptor("permitted")), encoding="utf-8")
        bad_dir = region_dir / "linked"
        bad_dir.symlink_to(self.root)
        with self.assertRaises(ToolingError):
            stage_terrain_credits(self.project, self.payload)

    def test_allows_legacy_descriptor_without_redistribution_field(self) -> None:
        region_dir = self.project / "terrain-sources"
        region_dir.mkdir()
        (region_dir / "terrain.source.json").write_text(json.dumps(_make_descriptor(None)), encoding="utf-8")
        self.assertTrue(stage_terrain_credits(self.project, self.payload))
        self.assertTrue((self.payload / "licenses/Terrain/CREDITS.txt").is_file())


if __name__ == "__main__":
    unittest.main()
