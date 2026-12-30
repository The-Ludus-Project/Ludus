"""Regression checks for the installed-player and live-viewport terrain trial."""
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch

TRIAL = Path(__file__).resolve().parents[2] / "tests/sdk_consumer/cliff_world"
with patch.object(sys, "path", [str(TRIAL), *sys.path]), patch.dict(sys.modules):
    trial = runpy.run_path(str(TRIAL / "layers_trial.py"))


class TerrainLayersTrialTests(unittest.TestCase):
    def test_metal_uses_play_spawn_and_stages_the_same_snapshot_in_the_app(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            snapshot = root / "layers"
            snapshot.mkdir()
            (snapshot / "spawn.txt").write_text("player")
            (snapshot / "world.luplay").write_bytes(b"painted")
            app = root / "installed/Cliff.app"
            (app / "Contents/MacOS").mkdir(parents=True)
            (app / "Contents/MacOS/cliff_player").touch()
            play = trial["play_command"](root, snapshot, True)
            self.assertEqual(play, [root / "editor/ludus_editor.app/Contents/MacOS/ludus_first_person_player",
                                    snapshot / "world.luplay", "player"])
            player, assets = trial["package_command"](app, snapshot, True)
            self.assertTrue(player.is_file())
            self.assertEqual((assets / "world.luplay").read_bytes(), b"painted")
            self.assertFalse((app / "Contents/Resources").exists())
            self.assertEqual(trial["play_command"](root, snapshot, False),
                             [root / "first_person_player/ludus_terrain_player_trial", snapshot])

    def test_p95_pairs_passes_within_frames_and_checks_every_sample(self):
        samples = [dict(frameNs=i * 1e6, passCount=2, rasterNs=[["draw", i * 1e6], ["output", (101-i) * 1e6]])
                   for i in range(1, 101)]
        raw = dict(width=1280, height=960, samples=samples)
        report = trial["summarize"](raw)
        self.assertEqual(report["frameMs"], 95)
        self.assertEqual(report["rasterMs"], 101)
        for change in (dict(passCount=3), dict(rasterNs=[["draw", 1], ["other", 1]]),
                       dict(rasterNs=[["draw", 1], ["output", 0]]), dict(frameNs=float("nan"))):
            with self.subTest(change=change), self.assertRaises(ValueError):
                trial["summarize"](dict(raw, samples=samples[:-1] + [dict(samples[-1], **change)]))
        with self.assertRaises(ValueError):
            trial["summarize"](dict(raw, samples=samples[:-1]))

    def test_metal_limits_are_applied_per_run_and_keep_misses_visible(self):
        reports = {world: dict(width=1280, height=960, passes=["draw"], passCount=1, frameMs=16.67, rasterMs=10)
                   for world in trial["WORLDS"]}
        residency = {world: dict(colorAtlasBytes=4, surfaceAtlasBytes=4, controlBytes=2)
                     for world in trial["WORLDS"]}
        reports["planar"]["rasterMs"] = 11
        reports["cliff"].update(frameMs=17, rasterMs=11.01)
        reports["layers-wide"]["rasterMs"] = 11.01
        trial["check_run"](reports, residency, True)
        self.assertTrue(reports["planar"]["withinAddedLimit"])
        self.assertTrue(reports["planar"]["withinFrameLimit"])
        self.assertFalse(reports["cliff"]["withinAddedLimit"])
        self.assertFalse(reports["cliff"]["withinFrameLimit"])
        self.assertFalse(reports["layers-wide"]["withinAreaLimit"])
        for change in (dict(height=720), dict(passCount=2), dict(passes=["other"])):
            with self.subTest(change=change), self.assertRaises(ValueError):
                trial["check_run"](dict(reports, cliff=dict(reports["cliff"], **change)), residency, True)
        residency["layers-wide"]["controlBytes"] = trial["MAX_LAYER_BYTES"]
        with self.assertRaises(ValueError):
            trial["check_run"](reports, residency, True)


if __name__ == "__main__":
    unittest.main()
