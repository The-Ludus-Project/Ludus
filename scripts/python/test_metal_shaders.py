"""Admission checks for Metal's independently reflected shader layout."""
import argparse
import copy
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("ludus_shader_driver", ROOT / "cmake/shaders/compile_shader.py")
DRIVER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(DRIVER)


class MetalReflectionTests(unittest.TestCase):
    def size(self, data):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "reflection.json"
            path.write_text(json.dumps(data))
            return DRIVER.metal_uniform_size(path)

    def fixture(self):
        return {"parameters": [{"binding": {"kind": "constantBuffer", "index": 0},
                "type": {"kind": "constantBuffer", "elementVarLayout": {"binding": {"size": 48}}}}]}

    def test_empty_uniform_and_actual_metal_binding_category(self):
        self.assertEqual(self.size({"parameters": []}), 0)
        self.assertEqual(self.size(self.fixture()), 48)
        data = self.fixture()
        data["parameters"][0]["binding"]["kind"] = "descriptorTableSlot"
        with self.assertRaisesRegex(RuntimeError, "buffer 0"):
            self.size(data)

    def test_capacity_boundaries(self):
        for size in (1, 48, 16384):
            data = self.fixture()
            data["parameters"][0]["type"]["elementVarLayout"]["binding"]["size"] = size
            self.assertEqual(self.size(data), size)
        for size in (0, 16385):
            data = self.fixture()
            data["parameters"][0]["type"]["elementVarLayout"]["binding"]["size"] = size
            with self.assertRaisesRegex(RuntimeError, "bounds"):
                self.size(data)

    def test_extra_resources_and_nonzero_bindings_are_rejected(self):
        data = self.fixture()
        data["parameters"].append(copy.deepcopy(data["parameters"][0]))
        with self.assertRaisesRegex(RuntimeError, "one uniform"):
            self.size(data)
        for changes in ({"index": 1}, {"space": 1}, {"kind": "texture"}):
            data = self.fixture()
            data["parameters"][0]["binding"].update(changes)
            with self.assertRaisesRegex(RuntimeError, "buffer 0"):
                self.size(data)

    def test_host_archives_are_independently_pinned(self):
        pin = json.loads((ROOT / "config/shader_toolchain.json").read_text())["slang"]
        self.assertEqual(pin["version"], "2026.1.2")
        self.assertEqual(set(pin["macos"]), {"arm64", "x86_64"})
        for architecture, asset in pin["macos"].items():
            self.assertRegex(asset["sha256"], r"^[0-9a-f]{64}$")
            self.assertIn("macos-" + ("aarch64" if architecture == "arm64" else architecture), asset["url"])
            self.assertNotEqual(asset["sha256"], pin["sha256"])


FAKE_SLANG = '''#!/usr/bin/env python3
"""Stand-in slangc: emits Metal text naming its inputs by absolute path."""
import sys
arguments = sys.argv[1:]
source = arguments[0]
option = lambda flag: arguments[arguments.index(flag) + 1]
stage = option("-stage")
include = option("-I")
entry = option("-entry")
with open(option("-o"), "w") as artifact:
    artifact.write("#include <metal_stdlib>\\n#line 90 \\"core\\"\\nstruct Varying_0 { float4 position_0 [[position]]; };\\n"
                   f"#line 3 \\"{source}\\"\\nstruct Parameters_0 {{ float4 Output_0; }};\\n"
                   f"#line 7 \\"{include}/shared.slang\\"\\nfloat Shared_0(float x) {{ return x; }}\\n"
                   f"#line 15 \\"{source}\\"\\n[[{stage}]] float4 {entry}(Parameters_0 constant* parameters_0 [[buffer(0)]]) {{\\n"
                   "#line 16\\n    return float4(Shared_0(1.0));\\n}\\n")
with open(option("-reflection-json"), "w") as reflection:
    reflection.write('{"entryPoints": [{"stage": "%s"}], "parameters": [{"binding": {"kind": "constantBuffer", "index": 0},'
                     ' "type": {"kind": "constantBuffer", "elementVarLayout": {"binding": {"size": 16}}}}]}' % stage)
with open(option("-depfile"), "w") as depfile:
    depfile.write(f"{option('-o')}: {source} {include}/shared.slang\\n")
'''


