"""Tests of the SDK .luslh generator (cmake/shaders/generate_luslh.py)."""

import contextlib
import importlib.util
import io
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

HELPER = Path(__file__).resolve().parents[2] / 'cmake' / 'shaders' / 'generate_luslh.py'
SPECIFICATION = importlib.util.spec_from_file_location('generate_luslh', HELPER)
generate_luslh = importlib.util.module_from_spec(SPECIFICATION)
SPECIFICATION.loader.exec_module(generate_luslh)
SHARED_SPECIFICATION = importlib.util.spec_from_file_location(
    'generate_shared_shaders', HELPER.with_name('generate_shared_shaders.py'))
generate_shared_shaders = importlib.util.module_from_spec(SHARED_SPECIFICATION)
SHARED_SPECIFICATION.loader.exec_module(generate_shared_shaders)

# A stand-in lusl-declarations that prints fixed records and the files it was given.
RECORDS = '\n'.join([
    'constant\tPI\tfloat32',
    'struct\tPair',
    'field\tFirst\tuint32x2',
    'field\tSecond\tfloat32',
    'function\tIsFinite\tbool',
    'parameter\tvalue\tin\tfloat32',
    'function\tIsFinite\tbool',
    'parameter\tvalue\tin\tfloat32x3',
    'function\tSplit\tvoid',
    'parameter\tvalue\tin\tuint32',
    'parameter\toutLow\tout\tuint32',
    'parameter\tinoutHigh\tinout\tuint32',
    'function\tUseTexture\tfloat32x4',
    'parameter\timage\tin\t?Texture2D<float4>',
    'enum\tMode\tuint32',
    'enumerator\tOff\t0',
    'enumerator\tOn\t7',
    'function\tLong\tfloat32x3',
    *[f'parameter\tveryLongParameterName{i}\tin\tfloat32x3' for i in range(4)],
])
FAKE_TOOL = textwrap.dedent('''\
    #!{python}
    import pathlib, sys
    arguments = sys.argv[1:]
    root = pathlib.Path(arguments[arguments.index('--root') + 1])
    source = arguments[arguments.index('--source') + 1]
    probe = (root / source).read_text().splitlines() if source == '_lusl_macro_probe.slang' else []
    constants = [line for line in probe if '_luslMacro' in line]
    if constants:
        # One record per probe constant, valued by its macro's position in the probe.
        sys.stdout.write(''.join(f'constant\\t_luslMacro{{i}}\\tuint32\\t{{64 + i}}\\n' for i in range(len(constants))))
    else:
        sys.stdout.write({records!r} + '\\n')
    if probe:
        sys.stderr.write('probe:' + '|'.join(probe))
    staged = sorted(p.name for p in root.iterdir())
    sys.stderr.write(' '.join(staged))
''')


