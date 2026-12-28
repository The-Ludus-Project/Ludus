"""Tests of the luslc command-line compiler (docs/modules/tooling/shader-language.md#luslc)."""

import argparse
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

import check_format

LUSLC = None
REPOSITORY = None
# Names one luslc call accepts for --byte-address-record: shader_language::MAX_BYTE_ADDRESS_RECORDS.
MAX_BYTE_ADDRESS_RECORDS = 64


def run(*arguments, root):
    return subprocess.run([LUSLC, *arguments, "--root", str(root)], capture_output=True, text=True, check=False)


# A shader that starts visibility at the raw position of the hit the SDK loads (LUSL0561).
VISIBILITY_ORIGIN_SOURCE = (
    '#include "scene_shader.luslh"\n'
    "float32 Shade(in SceneContext scene, in RayLaunch launch, inout RayQueryContext queries,\n"
    "              in IncidentLightSample light)\n"
    "{\n"
    "    SurfaceHit hit = void;\n"
    "    if (LoadVisibilitySurface(scene = scene, launch = launch, inoutQueries <=> queries, outHit => hit) !=\n"
    "        SceneQuery::Surface)\n"
    "    {\n"
    "        return 0.0;\n"
    "    }\n"
    "    return TestVisibility(scene = scene, queries <=> queries, originWorld = hit.PositionWorld, light = light) ==\n"
    "        SceneQuery::Miss ? 1.0 : 0.0;\n"
    "}\n")


def stage_sdk_scene_headers(root):
    """Copy the SDK scene and math declarations, byte for byte, into `root`, with the Slang files
    the math declarations name."""
    repository = pathlib.Path(REPOSITORY)
    math = repository / "modules/foundation/math/shaders"
    for source in (repository / "modules/graphics/renderer/shaders/scene_shader.luslh",
                   math / "foundation_math.luslh", math / "math.slang", math / "complex.slang", math / "double_float.slang"):
        (root / source.name).write_bytes(source.read_bytes())


class LuslcTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)

    def tearDown(self):
        self.directory.cleanup()

    def write(self, path, text):
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")

    def test_lower_writes_slang_with_line_directives(self):
        self.write("main/common.luslh", "static const uint32 COUNT = 4;\n")
        self.write(
            "main/shade.lusl",
            '#include "common.luslh"\n'
            "float32 Scale(in float32 value, in float32 factor = 2.0)\n{\n    return value * factor;\n}\n",
        )
        result = run("lower", "main/shade.lusl", root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('#line 2 "main/shade.lusl"', result.stdout)
        self.assertIn("static const uint COUNT = 4u;", result.stdout)
        self.assertIn("float Scale(float value, float factor)", result.stdout)

    def test_complex_widths_lower_from_sdk_without_colliding_with_copied_graphs(self):
        if not REPOSITORY:
            self.skipTest("requires the SDK math declarations")
        shaders = pathlib.Path(REPOSITORY) / "modules/foundation/math/shaders"
        for name in ("foundation_math.luslh", "math.slang", "complex.slang", "double_float.slang"):
            self.write(name, (shaders / name).read_text(encoding="utf-8"))
        for width, scalar in ((32, "float"), (64, "double")):
            with self.subTest(width=width):
                self.write("probe.lusl", f'''#include "foundation_math.luslh"
struct Complex
{{
    float32 Real;
    float32 Imaginary;
}};
Complex MakeComplex(in Complex value)
{{
    return value;
}}
RWStructuredBuffer<float{width}x2> values;
[stage(compute), threads(1, 1, 1)]
void ComputeMain()
{{
    Complex{width} value = MakeComplex{width}(values[0].x, values[0].y);
    Complex{width} root = ComputeComplexSquareRoot{width}(value);
    Complex{width} result = DivideComplex{width}(ComputeComplexExponential{width}(value), root);
    values[0] = float{width}x2(result.Real + ComputeComplexPhase{width}(value), result.Imaginary);
}}
''')
                result = run("lower", "probe.lusl", root=self.root)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('#include "complex.slang"', result.stdout)
                self.assertIn(f"RWStructuredBuffer<{scalar}2>", result.stdout)
                self.assertIn(f"ComputeComplexExponential{width}(value)", result.stdout)

    def test_double_float_lowers_from_sdk_math_header(self):
        if not REPOSITORY:
            self.skipTest("requires the SDK math declarations")
        shaders = pathlib.Path(REPOSITORY) / "modules/foundation/math/shaders"
        for name in ("foundation_math.luslh", "math.slang", "complex.slang", "double_float.slang"):
            self.write(name, (shaders / name).read_text(encoding="utf-8"))
        self.write("probe.lusl", '''#include "foundation_math.luslh"
RWStructuredBuffer<float32x4> values;
[stage(compute), threads(1, 1, 1)]
void ComputeMain()
{
    DoubleFloat distance = ComputeDoubleFloatDistance(values[0].xyz, values[1].xyz);
    DoubleFloat cycles = ComputeDoubleFloatFractionalCycles(distance, MakeDoubleFloat(values[0].w));
    Complex32 phase = EvaluateDoubleFloatPhase(NegateDoubleFloat(cycles));
    values[2] = float32x4(RoundDoubleFloatToFloat32(distance), cycles.High, phase.Real, phase.Imaginary);
}
''')
        result = run("lower", "probe.lusl", root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('#include "double_float.slang"', result.stdout)
        self.assertIn("ComputeDoubleFloatDistance(", result.stdout)
        self.assertIn("EvaluateDoubleFloatPhase(", result.stdout)

    def test_raw_surface_origin_warns_without_changing_the_result(self):
        if not REPOSITORY:
            self.skipTest("requires the SDK scene declarations")
        stage_sdk_scene_headers(self.root)
        self.write("shade.lusl", VISIBILITY_ORIGIN_SOURCE)
        for style in ("strict", "warn", "off"):
            with self.subTest(style=style):
                checked = run("check", "shade.lusl", "--style", style, root=self.root)
                self.assertEqual(checked.returncode, 0, checked.stderr)
                self.assertEqual(checked.stderr.count("warning LUSL0561"), 1, checked.stderr)
                self.assertIn("shade.lusl:11:77: warning LUSL0561 surface-visibility-origin:", checked.stderr)
                self.assertIn("'receiver = hit'", checked.stderr)
        warned = run("lower", "shade.lusl", root=self.root)
        self.assertEqual(warned.returncode, 0, warned.stderr)
        self.assertIn("warning LUSL0561", warned.stderr)
        # A project copy of the header is not the SDK's: no advisory, the same lowered text.
        (self.root / "scene_shader.luslh").write_bytes(
            (self.root / "scene_shader.luslh").read_bytes() + b"// A project copy.\n")
        copied = run("lower", "shade.lusl", root=self.root)
        self.assertEqual((copied.returncode, copied.stderr), (0, ""))
        self.assertEqual(copied.stdout, warned.stdout)

    def test_output_file_and_check(self):
        self.write("shade.lusl", "static const uint32 COUNT = 4;\n")
        output = self.root / "out" / "shade.lusl.slang"
        output.parent.mkdir()
        self.assertEqual(run("lower", "shade.lusl", "--output", str(output), root=self.root).returncode, 0)
        self.assertIn("COUNT", output.read_text(encoding="utf-8"))
        self.assertEqual(run("check", "shade.lusl", root=self.root).returncode, 0)

    def test_diagnostics_name_file_line_and_code(self):
        self.write("bad.lusl", "void Main()\n{\n    float32 x = 1;\n    uint32 y = x;\n}\n")
        result = run("check", "bad.lusl", root=self.root)
        self.assertEqual(result.returncode, 1)
        self.assertIn("bad.lusl:4:16: error LUSL0504 type-mismatch:", result.stderr)

    def test_style_setting(self):
        self.write("style.lusl", "static const uint32 count = 4;\n")
        self.assertEqual(run("check", "style.lusl", root=self.root).returncode, 1)
        warned = run("check", "style.lusl", "--style", "warn", root=self.root)
        self.assertEqual(warned.returncode, 0)
        self.assertIn("warning LUSL0601", warned.stderr)
        quiet = run("check", "style.lusl", "--style", "off", root=self.root)
        self.assertEqual((quiet.returncode, quiet.stderr), (0, ""))

    def test_argument_bindings_select_the_call_rule(self):
        source = ("void Split(in float32 value, out float32 low, inout float32 total)\n"
                  "{\n    low = value * 0.5;\n    total = total + value;\n}\n"
                  "void Caller(inout float32 sum)\n{\n    float32 half = 0;\n    %s\n}\n")
        directional = ("--argument-bindings", "directional")
        self.write("new.lusl", source % "Split(value = 2.0, low => half, total <=> sum);")
        self.write("old.lusl", (source % "Split(2.0, out half, inout inoutSum);")
                   .replace(" low", " outLow").replace("total", "inoutTotal").replace(" sum", " inoutSum"))
        # The default takes the new call and unprefixed names, and rejects the old form with its repair.
        for arguments in ((), directional):
            accepted = run("check", "new.lusl", *arguments, root=self.root)
            self.assertEqual((accepted.returncode, accepted.stderr), (0, ""))
            for command in ("check", "lower"):
                rejected = run(command, "old.lusl", *arguments, "--style", "off", root=self.root)
                self.assertEqual(rejected.returncode, 1)
                self.assertEqual(rejected.stderr.count("error LUSL0562 unnamed-argument"), 3, rejected.stderr)
                self.assertIn("write 'outLow => value'", rejected.stderr)
                self.assertIn("ludus render-graph migrate-arguments", rejected.stderr)
                self.assertIn("luslc migrate", rejected.stderr)
        # The strict style also asks for names without the direction that every call now states.
        self.write("prefixed.lusl", (source % "Split(value = 2.0, outLow => half, total <=> sum);").replace(" low", " outLow"))
        prefixed = run("check", "prefixed.lusl", root=self.root)
        self.assertIn("LUSL0601", prefixed.stderr)
        # Older sources still check and lower with the old rule, and the new call lowers the same way.
        legacy = run("check", "old.lusl", "--argument-bindings", "compatible", root=self.root)
        self.assertEqual((legacy.returncode, legacy.stderr), (0, ""))
        lowered = [run("lower", "new.lusl", "--style", "off", *arguments, root=self.root)
                   for arguments in (("--argument-bindings", "compatible"), directional)]
        self.assertEqual([result.returncode for result in lowered], [0, 0], lowered[0].stderr)
        self.assertEqual(lowered[0].stdout, lowered[1].stdout)
        self.assertIn("Split(2.0f, half, sum);", lowered[0].stdout)
        invalid = run("check", "new.lusl", "--argument-bindings", "strict", root=self.root)
        self.assertEqual(invalid.returncode, 2)
        self.assertIn("takes compatible or directional", invalid.stderr)

    def test_labels_of_a_renamed_sdk_parameter_name_their_migration(self):
        """An older copied caller still names a parameter that lost its direction prefix."""
        self.write("measure.luslh", "#pragma once\nvoid Measure(in float32 extent, out float32 areaWorld)\n{\n"
                                    "    areaWorld = extent * extent;\n}\n")
        caller = ('#include "measure.luslh"\nfloat32 Sense()\n{\n    float32 sensorAreaWorld = 0.0;\n'
                  "    Measure(%s);\n    return sensorAreaWorld;\n}\n")
        self.write("sense.lusl", caller % "extent = 2.0, outAreaWorld = out sensorAreaWorld")
        rejected = run("check", "sense.lusl", root=self.root)
        self.assertEqual(rejected.returncode, 1)
        self.assertIn("sense.lusl:5:27: error LUSL0564 legacy-argument-name:", rejected.stderr)
        self.assertIn("write 'areaWorld => value'", rejected.stderr)
        self.assertIn("luslc migrate", rejected.stderr)
        older = run("check", "sense.lusl", "--argument-bindings", "compatible", "--style", "off", root=self.root)
        self.assertEqual((older.returncode, older.stderr), (0, ""))
        migrated = run("migrate", "--write", "sense.lusl", root=self.root)
        self.assertEqual(migrated.returncode, 0, migrated.stderr)
        self.assertEqual((self.root / "sense.lusl").read_text(encoding="utf-8"),
                         caller % "extent = 2.0, areaWorld => sensorAreaWorld")
        self.assertEqual(run("check", "sense.lusl", root=self.root).stderr, "")

    def test_output_initializers_lower_to_entry_assignments(self):
        signature = "static const uint32 NO_TRIANGLE = 0xffffffff;\n" \
                    "bool TryFind(in float32 value, out uint32 triangle%s, out float32 distance%s)\n{\n"
        body = "    if (value < 0.0)\n    {\n        return false;\n    }\n" \
               "    distance = value;\n    return true;\n}\n" \
               "bool Caller()\n{\n    uint32  found;\n    float32 range;\n    return %s;\n}\n"
        call = "TryFind(value = 1.0, triangle => found, distance => range)"
        self.write("find.lusl", signature % (" = NO_TRIANGLE", " = 0") + body % call)
        lowered = run("lower", "find.lusl", root=self.root)
        self.assertEqual((lowered.returncode, lowered.stderr), (0, ""))
        self.assertIn("triangle = NO_TRIANGLE;", lowered.stdout)
        self.assertLess(lowered.stdout.index("triangle = NO_TRIANGLE;"), lowered.stdout.index("return false;"))
        self.assertEqual(run("format", "find.lusl", "--check", root=self.root).returncode, 0)
        # The arguments may be written in another order.
        self.write("arrows.lusl", (signature % (" = NO_TRIANGLE", " = 0") + body % (
            "TryFind(distance => range, value = 1.0, triangle => found)")))
        arrows = run("check", "arrows.lusl", root=self.root)
        self.assertEqual((arrows.returncode, arrows.stderr), (0, ""))
        # An initialized output is still required, and a run-time value names its repair.
        self.write("missing.lusl", signature % (" = NO_TRIANGLE", " = 0") + body % "TryFind(value = 1.0, triangle => found)")
        missing = run("check", "missing.lusl", root=self.root)
        self.assertEqual(missing.returncode, 1)
        self.assertNotIn("optional", missing.stderr)
        self.write("runtime.lusl", signature % (" = NO_TRIANGLE", " = value") + body % call)
        runtime = run("check", "runtime.lusl", root=self.root)
        self.assertEqual(runtime.returncode, 1)
        self.assertIn("runtime.lusl:2:", runtime.stderr)
        self.assertIn("assign a run-time value at the start of the body", runtime.stderr)

    def test_define_selects_configuration(self):
        self.write("mode.lusl", "#if MODE == 2\nstatic const uint32 SELECTED = 2;\n#endif\n")
        report = self.root / "report.txt"
        result = run("lower", "mode.lusl", "--define", "UNUSED=1", "--define", "MODE=2",
                     "--report", str(report), root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("SELECTED", result.stdout)
        self.assertEqual(report.read_text(encoding="utf-8"), "configuration-read-mask\t01\n")

    def test_include_directory(self):
        self.write("_sdk/ray.luslh", '#pragma once\nextern slang "ray.slang"\n{\n    struct Ray;\n};\n')
        self.write("_sdk/ray.slang", "struct Ray { float3 DirectionWorld; };\n")
        self.write("main/miss.lusl", '#include "ray.luslh"\nvoid Use(in Ray ray)\n{\n}\n')
        self.assertEqual(run("check", "main/miss.lusl", root=self.root).returncode, 1)
        result = run("lower", "main/miss.lusl", "--include-directory", "_sdk", root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('#include "../_sdk/ray.slang"', result.stdout)

    def test_specialization_budget_and_report(self):
        self.write(
            "shade.lusl",
            "interface Material\n{\n    static const uint32 LOBE_COUNT;\n};\n"
            "concept Opaque<T> = (T : Material) && (T::LOBE_COUNT == 1);\n"
            "struct Plastic : Material\n{\n    static const uint32 LOBE_COUNT = 1;\n};\n"
            "struct Stone : Material\n{\n    static const uint32 LOBE_COUNT = 1;\n};\n"
            "template <Opaque M>\nuint32 Count(in M material)\n{\n    return M::LOBE_COUNT;\n}\n"
            "uint32 Use(in Plastic plastic, in Stone stone)\n{\n    return Count(plastic) + Count(stone);\n}\n",
        )
        report = self.root / "report.txt"
        result = run("lower", "shade.lusl", "--report", str(report), "--max-specializations", "2", root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            report.read_text(encoding="utf-8").splitlines(),
            [
                "specialization\tshade.lusl:15\tCount<Plastic>\t_luslSpecialization0_Count",
                "specialization\tshade.lusl:15\tCount<Stone>\t_luslSpecialization1_Count",
            ],
        )
        over = run("check", "shade.lusl", "--max-specializations", "1", root=self.root)
        self.assertEqual(over.returncode, 1)
        self.assertIn("error LUSL0550 specialization-budget:", over.stderr)
        for budget in ("0", "257", "two"):
            invalid = run("check", "shade.lusl", "--max-specializations", budget, root=self.root)
            self.assertEqual(invalid.returncode, 2)
            self.assertIn("from 1 to 256", invalid.stderr)

    def test_report_lists_bindings_and_vertex_inputs(self):
        self.write(
            "composite.lusl",
            "Texture2D<float32x4> image;\nSamplerState imageSampler;\n"
            "struct Varying\n{\n    float32x4 Position : ClipPosition;\n    float32x2 Uv;\n};\n"
            "[stage(vertex)]\nVarying VertexMain(in float32x4 positionUv)\n{\n"
            "    Varying output = { .Position = positionUv, .Uv = positionUv.zw };\n    return output;\n}\n",
        )
        report = self.root / "report.txt"
        result = run("lower", "composite.lusl", "--report", str(report), root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            report.read_text(encoding="utf-8").splitlines(),
            [
                "binding\tcomposite.lusl:1\timage\tTexture2D\t0",
                "binding\tcomposite.lusl:2\timageSampler\tSamplerState\t1",
                "vertex-input\tcomposite.lusl:9\tpositionUv\t0",
            ],
        )

    def test_byte_address_record_lowers_named_structs(self):
        """--byte-address-record changes the generated Slang of the named struct's buffers, not the report."""
        self.write(
            "records.lusl",
            "struct Hit\n{\n    float32x4 Color;\n    uint32 Count;\n};\n"
            "RWStructuredBuffer<Hit> hits;\n"
            "[stage(compute), threads(1, 1, 1)]\nvoid Main(in uint32x3 dispatchThread : DispatchThreadId)\n{\n"
            "    hits[dispatchThread.x].Count = hits.GetDimensions();\n}\n",
        )
        plain = run("lower", "records.lusl", root=self.root)
        self.assertEqual(plain.returncode, 0, plain.stderr)
        self.assertIn("RWStructuredBuffer<Hit> hits : register(u0);", plain.stdout)
        unmatched = run("lower", "records.lusl", "--byte-address-record", "Absent", root=self.root)
        self.assertEqual((unmatched.returncode, unmatched.stdout), (0, plain.stdout))
        report = self.root / "report.txt"
        lowered = run("lower", "records.lusl", "--byte-address-record", "Absent", "--byte-address-record", "Hit",
                      "--report", str(report), root=self.root)
        self.assertEqual(lowered.returncode, 0, lowered.stderr)
        self.assertIn("RWByteAddressBuffer hits : register(u0);", lowered.stdout)
        self.assertIn(
            "_luslRecordReference<uint>(hits, min(uint(dispatchThread.x), Hit._luslRecordLimit) * Hit._luslStride"
            " + Hit._luslOffset_Count).Value = ",
            lowered.stdout,
        )
        self.assertIn("return bytes / Hit._luslStride;", lowered.stdout)
        self.assertEqual(report.read_text(encoding="utf-8"), "binding\trecords.lusl:6\thits\tRWStructuredBuffer\t0\n")

    def test_byte_address_record_validates_names(self):
        self.write("records.lusl", "static const uint32 COUNT = 4;\n")
        for name in ("not-a-name", "9Lives", ""):
            invalid = run("lower", "records.lusl", "--byte-address-record", name, root=self.root)
            self.assertEqual(invalid.returncode, 2)
            self.assertIn("--byte-address-record takes a struct name", invalid.stderr)
        names = [argument for index in range(MAX_BYTE_ADDRESS_RECORDS + 1)
                 for argument in ("--byte-address-record", f"Record{index}")]
        accepted = run("lower", "records.lusl", *names[:2 * MAX_BYTE_ADDRESS_RECORDS], root=self.root)
        self.assertEqual(accepted.returncode, 0, accepted.stderr)
        over = run("lower", "records.lusl", *names, root=self.root)
        self.assertEqual(over.returncode, 2)
        self.assertIn(f"at most {MAX_BYTE_ADDRESS_RECORDS} --byte-address-record names", over.stderr)

    def test_style_chain_in_read_only_project(self):
        self.write("Shaders/Water/Foam.lusl", "void Test(){return;}\n")
        self.write(".clang-format", "---\nBasedOnStyle: LLVM\nColumnLimit: 140\nIndentWidth: 6\n"
                   "SortIncludes: CaseSensitive\nAccessModifierOffset: -4\n"
                   "AlignConsecutiveDeclarations: Consecutive\nFutureOption: true\n"
                   "---\nLanguage: Java\nIndentWidth: 11\n---\nLanguage: Cpp\nIndentWidth: 4\n")
        self.write("Shaders/.clang-format", "BasedOnStyle: InheritParentConfig\nBinPackArguments: false\n")
        self.write("Shaders/.lusl-format", "BasedOnStyle: InheritClangFormat\nColumnLimit: 120\n"
                   "Ludus:\n  Wrapping: {MaxAlignmentColumn: 74, PreferFewerLines: false}\n"
                   "  Declarations: {LocalColumns: [Name, Assignment]}\n")
        self.write("Shaders/Water/.lusl-format", "BasedOnStyle: InheritParentConfig\nIndentWidth: 2\n"
                   "Ludus:\n  Wrapping:\n    PreferFewerLines: true\n  Declarations:\n    LocalColumns:\n      - Name\n")
        source = "Shaders/Water/Foam.lusl"
        files = list(self.root.rglob("*")) + [self.root]
        before = {p: p.read_bytes() for p in files if p.is_file()}
        try:
            if sys.platform != "win32":
                for path in files:
                    path.chmod(0o555 if path.is_dir() else 0o444)
            report = run("format", "--show-style", source, root=self.root)
            self.assertEqual(report.returncode, 0, report.stderr)
            self.assertIn(".clang-format:8: FutureOption", report.stderr)
            self.assertEqual(report.stderr.count("FutureOption"), 1)
            self.assertNotIn("AccessModifierOffset", report.stderr)
            rows = report.stdout.splitlines()
            self.assertEqual([r for r in rows if ": IndentWidth =" in r], [
                "Ludus:0: IndentWidth = 4", ".clang-format:4: IndentWidth = 6",
                ".clang-format:14: IndentWidth = 4", "Shaders/Water/.lusl-format:2: IndentWidth = 2"])
            self.assertIn(".clang-format:3: ColumnLimit = 140", rows)
            self.assertIn("Shaders/.lusl-format:2: ColumnLimit = 120", rows)
            self.assertIn("Shaders/.lusl-format:4: Ludus.Wrapping.MaxAlignmentColumn = 74", rows)
            self.assertIn("Shaders/Water/.lusl-format:5: Ludus.Wrapping.PreferFewerLines = true", rows)
            self.assertIn("Shaders/Water/.lusl-format:7: Ludus.Declarations.LocalColumns = [Name]", rows)
            self.assertIn("PackArguments.BinPack = OnePerLine [translated]", report.stdout)
            self.assertIn("SortIncludes = CaseSensitive [protected]", report.stdout)
            self.assertIn("AlignConsecutiveDeclarations = Consecutive [translated]", report.stdout)
            self.assertIn("AccessModifierOffset = -4 [inapplicable]", report.stdout)
            printed = run("format", source, root=self.root)
            self.assertEqual(printed.stdout, "void Test()\n{\n  return;\n}\n", printed.stderr)
            self.assertEqual(before, {p: p.read_bytes() for p in self.root.rglob("*") if p.is_file()})
        finally:
            if sys.platform != "win32":
                for path in reversed(files):
                    path.chmod(0o755 if path.is_dir() else 0o644)

    def test_style_limits_and_dialect(self):
        self.write("x.slang", "[shader]\n")
        self.write(".lusl-format", "IndentWidth: 7\n")
        original = (self.root / "x.slang").read_bytes()
        inspected = run("format", "--show-style", "x.slang", root=self.root)
        self.assertIn(".lusl-format:1: IndentWidth = 7", inspected.stdout)
        self.assertIn("Ludus:0: Ludus.Slang.StyleSource = Shader", inspected.stdout)
        refused = run("format", "--write", "x.slang", root=self.root)
        self.assertEqual(refused.returncode, 1)
        self.assertIn("ludus_tools/slang_format.py", refused.stderr)
        self.assertEqual((self.root / "x.slang").read_bytes(), original)
        self.write(".lusl-format", "Ludus: " + "{x: " * 9 + "true" + "}" * 9 + "\n")
        self.assertEqual(run("format", "--show-style", "x.slang", root=self.root).returncode, 1)
        deep = "a/" * 65 + "f.lusl"
        self.write(deep, "void Test(){}\n")
        self.assertIn("Shorten the source path", run("format", deep, root=self.root).stderr)
        for depth in range(1, 18):
            self.write("a/" * depth + ".lusl-format", "BasedOnStyle: InheritParentConfig\n")
        self.write("a/" * 17 + "f.lusl", "void Test(){}\n")
        self.assertIn("Too many inherited files", run("format", "a/" * 17 + "f.lusl", root=self.root).stderr)

    def test_style_root_and_import_policy(self):
        self.write(".lusl-format", "UnknownNative: stop\n")
        self.write("sub/f.lusl", "void Test(){return;}\n")
        self.write("sub/.lusl-format", "BasedOnStyle: InheritParentConfig\n")
        root = self.root / "sub"
        self.assertEqual(run("format", "f.lusl", root=root).returncode, 0)
        self.assertEqual(run("format", "sub/f.lusl", root=self.root).returncode, 1)
        self.write("sub/.lusl-format", "BasedOnStyle: Ludus\n")
        self.assertEqual(run("format", "sub/f.lusl", root=self.root).returncode, 0)
        self.write("sub/.lusl-format", "BasedOnStyle: InheritClangFormat\n")
        self.assertIn("Missing .clang-format", run("format", "f.lusl", root=root).stderr)
        self.write("sub/.clang-format", "BasedOnStyle: InheritParentConfig\n")
        self.assertIn("Missing .clang-format", run("format", "f.lusl", root=root).stderr)
        self.write("sub/.clang-format", "UnknownImport: 1\n")
        for policy, status in (("Ignore", 0), ("Warn", 0), ("Error", 1)):
            self.write("sub/.lusl-format", "BasedOnStyle: InheritClangFormat\n"
                       f"Ludus: {{Inheritance: {{UnsupportedOptions: {policy}}}}}\n")
            result = run("format", "f.lusl", root=root)
            self.assertEqual(result.returncode, status, result.stderr)
            self.assertEqual(".clang-format:1: UnknownImport" in result.stderr, policy != "Ignore")

    def test_reject_bad_style_before_writing(self):
        source = "void Test(){return;}\n"
        self.write("f.lusl", source)
        for invalid in ("IndentWidht: 2", "IndentWidth: 0", "IndentWidth: -1", "IndentWidth: 999999999999999999999",
                        "IndentWidth: 2\nIndentWidth: 3", "Ludus: {Wrapping: {PreferFewerLines: maybe}}",
                        "Ludus: {Wrapping: {}, Wrapping: {}}", "BasedOnStyle: Arbitrary", "ColumnLimit: [42]", "SortIncludes: {Enabled: bogus}",
                        "Ludus: &cycle {Wrapping: *cycle}", "IndentWidth: !!int 4", "Ludus:\n\tWrapping: {}",
                        "Ludus: {Overrides: {Enable: '// lusl-format off'}}", "Ludus: {Wrapping: [",
                        "Ludus: {Declarations: {LocalColumns: [Name, Name]}}", "# " + "x" * 65536):
            with self.subTest(invalid=invalid[:80]):
                self.write(".lusl-format", invalid + "\n")
                result = run("format", "--write", "f.lusl", root=self.root)
                self.assertEqual(result.returncode, 1)
                self.assertIn(".lusl-format:", result.stderr)
                if "IndentWidht" in invalid:
                    self.assertIn("IndentWidth", result.stderr)
                self.assertEqual((self.root / "f.lusl").read_text(encoding="utf-8"), source)
        self.assertEqual(run("format", "--show-style", "--write", "f.lusl", root=self.root).returncode, 2)

    @unittest.skipIf(sys.platform == "win32", "symlink creation can require elevation")
    def test_style_symlink_cycle_and_escape(self):
        self.write("project/f.lusl", "void Test(){return;}\n")
        self.write("outside", "IndentWidth: 6\n")
        root = self.root / "project"
        config = root / ".lusl-format"
        for target in (config, self.root / "outside"):
            config.symlink_to(target)
            result = run("format", "f.lusl", root=root)
            self.assertEqual(result.returncode, 1)
            self.assertIn("symlinks", result.stderr)
            config.unlink()

    def test_format_controls_prose_and_failed_write(self):
        name = "comments.lusl"
        self.write(".lusl-format", "ColumnLimit: 32\nMaxEmptyLinesToKeep: 0\n"
                   "Ludus: {Overrides: {SkipNext: '// freeze'}}\n")
        source = ("// Wrap this ordinary prose at the chosen width.\n\n\n"
                  "// freeze\n  void Hold(){x=0;}\n"
                  "#if ON\n #define X 1\n#endif\ny=2;// result\n")
        expected = ("// Wrap this ordinary prose at\n// the chosen width.\n"
                    "// freeze\n  void Hold(){x=0;}\n"
                    "#if ON\n#    define X 1\n#endif\ny = 2;  // result\n")
        self.write(name, source)
        preview = run("format", name, root=self.root)
        self.assertEqual(preview.returncode, 0, preview.stderr)
        self.assertEqual(preview.stdout, expected)
        self.assertEqual(run("format", "--write", name, root=self.root).returncode, 0)
        self.assertEqual((self.root / name).read_text(encoding="utf-8"), expected)
        self.assertEqual(run("format", "--check", name, root=self.root).returncode, 0)
        self.write(".lusl-format", "ColumnLimit: 32\nReflowComments: Never\n")
        self.assertTrue(run("format", name, root=self.root).stdout.startswith("// Wrap this ordinary prose at\n// the "))
        for marker in ("off", "on", "skip", "keep"):
            broken = f"x=1;\n// lusl-format {marker}\n"
            (self.root / name).write_bytes(broken.encode())
            failed = run("format", "--write", name, root=self.root)
            self.assertEqual(failed.returncode, 1)
            self.assertIn("comments.lusl:2:1:", failed.stderr)
            self.assertIn(f"lusl-format {marker}", failed.stderr)
            self.assertEqual((self.root / name).read_bytes(), broken.encode())

    def test_format_shader_layout_still_checks(self):
        self.write(".lusl-format", "ColumnLimit: 44\n")
        self.write("layout.lusl", """struct Sample { float32x2 Point; float32 Weight; };
float32 Evaluate(in float32 x, in float32 y)
{
    const float32x2x3 basis = float32x2x3(1.0, -20.0, 300.0, -40.0, 5.0, -6.0);
    Sample value = { .Point = float32x2(x, y), .Weight = basis[0][1] };
    return value.Point.x > 0.0 ? value.Weight : y;
}
""")
        for arguments in (("check",), ("format", "--write"), ("format", "--check"), ("check",)):
            result = run(*arguments, "layout.lusl", root=self.root)
            self.assertEqual(result.returncode, 0, result.stderr)
        printed = (self.root / "layout.lusl").read_text(encoding="utf-8")
        self.assertIn("          1.0, -20.0, 300.0,\n        -40.0,   5.0,  -6.0);", printed)
        self.assertIn("    Sample value =\n    {\n        .Point", printed)

    def test_format_check_and_write(self):
        self.write("format.lusl", "static const uint32 COUNT=4;\n")
        self.assertEqual(run("format", "--check", "format.lusl", root=self.root).returncode, 1)
        self.assertEqual(run("format", "--write", "format.lusl", root=self.root).returncode, 0)
        self.assertEqual((self.root / "format.lusl").read_text(encoding="utf-8"), "static const uint32 COUNT = 4;\n")
        self.assertEqual(run("format", "--check", "format.lusl", root=self.root).returncode, 0)

    def test_format_range_honors_overrides_before_writing(self):
        name = "controlled.lusl"
        path = self.root / name
        prefix = b"// lusl-format off\r\na= 1;\r\n// lusl-format on\r\n"
        path.write_bytes(prefix + b"b=2;// attached\r\n")
        result = run("format", "--range", f"0:{path.stat().st_size}", "--write", name, root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(path.read_bytes(), prefix + b"b = 2;  // attached\r\n")
        broken = b"a=1;\n// lusl-format off\nb=2;\n"
        path.write_bytes(broken)
        failed = run("format", "--range", "0:4", "--write", name, root=self.root)
        self.assertEqual(failed.returncode, 1)
        self.assertIn("lusl-format on", failed.stderr)
        self.assertEqual(path.read_bytes(), broken)

    def test_format_range(self):
        text = "// \u00e9\nint32 a=1;\nvoid F(){a=2; b=3;}\n"
        source = text.encode("utf-8")
        self.write("range.lusl", text)

        def format_range(offset, length, *options):
            return run("format", *options, "--range", f"{offset}:{length}", "range.lusl", root=self.root)

        caret = source.index(b"b=3")
        formatted = format_range(caret, 0)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertEqual(formatted.stdout, text.replace(" b=3;", "\n    b = 3;\n"))
        self.assertEqual(format_range(caret, 0, "--check").returncode, 1)
        cut = format_range(source.index(b"a=2"), 2)
        self.assertEqual(cut.returncode, 1)
        self.assertIn("cuts through a statement", cut.stderr)
        start = source.index(b"void")
        self.assertIn(f"--range {start}:{len(source) - 1 - start} for its declaration", cut.stderr)
        self.assertIn("splits a UTF-8 character", format_range(4, 0).stderr)
        self.assertIn("outside the file", format_range(len(source) + 1, 0).stderr)
        self.assertEqual(format_range("x", 0).returncode, 2)
        self.assertEqual(run("format", "--range", "0:0", "range.lusl", "other.lusl", root=self.root).returncode, 2)
        self.assertEqual((self.root / "range.lusl").read_bytes(), source)
        self.assertEqual(format_range(0, len(source), "--write").returncode, 0)
        self.assertEqual(run("format", "--check", "range.lusl", root=self.root).returncode, 0)

    def test_format_range_from_another_layout(self):
        self.write("range.slang", "int  a;\nint  $b;\n")

        def format_range(layout, *options):
            return subprocess.run([str(LUSLC), "format", "--root", str(self.root), *options], input=layout.encode("utf-8"),
                                  capture_output=True, check=False)

        layout = "int a;\nint $b;\n"
        self.assertEqual(format_range(layout, "--range", "9:0", "--layout-stdin", "range.slang").stdout,
                         b"int  a;\nint $b;\n")
        other = format_range("int c;\n", "--range", "9:0", "--layout-stdin", "range.slang")
        self.assertEqual((other.returncode, other.stdout), (1, b""))
        self.assertIn(b"formatting changed a token", other.stderr)
        for options in (("--layout-stdin", "range.slang"), ("--range", "0:0", "--layout-stdin", "range.lusl")):
            self.assertEqual(format_range(layout, *options).returncode, 2)

    def test_control_flow_blocks_required_under_every_style(self):
        self.write("valid.lusl", """static const uint32 LIMIT = 2;
uint32 Compute(in bool isFirst, in bool isSecond)
{
    uint32 total = 0;
    if (isFirst == true)
    {
        total = 1;
    }
    else if (isSecond == true)
    {
        total = 2;
    }
    else
    {
    }
    [unroll] for (uint32 i = 0; i < LIMIT; ++i)
    {
        continue;
    }
    do
    {
        total += 1;
    } while (total < LIMIT);
    switch (total)
    {
        case 0:
            return 0;
        default:
            break;
    }
    return total;
}
""")
        self.assertEqual(run("check", "valid.lusl", root=self.root).returncode, 0)
        self.assertEqual(run("format", "--check", "valid.lusl", root=self.root).returncode, 0)

        self.write("unbraced.lusl", """uint32 Fail(in bool isOn)
{
    if (isOn == true)
        return 1;
    do
        return 2;
    while (isOn == true);
    return 0;
}
""")
        for style in ("strict", "warn", "off"):
            result = run("check", "unbraced.lusl", "--style", style, root=self.root)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("unbraced.lusl:4:9: error LUSL0301 unexpected-token:", result.stderr)
            self.assertIn("'if'", result.stderr)
            self.assertIn("wrap the body in '{ ... }'", result.stderr)
            self.assertIn("unbraced.lusl:6:9: error LUSL0301 unexpected-token:", result.stderr)
            self.assertIn("'do'", result.stderr)

        # Formatting stays whitespace-only and never inserts missing braces.
        formatted = run("format", "--write", "unbraced.lusl", root=self.root)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("if (isOn == true)\n        return 1;\n", (self.root / "unbraced.lusl").read_text(encoding="utf-8"))
        self.assertEqual(run("check", "unbraced.lusl", root=self.root).returncode, 1)

    def test_migrate_previews_then_writes_the_same_edits(self):
        header = ("#pragma once\nvoid Load(in uint32 index, out uint32 outWord)\n{\n    outWord = index;\n}\n")
        module = ('#include "load.luslh"\nuint32 %s()\n{\n    uint32 word = 0;\n    Load(1, out word); // keep\n'
                  "    return word;\n}")
        self.write("load.luslh", header)
        self.write("a.lusl", module % "First")
        self.write("b.lusl", module % "Second")
        programs = ("--all-callers", "a.lusl", "b.lusl")
        preview = run("migrate", *programs, root=self.root)
        self.assertEqual(preview.returncode, 0, preview.stderr)
        self.assertEqual((self.root / "a.lusl").read_text(encoding="utf-8"), module % "First")
        self.assertIn("--- a.lusl\n+++ a.lusl\n@@ -2,6 +2,6 @@\n", preview.stdout)
        self.assertIn("-    Load(1, out word); // keep\n+    Load(index = 1, word => word); // keep\n", preview.stdout)
        self.assertIn(" }\n\\ No newline at end of file\n", preview.stdout)
        self.assertIn("2 calls and 1 parameter names in 3 files would change", preview.stderr)
        self.assertEqual(run("migrate", "--check", *programs, root=self.root).returncode, 1)
        written = run("migrate", "--write", *programs, root=self.root)
        self.assertEqual((written.returncode, written.stdout), (0, ""), written.stderr)
        self.assertIn("out uint32 word)\n{\n    word = index;", (self.root / "load.luslh").read_text(encoding="utf-8"))
        again = run("migrate", "--check", *programs, root=self.root)
        self.assertEqual((again.returncode, again.stdout), (0, ""), again.stderr)
        for name in ("a.lusl", "b.lusl"):
            checked = run("check", name, root=self.root)
            self.assertEqual((checked.returncode, checked.stderr), (0, ""))

    def test_migrate_keeps_names_and_owners_it_must_not_change(self):
        self.write("_sdk/sdk.luslh", "#pragma once\nvoid Get(out uint32 outWord)\n{\n    outWord = 1;\n}\n"
                                     "void Twice(out uint32 outWord)\n{\n    Get(out outWord);\n}\n")
        self.write("made.luslh", "// Generated by a tool; do not edit.\n#pragma once\n#include \"sdk.luslh\"\n"
                                 "void Make(out uint32 outWord)\n{\n    Get(out outWord);\n}\n")
        self.write("shared.luslh", "#pragma once\nvoid Share(out uint32 outWord)\n{\n    outWord = 1;\n}\n")
        self.write("main.lusl", '#include "made.luslh"\n#include "shared.luslh"\nvoid Main()\n{\n    uint32 word = 0;\n'
                                "    Make(out word);\n    Twice(out word);\n    Share(out word);\n}\n")
        arguments = ("--include-directory", "_sdk", "main.lusl")
        result = run("migrate", "--write", *arguments, root=self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("made.luslh:4:22: note generated-file: ", result.stderr)
        self.assertIn("_sdk/sdk.luslh:8:5: note external-file: ", result.stderr)
        self.assertIn("shared.luslh:2:23: note unavailable-caller: ", result.stderr)
        text = (self.root / "main.lusl").read_text(encoding="utf-8")
        for name in ("Make", "Twice", "Share"):
            self.assertIn(f"{name}(outWord => word);", text)
        # The old rule's names stay when only the calls are to change.
        self.write("keep.lusl", "void Set(out uint32 outWord)\n{\n    outWord = 1;\n}\n"
                                "void Main()\n{\n    uint32 word = 0;\n    Set(out word);\n}\n")
        kept = run("migrate", "--argument-bindings", "compatible", "keep.lusl", root=self.root)
        self.assertIn("+    Set(outWord => word);", kept.stdout)
        self.assertNotIn("+void Set(", kept.stdout)

    def test_migrate_groups_cover_every_configuration(self):
        self.write("wide.lusl", "void Set(out uint32 outWord)\n{\n#if WIDE\n    outWord = 2;\n#else\n    outWord = 1;\n"
                                "#endif\n}\n")
        directional = ("--define", "WIDE=0", "wide.lusl")
        narrow = run("migrate", *directional, root=self.root)
        self.assertEqual((narrow.returncode, narrow.stdout), (0, ""), narrow.stderr)
        self.assertIn("wide.lusl:4:5: note inactive-code: ", narrow.stderr)
        both = run("migrate", *directional, "--group", "--define", "WIDE=1", "wide.lusl", root=self.root)
        self.assertEqual(both.returncode, 0, both.stderr)
        self.assertIn("+    word = 2;", both.stdout)
        self.assertIn("+    word = 1;", both.stdout)
        self.assertEqual(run("migrate", "--group", "wide.lusl", root=self.root).returncode, 2)
        self.assertEqual(run("migrate", "--check", "--write", "wide.lusl", root=self.root).returncode, 2)

    def test_migrate_reports_what_it_cannot_read(self):
        self.write("broken.lusl", "void F(out uint32 outWord)\n{\n    outWord = missing;\n}\n")
        broken = run("migrate", "broken.lusl", root=self.root)
        self.assertEqual(broken.returncode, 1)
        self.assertIn("broken.lusl:3:15: note program-errors: ", broken.stderr)
        self.write("only.luslh", "#pragma once\n")
        header = run("migrate", "only.luslh", root=self.root)
        self.assertEqual(header.returncode, 1)
        self.assertIn("needs at least one .lusl module", header.stderr)

    def test_format_call_layout_matches_shader_language(self):
        source = ("void F()\n{\n    const bool hasValidSensorFootprint = TryComputeSensorFootprint(\n"
                  "        launch, float32x2(0), extent,\n"
                  "        out visibleSensorMinWorld, out visibleSensorMaxWorld, out visibleSensorAreaWorld);\n}\n")
        for limit in (119, 120, 121):
            with self.subTest(limit=limit):
                self.write(".lusl-format", f"ColumnLimit: {limit}\n")
                self.write("sample.lusl", source)
                preview = run("format", "sample.lusl", root=self.root)
                self.assertEqual(preview.returncode, 0, preview.stderr)
                expected = [40, 117, 62] if limit == 119 else [96, 120, 95]
                self.assertEqual([len(line) for line in preview.stdout.splitlines()[2:-1]], expected)
                self.assertEqual(run("format", "--check", "sample.lusl", root=self.root).returncode, 1)
                written = run("format", "--write", "sample.lusl", root=self.root)
                self.assertEqual(written.returncode, 0, written.stderr)
                self.assertEqual((self.root / "sample.lusl").read_text(encoding="utf-8"), preview.stdout)
                self.assertEqual(run("format", "--check", "sample.lusl", root=self.root).returncode, 0)

        self.write(".lusl-format", "ColumnLimit: 32\n")
        self.write("named.lusl", "Fail(queries<=>queries,reason=INVALID,area=>sensorArea);")
        self.assertEqual(run("format", "named.lusl", root=self.root).stdout,
                         "Fail(queries <=> queries,\n     reason   = INVALID,\n     area     => sensorArea);\n")
        for bad in ("Call(/*", "F(" * 5000 + "x" + ")" * 5000):
            self.write("broken.lusl", bad)
            failed = run("format", "--write", "broken.lusl", root=self.root)
            self.assertEqual(failed.returncode, 1, failed.stderr)
            self.assertEqual((self.root / "broken.lusl").read_bytes(), bad.encode())

    def test_repository_sources_are_formatted(self):
        """Every .lusl and .luslh file in the repository keeps the formatter's layout."""
        if REPOSITORY is None:
            self.skipTest("pass --repository to check the repository's LUSL sources")
        check_format.check(pathlib.Path(REPOSITORY), pathlib.Path(LUSLC))

    def test_repository_check_uses_current_style_after_a_rename(self):
        compiler = pathlib.Path(LUSLC)
        self.write(".lusl-format", "IndentWidth: 2\n")
        self.write("nested/.lusl-format", "BasedOnStyle: InheritParentConfig\n")
        self.write("nested/old.lusl", "void Test()\n{\n  return;\n}\n")
        self.write("nested/out/ignored.lusl", "void Ignored(){}")
        self.write(".git/ignored.luslh", "void Ignored(){}")
        check_format.check(self.root, compiler)
        name = "nested/new name.luslh"
        (self.root / "nested/old.lusl").rename(self.root / name)
        self.write(".lusl-format", "IndentWidth: 4\n")
        with self.assertRaisesRegex(RuntimeError, "nested/new name.luslh: not formatted") as failure:
            check_format.check(self.root, compiler)
        self.assertIn("format --write --root . 'nested/new name.luslh'", str(failure.exception))
        self.assertEqual(run("format", "--write", name, root=self.root).returncode, 0)
        check_format.check(self.root, compiler)
        self.write(".lusl-format", "IndentWidht: 2\n")
        with self.assertRaisesRegex(RuntimeError, ".lusl-format:1"):
            check_format.check(self.root, compiler)

    def test_repository_check_includes_generated_layouts_without_overwriting_them(self):
        name = "modules/graphics/renderer/shaders/ggx_albedo_table_layout.luslh"
        source = "static const uint32 COUNT=4;\n"
        self.write(name, source)
        with self.assertRaisesRegex(RuntimeError, "generate_lusl_layouts.py") as failure:
            check_format.check(self.root, pathlib.Path(LUSLC))
        self.assertNotIn("--write", str(failure.exception))
        self.assertEqual((self.root / name).read_text(encoding="utf-8"), source)

    def test_early_check_reports_missing_candidate_without_falling_back(self):
        missing = self.root / "missing%compiler"
        result = subprocess.run([sys.executable, check_format.__file__, "--luslc", missing],
                                env={**os.environ, "GITHUB_ACTIONS": "true"}, text=True, capture_output=True)
        self.assertEqual(result.returncode, 1)
        self.assertTrue(result.stderr.startswith("::warning title=LUSL formatting::"), result.stderr)
        self.assertIn("missing%25compiler", result.stderr)
        self.assertIn("Build the luslc target", result.stderr)

    def test_repository_check_rejects_empty_inventory_and_checks_the_last_batch(self):
        compiler = pathlib.Path(LUSLC)
        with self.assertRaisesRegex(RuntimeError, "No LUSL sources"):
            check_format.check(self.root, compiler)
        for index in range(check_format.MAX_FORMAT_FILES):
            self.write(f"file{index}.lusl", "static const uint32 COUNT = 4;\n")
        self.write("tail.luslh", "static const uint32 COUNT=4;\n")
        with self.assertRaisesRegex(RuntimeError, "tail.luslh: not formatted"):
            check_format.check(self.root, compiler)

    def test_too_many_paths_name_the_limit(self):
        """A format call beyond the snapshot's file limit says how to repair it instead of printing usage."""
        names = [f"file{i}.lusl" for i in range(check_format.MAX_FORMAT_FILES + 1)]
        for name in names:
            self.write(name, "static const uint32 COUNT = 4;\n")
        self.assertEqual(run("format", "--check", *names[:check_format.MAX_FORMAT_FILES], root=self.root).returncode, 0)
        result = run("format", "--check", *names, root=self.root)
        self.assertEqual(result.returncode, 2)
        self.assertIn(f"at most {check_format.MAX_FORMAT_FILES} FILE arguments", result.stderr)
        self.assertIn("split the list into several calls", result.stderr)

    def test_usage(self):
        result = subprocess.run([LUSLC], capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 2)
        self.assertIn("usage: luslc", result.stderr)


def utf16_offset(text, position):
    """The index in `text` of an LSP position, whose character counts UTF-16 code units."""
    lines = text.split("\n")
    index = sum(len(line) + 1 for line in lines[:position["line"]])
    units = 0
    for character in lines[position["line"]]:
        if units >= position["character"]:
            break
        units += 2 if ord(character) > 0xFFFF else 1
        index += 1
    return index


def apply_text_edits(text, edits):
    """Apply LSP TextEdits, whose ranges all refer to the original text."""
    spans = sorted(((utf16_offset(text, edit["range"]["start"]), utf16_offset(text, edit["range"]["end"]),
                     edit["newText"]) for edit in edits), reverse=True)
    for start, end, inserted in spans:
        text = text[:start] + inserted + text[end:]
    return text


class LanguageServer:
    """A minimal LSP client: framed JSON-RPC over the server's standard input and output."""

    def __init__(self, root, *arguments):
        self.process = subprocess.Popen([LUSLC, "lsp", "--root", str(root), *arguments], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.next_id = 0
        self.notifications = []

    def send(self, message):
        body = json.dumps({"jsonrpc": "2.0", **message}).encode("utf-8")
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.process.stdin.flush()

    def receive(self):
        length = None
        while True:
            line = self.process.stdout.readline()
            if not line:
                raise AssertionError("the language server closed its output")
            if line in (b"\r\n", b"\n"):
                break
            name, _, value = line.decode("ascii").partition(":")
            if name.strip().lower() == "content-length":
                length = int(value.strip())
        return json.loads(self.process.stdout.read(length))

    def request(self, method, params):
        self.next_id += 1
        self.send({"id": self.next_id, "method": method, "params": params})
        while True:
            message = self.receive()
            if message.get("id") == self.next_id:
                return message
            self.notifications.append(message)

    def notify(self, method, params):
        self.send({"method": method, "params": params})

    def diagnostics(self):
        """The next publishDiagnostics notification."""
        while True:
            message = self.notifications.pop(0) if self.notifications else self.receive()
            if message.get("method") == "textDocument/publishDiagnostics":
                return message["params"]

    def close(self):
        self.request("shutdown", None)
        self.notify("exit", None)
        return self.process.wait(timeout=10)


class LanguageServerTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name).resolve()
        (self.root / "common.luslh").write_text(
            "#pragma once\nstruct Light\n{\n    float32x3 Color;\n    float32 Power;\n};\n"
            "float32 Scale(in float32 value)\n{\n    return value * 2.0;\n}\n", encoding="utf-8")
        self.server = LanguageServer(self.root)
        self.addCleanup(self.directory.cleanup)

    def tearDown(self):
        self.stop(self.server)

    @staticmethod
    def stop(server):
        if server.process.poll() is None:
            server.process.kill()
            server.process.wait()
        server.process.stdin.close()
        server.process.stdout.close()
        server.process.stderr.close()

    def test_format_virtual_source_rechecks_missing_and_changed_styles(self):
        server = self.server
        server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(), "capabilities": {}})
        server.notify("initialized", {})
        uri = (self.root / "virtual.lusl").as_uri()
        server.notify("textDocument/didOpen", {"textDocument": {
            "uri": uri, "languageId": "lusl", "version": 1, "text": "void Test(){return;}\n"}})
        server.diagnostics()

        def request():
            return server.request("textDocument/formatting", {
                "textDocument": {"uri": uri}, "options": {"tabSize": 8, "insertSpaces": False}})

        config = self.root / ".lusl-format"
        self.assertIn("\n    return;", request()["result"][0]["newText"])
        for width in (2, 3):
            config.write_text(f"IndentWidth: {width}\n", encoding="utf-8")
            self.assertEqual(request()["result"][0]["newText"], "void Test()\n{\n" + " " * width + "return;\n}\n")
        config.write_text("IndentWidh: 2\n", encoding="utf-8")
        self.assertIn(".lusl-format:1: IndentWidh", request()["error"]["message"])
        config.unlink()
        self.assertIn("\n    return;", request()["result"][0]["newText"])
        self.assertFalse((self.root / "virtual.lusl").exists())

    def test_formats_ranges_with_minimal_edits(self):
        server = self.server
        initialized = server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(),
                                                    "capabilities": {}})
        self.assertEqual(initialized["result"]["capabilities"]["documentRangeFormattingProvider"],
                         {"rangesSupport": True})
        server.notify("initialized", {})
        uri = (self.root / "main.lusl").as_uri()
        text = ("void F()\r\n{\r\n    /* \U0001f600 */ a=1; // one\r\n  b=G( c,\r\n       d );\r\n    e=2;\r\n}\r\n")
        server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl", "version": 1,
                                                                "text": text}})
        server.diagnostics()

        def spot(needle, width=0):
            line = next(index for index, value in enumerate(text.split("\r\n")) if needle in value)
            column = len(text.split("\r\n")[line].split(needle)[0].encode("utf-16-le")) // 2
            return {"start": {"line": line, "character": column}, "end": {"line": line, "character": column + width}}

        def request(method="rangeFormatting", **ranges):
            return server.request(f"textDocument/{method}", {
                "textDocument": {"uri": uri}, **ranges, "options": {"tabSize": 8, "insertSpaces": False}})

        edits = request(range=spot("a=1", 4))["result"]
        self.assertEqual([edit["newText"] for edit in edits], [" ", " "])
        self.assertEqual(apply_text_edits(text, edits), text.replace("a=1", "a = 1"))
        edits = request(range=spot("b=G"))["result"]
        self.assertEqual(apply_text_edits(text, edits), text.replace("  b=G( c,\r\n       d );", "    b = G(c, d);"))
        edits = request("rangesFormatting", ranges=[spot("e=2"), spot("a=1")])["result"]
        self.assertEqual(apply_text_edits(text, edits), text.replace("a=1; //", "a = 1;  //").replace("e=2", "e = 2"))
        # The whole range agrees with document formatting, and a second pass has no edits.
        whole = {"start": {"line": 0, "character": 0}, "end": {"line": 7, "character": 0}}
        formatted = apply_text_edits(text, request(range=whole)["result"])
        document = server.request("textDocument/formatting", {"textDocument": {"uri": uri}, "options": {}})["result"]
        self.assertEqual(formatted, document[0]["newText"])
        self.assertNotIn("\n", formatted.replace("\r\n", ""))
        self.assertEqual(request(range=spot("a=1", 2))["error"]["code"], -32803)
        self.assertIn("Expand it", request(range=spot("a=1", 2))["error"]["message"])
        self.assertEqual(request()["error"]["code"], -32600)
        server.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": 2},
                                                  "contentChanges": [{"text": formatted}]})
        server.diagnostics()
        self.assertEqual(request(range=whole)["result"], [])
        self.assertEqual(request(range={"start": {"line": 9, "character": 0},
                                        "end": {"line": 9, "character": 0}})["result"], [])

    def test_preprocesses_documents_with_selected_configuration(self):
        server = LanguageServer(self.root, "--define", "MODE=2")
        with server.process:
            try:
                server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(),
                                              "capabilities": {}})
                server.notify("initialized", {})
                uri = (self.root / "mode.lusl").as_uri()
                text = "#if MODE == 2\nstatic const uint32 SELECTED = 2;\n#else\n#error Wrong mode\n#endif\n"
                server.notify("textDocument/didOpen", {"textDocument": {
                    "uri": uri, "languageId": "lusl", "version": 1, "text": text}})
                self.assertEqual(server.diagnostics()["diagnostics"], [])
                self.assertEqual(server.close(), 0)
            finally:
                if server.process.poll() is None:
                    server.process.kill()

    def test_header_navigation_uses_the_including_module_and_unsaved_header_offsets(self):
        (self.root / "main.lusl").write_text('#include "common.luslh"\n#include "bridge.luslh"\n')
        (self.root / "bridge.luslh").write_text('#include "draft.luslh"\n')
        (self.root / "draft.luslh").write_text('#error The overlay must replace this file\n')
        uri = (self.root / "draft.luslh").as_uri()
        text = ("float32 Local(in float32 value) { return Scale(value); }\n"
                "float32 Shade(in Light light) { return Local(light.Power); }\n")
        server = LanguageServer(self.root, "--translation-unit", "main.lusl")
        with server.process:
            try:
                server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(), "capabilities": {}})
                server.notify("initialized", {})
                server.notify("textDocument/didOpen", {"textDocument": {
                    "uri": uri, "languageId": "lusl", "version": 1, "text": text}})
                self.assertEqual(server.diagnostics()["diagnostics"], [])
                start = {"line": 0, "character": 0}
                server.notify("textDocument/didChange", {
                    "textDocument": {"uri": uri, "version": 2},
                    "contentChanges": [{"range": {"start": start, "end": start}, "text": "// draft\n"}]})
                self.assertEqual(server.diagnostics()["diagnostics"], [])
                for line, name, target, target_line in ((1, "Scale", "common.luslh", 6), (2, "Local", "draft.luslh", 1)):
                    definition = server.request("textDocument/definition", {
                        "textDocument": {"uri": uri},
                        "position": {"line": line, "character": text.splitlines()[line - 1].index(name)}})["result"]
                    self.assertEqual(definition["uri"], (self.root / target).as_uri())
                    self.assertEqual(definition["range"]["start"], {"line": target_line, "character": 8})
                self.assertEqual(server.close(), 0)
            finally:
                if server.process.poll() is None:
                    server.process.kill()

    def test_serves_diagnostics_navigation_formatting_and_completion(self):
        server = self.server
        initialized = server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(),
                                                    "capabilities": {}})
        capabilities = initialized["result"]["capabilities"]
        self.assertEqual(capabilities["textDocumentSync"]["change"], 2)
        for provider in ("definitionProvider", "hoverProvider", "documentSymbolProvider",
                         "documentFormattingProvider"):
            self.assertTrue(capabilities[provider], provider)
        server.notify("initialized", {})

        uri = (self.root / "main.lusl").as_uri()
        text = ('#include "common.luslh"\n'
                "float32 Shade(in Light light)\n{\n    uint32 power = light.Power;\n    return Scale(light.Power);\n}\n")
        server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl", "version": 1,
                                                                "text": text}})
        published = server.diagnostics()
        self.assertEqual(published["uri"], uri)
        self.assertEqual(len(published["diagnostics"]), 1)
        mismatch = published["diagnostics"][0]
        self.assertEqual(mismatch["code"], "LUSL0504")
        self.assertEqual(mismatch["severity"], 1)
        self.assertEqual(mismatch["range"]["start"]["line"], 3)
        self.assertIn("type-mismatch", mismatch["message"])

        # An incremental edit replaces `uint32` with `float32` on line 3.
        server.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": 2},
            "contentChanges": [{"range": {"start": {"line": 3, "character": 4}, "end": {"line": 3, "character": 10}},
                                "text": "float32"}]})
        self.assertEqual(server.diagnostics()["diagnostics"], [])

        # Scale is defined in the included header.
        definition = server.request("textDocument/definition", {"textDocument": {"uri": uri},
                                                                 "position": {"line": 4, "character": 12}})
        self.assertEqual(definition["result"]["uri"], (self.root / "common.luslh").as_uri())
        self.assertEqual(definition["result"]["range"]["start"], {"line": 6, "character": 8})

        hover = server.request("textDocument/hover", {"textDocument": {"uri": uri},
                                                       "position": {"line": 3, "character": 13}})
        self.assertIn("float32 power", hover["result"]["contents"]["value"])
        called = server.request("textDocument/hover", {"textDocument": {"uri": uri},
                                                        "position": {"line": 4, "character": 13}})
        self.assertIn("float32 Scale(in float32 value)", called["result"]["contents"]["value"])

        symbols = server.request("textDocument/documentSymbol", {"textDocument": {"uri": uri}})
        self.assertEqual([symbol["name"] for symbol in symbols["result"]], ["Shade"])

        completion = server.request("textDocument/completion", {"textDocument": {"uri": uri},
                                                                 "position": {"line": 4, "character": 23}})
        labels = {item["label"] for item in completion["result"]}
        self.assertEqual(labels, {"Color", "Power"})
        names = server.request("textDocument/completion", {"textDocument": {"uri": uri},
                                                            "position": {"line": 4, "character": 4}})
        labels = {item["label"] for item in names["result"]}
        self.assertTrue({"Scale", "Light", "return", "float32x3", "Texture2D"} <= labels)

        server.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": 3},
            "contentChanges": [{"text": "static const uint32 COUNT=4;\n"}]})
        server.diagnostics()
        formatting = server.request("textDocument/formatting", {"textDocument": {"uri": uri},
                                                                 "options": {"tabSize": 4, "insertSpaces": True}})
        self.assertEqual(formatting["result"][0]["newText"], "static const uint32 COUNT = 4;\n")

        unknown = server.request("textDocument/rename", {"textDocument": {"uri": uri}})
        self.assertEqual(unknown["error"]["code"], -32601)
        server.notify("textDocument/didClose", {"textDocument": {"uri": uri}})
        self.assertEqual(server.diagnostics()["diagnostics"], [])
        self.assertEqual(server.close(), 0)

    def test_describes_const_locals_as_function_scoped(self):
        server = self.server
        server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(), "capabilities": {}})
        server.notify("initialized", {})
        uri = (self.root / "main.lusl").as_uri()
        text = ('#include "common.luslh"\nstatic const float32 GAIN = 2.0;\n'
                "float32 Shade(in Light light)\n{\n    const float32 scaled = Scale(light.Power);\n"
                "    return scaled * GAIN;\n}\n")
        server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl", "version": 1,
                                                                "text": text}})
        self.assertEqual(server.diagnostics()["diagnostics"], [])

        local = server.request("textDocument/hover", {"textDocument": {"uri": uri},
                                                       "position": {"line": 5, "character": 12}})
        self.assertIn("const float32 scaled", local["result"]["contents"]["value"])
        self.assertNotIn("static const float32 scaled", local["result"]["contents"]["value"])
        constant = server.request("textDocument/hover", {"textDocument": {"uri": uri},
                                                          "position": {"line": 5, "character": 22}})
        self.assertIn("static const float32 GAIN", constant["result"]["contents"]["value"])

        # Module-level names are offered everywhere; the function's const local is not one of them.
        names = server.request("textDocument/completion", {"textDocument": {"uri": uri},
                                                            "position": {"line": 1, "character": 0}})
        labels = {item["label"] for item in names["result"]}
        self.assertIn("GAIN", labels)
        self.assertNotIn("scaled", labels)
        self.assertEqual(server.close(), 0)

    def test_describes_const_parameters(self):
        server = self.server
        server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(), "capabilities": {}})
        server.notify("initialized", {})
        uri = (self.root / "main.lusl").as_uri()
        text = ('#include "common.luslh"\n'
                "float32 Shade(const in Light light, in float32 gain)\n{\n"
                "    return Scale(light.Power) * gain;\n}\n")
        server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl", "version": 1,
                                                                "text": text}})
        self.assertEqual(server.diagnostics()["diagnostics"], [])

        read_only = server.request("textDocument/hover", {"textDocument": {"uri": uri},
                                                           "position": {"line": 3, "character": 18}})
        self.assertIn("const in Light light", read_only["result"]["contents"]["value"])
        writable = server.request("textDocument/hover", {"textDocument": {"uri": uri},
                                                          "position": {"line": 3, "character": 33}})
        self.assertIn("in float32 gain", writable["result"]["contents"]["value"])
        self.assertNotIn("const", writable["result"]["contents"]["value"])
        self.assertEqual(server.close(), 0)

    def test_argument_labels_resolve_to_the_called_parameter(self):
        server = LanguageServer(self.root)
        with server.process:
            try:
                server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(), "capabilities": {}})
                server.notify("initialized", {})
                uri = (self.root / "main.lusl").as_uri()
                text = ("RWStructuredBuffer<uint32> counters;\n"
                        "void Load(in float32 value, out float32 result)\n{\n    result = value;\n}\n"
                        "void Caller(in float32 value, inout uint32 seed)\n{\n    float32 result = 0;\n"
                        "    Load(value = value, result => result);\n"
                        "    InterlockedAdd(destination = counters[0], value = 1, original => seed);\n"
                        "    seed = seed + 1;\n}\n")
                server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl",
                                                                        "version": 1, "text": text}})
                self.assertEqual(server.diagnostics()["diagnostics"], [])
                call = text.split("\n")[8]

                def ask(method, line, character):
                    return server.request(f"textDocument/{method}", {
                        "textDocument": {"uri": uri}, "position": {"line": line, "character": character}})["result"]

                # The label is the callee's parameter; the value beside it is the caller's variable.
                label = call.index("result")
                value = call.rindex("result")
                self.assertIn("out float32 result", ask("hover", 8, label)["contents"]["value"])
                self.assertNotIn("out ", ask("hover", 8, value)["contents"]["value"])
                self.assertEqual(ask("definition", 8, label)["range"]["start"], {"line": 1, "character": 40})
                self.assertEqual(ask("definition", 8, value)["range"]["start"], {"line": 7, "character": 12})
                # A read of an inout parameter shows its direction, like its declaration.
                self.assertIn("inout uint32 seed", ask("hover", 10, 11)["contents"]["value"])
                # Built-in labels have a direction and a type, but no declaration.
                atomic = text.split("\n")[9]
                self.assertIn("out uint32 original",
                              ask("hover", 9, atomic.index("original"))["contents"]["value"])
                self.assertIsNone(ask("definition", 9, atomic.index("original")))
                self.assertEqual(server.close(), 0)
            finally:
                if server.process.poll() is None:
                    server.process.kill()

    def test_offers_diagnostic_fixes_as_code_actions(self):
        server = self.server
        initialized = server.request("initialize", {
            "processId": None, "rootUri": self.root.as_uri(),
            "capabilities": {"workspace": {"workspaceEdit": {"documentChanges": True}}}})
        self.assertEqual(initialized["result"]["capabilities"]["codeActionProvider"],
                         {"codeActionKinds": ["quickfix", "refactor.rewrite"]})
        server.notify("initialized", {})
        uri = (self.root / "fixes.lusl").as_uri()
        # A comment with non-ASCII text precedes the first repair on its line: é is one UTF-16 unit and two
        # bytes, the emoji two units and four bytes.
        text = ("bool Invert(in bool isLit)\n{\n    /* é\U0001F600 */ return !isLit;\n}\n"
                "float32x4 Project(in float32x4x4 worldToClip, in float32x4 positionWorld)\n{\n"
                "    return mul(worldToClip, positionWorld);\n}\n"
                "float32x4 Tint(in fixed4 color)\n{\n    return color;\n}\n")
        state = {"text": text, "version": 1}
        server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl", "version": 1,
                                                                "text": text}})

        def apply_action(code, title):
            published = server.diagnostics()["diagnostics"]
            diagnostic = next(item for item in published if item["code"] == code)
            reply = server.request("textDocument/codeAction", {
                "textDocument": {"uri": uri}, "range": diagnostic["range"],
                "context": {"diagnostics": [diagnostic], "triggerKind": 1}})
            actions = reply["result"]
            self.assertEqual(len(actions), 1, actions)
            action = actions[0]
            self.assertEqual(action["title"], title)
            self.assertEqual(action["kind"], "quickfix")
            self.assertTrue(action["isPreferred"])
            self.assertEqual(action["diagnostics"], [diagnostic])
            [change] = action["edit"]["documentChanges"]
            self.assertEqual(change["textDocument"], {"uri": uri, "version": state["version"]})
            state["text"] = apply_text_edits(state["text"], change["edits"])
            state["version"] += 1
            server.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": state["version"]},
                                                     "contentChanges": [{"text": state["text"]}]})

        apply_action("LUSL0001", "Change `!isLit` to `isLit == false`")
        self.assertIn("/* é\U0001F600 */ return isLit == false;\n", state["text"])
        # The parser's repair lets the checker run: mul and fixed4 are reported next.
        apply_action("LUSL0501", "Change `mul(worldToClip, positionWorld)` to `(worldToClip * positionWorld)`")
        self.assertIn("    return (worldToClip * positionWorld);\n", state["text"])
        apply_action("LUSL0502", "Change `fixed4` to `float4`")
        self.assertIn("float32x4 Tint(in float4 color)\n", state["text"])
        self.assertEqual(server.diagnostics()["diagnostics"], [])

        # A request right after a change is answered for the changed text, versioned with it.
        state["version"] += 1
        server.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": state["version"]},
            "contentChanges": [{"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}},
                                "text": "bool IsDark(in bool isLit)\n{\n    return !isLit;\n}\n"}]})
        everything = {"start": {"line": 0, "character": 0}, "end": {"line": 100, "character": 0}}
        reply = server.request("textDocument/codeAction", {"textDocument": {"uri": uri}, "range": everything,
                                                           "context": {"diagnostics": []}})
        [action] = reply["result"]
        [change] = action["edit"]["documentChanges"]
        self.assertEqual(change["textDocument"]["version"], state["version"])
        self.assertEqual(change["edits"][0]["range"]["start"], {"line": 2, "character": 11})
        # Quick fixes only: a request for refactorings gets none.
        refactor = server.request("textDocument/codeAction", {"textDocument": {"uri": uri}, "range": everything,
                                                              "context": {"diagnostics": [], "only": ["refactor"]}})
        self.assertEqual(refactor["result"], [])
        self.assertEqual([item["code"] for item in server.diagnostics()["diagnostics"]], ["LUSL0001"])

        # A diagnostic without a fix, and a fix withdrawn because a macro spells the token, offer no action.
        state["version"] += 1
        server.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": state["version"]},
            "contentChanges": [{"text": "#define IS_DARK !isLit\nbool IsDark(in bool isLit)\n{\n    return IS_DARK;\n}\n"
                                        "float32 Missing()\n{\n    return missing;\n}\n"}]})
        codes = sorted(item["code"] for item in server.diagnostics()["diagnostics"])
        self.assertEqual(codes, ["LUSL0001"])
        reply = server.request("textDocument/codeAction", {"textDocument": {"uri": uri}, "range": everything,
                                                           "context": {"diagnostics": []}})
        self.assertEqual(reply["result"], [])
        state["version"] += 1
        server.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": state["version"]},
            "contentChanges": [{"text": "float32 Missing()\n{\n    return missing;\n}\n"}]})
        self.assertEqual([item["code"] for item in server.diagnostics()["diagnostics"]], ["LUSL0501"])
        reply = server.request("textDocument/codeAction", {"textDocument": {"uri": uri}, "range": everything,
                                                           "context": {"diagnostics": []}})
        self.assertEqual(reply["result"], [])
        self.assertEqual(server.close(), 0)

    def test_reports_the_raw_surface_origin_span(self):
        if not REPOSITORY:
            self.skipTest("requires the SDK scene declarations")
        stage_sdk_scene_headers(self.root)
        server = self.server
        server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(), "capabilities": {}})
        server.notify("initialized", {})
        uri = (self.root / "shade.lusl").as_uri()
        server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl", "version": 1,
                                                                "text": VISIBILITY_ORIGIN_SOURCE}})
        diagnostics = server.diagnostics()["diagnostics"]
        self.assertEqual([item["code"] for item in diagnostics], ["LUSL0561"])
        warning = diagnostics[0]
        self.assertEqual(warning["severity"], 2)
        # The whole authored `hit.PositionWorld`, not only its first word.
        self.assertEqual(warning["range"], {"start": {"line": 10, "character": 76},
                                            "end": {"line": 10, "character": 93}})
        self.assertIn("'receiver = hit'", warning["message"])
        self.assertEqual(server.close(), 0)

    def open_visibility_source(self, text, *, version=1, capabilities=None):
        """Open `text` as shade.lusl beside the SDK headers; the client confirms versioned edits by default."""
        if not REPOSITORY:
            self.skipTest("requires the SDK scene declarations")
        stage_sdk_scene_headers(self.root)
        if capabilities is None:
            capabilities = {"documentChanges": True, "changeAnnotationSupport": {}}
        self.server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(),
                                           "capabilities": {"workspace": {"workspaceEdit": capabilities}}})
        self.server.notify("initialized", {})
        uri = (self.root / "shade.lusl").as_uri()
        document = {"uri": uri, "languageId": "lusl", "text": text}
        if version is not None:
            document["version"] = version
        self.server.notify("textDocument/didOpen", {"textDocument": document})
        return uri

    def request_actions(self, uri, span=None):
        everything = {"start": {"line": 0, "character": 0}, "end": {"line": 1000, "character": 0}}
        return self.server.request("textDocument/codeAction", {
            "textDocument": {"uri": uri}, "range": span or everything, "context": {
                "diagnostics": [], "only": ["quickfix"]}})["result"]

    def test_receiver_fix_matches_a_handwritten_surface_call(self):
        """Both light types, on one line and over CRLF lines, after text whose UTF-16 and UTF-8 widths differ."""
        call = "TestVisibility(scene = scene, queries <=> queries, originWorld = hit.PositionWorld, light = light)"
        named = ("TestVisibility(scene = scene, queries <=> queries,\n"
                 "        /* \u00e9\U0001F600 */ originWorld = hit.PositionWorld, // keep\n        light = light)")
        cases = [
            (call, call.replace("originWorld = hit.PositionWorld", "receiver = hit"),
             "Change `originWorld = hit.PositionWorld` to `receiver = hit`. "),
            (named, named.replace("originWorld = hit.PositionWorld", "receiver = hit"),
             "Change `originWorld = hit.PositionWorld` to `receiver = hit`. "),
        ]
        uri = self.open_visibility_source("static const uint32 COUNT = 4;\n")
        self.assertEqual(self.server.diagnostics()["diagnostics"], [])
        version = 1
        for light in ("IncidentLightSample", "LightSample"):
            for written, handwritten, change_text in cases:
                with self.subTest(light=light, call=written):
                    template = VISIBILITY_ORIGIN_SOURCE.replace("in IncidentLightSample light", f"in {light} light")
                    # The call follows the emoji on its own line too.
                    template = template.replace("return TestVisibility", "/* \U0001F600 */ return TestVisibility")
                    text = template.replace(call, written).replace("\n", "\r\n")
                    expected = template.replace(call, handwritten).replace("\n", "\r\n")
                    version += 1
                    self.server.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": version},
                                                                  "contentChanges": [{"text": text}]})
                    [warning] = self.server.diagnostics()["diagnostics"]
                    self.assertEqual(warning["code"], "LUSL0561")
                    [action] = self.request_actions(uri, warning["range"])
                    self.assertEqual(action["title"], "Use surface hit as visibility receiver")
                    self.assertEqual((action["kind"], action["isPreferred"]), ("quickfix", True))
                    self.assertEqual(action["diagnostics"], [warning])
                    [change] = action["edit"]["documentChanges"]
                    self.assertEqual(change["textDocument"], {"uri": uri, "version": version})
                    [(identifier, annotation)] = action["edit"]["changeAnnotations"].items()
                    self.assertEqual({edit["annotationId"] for edit in change["edits"]}, {identifier})
                    self.assertTrue(annotation["needsConfirmation"])
                    self.assertEqual(annotation["label"], action["title"])
                    self.assertTrue(annotation["description"].startswith(change_text), annotation["description"])
                    applied = apply_text_edits(text, change["edits"])
                    self.assertEqual(applied, expected)
                    version += 1
                    self.server.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": version},
                                                                  "contentChanges": [{"text": applied}]})
                    self.assertEqual(self.server.diagnostics()["diagnostics"], [])
                    self.assertEqual(self.request_actions(uri), [])
                    # The command line agrees: the applied call lowers like the handwritten one, to the receiver.
                    lowered = []
                    for source in (applied, expected):
                        (self.root / "shade.lusl").write_bytes(source.encode("utf-8"))
                        result = run("lower", "shade.lusl", root=self.root)
                        self.assertEqual((result.returncode, result.stderr), (0, ""))
                        lowered.append(result.stdout)
                    self.assertEqual(lowered[0], lowered[1])
                    self.assertNotIn("hit.PositionWorld", lowered[0])
        self.assertEqual(self.server.close(), 0)

    def test_receiver_fix_needs_a_client_that_checks_versions(self):
        for capabilities, version, count in (({}, 1, 0), ({"documentChanges": True}, None, 0),
                                             ({"documentChanges": True}, 1, 1)):
            with self.subTest(capabilities=capabilities, version=version):
                self.stop(self.server)
                self.server = LanguageServer(self.root)
                uri = self.open_visibility_source(VISIBILITY_ORIGIN_SOURCE, version=version, capabilities=capabilities)
                self.assertEqual([item["code"] for item in self.server.diagnostics()["diagnostics"]], ["LUSL0561"])
                actions = self.request_actions(uri)
                self.assertEqual(len(actions), count)
                for action in actions:
                    self.assertNotIn("changeAnnotations", action["edit"])
                    self.assertNotIn("annotationId", action["edit"]["documentChanges"][0]["edits"][0])

    def test_receiver_fix_rejects_changed_headers_and_unsafe_calls(self):
        uri = self.open_visibility_source(VISIBILITY_ORIGIN_SOURCE)
        self.assertEqual([item["code"] for item in self.server.diagnostics()["diagnostics"]], ["LUSL0561"])
        self.assertEqual(len(self.request_actions(uri)), 1)
        # The header the fix relies on changes on disk after the check, with no edit of the source.
        header = self.root / "scene_shader.luslh"
        original = header.read_bytes()
        header.write_bytes(original + b"// Another SDK.\n")
        self.assertEqual(self.request_actions(uri), [])
        # A tool rewriting the header leaves it empty for a moment. Neither state is remembered.
        header.write_bytes(b"")
        self.assertEqual(self.request_actions(uri), [])
        header.write_bytes(original)
        self.assertEqual(len(self.request_actions(uri)), 1)
        # Each source keeps its warning and offers nothing.
        shared = VISIBILITY_ORIGIN_SOURCE.replace("float32 Shade", "#pragma once\nfloat32 Shade")
        (self.root / "shared.luslh").write_text(shared, encoding="utf-8")
        sources = {
            "macro": VISIBILITY_ORIGIN_SOURCE.replace("float32 Shade", "#define ORIGIN hit.PositionWorld\nfloat32 Shade")
                                             .replace("originWorld = hit.PositionWorld", "originWorld = ORIGIN"),
            "comment": VISIBILITY_ORIGIN_SOURCE.replace("hit.PositionWorld", "hit./* keep */PositionWorld"),
            "included": '#include "shared.luslh"\n',
        }
        for version, (name, text) in enumerate(sources.items(), start=2):
            with self.subTest(source=name):
                self.server.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": version},
                                                              "contentChanges": [{"text": text}]})
                self.assertEqual([item["code"] for item in self.server.diagnostics()["diagnostics"]], ["LUSL0561"])
                self.assertEqual(self.request_actions(uri), [])
        self.assertEqual(self.server.close(), 0)

    def test_exit_without_shutdown_fails(self):
        self.server.notify("exit", None)
        self.assertEqual(self.server.process.wait(timeout=10), 1)


