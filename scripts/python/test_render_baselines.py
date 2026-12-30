"""Tests for RV5 versioned render result baselines and shared headless comparator."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

from ludus_tools import render_baselines as baselines
from ludus_tools.errors import CONFLICT, DIGEST_MISMATCH, ToolingError

PYTHON_ROOT = Path(__file__).resolve().parent


def sha(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def make_record(*, name: str = "exhaustive-pec", method_id: str = "exhaustive", method_revision: int = 1,
                power: float = 0.42, uncertainty: float | None = 0.001,
                abs_tol: float | None = 0.01, rel_tol: float | None = 0.02,
                unit: str = "W", label: str = "Aperture power", field_id: str = "aperture_power",
                scene_fp: str | None = None, domain_fp: str | None = None,
                wavelength_nm: float = 550.0, polarization: str = "TE",
                extent: list[float] | None = None, quadrature: str = "midpoint",
                sample_count: int = 256, seed: int = 42,
                is_replay: bool = False, is_stale: bool = False, state: str = "Current",
                frame: int = 41, render: int = 17, revision: int = 7) -> dict:
    field: dict = {
        "id": field_id,
        "label": label,
        "type": "Float64",
        "unit": unit,
        "value": power,
    }
    if uncertainty is not None:
        field["uncertainty"] = uncertainty
    if abs_tol is not None:
        field["absoluteTolerance"] = abs_tol
    if rel_tol is not None:
        field["relativeTolerance"] = rel_tol
    return {
        "format": baselines.FORMAT,
        "version": baselines.VERSION,
        "id": f"rec-{name}",
        "name": name,
        "label": f"Label for {name}",
        "note": "Reference measurement",
        "schemaRevision": 2,
        "method": {"id": method_id, "revision": method_revision, "label": method_id.title()},
        "provenance": {
            "targetKind": "World",
            "target": "worlds/slit.world.json",
            "graph": "graphs/wave.lurender.json",
            "configuration": "Default",
            "eventId": "integrate_opening",
            "source": "scripts/integrate.luau",
            "planDigest": sha("plan-v1"),
            "frame": frame,
            "render": render,
            "revision": revision,
            "generation": 3,
            "sample": sample_count,
            "epoch": 1,
            "isReplay": is_replay,
            "isStale": is_stale,
            "state": state,
        },
        "inputs": {
            "sceneFingerprint": scene_fp if scene_fp is not None else sha("scene-a"),
            "domainFingerprint": domain_fp if domain_fp is not None else sha("domain-a"),
            "wavelengthNm": wavelength_nm,
            "polarization": polarization,
            "receiverExtent": extent if extent is not None else [1.0, 1.0],
            "quadrature": quadrature,
            "sampleCount": sample_count,
            "seed": seed,
            "extra": {"apertureMm": 50.0},
        },
        "fields": [field],
    }


def run_cli(*args: str, stdin_data: str | None = None) -> subprocess.CompletedProcess[str]:
    env = dict(os.environ, PYTHONPATH=str(PYTHON_ROOT))
    return subprocess.run([sys.executable, "-m", "ludus_tools", *args],
                          input=stdin_data, capture_output=True, text=True, env=env)


class RenderBaselineTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / "project"
        self.root.mkdir()

    def write_capture_manifest(self, rel: str = "captures/run-01/comparison.json",
                               schema_version: int = 1, world_sha: str = "") -> str:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        payload: dict = {"schemaVersion": schema_version, "baseline": {"kind": "rt1"}}
        if world_sha:
            payload["worldSha256"] = world_sha
        path.write_text(json.dumps(payload), encoding="utf-8")
        return rel

    def test_matching_control_and_label_rename_pass(self) -> None:
        saved = baselines.save_baseline(self.root, make_record(), name="control")["baseline"]
        cand = make_record(name="control-cand", label="Renamed Aperture Power", frame=99, render=42, revision=8)
        report = baselines.compare_records(saved, cand)
        self.assertEqual(report["verdict"], "Pass")
        self.assertEqual(report["fields"][0]["id"], "aperture_power")
        self.assertEqual(report["fields"][0]["signedDifference"], 0.0)
        self.assertEqual(report["fields"][0]["absoluteDifference"], 0.0)
        self.assertEqual(report["fields"][0]["relativeDifference"], 0.0)
        self.assertTrue(any(d["classification"] == "provenance_difference" for d in report["differences"]))

    def test_method_change_requires_allowlist_and_lists_estimator_differences(self) -> None:
        saved = baselines.save_baseline(self.root, make_record(method_id="exhaustive", sample_count=1024, seed=1),
                                        name="exhaustive")["baseline"]
        cand = make_record(name="slice-run", method_id="slice", method_revision=2,
                           power=0.422, sample_count=256, seed=7)

        rejected = baselines.compare_records(saved, cand)
        self.assertEqual(rejected["verdict"], "Incompatible")
        self.assertTrue(any("allow" in item["repair"].lower() for item in rejected["incompatibilities"]))

        allowed = baselines.compare_records(saved, cand, allowed_methods=["slice"])
        self.assertEqual(allowed["verdict"], "Pass")
        classifications = {(d["classification"], d["field"]) for d in allowed["differences"]}
        self.assertIn(("allowed_method_change", "method.id"), classifications)
        self.assertIn(("estimator_difference", "method.revision"), classifications)
        self.assertIn(("estimator_difference", "inputs.sampleCount"), classifications)
        self.assertIn(("estimator_difference", "inputs.seed"), classifications)

    def test_changed_scene_or_sampling_domain_is_incompatible(self) -> None:
        saved = baselines.save_baseline(self.root, make_record(), name="domain-base")["baseline"]
        for label, kwargs in (
            ("scene", {"scene_fp": sha("scene-b")}),
            ("domain", {"domain_fp": sha("domain-b")}),
            ("wavelength", {"wavelength_nm": 650.0}),
            ("polarization", {"polarization": "TM"}),
            ("extent", {"extent": [2.0, 1.0]}),
            ("quadrature", {"quadrature": "gauss"}),
        ):
            with self.subTest(change=label):
                report = baselines.compare_records(saved, make_record(**kwargs))
                self.assertEqual(report["verdict"], "Incompatible")
                self.assertTrue(report["repairs"])

    def test_deliberate_energy_bias_reports_signed_and_absolute_difference(self) -> None:
        saved = baselines.save_baseline(self.root, make_record(power=0.50, abs_tol=0.01, rel_tol=0.02),
                                        name="energy-base")["baseline"]
        biased = make_record(power=0.44, abs_tol=0.01, rel_tol=0.02)
        report = baselines.compare_records(saved, biased)
        self.assertEqual(report["verdict"], "Fail")
        field = report["fields"][0]
        self.assertAlmostEqual(field["signedDifference"], -0.06, places=9)
        self.assertAlmostEqual(field["absoluteDifference"], 0.06, places=9)
        self.assertAlmostEqual(field["relativeDifference"], -0.12, places=9)

    def test_zero_denominator_is_guarded(self) -> None:
        saved = baselines.save_baseline(self.root, make_record(power=0.0, abs_tol=None, rel_tol=0.05),
                                        name="zero-ref")["baseline"]
        report = baselines.compare_records(saved, make_record(power=0.001, abs_tol=None, rel_tol=0.05))
        self.assertEqual(report["verdict"], "Inconclusive")
        field = report["fields"][0]
        self.assertFalse(field["isRelativeAvailable"])
        self.assertIsNone(field["relativeDifference"])
        self.assertEqual(field["relativeStatus"], "guarded_zero_denominator")
        self.assertAlmostEqual(field["signedDifference"], 0.001, places=9)
        self.assertAlmostEqual(field["absoluteDifference"], 0.001, places=9)

    def test_uncertainty_straddling_and_unresolved_uncertainty(self) -> None:
        saved = baselines.save_baseline(self.root, make_record(power=1.0, uncertainty=0.02, abs_tol=0.05, rel_tol=None),
                                        name="unc-base")["baseline"]
        straddle = baselines.compare_records(saved, make_record(power=1.04, uncertainty=0.02, abs_tol=0.05, rel_tol=None))
        self.assertEqual(straddle["verdict"], "Inconclusive")

        unresolved_cand = make_record(power=1.001, uncertainty=0.0, abs_tol=0.05, rel_tol=None)
        unresolved_cand["fields"][0]["uncertaintyUnresolved"] = True
        unresolved = baselines.compare_records(saved, unresolved_cand)
        self.assertEqual(unresolved["verdict"], "Inconclusive")

    def test_corrupt_files_and_forbidden_handles_are_rejected(self) -> None:
        saved_info = baselines.save_baseline(self.root, make_record(), name="intact")
        target = self.root / saved_info["path"]
        # Tamper with value without updating digest
        data = json.loads(target.read_text(encoding="utf-8"))
        data["fields"][0]["value"] = 999.0
        target.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaises(ToolingError) as ctx:
            baselines.load_baseline(self.root, "intact")
        self.assertEqual(ctx.exception.code, DIGEST_MISMATCH)

        # Duplicate JSON key
        dup = self.root / "render_baselines" / "dup.luresult.json"
        dup.write_text('{"format":"x","format":"y"}', encoding="utf-8")
        with self.assertRaises(ToolingError):
            baselines.load_baseline(self.root, "dup")

        # NaN literal
        nan_file = self.root / "render_baselines" / "nan.luresult.json"
        nan_file.write_text('{"format":"x","v":NaN}', encoding="utf-8")
        with self.assertRaises(ToolingError):
            baselines.load_baseline(self.root, "nan")

        # List surfaces corrupt files instead of crashing
        listed = baselines.list_baselines(self.root)
        self.assertEqual(len(listed), 3)
        self.assertTrue(all(not item["valid"] for item in listed))

        # Forbidden live handle key
        bad = make_record(name="bad-handle")
        bad["deviceHandle"] = "0xDEADBEEF"
        with self.assertRaises(ToolingError):
            baselines.save_baseline(self.root, bad, name="bad-handle")

        # Replay cannot be promoted to baseline
        with self.assertRaises(ToolingError):
            baselines.save_baseline(self.root, make_record(is_replay=True), name="from-replay")

        # Incomplete/stale states cannot be saved
        for state in ("Unset", "Pending", "Failed", "Blocked"):
            with self.assertRaises(ToolingError):
                baselines.save_baseline(self.root, make_record(state=state), name=f"bad-{state.lower()}")

    def test_replace_confirmation_and_write_failure_recovery(self) -> None:
        info = baselines.save_baseline(self.root, make_record(power=1.0), name="named")
        target = self.root / info["path"]
        original_bytes = target.read_bytes()

        with self.assertRaises(ToolingError) as ctx:
            baselines.save_baseline(self.root, make_record(power=2.0), name="named", replace=False)
        self.assertEqual(ctx.exception.code, CONFLICT)
        self.assertEqual(target.read_bytes(), original_bytes)

        # Simulate unwritable directory so write fails; original file stays intact
        directory = target.parent
        original_mode = stat.S_IMODE(directory.stat().st_mode)
        if os.geteuid() != 0:
            directory.chmod(0o555)
            try:
                with self.assertRaises(ToolingError):
                    baselines.save_baseline(self.root, make_record(power=3.0), name="named", replace=True)
            finally:
                directory.chmod(original_mode)
            self.assertEqual(target.read_bytes(), original_bytes)

        # Explicit replace succeeds
        replaced = baselines.save_baseline(self.root, make_record(power=2.0), name="named", replace=True)
        self.assertEqual(replaced["baseline"]["fields"][0]["value"], 2.0)

    def test_relocated_project_and_capture_comparison_integration(self) -> None:
        manifest_rel = self.write_capture_manifest(schema_version=2, world_sha=sha("world-1"))
        baselines.save_baseline(self.root, make_record(), name="linked", capture_manifest=manifest_rel)

        relocated = Path(self.temp.name) / "moved-project"
        shutil.move(str(self.root), str(relocated))

        _, loaded = baselines.load_baseline(relocated, "linked")
        self.assertEqual(loaded["captureComparison"]["manifest"], manifest_rel)
        self.assertEqual(loaded["captureComparison"]["schemaVersion"], 2)
        self.assertEqual(loaded["captureComparison"]["worldSha256"], sha("world-1"))

        # Candidate referencing a different World SHA-256 fails compatibility
        cand = make_record()
        cand["captureComparison"] = {
            "manifest": manifest_rel,
            "manifestSha256": sha("other-manifest"),
            "schemaVersion": 2,
            "captureId": "",
            "baselineKind": "rt1",
            "worldSha256": sha("world-2"),
            "graphDigest": "",
        }
        report = baselines.compare_records(loaded, cand)
        self.assertEqual(report["verdict"], "Incompatible")

    def test_unit_mismatch_missing_field_and_display_only_tolerance_override(self) -> None:
        info = baselines.save_baseline(self.root, make_record(power=1.0, abs_tol=0.01, rel_tol=None), name="tol")
        base_path = self.root / info["path"]
        before = base_path.read_bytes()

        # Unit mismatch
        unit_bad = baselines.compare_records(info["baseline"], make_record(unit="mW"))
        self.assertEqual(unit_bad["verdict"], "Incompatible")

        # Missing field
        missing_cand = make_record(field_id="other_field")
        missing = baselines.compare_records(info["baseline"], missing_cand)
        self.assertEqual(missing["verdict"], "Incompatible")
        self.assertTrue(any(d["classification"] == "extra_field" for d in missing["differences"]))

        # Display-only tolerance override changes verdict without modifying baseline
        cand = make_record(power=1.03, abs_tol=0.01, rel_tol=None)
        self.assertEqual(baselines.compare_records(info["baseline"], cand)["verdict"], "Fail")
        overridden = baselines.compare_records(
            info["baseline"], cand, tolerance_overrides={"aperture_power": {"absoluteTolerance": 0.05}})
        self.assertEqual(overridden["verdict"], "Pass")
        self.assertEqual(base_path.read_bytes(), before)

    def test_headless_cli_end_to_end_and_exit_codes(self) -> None:
        manifest_rel = self.write_capture_manifest()
        payload = json.dumps(make_record(power=1.0, abs_tol=0.01, rel_tol=0.02))
        save = run_cli("--json", "render-graph", "save-baseline", "--project", str(self.root),
                       "--name", "cli-base", "--capture-manifest", manifest_rel, stdin_data=payload)
        self.assertEqual(save.returncode, 0, save.stderr + save.stdout)

        listed = run_cli("--json", "render-graph", "list-baselines", "--project", str(self.root))
        self.assertEqual(listed.returncode, 0, listed.stderr)
        self.assertEqual(json.loads(listed.stdout)["baselines"][0]["name"], "cli-base")

        # Matching control -> exit 0
        ok = run_cli("--json", "render-graph", "compare-baseline", "--project", str(self.root),
                     "--baseline", "cli-base", "--candidate", "-",
                     stdin_data=json.dumps(make_record(power=1.0)))
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
        self.assertEqual(json.loads(ok.stdout)["comparison"]["verdict"], "Pass")

        # Energy bias -> exit 1 + report file written cleanly
        report_path = self.root / "out-report.json"
        fail = run_cli("--json", "render-graph", "compare-baseline", "--project", str(self.root),
                       "--baseline", "cli-base", "--candidate", "-", "--report", str(report_path),
                       stdin_data=json.dumps(make_record(power=1.2)))
        self.assertEqual(fail.returncode, 1)
        self.assertTrue(report_path.is_file())
        self.assertEqual(json.loads(report_path.read_text(encoding="utf-8"))["verdict"], "Fail")

        # Method change allowlist via CLI
        allowed = run_cli("--json", "render-graph", "compare-baseline", "--project", str(self.root),
                          "--baseline", "cli-base", "--candidate", "-", "--allow-method", "slice",
                          stdin_data=json.dumps(make_record(method_id="slice", power=1.005)))
        self.assertEqual(allowed.returncode, 0, allowed.stdout + allowed.stderr)

        # Corrupt baseline -> exit 2
        corrupt = self.root / "render_baselines" / "broken.luresult.json"
        corrupt.write_text("{not json", encoding="utf-8")
        bad = run_cli("--json", "render-graph", "compare-baseline", "--project", str(self.root),
                      "--baseline", "broken", "--candidate", "-", stdin_data=payload)
        self.assertEqual(bad.returncode, 2)


if __name__ == "__main__":
    unittest.main()
