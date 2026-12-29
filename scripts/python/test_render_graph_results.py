"""RV5: baselines of render variables, compared from recorded data without a device or an Editor."""

import contextlib
import copy
import io
import json
import math
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest import mock

from ludus_tools import cli, render_callbacks as callbacks, render_graph, render_graph_build as build
from ludus_tools import render_results as results
from ludus_tools.errors import ToolingError
from test_render_graph_bindings import FIXTURE, WORLD, stage_project

EXACT = {"kind": "Exact"}
POWER = 0.0125  # W through the slit
POWER_ERROR = 0.00001
RELATIVE = 0.01
SAMPLES = 1024
PROFILE = {"array": {"record": [{"id": "x", "type": "Float64"}, {"id": "flux", "type": "Float32"}]}, "capacity": 4}


def variable(name, kind="Float64", *, unit="W", writer="meter", default=None, readers=(), scope="Target"):
    return {"id": name, "namespace": "Slit", "name": name, "type": kind, "scope": scope, "unit": unit,
            "default": default, "readers": list(readers), "writer": writer}


class RenderResultTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.project = Path(temporary.name).resolve() / "project"
        self.fixture = json.loads(FIXTURE.read_text())
        self.fixture["root"]["configurations"][0].pop("script_endpoints")
        stage_project(self.project, self.fixture)
        self.root = next(path for path in self.fixture["bindings"]["graphs"].values() if "Common" in path)
        self.package = self.project / self.root
        (self.package.parent / "transport.slang").write_text("float Exhaustive() { return 1; }\n")
        self.settings = [{"id": "SAMPLES_PER_POINT", "label": "Samples per point", "type": "UInt32", "value": 64,
                          "minimum": 1, "maximum": 4096},
                         {"id": "RECEIVER_WIDTH", "label": "Receiver width", "type": "Float32", "value": 0.02,
                          "minimum": 0, "maximum": 1}]
        self.write_settings()
        (self.project / "meter.luau").write_text("api.WriteFloat64(1, 0)\n")
        self.variables = [
            variable("Power"), variable("PowerError"), variable("Balance", unit=""), variable("Clipped", "Boolean", unit=""),
            variable("Hits", "UInt64", unit=""), variable("Profile", PROFILE, unit="W/m"),
            variable("Wavelength", unit="nm", writer=None, default=550.0, readers=["meter"]),
        ]
        self.values = {"Power": POWER, "PowerError": POWER_ERROR, "Balance": 0.0, "Clipped": False, "Hits": 2 ** 63 + 1,
                       "Profile": [{"x": -1.0, "flux": 0.25}, {"x": 1.0, "flux": 0.5}], "Wavelength": 550.0}
        self.world = {"version": 7, "entities": [
            {"id": "slit", "name": "Slit", "components": {"aperture": {"width": 0.0001}, "transform": {"x": 0}}},
            {"id": "lamp", "name": "Lamp", "components": {"light": {"intensity": 2}}}]}
        self.states, self.sample = {}, SAMPLES
        self.view = {"width": 800, "height": 600, "world_to_clip": [float(i == j) for i in range(4) for j in range(4)]}
        self.fields = [self.field("Power", {"kind": "Variable", "variable": "PowerError"}, relative=RELATIVE)]
        self.fixed_settings, self.fixed_variables, self.is_view_fixed = ["RECEIVER_WIDTH"], ["Wavelength"], True
        self.comparison, self.environment = "", {}

    @staticmethod
    def field(name, uncertainty=None, *, absolute=0, relative=0):
        return {"id": name, "uncertainty": uncertainty or EXACT, "tolerance": {"absolute": absolute, "relative": relative}}

    def write_settings(self):
        (self.package.parent / "main.lushader.json").write_text(json.dumps({"version": 1, "settings": self.settings}))

    def capture(self, name="Slit reference", *, has_choice=True):
        bindings = [{**{key: row[key] for key in ("id", "type", "scope", "unit")},
                     "access": "Read" if row["writer"] is None else "Write"} for row in self.variables]
        sidecar = {"version": 2, "sources": [], "variables": self.variables, "attachments": [
            {"id": "meter", "source": "meter.luau", "targets": [{"world": WORLD}], "graph": "common", "root": self.root,
             "configuration": "Default", "ports": [], "cadence": "BeforeRender", "bindings": bindings}]}
        source = {"frame": 41, "render": 7, "revision": 9, "generation": 2, "sample": self.sample, "epoch": 3}
        rows = [{"id": row["id"], "state": self.states.get(row["id"], "Current"), "problem": "", "writer": row["writer"] or "",
                 "version": 5, "source": source, "bytes": callbacks.pack(row["type"], self.values[row["id"]]).hex()}
                for row in self.variables if row["id"] in self.values]
        request = {"version": 1, "sidecar": json.dumps(sidecar), "sources": {}, "graph": "common", "root": self.root,
                   "configuration": "Default", "target": {"world": WORLD}, "world": self.world, "assets": "ab" * 32,
                   "view": self.view, "values": rows, "environment": self.environment}
        if has_choice:
            request["result"] = {"name": name, "fields": self.fields, "settings": self.fixed_settings,
                                 "variables": self.fixed_variables, "is_view_fixed": self.is_view_fixed,
                                 "comparison": self.comparison}
        return json.dumps(request).encode()

    def save(self, name="Slit reference", **options):
        return results.save(self.project, self.package, self.capture(name), **options)

    def compare(self, path, **options):
        before = (self.project / path).read_bytes()
        report = results.compare_capture(self.project, path, self.package, self.capture(has_choice=False), **options)
        self.assertEqual((self.project / path).read_bytes(), before)
        json.dumps(report, allow_nan=False)
        return report

    def reject(self, code, text, call, *args, **options):
        with self.assertRaises(ToolingError) as caught:
            call(*args, **options)
        self.assertEqual(caught.exception.code, code, caught.exception)
        self.assertIn(text, caught.exception.message)
        self.assertTrue(caught.exception.location["repair"])
        return caught.exception

    def assert_rejected(self, report, code, text):
        self.assertEqual(report["verdict"], "Rejected", report)
        for row in report["fields"]:
            self.assertEqual({row["verdict"], *(item["verdict"] for item in row["components"])}, {"Rejected"}, row)
        problem = next((row for row in report["problems"] if row["code"] == code), None)
        self.assertIsNotNone(problem, report["problems"])
        self.assertIn(text, problem["message"])
        self.assertTrue(problem["repair"])
        return problem

    def test_matching_control_passes_and_a_relocated_project_reopens_the_same_bytes(self):
        saved = self.save()
        self.assertEqual(saved["path"], "render-baselines/slit-reference.json")
        original = (self.project / saved["path"]).read_bytes()
        self.assertNotIn(str(self.project).encode(), original)
        self.project = self.project.rename(self.project.with_name("moved"))
        self.package = self.project / self.root
        report = self.compare(saved["path"])
        self.assertEqual((report["verdict"], report["problems"], report["differences"]), ("Passed", [], []))
        component, = report["fields"][0]["components"]
        self.assertEqual((component["signed"], component["absolute"], component["relative"]), (0, 0, 0))
        self.assertAlmostEqual(component["allowed"], RELATIVE * POWER)
        self.assertAlmostEqual(component["uncertainty"], results.COVERAGE * math.hypot(POWER_ERROR, POWER_ERROR))
        listed, = results.list_records(self.project)["baselines"]
        self.assertEqual((listed["path"], listed["sha256"], listed["problem"]), (saved["path"], saved["sha256"], ""))

    def test_labels_and_layout_change_nothing(self):
        path = self.save()["path"]
        self.world["entities"][0]["name"] = "Renamed slit"
        self.world["entities"].reverse()
        self.world["version"] += 1
        self.variables[0]["name"] = "Transmitted power"
        document = json.loads(self.package.read_text())
        document["configurations"][0].setdefault("layout", {})
        self.assertEqual(self.compare(path)["verdict"], "Passed")

    def test_a_deliberate_energy_bias_fails_with_its_signed_difference(self):
        path = self.save()["path"]
        self.values["Power"] = POWER * 0.95
        report = self.compare(path)
        self.assertEqual((report["verdict"], report["problems"]), ("Failed", []))
        component, = report["fields"][0]["components"]
        self.assertAlmostEqual(component["signed"], -0.05 * POWER)
        self.assertAlmostEqual(component["absolute"], 0.05 * POWER)
        self.assertAlmostEqual(component["relative"], -0.05)
        self.assertTrue(report["fields"][0]["repair"])

    def test_uncertainty_decides_between_pass_fail_and_no_verdict(self):
        path = self.save()["path"]
        self.values["Power"] = POWER * 1.005
        self.assertEqual(self.compare(path)["verdict"], "Passed")
        # The same estimate with ten times the error can be neither accepted nor blamed.
        self.values["PowerError"] = POWER_ERROR * 10
        report = self.compare(path)
        self.assertEqual(report["verdict"], "Unresolved")
        self.assertIn("samples", report["fields"][0]["repair"])
        self.fields[0]["uncertainty"] = {"kind": "Unknown"}
        path = self.save("Unknown error")["path"]
        report = self.compare(path)
        self.assertEqual((report["verdict"], report["fields"][0]["message"]), ("Unresolved", "The uncertainty is unknown."))
        self.assertEqual(report["fields"][0]["components"][0]["signed"], 0)
        self.fields[0]["uncertainty"] = {"kind": "Entered", "value": POWER_ERROR}
        self.assertEqual(self.compare(self.save("Entered error")["path"])["verdict"], "Passed")

    def test_a_method_change_needs_an_explicit_choice_and_stays_listed(self):
        path = self.save()["path"]
        (self.package.parent / "transport.slang").write_text("float Slice() { return 1; }\n")
        (self.project / "meter.luau").write_text("api.WriteFloat64(1, 1)\n")
        self.settings[0]["value"] = 16
        self.write_settings()
        self.sample = SAMPLES // 4
        report = self.compare(path)
        problem = self.assert_rejected(report, "MethodChanged", "transport.slang")
        self.assertEqual(problem["action"], "AllowMethodChange")
        # The numbers stay visible, so the author knows what allowing it would decide.
        self.assertEqual(float(report["fields"][0]["components"][0]["signed"]), 0)
        allowed = self.compare(path, allows_method_change=True)
        self.assertEqual((allowed["verdict"], allowed["problems"]), ("Passed", []))
        labels = {row["label"]: row for row in allowed["differences"]}
        self.assertEqual(set(labels), {"transport.slang", "meter · code", "Samples per point", "Power · samples"})
        self.assertEqual((labels["Samples per point"]["baseline"], labels["Samples per point"]["result"]), ("64", "16"))
        self.assertEqual((labels["Power · samples"]["baseline"], labels["Power · samples"]["result"]), ("1024", "256"))
        self.values["Power"] = POWER * 1.2
        self.assertEqual(self.compare(path, allows_method_change=True)["verdict"], "Failed")

    def test_another_physical_problem_is_rejected_even_with_a_method_change(self):
        path = self.save()["path"]

        def rejected(code, text):
            self.assert_rejected(self.compare(path, allows_method_change=True), code, text)

        slit = self.world["entities"][0]["components"]["aperture"]
        slit["width"] = 0.0002
        rejected("SceneChanged", "Slit · aperture")
        slit["width"] = 0.0001
        added = copy.deepcopy(self.world["entities"][1])
        added["id"] = "lamp-2"
        self.world["entities"].append(added)
        rejected("SceneChanged", "Lamp")
        self.world["entities"].pop()
        self.settings[1]["value"] = 0.04
        self.write_settings()
        rejected("InputChanged", "Receiver width changed from 0.02 to 0.04")
        self.settings[1]["value"] = 0.02
        self.write_settings()
        self.values["Wavelength"] = 633.0
        rejected("InputChanged", "Wavelength changed from 550 nm to 633 nm")
        self.values["Wavelength"] = 550.0
        self.variables[0]["unit"] = self.variables[1]["unit"] = "mW"
        rejected("Incompatible", "Power is now in mW, not W")
        self.variables[0]["unit"] = self.variables[1]["unit"] = "W"
        self.assertEqual(self.compare(path)["verdict"], "Passed")

    def test_the_view_is_part_of_the_sampling_domain_unless_the_author_says_otherwise(self):
        fixed = self.save()["path"]
        self.is_view_fixed = False
        free = self.save("Any view")["path"]
        self.view["width"] = 801
        self.assert_rejected(self.compare(fixed), "DomainChanged", "800 x 600 became 801 x 600")
        report = self.compare(free)
        self.assertEqual((report["verdict"], [row["label"] for row in report["differences"]]), ("Passed", ["Viewport size"]))
        self.view["width"] = 800
        self.view["world_to_clip"][3] = 1e-7
        self.assertEqual(self.compare(fixed)["verdict"], "Passed")
        self.view["world_to_clip"][3] = 0.5
        self.assert_rejected(self.compare(fixed), "DomainChanged", "camera moved")

    def test_stale_missing_and_nonfinite_values_are_refused_with_a_repair(self):
        path = self.save()["path"]
        original = (self.project / path).read_bytes()
        for state, code in (("Previous", "Stale"), ("Pending", "Stale"), ("Failed", "Stale"), ("Blocked", "Stale"),
                            ("Unset", "Missing")):
            self.states["Power"] = state
            with self.subTest(state):
                self.assert_rejected(self.compare(path), code, state.lower())
                self.reject("RenderResult", state.lower(), self.save, "Never written")
        self.states = {"PowerError": "Previous"}
        self.assert_rejected(self.compare(path), "Stale", "PowerError")
        self.states = {}
        for value in (math.nan, math.inf):
            self.values["Power"] = value
            self.assert_rejected(self.compare(path), "Nonfinite", "NaN or infinite")
            self.reject("RenderResult", "NaN or infinite", self.save, "Never written")
        self.values["Power"] = POWER
        self.values["PowerError"] = -1.0
        self.assert_rejected(self.compare(path), "Nonfinite", "negative")
        del self.values["Power"]
        self.assert_rejected(self.compare(path), "Missing", "no value")
        self.variables.pop(0)
        self.assert_rejected(self.compare(path), "Missing", "no longer declared")
        self.assertEqual([row.name for row in (self.project / results.DIRECTORY).iterdir()], [Path(path).name])
        self.assertEqual((self.project / path).read_bytes(), original)

    def test_a_zero_reference_has_no_relative_difference(self):
        self.fields = [self.field("Balance", relative=RELATIVE)]
        path = self.save()["path"]
        self.values["Balance"] = 1e-9
        report = self.compare(path)
        component, = report["fields"][0]["components"]
        self.assertEqual((report["verdict"], component["relative"], component["signed"]), ("Unresolved", None, 1e-9))
        self.assertIn("absolute tolerance", report["fields"][0]["repair"])
        self.fields = [self.field("Balance", absolute=1e-6, relative=RELATIVE)]
        self.values["Balance"] = 0.0
        path = self.save("Absolute")["path"]
        self.values["Balance"] = 1e-9
        self.assertEqual(self.compare(path)["verdict"], "Passed")
        # A baseline inside its own noise is zero too, however large its number looks.
        self.values["Balance"] = 1e-3
        self.fields = [self.field("Balance", {"kind": "Entered", "value": 1e-2}, relative=1)]
        self.assertEqual(self.compare(self.save("Noise")["path"])["verdict"], "Unresolved")

    def test_every_type_keeps_its_exact_value_and_compares_by_component(self):
        self.fields = [self.field(name) for name in ("Clipped", "Hits", "Profile")]
        path = self.save()["path"]
        self.assertEqual(self.compare(path)["verdict"], "Passed")
        self.values["Hits"] += 1
        self.values["Profile"][1]["flux"] = 0.75
        self.values["Clipped"] = True
        report = self.compare(path)
        rows = {row["id"]: row for row in report["fields"]}
        self.assertEqual({row["verdict"] for row in rows.values()}, {"Failed"})
        self.assertEqual((rows["Hits"]["components"][0]["signed"], rows["Hits"]["components"][0]["baseline"]),
                         (1, str(2 ** 63 + 1)))
        worst = rows["Profile"]["components"][0]
        self.assertEqual((worst["path"], worst["signed"], worst["relative"]), ("[1].flux", 0.25, 0.5))
        self.assertIsNone(rows["Clipped"]["components"][0]["signed"])
        self.values["Profile"].pop()
        self.assert_rejected(self.compare(path), "Incompatible", "another number of elements")
        self.values["Profile"] = []
        self.values["Clipped"], self.values["Hits"] = False, 2 ** 63 + 1
        self.assertEqual(self.compare(self.save("Empty")["path"])["verdict"], "Passed")

    def test_an_uncertainty_covers_every_element_of_its_value(self):
        self.variables.append(variable("ProfileError", PROFILE, unit="W/m"))
        self.values["ProfileError"] = [{"x": 0.0, "flux": 0.01}]
        self.fields = [self.field("Profile", {"kind": "Variable", "variable": "ProfileError"}, absolute=0.1)]
        self.reject("RenderResult", "another number of elements", self.save)
        self.assertEqual(results.list_records(self.project)["baselines"], [])
        self.values["ProfileError"].append({"x": 0.0, "flux": 0.01})
        saved = self.save()
        self.assertEqual(self.compare(saved["path"])["verdict"], "Passed")
        # The live estimate can lose an element later, and a file can be edited.
        self.values["ProfileError"].pop()
        self.assert_rejected(self.compare(saved["path"]), "Incompatible", "another number of elements")
        file = self.project / saved["path"]
        record, _ = results.read(self.project, saved["path"])
        record["fields"][0]["uncertainty"]["value"].pop()
        file.write_bytes(results.encode(record))
        self.reject("RenderResultInvalid", "another number of elements", results.read, self.project, saved["path"])

    def test_a_full_project_replaces_but_adds_no_baseline(self):
        with mock.patch.object(results, "MAX_BASELINES", 2):
            first = self.save("First")
            self.save("Second")
            self.reject("RenderResult", "already has 2 baselines", self.save, "Third")
            self.save("First", replace=first["sha256"])
            self.assertEqual(len(results.list_records(self.project)["baselines"]), 2)

    def test_replacement_names_the_confirmed_bytes(self):
        saved = self.save()
        file = self.project / saved["path"]
        original = file.read_bytes()
        self.values["Power"] = POWER * 2
        error = self.reject("RenderResultExists", "already exists", self.save)
        self.assertEqual((error.location["path"], error.location["sha256"]), (saved["path"], saved["sha256"]))
        self.reject("RenderResultExists", "changed since", self.save, replace="0" * 64)
        self.assertEqual(file.read_bytes(), original)
        replaced = self.save(replace=saved["sha256"])
        self.assertEqual(replaced["path"], saved["path"])
        self.assertEqual(self.compare(saved["path"])["verdict"], "Passed")
        file.unlink()
        self.reject("RenderResultExists", "was removed", self.save, replace=replaced["sha256"])
        # Names that share letters keep separate files, also outside ASCII.
        names = ["Slit reference", "Slit  reference!", "슬릿 기준", "슬릿 기준 2"]
        self.assertEqual(len({results.get_path(name) for name in names}), len(names))
        self.assertEqual(results.get_path("SLIT reference"), results.get_path("slit Reference"))

    def test_a_failed_write_keeps_the_earlier_baseline(self):
        with mock.patch.object(build, "_replace", side_effect=OSError(28, "No space left on device")):
            self.reject("RenderResultWrite", "No space left", self.save)
        self.assertFalse((self.project / results.DIRECTORY).exists())
        saved = self.save()
        file = self.project / saved["path"]
        original = file.read_bytes()
        self.values["Power"] = POWER * 2
        with mock.patch.object(build, "_replace", side_effect=PermissionError(13, "Permission denied")):
            self.reject("RenderResultWrite", "Permission denied", self.save, replace=saved["sha256"])
        self.assertEqual([path.name for path in file.parent.iterdir()], [file.name])
        self.assertEqual(file.read_bytes(), original)
        self.save(replace=saved["sha256"])

    def test_a_damaged_file_is_never_read_as_a_result(self):
        path = self.save()["path"]
        file = self.project / path
        original = file.read_bytes()
        record = json.loads(original)
        biased = original.replace(b'"value": 0.0125', b'"value": 0.0126')
        self.assertNotEqual(biased, original)
        newer = {**record, "version": 2}
        no_unit = copy.deepcopy(record)
        del no_unit["fields"][0]["unit"]
        nan = copy.deepcopy(record)
        nan["fields"][0]["value"] = "NaN"
        absolute = copy.deepcopy(record)
        absolute["selection"]["root"] = "/Users/someone/project/main.lurender.json"
        cases = {"truncated": original[:-40], "biased": biased, "empty": b"", "list": b"[]", "binary": b"\xff\x00",
                 "newer": json.dumps(newer).encode(), "member": results.encode(no_unit), "nan": results.encode(nan),
                 "absolute": results.encode(absolute), "nothing": results.encode({**record, "fields": []})}
        for name, data in cases.items():
            with self.subTest(name):
                file.write_bytes(data)
                error = self.reject("RenderResultInvalid", path, results.read, self.project, path)
                self.assertNotIn(str(self.project), error.message)
                row, = results.list_records(self.project)["baselines"]
                self.assertEqual((row["path"], row["problem"]), (path, error.message))
                self.assertEqual(file.read_bytes(), data)
        file.write_bytes(original)
        self.assertEqual(self.compare(path)["verdict"], "Passed")

    def test_records_hold_descriptions_and_no_live_state(self):
        self.environment = {"device": {"available": True, "backend": "Metal", "adapterName": "Apple M5", "vendorId": 1,
                                       "features": {"compute": True}},
                            "tools": {"editorVersion": "development", "qtVersion": "6.12.0"}}
        path = self.save()["path"]
        record = json.loads((self.project / path).read_text())
        self.assertEqual(set(record), {"format", "version", "name", "saved", "selection", "fields", "inputs", "evidence",
                                       "digest"})
        self.assertEqual([row["id"] for row in record["inputs"]["variables"]], ["Wavelength"])
        self.assertEqual([row["id"] for row in record["inputs"]["method"]["events"]], ["meter"])
        self.environment["device"]["backend"] = "Vulkan"
        report = self.compare(path)
        self.assertEqual((report["verdict"], [row["role"] for row in report["differences"]]), ("Passed", ["Machine"]))
        self.environment["device"]["handle"] = 42
        self.reject("RenderResult", "unknown members", self.save, "Handle")

    def test_a_capture_record_is_linked_by_content(self):
        folder = self.project / "captures/slit"
        folder.mkdir(parents=True)
        manifest = {"schemaVersion": 2, "worldPath": WORLD, "sceneAssetsIdentity": "ab" * 32}
        (folder / "comparison.json").write_text(json.dumps(manifest))
        self.comparison = "captures/slit/comparison.json"
        path = self.save()["path"]
        self.assertEqual(self.compare(path)["differences"], [])
        (folder / "comparison.json").write_text(json.dumps({**manifest, "state": "Complete"}))
        report = self.compare(path)
        self.assertEqual((report["verdict"], [row["role"] for row in report["differences"]]), ("Passed", ["Evidence"]))
        (folder / "comparison.json").write_text(json.dumps({**manifest, "worldPath": "title.world.json"}))
        self.reject("RenderResult", "captured title.world.json", self.save, "Other World")
        self.comparison = "../comparison.json"
        self.reject("RenderResult", "invalid project path", self.save, "Outside")

    def run_cli(self, *arguments, data=b""):
        output, errors = io.StringIO(), io.StringIO()
        with (mock.patch.object(sys, "stdin", types.SimpleNamespace(buffer=io.BytesIO(data))),
              contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors)):
            code = cli.main(["--json", "render-graph", *map(str, arguments)])
        return code, json.loads(output.getvalue() or errors.getvalue())

    def test_the_command_line_uses_the_same_comparator(self):
        target = [self.package, "--project", self.project]
        code, saved = self.run_cli("save-result", *target, data=self.capture())
        self.assertEqual(code, 0, saved)
        path = saved["result"]["path"]
        code, listed = self.run_cli("list-results", "--project", self.project)
        self.assertEqual([row["path"] for row in listed["results"]["baselines"]], [path])
        self.values["Power"] = POWER * 0.95
        self.save("Biased")
        files = [self.project / path, self.project / results.get_path("Biased")]
        before = [file.read_bytes() for file in files]
        with mock.patch.object(render_graph, "compile_script_candidates", side_effect=AssertionError("replay compiles nothing")):
            code, replayed = self.run_cli("compare-results", *files)
            self.assertEqual((code, replayed["comparison"]["verdict"]), (0, "Failed"))
            self.assertIn("signed", replayed["comparison"]["text"])
            self.assertEqual(self.run_cli("compare-results", *files, "--check")[0], 1)
            self.assertEqual(self.run_cli("compare-results", files[0], files[0], "--check")[0], 0)
        code, live = self.run_cli("compare-result", *target, "--baseline", path, data=self.capture(has_choice=False))
        self.assertEqual(live["comparison"]["fields"], replayed["comparison"]["fields"])
        self.assertEqual([file.read_bytes() for file in files], before)


if __name__ == "__main__":
    unittest.main()