CARET = "\u2038"
SCENE_HEADERS = ("modules/graphics/renderer/shaders/scene_shader.luslh", "modules/foundation/math/shaders/foundation_math.luslh")
SHADE_HEAD = ('#include "scene_shader.luslh"\n'
              "float32x3 Shade(in SceneContext scene, in SurfaceHit hit, in IncidentLightSample incident,\n"
              "                in LightSample legacy, inout RayQueryContext queries)\n{\n")
SHADE_TAIL = "    return float32x3(0.0);\n}\n"

def split_caret(text):
    """`text` without its caret marker, and the marker's LSP position (UTF-16 columns)."""
    before, _, after = text.partition(CARET)
    return before + after, position_after(before)


def position_after(text):
    return {"line": text.count("\n"), "character": len(text.rsplit("\n", 1)[-1].encode("utf-16-le")) // 2}


def parameter_label(signature, index):
    """The text a parameter's label offsets (or string) name in the signature label."""
    label = signature["parameters"][index]["label"]
    if isinstance(label, str):
        return label
    units = signature["label"].encode("utf-16-le")
    return units[label[0] * 2:label[1] * 2].decode("utf-16-le")


class SignatureHelpTests(unittest.TestCase):
    """Signature help over the SDK scene header: which receiver to pass to TestVisibility."""

    def setUp(self):
        if not REPOSITORY:
            self.skipTest("requires the SDK scene declarations")
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name).resolve()
        self.header = (pathlib.Path(REPOSITORY) / SCENE_HEADERS[0]).read_text(encoding="utf-8")
        for path in SCENE_HEADERS:
            source = pathlib.Path(REPOSITORY) / path
            (self.root / source.name).write_text(source.read_text(encoding="utf-8"), encoding="utf-8")
        self.version = 0

    def start(self, can_use_offsets=True):
        server = LanguageServer(self.root)
        self.addCleanup(self.stop, server)
        capabilities = {}
        if can_use_offsets:
            capabilities = {"textDocument": {"signatureHelp": {"signatureInformation": {
                "parameterInformation": {"labelOffsetSupport": True}}}}}
        initialized = server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(),
                                                    "capabilities": capabilities})
        server.notify("initialized", {})
        return server, initialized["result"]["capabilities"]

    @staticmethod
    def stop(server):
        if server.process.poll() is None:
            server.process.kill()
            server.process.wait()
        for stream in (server.process.stdin, server.process.stdout, server.process.stderr):
            stream.close()

    def ask(self, server, text, name="shade.lusl"):
        """Open or replace document `name` with `text` and ask for signature help at its caret."""
        source, position = split_caret(text)
        uri = (self.root / name).as_uri()
        self.version += 1
        if self.version == 1:
            server.notify("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "lusl",
                                                                    "version": self.version, "text": source}})
        else:
            server.notify("textDocument/didChange", {"textDocument": {"uri": uri, "version": self.version},
                                                     "contentChanges": [{"text": source}]})
        return server.request("textDocument/signatureHelp", {"textDocument": {"uri": uri}, "position": position,
                                                             "context": {"triggerKind": 1, "isRetrigger": False}})

    def active(self, result):
        """The active signature, its active parameter's label and that parameter's documentation."""
        signature = result["signatures"][result["activeSignature"]]
        index = signature["activeParameter"]
        self.assertEqual(index, result["activeParameter"])
        return signature, parameter_label(signature, index), signature["parameters"][index].get("documentation", "")

    def test_advertises_signature_help_triggers(self):
        _, capabilities = self.start()
        self.assertEqual(capabilities["signatureHelpProvider"],
                         {"triggerCharacters": ["(", ","], "retriggerCharacters": [")", "="]})

    def test_shows_declared_coordinate_spaces_in_hover_and_signatures(self):
        server, _ = self.start()
        source = ("space Pixel;\nuint32<Pixel> Column(in uint32x2<Pixel> positionPixel)\n"
                  "{\n    return positionPixel.x;\n}\nuint32 Read(in uint32x2<Pixel> inputPixel)\n"
                  "{\n    return Column(in" + CARET + "putPixel);\n}\n")
        signature, parameter, _ = self.active(self.ask(server, source)["result"])
        self.assertEqual(signature["label"], "uint32<Pixel> Column(in uint32x2<Pixel> positionPixel)")
        self.assertEqual(parameter, "in uint32x2<Pixel> positionPixel")
        _, position = split_caret(source)
        hover = server.request("textDocument/hover", {"textDocument": {"uri": (self.root / "shade.lusl").as_uri()},
                                                       "position": position})
        self.assertIn("uint32x2<Pixel> inputPixel", hover["result"]["contents"]["value"])

    def test_explains_surface_and_point_origins_for_complete_calls(self):
        server, _ = self.start()
        # Complete: the receiver's name and the light's type leave the surface overload that the checker resolved and
        # the edge overload that shares its parameter names.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                          "receiver = h" + CARET + "it, light = incident);\n" + SHADE_TAIL)["result"]
        labels = [signature["label"] for signature in result["signatures"]]
        self.assertEqual(len(labels), 2, labels)
        self.assertTrue(all("in IncidentLightSample light" in label for label in labels), labels)
        signature, parameter, documentation = self.active(result)
        self.assertEqual(parameter, "in SurfaceHit receiver")
        self.assertIn("offset from its triangle by SpawnSurfaceRay", documentation)
        self.assertIn("cannot shadow itself", signature["documentation"])
        self.assertIn("A raw hit.PositionWorld lies on that triangle", signature["documentation"])

        # Named and reordered: the binding names the parameter; the legacy surface overload binds, and the edge
        # receiver of the same name stays listed.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(light = legacy, receiver = h"
                          + CARET + "it, queries <=> queries, scene = scene);\n" + SHADE_TAIL)["result"]
        self.assertEqual(len(result["signatures"]), 2, result)
        signature, parameter, _ = self.active(result)
        self.assertIn("in LightSample light", signature["label"])
        self.assertEqual(parameter, "in SurfaceHit receiver")

        # Directional labels bind the same way while the value is still missing.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> "
                          "queries, receiver = " + CARET)["result"]
        self.assertEqual(self.active(result)[1], "in SurfaceHit receiver")

        # A deliberate point origin resolves the point overload and explains its lights.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                          "originWorld = hit.Position" + CARET + "World, light = incident);\n" + SHADE_TAIL)["result"]
        signature, parameter, documentation = self.active(result)
        self.assertEqual(parameter, "in float32x3 originWorld")
        self.assertIn("no offset is applied", documentation)
        self.assertIn("legacy LightSample", signature["parameters"][3]["documentation"])

    def test_lists_viable_overloads_while_the_call_is_unfinished(self):
        server, _ = self.start()
        # At the receiver every form fits: surface, edge and point origins, both light types.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                          + CARET)["result"]
        self.assertEqual(len(result["signatures"]), 6, result)
        # The caret's argument has no name yet, so each form explains the first parameter that nothing names.
        self.assertEqual({parameter_label(item, item["activeParameter"]) for item in result["signatures"]},
                         {"in SurfaceHit receiver", "in EdgeHit receiver", "in float32x3 originWorld"})
        point = next(item for item in result["signatures"] if "in float32x3 originWorld" in item["label"])
        self.assertIn("no offset is applied", point["parameters"][2]["documentation"])
        self.assertEqual({item["label"].rsplit(", ", 1)[1] for item in result["signatures"]},
                         {"in IncidentLightSample light)", "in LightSample light)"})

        # Mixed: a named light of a known type and a named point origin keep one overload.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                          "light = incident, originWorld = " + CARET + "\n" + SHADE_TAIL)["result"]
        self.assertEqual(len(result["signatures"]), 1, result)
        signature, parameter, _ = self.active(result)
        self.assertIn("in IncidentLightSample light", signature["label"])
        self.assertEqual(parameter, "in float32x3 originWorld")

        # A surface receiver written before the caret drops the point overloads.
        result = self.ask(server, SHADE_HEAD + "    if (TestVisibility(scene = scene, queries <=> queries, receiver = hit, "
                          + CARET)["result"]
        self.assertEqual(len(result["signatures"]), 2, result)
        self.assertTrue(all("in SurfaceHit receiver" in item["label"] for item in result["signatures"]))
        self.assertEqual(result["activeParameter"], 3)

        # The innermost call holds the caret; outer arguments do not move its parameter.
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                          "SpawnSurfaceRay(hit, " + CARET + ")")["result"]
        signature, parameter, _ = self.active(result)
        self.assertTrue(signature["label"].startswith("Ray SpawnSurfaceRay("), signature)
        self.assertEqual(parameter, "in float32x3 directionWorld")

        # UTF-16 positions: a comment with é (one unit) and an emoji (two units) precedes the call.
        result = self.ask(server, SHADE_HEAD + "    /* é\U0001F600 */ SceneQuery query = TestVisibility(scene = scene, "
                          "queries <=> queries, receiver = hit, light = incident" + CARET + ");\n" + SHADE_TAIL)["result"]
        signature, parameter, _ = self.active(result)
        self.assertEqual(parameter, "in IncidentLightSample light")

        # No call, a closed call and a comment have no signature.
        for text in (SHADE_HEAD + "    " + CARET + "\n" + SHADE_TAIL,
                     SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                     "receiver = hit, light = incident)"
                     + CARET + ";\n" + SHADE_TAIL,
                     SHADE_HEAD + "    // TestVisibility(scene, " + CARET + "\n" + SHADE_TAIL):
            self.assertIsNone(self.ask(server, text)["result"], text)

    def test_parameter_labels_are_strings_without_offset_support(self):
        server, _ = self.start(can_use_offsets=False)
        result = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, "
                          + CARET)["result"]
        for signature in result["signatures"]:
            self.assertEqual(signature["parameters"][0]["label"], "in SceneContext scene")

    def test_explains_checked_edge_receivers(self):
        server, _ = self.start()
        head = SHADE_HEAD.replace("in LightSample legacy,", "in LightSample legacy, in EdgeHit edgeHit,")
        # In either order, the edge overload is resolved and explained.
        for arguments in ("scene = scene, queries <=> queries, receiver = edge" + CARET + "Hit, light = incident",
                          "light = incident, receiver = edge" + CARET + "Hit, queries <=> queries, scene = scene"):
            result = self.ask(server, head + "    SceneQuery query = TestVisibility(" + arguments + ");\n"
                              + SHADE_TAIL)["result"]
            signature, parameter, documentation = self.active(result)
            self.assertEqual(parameter, "in EdgeHit receiver")
            self.assertIn("diffraction point on a mesh edge", signature["documentation"])
            self.assertIn("EdgeHit it leaves without an offset", documentation)
        result = self.ask(server, head + "    SceneQuery query = TestVisibilityToEdge(scene = scene, queries <=> queries, "
                          "receiver = hit, "
                          + CARET)["result"]
        self.assertEqual(len(result["signatures"]), 1, result)
        signature, parameter, _ = self.active(result)
        self.assertEqual(parameter, "in EdgeHit edge")
        self.assertIn("No light sample or PDF is involved", signature["documentation"])

    def test_lookalike_declarations_keep_their_own_documentation(self):
        (self.root / "lookalike.luslh").write_text(
            "#pragma once\nstruct SurfaceHit\n{\n    float32x3 PositionWorld;\n};\n"
            "/// Project-local visibility test.\n"
            "uint32 TestVisibility(in float32x3 originWorld, in float32 light)\n{\n    return 0;\n}\n"
            "uint32 TestVisibility(in SurfaceHit receiver, in float32 light)\n{\n    return 1;\n}\n", encoding="utf-8")
        server, _ = self.start()
        result = self.ask(server, '#include "lookalike.luslh"\nuint32 Shade(in SurfaceHit hit)\n{\n'
                          "    return TestVisibility(" + CARET + "\n}\n", name="lookalike.lusl")["result"]
        self.assertEqual(len(result["signatures"]), 2, result)
        for signature in result["signatures"]:
            self.assertEqual(signature["documentation"], "Project-local visibility test.")
            self.assertNotIn("documentation", signature["parameters"][0])
        self.assertNotIn("SpawnSurfaceRay", json.dumps(result))

    def test_cancellation_and_changes_answer_for_the_current_text(self):
        server, _ = self.start()
        first = self.ask(server, SHADE_HEAD + "    SceneQuery query = TestVisibility(" + CARET)
        # Cancelling an answered request is a notification the server accepts silently.
        server.notify("$/cancelRequest", {"id": first["id"]})
        # The next request answers for the changed text, not the earlier call.
        result = self.ask(server, SHADE_HEAD + "    Ray ray = SpawnSurfaceRay(" + CARET)["result"]
        self.assertTrue(result["signatures"][0]["label"].startswith("Ray SpawnSurfaceRay("), result)
        self.assertEqual(self.ask(server, SHADE_HEAD + "    " + CARET + "\n" + SHADE_TAIL)["result"], None)
        self.assertEqual(server.close(), 0)