@unittest.skipIf(os.name == 'nt', 'the stand-in tool is a POSIX script')
class GenerateLuslhTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.tool = self.root / 'tool'
        self.tool.write_text(FAKE_TOOL.format(python=sys.executable, records=RECORDS))
        self.tool.chmod(self.tool.stat().st_mode | stat.S_IXUSR)
        (self.root / 'math.slang').write_text('#include "detail.slang"\n')
        (self.root / 'detail.slang').write_text('')

    def tearDown(self):
        self.directory.cleanup()

    def expand(self, body):
        template = self.root / 'math.luslh.in'
        template.write_text(body)
        return generate_luslh.expand(template, self.tool)

    def test_spells_every_kind_and_keeps_comments(self):
        text = self.expand('// Header comment.\n#pragma once\n\n@extern "math.slang"\n@declare PI\n\n'
                           '/// Two values.\n@declare Pair\n@declare IsFinite Split\n@end\n')
        self.assertTrue(text.startswith('// Generated from math.luslh.in'))
        self.assertIn('// Header comment.\n#pragma once\n\nextern slang "math.slang"\n{\n', text)
        self.assertIn('    static const float32 PI;\n\n    /// Two values.\n', text)
        self.assertIn('    struct Pair\n    {\n        uint32x2 First;\n        float32 Second;\n    };\n', text)
        self.assertIn('    bool IsFinite(in float32 value);\n    bool IsFinite(in float32x3 value);\n', text)
        self.assertIn('    void Split(in uint32 value, out uint32 outLow, inout uint32 inoutHigh);\n};\n', text)

    def test_path_less_blocks_and_long_signatures(self):
        text = self.expand('@extern from "math.slang"\n@declare Long\n@end\n')
        self.assertIn('extern slang\n{\n', text)
        self.assertIn('    float32x3 Long(in float32x3 veryLongParameterName0,\n'
                      '                   in float32x3 veryLongParameterName1,\n', text)
        self.assertIn('                   in float32x3 veryLongParameterName3);\n', text)

    def test_includes_reach_the_tool(self):
        files = generate_luslh.collect(self.root, 'math.slang')
        self.assertEqual(files, ['math.slang', 'detail.slang'])

    def test_template_errors_name_the_line(self):
        cases = {
            '@declare PI\n': 'inside an @extern block',
            '@extern "math.slang"\n@declare Missing\n@end\n': 'declares no function, struct, enum or constant Missing',
            '@macro uint32 SAME = SAME from "math.slang"\n': 'differently from the macro',
            '@extern "elsewhere.slang"\n@end\n': 'not in the template directory or a @search directory',
            '@extern "math.slang"\n@declare PI PI\n@end\n': 'declared twice',
            '@extern "math.slang"\n@declare UseTexture\n@end\n': 'LUSL cannot declare yet',
            '@extern "math.slang"\n@declare PI\n': 'has no @end',
            '@frobnicate\n': 'unknown directive',
        }
        for body, message in cases.items():
            with self.subTest(body=body):
                with self.assertRaises(generate_luslh.TemplateError) as failure:
                    self.expand(body)
                self.assertIn(message, str(failure.exception))

    def test_enums_macros_and_search_directories(self):
        (self.root / 'sdk').mkdir()
        (self.root / 'sdk' / 'layout.h').write_text('#define LAYOUT_FIRST 64u\n')
        (self.root / 'detail.slang').write_text('#include "layout.h"\n')
        text = self.expand('@search "sdk"\n@macro uint32 FIRST = LAYOUT_FIRST from "math.slang"\n'
                           '@macro uint32 SECOND = LAYOUT_SECOND from "math.slang"\n'
                           '@extern from "math.slang"\n@declare Mode\n'
                           'void Hand(in uint32 value);\n@end\n')
        # Probe constants are numbered in macro-name order.
        self.assertIn('static const uint32 FIRST = 64;\nstatic const uint32 SECOND = 65;\n', text)
        self.assertIn('    enum class Mode : uint32\n    {\n        Off = 0,\n        On = 7,\n    };\n', text)
        # Hand-written lines in a block are copied, for functions that generated wrappers define.
        self.assertIn('    void Hand(in uint32 value);\n};\n', text)
        (self.root / 'staged').mkdir()
        staged = generate_luslh.stage([self.root, self.root / 'sdk'], 'math.slang', self.root / 'staged')
        self.assertEqual(staged, ['detail.slang', 'layout.h', 'math.slang'])

    def test_prelude_precedes_the_reflected_file(self):
        (self.root / 'uniforms.slang').write_text('')
        template = self.root / 'math.luslh.in'
        template.write_text('@prelude #define MODE 1\n@prelude #include "uniforms.slang"\n'
                            '@extern from "math.slang"\n@declare PI\n@end\n')
        roots = [self.root]
        with tempfile.TemporaryDirectory() as directory:
            staged = generate_luslh.stage(roots, 'math.slang', Path(directory), ['uniforms.slang'])
        self.assertIn('uniforms.slang', staged)
        text = generate_luslh.expand(template, self.tool)
        self.assertIn('extern slang\n{\n    static const float32 PI;\n};\n', text)
        self.assertNotIn('@prelude', text)

    def test_check_reports_stale_headers(self):
        template = self.root / 'math.luslh.in'
        template.write_text('@extern "math.slang"\n@declare PI\n@end\n')
        header = self.root / 'math.luslh'
        header.write_text('stale\n')
        sys.argv = ['generate_luslh.py', '--check', '--tool', str(self.tool), str(template)]
        self.assertEqual(generate_luslh.main(), 1)
        self.assertEqual(header.read_text(), 'stale\n')
        # The failure names the one command that repairs it.
        sys.argv = ['generate_luslh.py', '--check', '--regenerate-target', 'ludus_generate_luslh', '--tool',
                    str(self.tool), str(template)]
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            self.assertEqual(generate_luslh.main(), 1)
        self.assertIn('Regenerate them with: cmake --build <build> --target ludus_generate_luslh', errors.getvalue())
        self.assertEqual(header.read_text(), 'stale\n')
        sys.argv = ['generate_luslh.py', '--tool', str(self.tool), str(template)]
        self.assertEqual(generate_luslh.main(), 0)
        sys.argv = ['generate_luslh.py', '--check', '--tool', str(self.tool), str(template)]
        self.assertEqual(generate_luslh.main(), 0)


