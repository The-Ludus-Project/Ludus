"""RV4 declarations, generated views and edits, without compiling project code."""
import contextlib
import io
import json
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import unittest

from ludus_tools import render_callback_edit as editing, render_callbacks as callbacks
from ludus_tools import render_graph_bindings as bindings, render_graph_scripts as scripts
from ludus_tools import render_variables as variables
from ludus_tools.errors import ToolingError
from test_render_graph_bindings import FIXTURE, WORLD, stage_project

SELECTION = {"kind": "world", "path": WORLD, "configuration": "Default"}


def stage(root):
    """A project with a bound graph and no render declarations."""
    fixture = json.loads(FIXTURE.read_text())
    stage_project(root, fixture)
    bindings.save(root, json.dumps(fixture["bindings"]).encode())
    return root


def edit(root, action, *, apply=True, **fields):
    return editing.edit(root, json.dumps({"action": action, **fields}).encode(), apply=apply)


def generate(root):
    return callbacks.generate(root, scripts.resolve(root, "world", WORLD, configuration="Default", check_sources=True))


class RenderCallbackTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = stage(Path(temporary.name).resolve() / "project")

    def reject(self, text, call, *args, **fields):
        with self.assertRaises(ToolingError) as caught:
            call(*args, **fields)
        self.assertIn(text, caught.exception.message)
        return caught.exception

    def test_example_declares_a_scalar_collection_dependency_and_status(self):
        preview = edit(self.root, "create-callback", apply=False, id="meter", example=True, **SELECTION)
        self.assertEqual(preview["files"], ["render/callbacks/meter.cpp", "render/callbacks/meter_sampler.cpp"])
        self.assertFalse((self.root / "render").exists())
        self.assertFalse((self.root / scripts.FILE_NAME).exists())
        applied = edit(self.root, "create-callback", id="meter", example=True, **SELECTION)
        self.assertEqual({key: applied[key] for key in ("changes", "files", "document")},
                         {key: preview[key] for key in ("changes", "files", "document")})
        plan, contents = generate(self.root)
        self.assertEqual([operation["id"] for operation in plan["operations"]], ["meter_sampler", "meter"])
        self.assertEqual([slot["id"] for slot in plan["slots"]], ["meter_average", "meter_samples", "meter_scale"])
        source = (self.root / "render/callbacks/meter.cpp").read_text()
        self.assertIn("Outcome::Unresolved", source)
        self.assertIn("inoutTrace.Report", source)
        view = contents["include/ludus_render/meter.hpp"]
        self.assertIn("struct Inputs final", view)
        self.assertIn("ludus_render::types::meter_samples meter_samples{};", view)
        self.assertIn("Implemented in render/callbacks/meter.cpp.", view)
        self.assertIn("Sequence<ludus::foundation::float32, 8>", contents["include/ludus_render/types.hpp"])

    def test_generated_references_lead_to_the_owner(self):
        row = {"id": "gain", "namespace": "Camera", "name": "Gain", "type": "Float32", "scope": "Target", "unit": "EV",
               "default": 1.0, "readers": ["fit"], "writer": None}
        owner = self.root / "owner.cpp"
        owner.write_text("// Camera policy\n// ludus-variable-v1 " + json.dumps(row) + "\n")
        self.reject("unknown variable 'gain'", edit, self.root, "create-callback", id="fit", reads=["gain"], **SELECTION)
        # A grant names the callback, so attach it before its code-first input.
        edit(self.root, "create-callback", id="fit", declare=[{"id": "level", "type": "Float32x3[4]"}], **SELECTION)
        edit(self.root, "add-source", source="owner.cpp")
        edit(self.root, "set-callback", id="fit", reads=["gain"], writes=["level"])
        plan, contents = generate(self.root)
        gain = next(slot for slot in plan["slots"] if slot["id"] == "gain")
        self.assertEqual((gain["owner"], gain["line"]), ("owner.cpp", 2))
        for reference in plan["references"]:
            line = contents[reference["file"]].splitlines()[reference["line"] - 1]
            self.assertIn("Evaluate" if reference["kind"] == "operation" else reference["id"], line)
        self.assertIn("Declared in owner.cpp:2.", contents["include/ludus_render/fit.hpp"])
        described = editing.describe(self.root)
        self.assertIsNone(described["error"])
        self.assertEqual({row["id"]: (row["owner"], row["line"]) for row in described["variables"]},
                         {"gain": ("owner.cpp", 2), "level": ("Project", 0)})
        self.assertEqual(described["callbacks"][0]["bindings"],
                         [{"id": "gain", "access": "Read"}, {"id": "level", "access": "Write"}])
        # One owner per declaration: the Logic window cannot edit it.
        self.reject("owner.cpp owns", edit, self.root, "set-variable", variable={"id": "gain", "type": "Float32"}, replace=True)
        self.reject("owner.cpp owns", edit, self.root, "remove-variable", id="gain")
        # Changing the source requires the explicit rebuild, then an explicit rebind.
        owner.write_text(owner.read_text().replace('"EV"', '"cd/m2"'))
        self.reject("outdated generated declarations", generate, self.root)
        before = (self.root / scripts.FILE_NAME).read_bytes()
        error = self.reject("changed unit", scripts.save, self.root, before, apply=True)
        self.assertEqual(error.code, "RenderGraphScript")
        self.assertEqual((self.root / scripts.FILE_NAME).read_bytes(), before)
        result = edit(self.root, "rebind")
        self.assertEqual(result["resets"], ["gain"])
        self.assertIn("cd/m2", " ".join(result["changes"]))
        generate(self.root)

    def test_the_builds_of_a_callback_are_an_edit(self):
        result = edit(self.root, "create-callback", id="probe", purpose="Development", declare=[{"id": "mark", "type": "Float32"}],
                      **SELECTION)
        self.assertIn("Include probe in development builds only.", result["changes"])
        self.assertEqual(editing.describe(self.root)["callbacks"][0]["purpose"], "Development")
        self.assertNotIn("purpose", " ".join(edit(self.root, "set-callback", id="probe", writes=["mark"])["changes"]))
        self.assertEqual(editing.describe(self.root)["callbacks"][0]["purpose"], "Development")
        self.reject("unknown purpose", edit, self.root, "set-callback", id="probe", writes=["mark"], purpose="Debug")
        result = edit(self.root, "set-callback", id="probe", writes=["mark"], purpose="Required")
        self.assertIn("Include probe in every build.", result["changes"])
        self.assertNotIn(b"purpose", (self.root / scripts.FILE_NAME).read_bytes())

    def test_edits_are_atomic_and_name_their_effects(self):
        edit(self.root, "create-callback", id="meter", example=True, **SELECTION)
        original = (self.root / scripts.FILE_NAME).read_bytes()
        self.reject("ambiguous ID", edit, self.root, "create-callback", id="METER", **SELECTION)
        self.reject("already writes", edit, self.root, "create-callback", id="other", writes=["meter_average"], **SELECTION)
        self.assertFalse((self.root / "render/callbacks/other.cpp").exists())
        self.reject("unknown type", edit, self.root, "set-variable", variable={"id": "x", "type": "Float16"})
        self.reject("invalid path", edit, self.root, "create-callback", id="other", source="../other.cpp", **SELECTION)
        self.assertEqual((self.root / scripts.FILE_NAME).read_bytes(), original)
        # A type change rebinds both users and names the value it resets.
        result = edit(self.root, "set-variable", replace=True, variable={"id": "meter_samples", "type": "Float32[16]"})
        self.assertEqual(result["resets"], ["meter_samples"])
        self.assertEqual(sum("Float32[16]" in change for change in result["changes"]), 2)
        generate(self.root)
        # Detaching a producer leaves its output with a visible default and its source on disk.
        result = edit(self.root, "remove-callback", id="meter_sampler")
        self.assertTrue(any("default []" in change for change in result["changes"]))
        self.assertTrue((self.root / "render/callbacks/meter_sampler.cpp").is_file())
        result = edit(self.root, "remove-variable", id="meter_samples")
        self.assertTrue(any("meter loses access" in change for change in result["changes"]))

    def test_an_existing_source_is_attached_unchanged(self):
        source = self.root / "mine.cpp"
        source.write_text("// ludus_render::mine::Evaluate belongs to the author\n")
        result = edit(self.root, "create-callback", id="mine", source="mine.cpp",
                      declare=[{"id": "x", "type": "Boolean"}], **SELECTION)
        self.assertEqual(result["files"], [])
        self.assertEqual(source.read_text(), "// ludus_render::mine::Evaluate belongs to the author\n")
        source.write_text("int unrelated;\n")
        error = self.reject("no Evaluate definition", generate, self.root)
        self.assertEqual(error.location["source"], "mine.cpp")

    def test_ports_stay_with_the_luau_host(self):
        fixture = json.loads(FIXTURE.read_text())
        document = fixture["scripts"]
        (self.root / "meter.cpp").write_text("")
        document["attachments"][0]["source"] = "meter.cpp"
        self.reject("graph ports need a .luau script", scripts.save, self.root, json.dumps(document).encode())

    def test_names_and_text_cannot_break_out_of_cpp(self):
        self.assertEqual(callbacks._names(["a-b", "class", "Inputs"], "variables"),
                         {"a-b": "a_b", "class": "class_", "Inputs": "Inputs_"})
        self.reject("share the C++ name", callbacks._names, ["a-b", "a_b"], "variables")
        self.assertEqual(callbacks._text('a"\\\u00e9'), '"a\\042\\134\\303\\251"')
        edit(self.root, "create-callback", id="fit", **SELECTION,
             declare=[{"id": "x", "type": "Float32", "name": "ends with \\", "unit": '*/ "'}])
        _, contents = generate(self.root)
        for text in contents.values():
            self.assertFalse(re.search(r"\\\s*$", text, re.MULTILINE))

    def test_packed_layout_matches_the_native_codec(self):
        kind = {"record": [{"id": "ok", "type": "Boolean"}, {"id": "axis", "type": {"vector": "Float64", "length": 2}},
                           {"id": "ids", "type": {"array": "UInt16", "capacity": 3}}]}
        packed = callbacks.pack(kind, {"ok": True, "axis": [1.0, -2.0], "ids": [7]})
        self.assertEqual(packed, struct.pack("<?ddI3H", True, 1.0, -2.0, 1, 7, 0, 0))
        self.assertEqual(len(packed), variables._layout(kind, "type"))
        self.assertEqual(callbacks._nodes(kind), [[13, 3], [0, 0], [11, 2], [10, 0], [12, 3], [6, 0]])
        header = (Path(__file__).resolve().parents[2] / "modules/runtime/render_callbacks/include/ludus/runtime"
                  "/render_callbacks/value_codec.hpp").read_text()
        native = re.search(r"enum class LayoutKind : uint8\n\{(.*?)\};", header, re.DOTALL).group(1)
        self.assertEqual(tuple(re.findall(r"^\s*(\w+),", native, re.MULTILINE)), callbacks.KINDS)

    def test_contract_covers_exactly_the_retained_fields(self):
        row = {"id": "x", "type": "Float32", "unit": "W", "scope": "Target", "name": "X", "default": 1}
        self.assertEqual(callbacks.contract(row), callbacks.contract({**row, "name": "Y", "default": 2}))
        for key, value in (("id", "y"), ("type", "Float64"), ("unit", ""), ("scope", "View")):
            self.assertNotEqual(callbacks.contract(row), callbacks.contract({**row, key: value}))

    def test_unchanged_declarations_write_nothing(self):
        edit(self.root, "create-callback", id="meter", example=True, **SELECTION)
        output = self.root.parent / "generated"
        arguments = ["--project", str(self.root), "--output", str(output), "--world", WORLD, "--configuration", "Default"]
        self.assertEqual(callbacks.main(arguments), 0)
        stamps = {path: path.stat().st_mtime_ns for path in output.rglob("*") if path.is_file()}
        self.assertEqual(callbacks.main(arguments), 0)
        self.assertEqual(stamps, {path: path.stat().st_mtime_ns for path in output.rglob("*") if path.is_file()})
        edit(self.root, "remove-callback", id="meter_sampler")
        self.assertEqual(callbacks.main(arguments), 0)
        self.assertFalse((output / "include/ludus_render/meter_sampler.hpp").exists())
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(callbacks.main([*arguments[:-1], "Missing"]), 1)
        self.assertIn("Missing", errors.getvalue())

    def test_describe_survives_a_broken_document(self):
        self.assertEqual([choice["path"] for choice in editing.describe(self.root)["choices"]][:1], [WORLD])
        (self.root / scripts.FILE_NAME).write_text('{"version":2,"attachments":[{}],"variables":[],"sources":[]}')
        self.assertIn("malformed", editing.describe(self.root)["error"]["message"])
        (self.root / scripts.FILE_NAME).write_text("{")
        self.assertIn("UTF-8 JSON", editing.describe(self.root)["error"]["message"])


def generate_fixture(output):
    """Native build fixture: the worked example, with a producer that also prints to stdout."""
    root = output / "project"
    shutil.rmtree(root, ignore_errors=True)
    root.parent.mkdir(parents=True, exist_ok=True)
    stage(root.resolve())
    edit(root, "create-callback", id="meter", example=True, **SELECTION)
    source = root / "render/callbacks/meter_sampler.cpp"
    text = source.read_text().replace("#include <ludus_render/meter_sampler.hpp>\n",
                                      "#include <ludus_render/meter_sampler.hpp>\n\n#include <cstdio>\n", 1)
    text = text.replace("noexcept\n{\n", 'noexcept\n{\n    (void)std::puts("project output");\n', 1)
    source.write_text(text)
    callbacks.write(root, output / "generated", "world", WORLD, configuration="Default")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--generate":
        generate_fixture(Path(sys.argv[2]))
    else:
        unittest.main()