class LineDirectiveTests(unittest.TestCase):
    """Generated Metal text must be identical in every checkout.

    A compiler cache shared between checkouts hashes preprocessed output with
    every line-start #line path relativized, so a header whose embedded MSL
    differs only by a checkout path pairs one checkout's literal with another
    checkout's folded length. The helpers name emitted files relative to the
    captured source and include directories instead.
    """

    def test_line_directive_files_are_named_relative_to_the_shortest_captured_root(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            source_root = root / "checkout-a" / "shaders"
            include_root = root / "checkout-a" / "math"
            code = (f'#line 90 "core"\n#line 5044 "core.meta.slang"\n#line 3 "{source_root}/output.slang"\n'
                    f'  #line 7 "{include_root}/nested/random.slang"\n#line 12 "{source_root}/sub/../output.slang"\n'
                    f'const char* text = "#line 1 \\"{root}/elsewhere.slang\\"";\n')
            rewritten = DRIVER.relative_line_directives(code, [source_root, str(include_root)])
            self.assertEqual(rewritten, ('#line 90 "core"\n#line 5044 "core.meta.slang"\n#line 3 "output.slang"\n'
                                         '  #line 7 "nested/random.slang"\n#line 12 "output.slang"\n'
                                         f'const char* text = "#line 1 \\"{root}/elsewhere.slang\\"";\n'))

    def test_line_directive_outside_the_captured_roots_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            code = f'#line 3 "{root}/other/shared.slang"\n'
            with self.assertRaisesRegex(RuntimeError, "outside the captured source and include directories"):
                DRIVER.relative_line_directives(code, [root / "shaders"])

    def test_checkout_directory_left_elsewhere_in_the_text_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve() / "shaders"
            code = f'#line 3 "{root}/output.slang"\n// compiled from {root}/output.slang\n'
            with self.assertRaisesRegex(RuntimeError, "still names the checkout directory"):
                DRIVER.relative_line_directives(code, [root])

    def test_metal_headers_and_manifests_are_identical_across_checkout_paths(self):
        results = []
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            compiler = root / "slangc"
            compiler.write_text(FAKE_SLANG)
            compiler.chmod(0o755)
            for checkout in ("checkout-a", "checkout-with-a-longer-name-b"):
                source_dir = root / checkout / "shaders"
                include_dir = root / checkout / "math"
                output = root / checkout / "out"
                for directory in (source_dir, include_dir):
                    directory.mkdir(parents=True)
                (source_dir / "fullscreen.slang").write_text("// source\n")
                arguments = argparse.Namespace(source=str(source_dir / "fullscreen.slang"), output=str(output), name="fullscreen",
                                               compiler=str(compiler), include=[str(include_dir)], define=[],
                                               vertex="vertexMain", fragment="fragmentMain")
                DRIVER.compile_metal(arguments, {"slang": {"version": "test"}})
                header = (output / "fullscreen.h").read_text()
                manifest = json.loads((output / "manifest.json").read_text())
                self.assertNotIn(str(root), header)
                self.assertIn('#line 3 "fullscreen.slang"', header)
                self.assertIn('#line 7 "shared.slang"', header)
                self.assertNotIn(str(root), (output / "fullscreen.fragment.metal").read_text())
                self.assertIn(str(root / checkout), manifest["commands"][0][1])
                results.append((header, manifest["sha256"]))
        self.assertEqual(results[0], results[1])


NOINLINE_SOURCE = '''RWStructuredBuffer<float> values;
[noinline] float Heavy(float x) { return sin(x) + cos(x); }
[noinline] bool
TryHeavy(float x, out float y) { y = x * 2; return y > 0; }
float Light(float x) { return x + 1; }
[shader("compute")] [numthreads(64, 1, 1)] void Main(uint3 id : SV_DispatchThreadID)
{
    float y;
    values[id.x] = Heavy(values[id.x]) + Light(values[id.x]) + (TryHeavy(values[id.x], y) == true ? y : 0);
}
'''


class NoinlineTests(unittest.TestCase):
    """Slang's Metal backend drops [noinline]; the helpers restore it in MSL.

    Without it the Metal compiler inlined the reference path tracer's resampled
    light sampling and its pipeline took tens of seconds to build (a bare
    "Compilation failed" on the macOS 15.7 CI runner).
    """

    def restore(self, source, code, name="shader.slang"):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            (root / name).write_text(source)
            return DRIVER.restore_metal_noinline(code.replace("@ROOT@", str(root)), [root])

    def test_definitions_of_noinline_functions_are_marked_wherever_the_attribute_is(self):
        source = "\n".join(["[noinline] float Heavy(float x)", "[noinline] bool", "TryHeavy(float x)",
                            "float Light(float x)"]) + "\n"
        code = ('#line 1 "@ROOT@/shader.slang"\nfloat Heavy_0(float x_0)\n{\n    return x_0;\n}\n'
                '#line 1\nfloat Heavy_1(float x_1)\n{\n    return x_1;\n}\n'
                '#line 3\nbool TryHeavy_0(float x_2, float thread* y_0)\n{\n    return true;\n}\n'
                '#line 4\nfloat Light_0(float x_3)\n{\n    return x_3;\n}\n')
        restored = self.restore(source, code)
        self.assertIn("\n__attribute__((noinline)) float Heavy_0(float x_0)\n", restored)
        self.assertIn("\n__attribute__((noinline)) float Heavy_1(float x_1)\n", restored)
        self.assertIn("\n__attribute__((noinline)) bool TryHeavy_0(float x_2, float thread* y_0)\n", restored)
        self.assertIn("\nfloat Light_0(float x_3)\n", restored)
        self.assertEqual(restored.count("noinline"), 3)

    def test_dxil_exclusions_preserve_metal_noinline(self):
        source = ("LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED float Heavy(float x)\n"
                  "#if !defined(LUDUS_DXIL)\n[noinline]\n#elif LUDUS_DXIL == 0\n[noinline]\n#endif\nfloat Wave(float x)\n")
        code = ('#line 1 "@ROOT@/shader.slang"\nfloat Heavy_0(float x)\n{\n    return x;\n}\n'
                '#line 7\nfloat Wave_0(float x)\n{\n    return x;\n}\n')
        self.assertEqual(self.restore(source, code).count("__attribute__((noinline))"), 2)

    def test_reference_transport_keeps_noinline_at_lusl_source_locations(self):
        source = ROOT / 'modules/graphics/renderer/shaders/renderer_reference_transport.luslh'
        lines = source.read_text().splitlines()
        for name in ('ReadTexel', 'ConnectLightSubpath', 'TraceMediumScattering'):
            with self.subTest(name=name):
                number = next(index for index, line in enumerate(lines, 1)
                              if line.startswith('REFERENCE_NOINLINE ') and f' {name}(' in line)
                code = f'#line {number} "{source.as_posix()}"\nbool {name}_0()\n{{\n    return true;\n}}\n'
                restored = DRIVER.restore_metal_noinline(code, [ROOT])
                self.assertIn(f'__attribute__((noinline)) bool {name}_0(', restored)

    def test_definitions_without_their_own_directive_use_preprocessor_numbering(self):
        source = "float Light(float x) { return x; }\n\n\n[noinline] float Heavy(float x)\n"
        code = ('#line 1 "@ROOT@/shader.slang"\nfloat Light_0(float x_0)\n{\n\n#line 1\n    return x_0;\n}\n\n'
                'float Heavy_0(float x_1)\n{\n    return x_1;\n}\n')
        restored = self.restore(source, code)
        self.assertIn("\n\n__attribute__((noinline)) float Heavy_0(float x_1)\n", restored)
        self.assertEqual(restored.count("noinline"), 1)

    def test_relative_names_resolve_against_the_roots(self):
        restored = self.restore("[noinline] float Heavy(float x)\n",
                                '#line 1 "shader.slang"\nfloat Heavy_0(float x_0)\n{\n    return x_0;\n}\n')
        self.assertTrue(restored.startswith('#line 1 "shader.slang"\n__attribute__((noinline)) float Heavy_0('))

    def test_prototypes_structs_other_names_and_unknown_files_are_left_alone(self):
        source = "[noinline] float Heavy(float x)\nfloat Other(float x)\n[noinline] struct Heavy\n"
        code = ('#line 1 "@ROOT@/shader.slang"\nfloat Heavy_0(float x_0);\n'
                '#line 2\nfloat Other_0(float x_0)\n{\n    return x_0;\n}\n'
                '#line 3\nstruct Heavy_1\n{\n    float x_0;\n};\n'
                '#line 1 "@ROOT@/missing.slang"\nfloat Heavy_2(float x_0)\n{\n    return x_0;\n}\n')
        restored = self.restore(source, code)
        self.assertNotIn("noinline", restored)

    def test_pinned_slang_metal_output_is_marked(self):
        compiler = ROOT / "out/shader-tools/slang/bin/slangc"
        if compiler.is_file() is False:
            self.skipTest("the pinned slangc is not installed in this checkout")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            source = root / "helpers.slang"
            source.write_text(NOINLINE_SOURCE)
            artifact = root / "helpers.metal"
            DRIVER.run([str(compiler), str(source), "-target", "metal", "-profile", "sm_6_0", "-entry", "Main",
                        "-stage", "compute", "-o", str(artifact)])
            emitted = artifact.read_text()
            self.assertNotIn("noinline", emitted)
            restored = DRIVER.restore_metal_noinline(emitted, [root])
        self.assertRegex(restored, r"\n__attribute__\(\(noinline\)\) float Heavy_\d+\(")
        self.assertRegex(restored, r"\n__attribute__\(\(noinline\)\) bool TryHeavy_\d+\(")
        self.assertRegex(restored, r"\nfloat Light_\d+\(")
        self.assertEqual(restored.count("__attribute__((noinline))"), 2)




# The pinned slangc (2026.1.2) output for a `double` that reaches its Metal or WGSL emitter.
SLANG_DOUBLE_CRASH = (
    "main_shaders/generate.lusl(14): note 99999: an internal error threw an exception while working on code near "
    "this location\n"
    "    double2 directComplexAmplitude = double2(0.0l);\n"
    "                                     ^\n"
    "(0): error 99999: Slang compilation aborted due to an exception of N5Slang13InternalErrorE: unexpected: "
    "'double' type emitted\n"
    "For assistance, file an issue on GitHub (https://github.com/shader-slang/slang/issues) or join the Slang "
    "Discord (https://khr.io/slangdiscord)\n")
FLOAT64_SOURCE = """RWStructuredBuffer<float> result;
[numthreads(1, 1, 1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    double2 value = double2(id.xy);
    result[0] = float(value.x * value.y);
}
"""


class Float64TargetTests(unittest.TestCase):
    def test_slang_crash_becomes_a_located_error_with_the_repair(self):
        for target, name in (("metal", "Metal"), ("wgsl", "WebGPU"), (None, "Metal or WebGPU")):
            explained = DRIVER.explain_unsupported_float64(SLANG_DOUBLE_CRASH, target)
            lines = explained.split("\n")
            self.assertTrue(lines[0].startswith(f"main_shaders/generate.lusl(14): error: float64 is not available on {name}:"),
                            lines[0])
            self.assertIn("Use float32", lines[0])
            self.assertIn("If a compute or ray pass needs more precision, use DoubleFloat", lines[0])
            self.assertEqual(lines[1:3], ["    double2 directComplexAmplitude = double2(0.0l);",
                                          "                                     ^"])
            self.assertNotIn("99999", explained)
            self.assertNotIn("InternalError", explained)
            self.assertNotIn("For assistance", explained)

    def test_crash_without_a_note_is_reported_unlocated(self):
        output = SLANG_DOUBLE_CRASH.split("\n", 3)[3]
        self.assertEqual(DRIVER.explain_unsupported_float64(output, "metal"),
                         "error: " + DRIVER.float64_unavailable_message("metal"))

    def test_other_failures_are_unchanged(self):
        for output in ("", "a.slang(3): error 30015: undefined identifier 'x'.\n",
                       "(0): error 99999: Slang compilation aborted due to an exception of X: unexpected: other\n"):
            self.assertEqual(DRIVER.explain_unsupported_float64(output, "metal"), output)

    def test_translated_metal_double_is_rejected_at_its_line(self):
        code = ('#include <metal_stdlib>\n#line 10 "main_shaders/generate.lusl"\nfloat a = 1.0;\n'
                'double2 b = double2(0.0);\n')
        with self.assertRaisesRegex(RuntimeError, r"^main_shaders/generate\.lusl\(11\): error: float64 is not "
                                                  r"available on Metal"):
            DRIVER.reject_metal_float64(code)
        with self.assertRaisesRegex(RuntimeError, r"^error: float64 is not available on Metal"):
            DRIVER.reject_metal_float64("kernel void Main()\n{\n    double value = 0.0;\n}\n")
        for code in ("float doubled = 2.0;\n", "// double precision is not used\n", "float4x4 doubleSided;\n"):
            DRIVER.reject_metal_float64(code)

    def test_metal_raster_double_float_is_rejected_while_compute_is_allowed(self):
        code = ('#include <metal_stdlib>\n#line 12 "main_shaders/shade.lusl"\nfloat a = 1.0;\n'
                'struct DoubleFloat_0 { float High_0; float Low_0; };\n')
        for stage in ("vertex", "fragment"):
            with self.assertRaisesRegex(RuntimeError, rf"^main_shaders/shade\.lusl\(13\): error: DoubleFloat is not "
                                                      rf"allowed in Metal {stage} stages"):
                DRIVER.reject_metal_raster_double_float(code, stage)
        DRIVER.reject_metal_raster_double_float(code, "compute")
        for benign in ("// DoubleFloat is unused\n", "float doubleFloatCount = 1.0;\n"):
            DRIVER.reject_metal_raster_double_float(benign, "fragment")

    def test_pinned_slang_double_crash_is_explained(self):
        compiler = ROOT / "out/shader-tools/slang/bin/slangc"
        if compiler.is_file() is False:
            self.skipTest("the pinned slangc is not installed in this checkout")
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / "float64.slang"
            source.write_text(FLOAT64_SOURCE)
            for target in ("metal", "wgsl"):
                with self.assertRaises(RuntimeError) as failure:
                    DRIVER.run([str(compiler), str(source), "-target", target, "-profile", "sm_6_0", "-entry", "Main",
                                "-stage", "compute", "-o", str(Path(temporary) / f"out.{target}")])
                explained = DRIVER.explain_unsupported_float64(str(failure.exception), target)
                self.assertRegex(explained, r"float64\.slang\(5\): error: float64 is not available on ")
                self.assertNotIn("InternalError", explained)



class MetalIndentationTests(unittest.TestCase):
    def test_generated_indentation_is_removed_without_changing_lines(self):
        source = 'kernel void main()\n{\n' + ' ' * 100 + 'value = 2;\n}\n'
        result = DRIVER.compact_metal_indentation(source)
        self.assertEqual(result, 'kernel void main()\n{\nvalue = 2;\n}\n')
        self.assertEqual(result.count('\n'), source.count('\n'))

    def test_multiline_literals_and_comments_keep_their_contents(self):
        source = '  const char* x = R"tag(first\n    second)tag";\n  /* first\n    second */\n  value = "  text"; //  comment\n'
        result = DRIVER.compact_metal_indentation(source)
        self.assertIn('R"tag(first\n    second)tag"', result)
        self.assertIn('/* first\n    second */', result)
        self.assertIn('"  text"; //  comment', result)
        self.assertNotIn('  const char', result)

    def test_compaction_is_idempotent_and_keeps_preprocessor_lines(self):
        source = '  #line 30 "file.metal"\n  #define VALUE \\\n    2\n'
        result = DRIVER.compact_metal_indentation(source)
        self.assertIn('#line 30 "file.metal"', result)
        self.assertEqual(DRIVER.compact_metal_indentation(result), result)

    def test_continuation_whitespace_keeps_tokens_separate(self):
        source = "  #define TOKEN foo" + chr(92) + "\n    bar\n"
        result = DRIVER.compact_metal_indentation(source)
        self.assertEqual(result, source.lstrip(' '))


if __name__ == '__main__':
    unittest.main()