class GenerateLuslLayoutsTests(unittest.TestCase):
    def test_check_rejects_layout_header_drift(self):
        generator = HELPER.with_name('generate_lusl_layouts.py')
        specification = importlib.util.spec_from_file_location('generate_lusl_layouts', generator)
        layouts = importlib.util.module_from_spec(specification)
        specification.loader.exec_module(layouts)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for owner, _ in layouts.OWNERS:
                (root / owner).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(layouts.ROOT / owner, root / owner)
            command = [sys.executable, '-O', str(generator), '--root', str(root)]
            subprocess.run(command, check=True)
            subprocess.run([*command, '--check'], check=True)

            owner = next(owner for owner, _ in layouts.OWNERS if owner.name == 'point_search_layout.h')
            header = (root / owner).with_suffix('.luslh')
            authored = header.read_text(encoding='utf-8')
            edited, count = re.subn(r'(?m)^(#define LUDUS_POINT_SEARCH_GROUP_SIZE )\d+$', r'\g<1>1', authored)
            self.assertEqual(count, 1)
            self.assertNotEqual(edited, authored)
            header.write_text(edited, encoding='utf-8')
            result = subprocess.run([*command, '--check'], capture_output=True, text=True, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Stale LUSL layout headers', result.stderr)
            self.assertIn(str(header), result.stderr)
            self.assertEqual(header.read_text(encoding='utf-8'), edited)


class PublishedParameterNamesTests(unittest.TestCase):
    def publish(self, body):
        return generate_shared_shaders.publish_parameter_names(body, 'LudusMath')

    def test_slang_regains_the_direction_prefix(self):
        self.assertEqual(
            self.publish('void Split(uint value, out uint low, inout Pair<uint> pair)\n'
                         '{\n    { low = value; }\n    pair.low = low;\n}\nuint low;\n'),
            'void Split(uint value, out uint outLow, inout Pair<uint> inoutPair)\n'
            '{\n    { outLow = value; }\n    inoutPair.low = outLow;\n}\nuint low;\n')

    def test_generic_functions_and_prototypes_are_renamed(self):
        self.assertEqual(self.publish('bool Read<T : IReader>(T reader, out float value);\n'),
                         'bool Read<T : IReader>(T reader, out float outValue);\n')

    def test_inputs_published_names_and_private_helpers_are_unchanged(self):
        for body in ('uint Twice(uint value) { return value * 2; }\n',
                     'void Load(out uint outValue) { outValue = 1; }\n',
                     'void LudusMathWrap0(inout int target) { target += 1; }\n'):
            self.assertEqual(self.publish(body), body)

    def test_an_input_with_the_unprefixed_name_keeps_the_published_output(self):
        self.assertIn('Polygon polygon, out Prepared outPolygon) { outPolygon.Count = polygon.Count; }', self.publish(
            'bool TryPrepareProjectedSolidAnglePolygon(Polygon polygon, out Prepared preparedPolygon) '
            '{ preparedPolygon.Count = polygon.Count; }'))

    def test_a_captured_name_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'Split: outLow is already used beside parameter low'):
            self.publish('void Split(out uint low) { uint outLow = 1; low = outLow; }')


if __name__ == '__main__':
    unittest.main()