def main():
    global LUSLC, REPOSITORY
    parser = argparse.ArgumentParser()
    parser.add_argument("--luslc", required=True)
    parser.add_argument("--repository")
    arguments, remaining = parser.parse_known_args()
    LUSLC = arguments.luslc
    REPOSITORY = arguments.repository
    unittest.main(argv=[sys.argv[0], *remaining])


KNIFE_SOURCE = """struct SceneQueries
{
    uint32 Failures;
};
static const uint32 SCENE_FAILURE_INVALID_ARGUMENT = 3;

float32x3 RejectKnifeSample(inout SceneQueries queries, in uint32 reason)
{
    queries.Failures = queries.Failures + reason;
    return float32x3(0);
}
"""

ACTION_CAPABILITIES = {
    "workspace": {"workspaceEdit": {"documentChanges": True, "changeAnnotationSupport": {}}},
    "textDocument": {"codeAction": {"disabledSupport": True}},
}


class DirectionalServiceTests(unittest.TestCase):
    """Parameter tokens, same-name completion and migration actions of the language service."""

    MODIFIERS = ("declaration", "in", "out", "inout", "label")

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name).resolve()
        self.uri = (self.root / "main.lusl").as_uri()
        self.version = 0

    def start(self, rule="directional", capabilities=None):
        server = LanguageServer(self.root, "--argument-bindings", rule)
        self.server = server
        self.addCleanup(self.stop)
        self.initialized = server.request("initialize", {
            "processId": None, "rootUri": self.root.as_uri(),
            "capabilities": ACTION_CAPABILITIES if capabilities is None else capabilities})["result"]["capabilities"]
        server.notify("initialized", {})

    def stop(self):
        if self.server.process.poll() is None:
            self.server.process.kill()
        self.server.process.wait()
        for stream in (self.server.process.stdin, self.server.process.stdout, self.server.process.stderr):
            if stream is not None:
                stream.close()

    def show(self, text):
        """Open or replace the document and return its diagnostics."""
        self.text = text
        self.version += 1
        document = {"uri": self.uri, "version": self.version}
        if self.version == 1:
            self.server.notify("textDocument/didOpen", {"textDocument": {**document, "languageId": "lusl",
                                                                         "text": text}})
        else:
            self.server.notify("textDocument/didChange", {"textDocument": document, "contentChanges": [{"text": text}]})
        return self.server.diagnostics()["diagnostics"]

    def position(self, offset):
        before = self.text[:offset]
        line = before.split("\n")[-1]
        return {"line": before.count("\n"), "character": len(line.encode("utf-16-le")) // 2}

    def offset(self, position):
        lines = self.text.split("\n")
        line = lines[position["line"]].encode("utf-16-le")[:position["character"] * 2].decode("utf-16-le")
        return sum(len(item) + 1 for item in lines[:position["line"]]) + len(line)

    def tokens(self):
        """Each token as (line, spelling, modifiers)."""
        data = self.server.request("textDocument/semanticTokens/full",
                                   {"textDocument": {"uri": self.uri}})["result"]["data"]
        line = character = 0
        found = []
        for index in range(0, len(data), 5):
            delta_line, delta_start, length, kind, modifiers = data[index:index + 5]
            character = delta_start if delta_line else character + delta_start
            line += delta_line
            self.assertEqual(kind, 0)
            start = self.offset({"line": line, "character": character})
            end = self.offset({"line": line, "character": character + length})
            names = {name for bit, name in enumerate(self.MODIFIERS) if modifiers & (1 << bit)}
            found.append((line, self.text[start:end], names))
        return found

    def complete(self, template):
        """Complete at `|` and return (every item, the binding items)."""
        caret = template.index("|")
        self.show(template.replace("|", "", 1))
        items = self.server.request("textDocument/completion", {
            "textDocument": {"uri": self.uri}, "position": self.position(caret)})["result"]
        return items, [item for item in items if "textEdit" in item]

    def bindings(self, template):
        items, bindings = self.complete(template)
        # Ordinary suggestions stay available whether or not a binding is offered.
        self.assertIn("RejectKnifeSample", {item["label"] for item in items})
        return [item["label"] for item in bindings]

    def apply(self, edits):
        text = self.text
        spans = sorted(((self.offset(edit["range"]["start"]), self.offset(edit["range"]["end"]), edit["newText"])
                        for edit in edits), key=lambda span: span[0], reverse=True)
        for start, end, inserted in spans:
            text = text[:start] + inserted + text[end:]
        return text

    def actions(self, marker, trigger=1):
        position = self.position(self.text.index(marker))
        return {action["title"]: action for action in self.server.request("textDocument/codeAction", {
            "textDocument": {"uri": self.uri}, "range": {"start": position, "end": position},
            "context": {"diagnostics": [], "triggerKind": trigger}})["result"]}

    def test_tokens_keep_the_declared_direction_at_every_use(self):
        self.start()
        legend = self.initialized["semanticTokensProvider"]["legend"]
        self.assertEqual(legend, {"tokenTypes": ["parameter"], "tokenModifiers": list(self.MODIFIERS)})
        self.assertEqual(self.show(
            "// \U0001F600\n"
            "void AccumulatePower(in float32 contribution, inout float32 total, out float32 previous)\n{\n"
            "    previous = total;\n    total += contribution;\n}\n"), [])
        self.assertEqual(self.tokens(), [
            (1, "contribution", {"declaration", "in"}),
            (1, "total", {"declaration", "inout"}),
            (1, "previous", {"declaration", "out"}),
            (3, "previous", {"out"}),
            (3, "total", {"inout"}),
            (4, "total", {"inout"}),
            (4, "contribution", {"in"}),
        ])

    def test_tokens_separate_labels_fields_and_locals_from_parameters(self):
        self.start()
        # A field of the same name breaks the naming rule, and still is not a parameter.
        self.assertEqual([item["code"] for item in self.show(
            KNIFE_SOURCE +
            "struct Holder\n{\n    SceneQueries queries;\n};\n"
            "float32x3 Forward(inout SceneQueries queries)\n{\n"
            "    return RejectKnifeSample(queries <=> queries, reason = 1);\n}\n"
            "float32x3 Local()\n{\n    Holder holder = {.queries = {.Failures = 0}};\n"
            "    SceneQueries queries = holder.queries;\n"
            "    return RejectKnifeSample(queries <=> queries, reason = 1);\n}\n")], ["LUSL0601"])
        after = KNIFE_SOURCE.count("\n")
        self.assertEqual([token for token in self.tokens() if token[0] > after], [
            (after + 4, "queries", {"declaration", "inout"}),
            # The callee's label, then the caller's own inout parameter.
            (after + 6, "queries", {"inout", "label"}),
            (after + 6, "queries", {"inout"}),
            (after + 6, "reason", {"in", "label"}),
            # The caller's variable is a local: no token, so no parameter color.
            (after + 12, "queries", {"inout", "label"}),
            (after + 12, "reason", {"in", "label"}),
        ])

    def test_tokens_follow_edits_and_disappear_without_a_model(self):
        self.start()
        source = "void Load(out float32 value)\n{\n    value = 1;\n}\n"
        self.assertEqual(self.show(source), [])
        self.assertEqual([token[2] for token in self.tokens()], [{"declaration", "out"}, {"out"}])
        self.show(source.replace("out float32", "inout float32"))
        self.assertEqual([token[2] for token in self.tokens()], [{"declaration", "inout"}, {"inout"}])
        self.show(source.replace("value = 1;", "value = (;"))
        self.assertEqual(self.tokens(), [])
        self.show(source)
        self.assertEqual(len(self.tokens()), 2)

    def test_tokens_resolve_included_declarations_and_configuration(self):
        (self.root / "load.luslh").write_text(
            "void Load(out float32 value)\n{\n    value = 1;\n}\n", encoding="utf-8")
        self.start()
        self.assertEqual(self.show('#include "load.luslh"\nfloat32 Use()\n{\n    float32 value;\n'
                                   "    Load(value => value);\n    return value;\n}\n"), [])
        self.assertEqual(self.tokens(), [(4, "value", {"out", "label"})])

    def test_completes_the_whole_binding_from_a_prefix(self):
        for rule in ("directional", "compatible"):
            with self.subTest(rule=rule):
                self.version = 0
                self.start(rule)
                template = (KNIFE_SOURCE + "float32x3 Fail(in SceneQueries scene)\n{\n"
                            "    SceneQueries queries = scene;\n"
                            "    return RejectKnifeSample(\n        quer|, // keep\n"
                            "        reason   = SCENE_FAILURE_INVALID_ARGUMENT);\n}\n")
                items, bindings = self.complete(template)
                self.assertEqual([item["label"] for item in bindings], ["queries <=> queries"])
                binding = bindings[0]
                self.assertEqual(binding["filterText"], "queries")
                self.assertEqual(binding["detail"], "inout SceneQueries queries")
                self.assertEqual(items[0], binding)
                completed = self.apply([binding["textEdit"]])
                self.assertEqual(completed, template.replace("quer|", "queries <=> queries"))
                # Strict style asks for direction prefixes under the compatible rule only.
                self.assertEqual({item["code"] for item in self.show(completed)},
                                 set() if rule == "directional" else {"LUSL0601"})
                self.stop()

    def test_selects_the_operator_from_the_declaration(self):
        self.start()
        declarations = KNIFE_SOURCE + (
            "struct Ray\n{\n    float32x3 OriginWorld;\n};\n"
            "void Generate(in uint32 launch, out Ray ray)\n{\n    ray.OriginWorld = float32x3(float32(launch));\n}\n")
        body = "float32x3 Use(in uint32 launch)\n{\n    Ray ray;\n    Generate(@);\n    return ray.OriginWorld;\n}\n"
        self.assertEqual(self.bindings(declarations + body.replace("@", "la|, ray => ray")), ["launch = launch"])
        self.assertEqual(self.bindings(declarations + body.replace("@", "launch = launch, r|")), ["ray => ray"])
        # Arguments that are still missing do not withhold a binding, and nothing typed lists all.
        self.assertEqual(self.bindings(declarations + body.replace("@", "la|")), ["launch = launch"])
        self.assertEqual(self.bindings(declarations + body.replace("@", "|")), ["launch = launch", "ray => ray"])
        # An unfinished statement, and an unrelated error after the call.
        self.assertEqual(self.bindings(declarations + body.replace("@);", "launch = launch, ra|")), ["ray => ray"])
        self.assertEqual(self.bindings(declarations + body.replace("@", "la|").replace("return ray.", "return nope.")),
                         ["launch = launch"])

    def test_withholds_bindings_the_checker_rejects(self):
        self.start()
        caller = "float32x3 Use(@)\n{\n    %return RejectKnifeSample(quer|, reason = 1);\n}\n"

        def offered(parameters, statements="", source=KNIFE_SOURCE):
            return self.bindings(source + caller.replace("@", parameters).replace("%", statements))

        self.assertEqual(offered("inout SceneQueries queries"), ["queries <=> queries"])
        self.assertEqual(offered(""), [], "no variable")
        self.assertEqual(offered("in float32 queries"), [], "incompatible type")
        self.assertEqual(offered("const in SceneQueries queries"), [], "read-only parameter")
        self.assertEqual(offered("", "const SceneQueries queries = {.Failures = 0};\n    "), [], "constant")
        self.assertEqual(offered("", "SceneQueries queries;\n    "), [], "uninitialized for inout")
        output = KNIFE_SOURCE.replace("inout SceneQueries queries", "out SceneQueries queries").replace(
            "queries.Failures = queries.Failures + reason", "queries.Failures = reason")
        self.assertEqual(offered("", "SceneQueries queries;\n    ", output), ["queries => queries"])
        self.assertEqual(offered("in SceneQueries queries, in float32 queriesTotal"), ["queries <=> queries"])
        # A nested scope that has ended does not declare the variable.
        self.assertEqual(offered("", "{\n        SceneQueries queries = {.Failures = 0};\n    }\n    "), [])

    def test_withholds_bindings_for_read_only_storage_and_overlapping_writes(self):
        self.start()
        source = KNIFE_SOURCE + ("StructuredBuffer<uint32> records;\n"
                                 "void Swap(inout uint32 left, inout uint32 right)\n{\n"
                                 "    const uint32 kept = left;\n    left = right;\n    right = kept;\n}\n"
                                 "void Store(inout StructuredBuffer<uint32> other)\n{\n}\n")
        use = "void Use(inout uint32 left, inout uint32 right)\n{\n    Swap(@);\n}\n"
        self.assertEqual(self.bindings(source.replace("void Store(inout StructuredBuffer<uint32> other)\n{\n}\n", "") +
                                       use.replace("@", "left <=> left, rig|")), ["right <=> right"])
        plain = source.replace("void Store(inout StructuredBuffer<uint32> other)\n{\n}\n", "")
        self.assertEqual(self.bindings(plain + use.replace("@", "left <=> right, rig|")), [], "overlap")
        # The parameter is bound before, or after, the caret.
        self.assertEqual(self.bindings(plain + use.replace("@", "left <=> left, lef|")), [])
        self.assertEqual(self.bindings(plain + use.replace("@", "lef|, left <=> left")), [])
        # Part of an expression, a value beside a label, and a comment are not a new argument.
        self.assertEqual(self.bindings(plain + use.replace("@", "left <=> lef|")), [])
        self.assertEqual(self.bindings(plain + use.replace("@", "lef| + 1")), [])

    def test_withholds_bindings_for_ambiguous_signatures(self):
        self.start()
        overloads = KNIFE_SOURCE + (
            "void Mix(in uint32 seed, in uint32 count)\n{\n}\n"
            "void Mix(out uint32 seed, in float32 weight)\n{\n    seed = 1;\n}\n")
        use = "void Use()\n{\n    uint32 seed = 0;\n    Mix(@);\n    seed = seed + 1;\n}\n"
        self.assertEqual(self.bindings(overloads + use.replace("@", "see|")), [])
        self.assertEqual(self.bindings(overloads + use.replace("@", "see|, weight = 1.0")), ["seed => seed"])
        self.assertEqual(self.bindings(overloads + use.replace("@", "see|, count = 1")), ["seed = seed"])

    def test_completes_built_in_labels_methods_and_visible_locals(self):
        self.start()
        source = KNIFE_SOURCE + (
            "RWStructuredBuffer<uint32> counters;\n"
            "struct Meter\n{\n    float32 Total;\n    void Read(out float32 level)\n    {\n        level = Total;\n"
            "    }\n};\n"
            "float32 Use(in Meter meter)\n{\n    uint32 original;\n    float32 level;\n"
            "    InterlockedAdd(destination = counters[0], value = 1, original => original);\n"
            "    meter.Read(level => level);\n    return level + float32(original);\n}\n")
        self.assertEqual(self.show(source), [])
        self.assertEqual(self.bindings(source.replace("original => original", "orig|")), ["original => original"])
        self.assertEqual(self.bindings(source.replace("level => level", "lev|")), ["level => level"])
        items, _ = self.complete(source.replace("return level", "|return level"))
        labels = [item["label"] for item in items]
        for name in ("meter", "original", "level"):
            self.assertEqual(labels.count(name), 1, name)
        items, _ = self.complete(source.replace("    uint32 original;", "    |uint32 original;"))
        self.assertNotIn("level", {item["label"] for item in items})

    def test_migrates_the_call_at_the_caret_and_the_file(self):
        self.start("compatible")
        source = KNIFE_SOURCE + (
            "// \U0001F600\nfloat32x3 First(inout SceneQueries inoutQueries)\n{\n"
            "    return RejectKnifeSample(inout inoutQueries, /* why */ 1);\n}\n"
            "float32x3 Second(inout SceneQueries inoutQueries)\n{\n"
            "    return RejectKnifeSample(queries = inout inoutQueries, reason = 2);\n}\n")
        self.show(source)
        call = "Write this call's arguments with direction operators"
        whole = "Write every call in this file with direction operators"
        # Moving the caret offers the call only.
        self.assertEqual(set(self.actions("/* why", trigger=2)), {call})
        actions = self.actions("/* why")
        self.assertLessEqual({call, whole}, set(actions))
        self.assertEqual(actions[call]["kind"], "refactor.rewrite")
        # The caret may rest on the function's name or among its arguments.
        self.assertIn(call, self.actions("RejectKnifeSample(inout inoutQueries"))
        change = actions[call]["edit"]["documentChanges"][0]
        self.assertEqual(change["textDocument"], {"uri": self.uri, "version": self.version})
        self.assertNotIn("changeAnnotations", actions[call]["edit"])
        self.assertIn("RejectKnifeSample(queries <=> inoutQueries, /* why */ reason = 1)", self.apply(change["edits"]))
        self.assertIn("queries = inout inoutQueries, reason = 2", self.apply(change["edits"]))
        edit = actions[whole]["edit"]
        self.assertTrue(edit["changeAnnotations"]["argument-migration"]["needsConfirmation"])
        migrated = self.apply(edit["documentChanges"][0]["edits"])
        self.assertNotIn("= inout", migrated)
        self.show(migrated)
        self.assertEqual([title for title in self.actions("/* why") if title.startswith("Write")], [])
        self.assertEqual(self.actions("return RejectKnifeSample", trigger=2), {})

    def test_repairs_directional_errors_and_explains_blocked_places(self):
        (self.root / "shared.luslh").write_text(
            "void Load(out float32 outValue)\n{\n    outValue = 1;\n}\n", encoding="utf-8")
        self.start()
        call = "Write this call's arguments with direction operators"
        rename = "Drop the out and inout prefixes of this file's parameters"
        source = ('#include "shared.luslh"\n#define DESTINATION out value\n'
                  "void Measure(out float32 outSize, in float32 outgoingWorld)\n{\n    outSize = outgoingWorld;\n}\n"
                  "float32 Use()\n{\n    float32 value;\n    float32 size;\n    Load(out value);\n"
                  "    Measure(out size, 2);\n    Load(DESTINATION);\n    return value + size;\n}\n")
        self.assertNotEqual(self.show(source), [])
        actions = self.actions("out size, 2")
        self.assertEqual(actions[call]["kind"], "quickfix")
        self.assertIn("Measure(outSize => size, outgoingWorld = 2)",
                      self.apply(actions[call]["edit"]["documentChanges"][0]["edits"]))
        blocked = self.actions("DESTINATION);")[call]
        self.assertNotIn("edit", blocked)
        self.assertIn("macro", blocked["disabled"]["reason"])
        renamed = self.actions("out float32 outSize")[rename]["edit"]
        text = self.apply(renamed["documentChanges"][0]["edits"])
        self.assertIn("void Measure(out float32 size, in float32 outgoingWorld)", text)
        self.assertIn("Measure(size => size, outgoingWorld = 2)", text)
        # The header's parameter keeps its name: its other callers are not in this program.
        self.assertIn("Load(outValue => value)", text)

    def test_withholds_a_rename_that_an_included_header_names(self):
        (self.root / "caller.luslh").write_text(
            "void Call(inout float32 total)\n{\n    Forward(outArea => total);\n}\n", encoding="utf-8")
        self.start()
        rename = "Drop the out and inout prefixes of this file's parameters"
        reported = self.show("void Forward(out float32 outArea)\n{\n    outArea = 1;\n}\n"
                             '#include "caller.luslh"\n')
        self.assertEqual([item["code"] for item in reported], ["LUSL0601"])
        blocked = self.actions("out float32 outArea")[rename]
        self.assertNotIn("edit", blocked)
        self.assertIn("caller.luslh", blocked["disabled"]["reason"])

    def test_explains_a_blocked_call_around_one_that_migrates(self):
        self.start("compatible")
        call = "Write this call's arguments with direction operators"
        self.show("#define TARGETS 1.0, out sink\n"
                  "float32 Inner(in float32 value, inout float32 inoutTotal)\n{\n    return value;\n}\n"
                  "void Outer(in float32 first, in float32 second, out float32 outValue)\n"
                  "{\n    outValue = first + second;\n}\n"
                  "void Use()\n{\n    float32 total = 0;\n    float32 sink;\n"
                  "    Outer(Inner(1.0, inout total), TARGETS);\n}\n")
        blocked = self.actions("Outer(Inner")[call]
        self.assertNotIn("edit", blocked)
        self.assertIn("macro", blocked["disabled"]["reason"])
        nested = self.actions("inout total)")[call]["edit"]["documentChanges"][0]["edits"]
        self.assertIn("Inner(value = 1.0, inoutTotal <=> total), TARGETS", self.apply(nested))

    def test_an_output_initializer_leaves_its_binding_an_output(self):
        self.start()
        found = self.complete("void Find(in float32 value, out uint32 triangleIndex = 0)\n{\n}\n"
                              "void Use()\n{\n    uint32 triangleIndex;\n    Find(value = 1.0, tri|);\n}\n")[1]
        self.assertEqual([item["label"] for item in found], ["triangleIndex => triangleIndex"])
        self.assertEqual(self.show(self.text.replace("tri);", "triangleIndex => triangleIndex);")), [])
        self.assertEqual([names for _, name, names in self.tokens() if name == "triangleIndex"],
                         [{"declaration", "out"}, {"out", "label"}])

    def test_completes_a_binding_when_forwarding_to_an_overload(self):
        self.start()
        mix = ("void Mix(inout uint32 queries, in uint32 launch)\n{\n    queries = queries + launch;\n}\n"
               "void Mix(%s)\n{\n    Mix(quer|%s);\n}\n")
        forwarded = self.complete(mix % ("inout uint32 queries", ", launch = 1"))[1]
        self.assertEqual([item["label"] for item in forwarded], ["queries <=> queries"])
        # Alone, the binding would select the enclosing overload, and LUSL has no recursion.
        self.assertEqual(self.complete(mix % ("inout uint32 queries", ""))[1], [])
        self.assertEqual(self.complete(mix % ("inout uint32 total", ", launch = 1"))[1], [])


class OutputInitializerServiceTests(unittest.TestCase):
    """Hover, signature help, completion, diagnostics and header refresh for output initializers."""

    FIXTURE_HEADER = (
        "#pragma once\n"
        "static const uint32 NO_TRIANGLE = 0xffffffff;\n"
        "struct Ray\n{\n    float32 Range;\n};\n"
        "struct RayQueryContext\n{\n    uint32 Failures;\n};\n"
        "/// Accept a candidate sample with a defaulted input, initialized output, plain output and inout state.\n"
        "bool TryAcceptSample(in float32 scale = 1,\n"
        "                     out Ray ray = 0,\n"
        "                     out float32 plain,\n"
        "                     inout RayQueryContext queries)\n{\n"
        "    if (scale <= 0)\n    {\n        plain = 0;\n        return false;\n    }\n"
        "    plain = scale;\n    queries.Failures += 1;\n    return true;\n}\n"
        "bool TrySelectEmissiveTriangle(in uint32 total,\n"
        "                               out uint32 triangle = NO_TRIANGLE,\n"
        "                               out float32 pmf = 0)\n{\n"
        "    if (total == 0)\n    {\n        return false;\n    }\n"
        "    triangle = 0;\n    pmf = 1.0 / float32(total);\n    return true;\n}\n"
        "struct EmitterCandidate\n{\n    uint32 Index;\n};\n"
        "struct AuthoredProposal\n{\n    uint32 Count;\n"
        "    bool TrySample(in uint32 seed, inout RayQueryContext queries, out EmitterCandidate drawnCandidate = 0)\n"
        "    {\n        const uint32 ticket = seed + 1;\n"
        "        if (ticket >= Count)\n        {\n            return false;\n        }\n"
        "        EmitterCandidate local = { .Index = ticket };\n"
        "        drawnCandidate = local;\n        return true;\n    }\n};\n"
    )

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name).resolve()
        self.header = self.root / "sampling_header.luslh"
        self.header.write_text(self.FIXTURE_HEADER, encoding="utf-8")
        self.uri = (self.root / "caller.lusl").as_uri()
        self.version = 0

    def start(self):
        self.server = LanguageServer(self.root)
        self.addCleanup(self.stop)
        capabilities = {"textDocument": {"signatureHelp": {"signatureInformation": {
            "parameterInformation": {"labelOffsetSupport": True}}}}}
        self.server.request("initialize", {"processId": None, "rootUri": self.root.as_uri(),
                                           "capabilities": capabilities})
        self.server.notify("initialized", {})

    def stop(self):
        if self.server.process.poll() is None:
            self.server.process.kill()
        self.server.process.wait()
        for stream in (self.server.process.stdin, self.server.process.stdout, self.server.process.stderr):
            if stream is not None:
                stream.close()

    def show(self, text):
        self.text = text
        self.version += 1
        document = {"uri": self.uri, "version": self.version}
        if self.version == 1:
            self.server.notify("textDocument/didOpen", {"textDocument": {**document, "languageId": "lusl",
                                                                         "text": text}})
        else:
            self.server.notify("textDocument/didChange", {"textDocument": document, "contentChanges": [{"text": text}]})
        return self.server.diagnostics()["diagnostics"]

    def position(self, offset):
        before = self.text[:offset]
        line = before.split("\n")[-1]
        return {"line": before.count("\n"), "character": len(line.encode("utf-16-le")) // 2}

    def hover(self, marker):
        position = self.position(self.text.index(marker))
        return self.server.request("textDocument/hover", {
            "textDocument": {"uri": self.uri}, "position": position})["result"]["contents"]["value"]

    def signature(self, text):
        source, position = split_caret(text)
        self.show(source)
        return self.server.request("textDocument/signatureHelp", {
            "textDocument": {"uri": self.uri}, "position": position,
            "context": {"triggerKind": 1, "isRetrigger": False}})["result"]

    def test_distinguishes_all_four_parameter_kinds_in_hover_signature_and_completion(self):
        self.start()
        source = (
            '#include "sampling_header.luslh"\n'
            'bool Use(inout RayQueryContext queries)\n{\n'
            '    float32 scale = 1;\n'
            '    Ray ray;\n'
            '    float32 plain;\n'
            '    return TryAcceptSample(scale = scale, ray => ray, plain => plain, queries <=> queries);\n'
            '}\n'
        )
        self.assertEqual(self.show(source), [])

        # Hover on function call shows every initializer and requirement summary.
        function_hover = self.hover("TryAcceptSample(")
        self.assertIn("in float32 scale = 1", function_hover)
        self.assertIn("out Ray ray = 0", function_hover)
        self.assertIn("out float32 plain", function_hover)
        self.assertIn("inout RayQueryContext queries", function_hover)
        self.assertIn("Optional input. Omit it to use 1.", function_hover)
        self.assertIn("Required destination. The function initializes ray to zero on entry.", function_hover)

        # Hover on each call label distinguishes defaulted input, initialized output, plain output and inout.
        self.assertIn("Optional input. Omit it to use 1.", self.hover("scale = scale"))
        ray_hover = self.hover("ray => ray")
        self.assertIn("out Ray ray = 0", ray_hover)
        self.assertIn("Required destination. The function initializes ray to zero on entry.", ray_hover)
        plain_hover = self.hover("plain => plain")
        self.assertIn("out float32 plain", plain_hover)
        self.assertIn("Required destination.", plain_hover)
        self.assertNotIn("initializes", plain_hover)
        self.assertIn("Required initialized writable destination.", self.hover("queries <=> queries"))

        # Completion never omits the initialized output, even for an uninitialized local destination.
        template = source.replace("ray => ray", "r|")
        caret = template.index("|")
        self.show(template.replace("|", "", 1))
        items = self.server.request("textDocument/completion", {
            "textDocument": {"uri": self.uri}, "position": self.position(caret)})["result"]
        binding = next(item for item in items if item["label"] == "ray => ray")
        self.assertEqual(binding["detail"], "out Ray ray = 0")
        self.assertEqual(binding["documentation"],
                         "Required destination. The function initializes ray to zero on entry.")

        # Signature help includes initializers, parameter docs, and offsets on every parameter.
        sig_result = self.signature(source.replace("ray => ray", "ray => " + CARET + "ray"))
        sig = sig_result["signatures"][sig_result["activeSignature"]]
        self.assertEqual(sig["label"],
                         "bool TryAcceptSample(in float32 scale = 1, out Ray ray = 0, "
                         "out float32 plain, inout RayQueryContext queries)")
        self.assertEqual(sig["activeParameter"], 1)
        self.assertEqual(parameter_label(sig, 0), "in float32 scale = 1")
        self.assertEqual(parameter_label(sig, 1), "out Ray ray = 0")
        self.assertEqual(parameter_label(sig, 2), "out float32 plain")
        self.assertEqual(parameter_label(sig, 3), "inout RayQueryContext queries")
        self.assertIn("Optional input. Omit it to use 1.", sig["parameters"][0]["documentation"])
        self.assertIn("Required destination. The function initializes ray to zero on entry.",
                      sig["parameters"][1]["documentation"])
        self.assertIn("Required destination.", sig["parameters"][2]["documentation"])
        self.assertIn("Required initialized writable destination.", sig["parameters"][3]["documentation"])

        # Sentinel and method TrySample fixtures also show their initializers in signature help.
        sentinel_sig = self.signature(
            '#include "sampling_header.luslh"\n'
            'bool Use()\n{\n    uint32 triangle;\n    float32 pmf;\n'
            '    return TrySelectEmissiveTriangle(total = 4, triangle => ' + CARET + 'triangle, pmf => pmf);\n}\n'
        )
        active_sentinel = sentinel_sig["signatures"][sentinel_sig["activeSignature"]]
        self.assertIn("out uint32 triangle = NO_TRIANGLE", active_sentinel["label"])
        self.assertIn("Required destination. The function initializes triangle to NO_TRIANGLE on entry.",
                      active_sentinel["parameters"][1]["documentation"])

        method_sig = self.signature(
            '#include "sampling_header.luslh"\n'
            'bool Use(inout AuthoredProposal proposal, inout RayQueryContext queries)\n{\n'
            '    EmitterCandidate drawnCandidate;\n'
            '    return proposal.TrySample(seed = 2, queries <=> queries, drawnCandidate => ' + CARET +
            'drawnCandidate);\n}\n'
        )
        active_method = method_sig["signatures"][method_sig["activeSignature"]]
        self.assertIn("out EmitterCandidate drawnCandidate = 0", active_method["label"])
        self.assertIn("Required destination. The function initializes drawnCandidate to zero on entry.",
                      active_method["parameters"][2]["documentation"])

    def test_missing_destination_diagnostic_active_parameter_header_refresh_and_format(self):
        self.start()
        complete = (
            '#include "sampling_header.luslh"\n'
            'bool Use(inout RayQueryContext queries)\n{\n'
            '    float32 scale = 1; // keep comment\n'
            '    Ray ray;\n'
            '    float32 plain;\n'
            '    return TryAcceptSample(scale = scale, ray => ray, plain => plain, queries <=> queries);\n'
            '}\n'
        )
        self.assertEqual(self.show(complete), [])

        # Removing the initialized output reports a local actionable diagnostic and active parameter 1.
        removed = complete.replace("ray => ray, ", "")
        diagnostics = self.show(removed)
        self.assertEqual([item["code"] for item in diagnostics], ["LUSL0514"])
        self.assertIn("needs a destination for parameter 'ray'", diagnostics[0]["message"])
        self.assertIn("initialized on entry, still required", diagnostics[0]["message"])
        self.assertIn("add 'ray => value'", diagnostics[0]["message"])
        sig_missing = self.signature(removed.replace("scale = scale, plain => plain",
                                                     "scale = scale, " + CARET + ", plain => plain"))
        self.assertEqual(sig_missing["activeParameter"], 1)
        self.assertEqual(parameter_label(sig_missing["signatures"][0], 1), "out Ray ray = 0")

        # Restoring it clears the diagnostic.
        self.assertEqual(self.show(complete), [])

        # Editing the header on disk refreshes signature help and hover with no stale signature.
        updated_header = self.FIXTURE_HEADER.replace("out Ray ray = 0,", "out Ray ray = { .Range = 3.0 },")
        self.header.write_text(updated_header, encoding="utf-8")
        _, caret_position = split_caret(complete.replace("ray => ray", "ray => " + CARET + "ray"))
        refreshed = self.server.request("textDocument/signatureHelp", {
            "textDocument": {"uri": self.uri}, "position": caret_position,
            "context": {"triggerKind": 1, "isRetrigger": False}})["result"]
        self.assertIn("out Ray ray = { .Range = 3.0 }", refreshed["signatures"][0]["label"])
        self.assertIn("Required destination. The function initializes ray to { .Range = 3.0 } on entry.",
                      refreshed["signatures"][0]["parameters"][1]["documentation"])
        self.assertIn("out Ray ray = { .Range = 3.0 }", self.hover("ray => ray"))

        # Formatting twice preserves comments and is idempotent.
        messy = (
            'bool TryAcceptSample(in float32 scale=1, // defaulted input\n'
            'out Ray ray=0, /* entry value */ out float32 plain, inout RayQueryContext queries)\n'
            '{\nplain=scale;\nreturn true;\n}\n'
        )
        self.show(messy)
        first_edits = self.server.request("textDocument/formatting", {
            "textDocument": {"uri": self.uri}, "options": {"tabSize": 4, "insertSpaces": True}})["result"]
        self.assertEqual(len(first_edits), 1)
        first_text = first_edits[0]["newText"]
        self.assertIn("// defaulted input", first_text)
        self.assertIn("/* entry value */", first_text)
        self.show(first_text)
        second_edits = self.server.request("textDocument/formatting", {
            "textDocument": {"uri": self.uri}, "options": {"tabSize": 4, "insertSpaces": True}})["result"]
        self.assertEqual(second_edits, [])


if __name__ == "__main__":
    main()
