"""Target code export and its source line maps (code editor M7): Metal `#line` directives, WGSL
directive copies and SPIR-V `OpLine` assembly."""
from contextlib import redirect_stdout
import hashlib
from io import StringIO
import json
import os
from pathlib import Path
import shutil
import stat
import struct
import sys
import tempfile
import unittest

from ludus_tools import render_graph as graph, render_graph_build as build
from ludus_tools.cli import main
from ludus_tools.errors import ToolingError
from ludus_tools.shader_target import (TARGET_DIRECTORY_PREFIX, align_visible_lines, export_target,
                                       map_line_directives, map_spirv_lines)

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'cmake/shaders'))
from compile_graph_stage import count_spirv_instructions, spirv_instructions, write_line_map  # noqa: E402

SPIRV_MAGIC = 0x07230203
SPIRV_HEADER = (SPIRV_MAGIC, 0x00010300, 0, 8, 0)
OP_CAPABILITY, OP_STRING, OP_LINE, OP_RETURN = 17, 7, 8, 253


def spirv_module(*instructions):
    """A little-endian SPIR-V module: the header, then (opcode, operand words) instructions."""
    words = list(SPIRV_HEADER)
    for opcode, *operands in instructions:
        words += [(len(operands) + 1) << 16 | opcode, *operands]
    return struct.pack('<%dI' % len(words), *words)


class LineDirectiveMapTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name) / 'source'
        self.editable = {'main_shaders/color.slang': 4, 'main_shaders/common.slang': 2}

    def test_directives_name_absolute_and_relative_files_and_numbered_lines_continue(self):
        text = '\n'.join([
            '#include <metal_stdlib>',
            f'#line 1 "{self.root / "wrapper.slang"}"',
            'struct Wrapper {};',
            f'#line 3 "{self.root / "main_shaders/color.slang"}"',
            'float4 a;',
            'float4 b;',
            '#line 1 "main_shaders/common.slang"',
            'float c;',
            '#line 4',
            'float d;',
        ])
        files, lines = map_line_directives(text, self.root, self.editable)
        self.assertEqual([{'file': '', 'label': 'generated wrapper'},
                          {'file': 'main_shaders/color.slang', 'label': 'main_shaders/color.slang'},
                          {'file': 'main_shaders/common.slang', 'label': 'main_shaders/common.slang'}], files)
        self.assertEqual([None, None, [0, 1], None, [1, 3], [1, 4], None, [2, 1], None, None], lines)
        self.assertEqual(len(text.split('\n')), len(lines))

    def test_lines_past_the_end_of_a_source_and_files_outside_the_package_are_not_editable(self):
        text = '\n'.join([
            f'#line 4 "{self.root / "main_shaders/color.slang"}"',
            'last;',
            'past the end;',
            '#line 7 "/sdk/shaders/scene_interface.slang"',
            'sdk;',
            '#line 2 "C:\\\\sdk\\\\escaped.slang"\r',
            'escaped;',
        ])
        files, lines = map_line_directives(text, self.root, self.editable)
        self.assertEqual([[0, 4], None], lines[1:3])
        self.assertEqual({'file': '', 'label': 'scene_interface.slang'}, files[1])
        self.assertEqual([1, 7], lines[4])
        self.assertEqual('', files[2]['file'])
        self.assertEqual([2, 2], lines[6])

    def test_blank_metal_lines_advance_the_source_line_without_linking(self):
        text = '#line 2 "main_shaders/color.lusl"\nfirst;\n \nlast;'
        _, lines = map_line_directives(text, self.root, {'main_shaders/color.lusl': 4}, skip_blank_lines=True)
        self.assertEqual([None, [0, 2], None, [0, 4]], lines)

    def test_text_without_directives_has_no_map(self):
        files, lines = map_line_directives('a\nb\n', self.root, self.editable)
        self.assertEqual([], files)
        self.assertEqual([None, None, None], lines)

    def test_without_directives_the_map_describes_the_text_with_directives_removed(self):
        text = '\n'.join([f'#line 2 "{self.root / "main_shaders/color.slang"}"', 'a;', '', '#line 4', 'b;'])
        files, lines = map_line_directives(text, self.root, self.editable, keep_directives=False)
        self.assertEqual(['main_shaders/color.slang'], [item['file'] for item in files])
        self.assertEqual([[0, 2], [0, 3], [0, 4]], lines)


class VisibleLineAlignmentTests(unittest.TestCase):
    def test_blank_lines_differ_and_code_lines_keep_their_entries(self):
        mapped = '\nfn a()\n\n{\n}'
        lines = align_visible_lines('fn a()\n{\n\n}\n', mapped, [None, [0, 1], None, [0, 2], [0, 3]])
        self.assertEqual([[0, 1], [0, 2], None, [0, 3], None], lines)

    def test_a_different_number_of_code_lines_is_refused(self):
        for text in ('fn a()\n{', 'fn a()\n{\n}\nextra'):
            with self.assertRaises(ToolingError):
                align_visible_lines(text, 'fn a()\n{\n}', [[0, 1], [0, 2], [0, 3]])


class SpirvLineMapTests(unittest.TestCase):
    def setUp(self):
        self.root = Path('/work/source')
        self.editable = {'main_shaders/color.slang': 10, 'main_shaders/shared.slang': 4}

    def test_opline_scopes_end_at_the_next_line_no_line_or_block_terminator(self):
        text = '\n'.join([
            '; SPIR-V',
            'OpCapability Shader',
            '%1 = OpString "/work/source/main_shaders/shared.slang"',
            '%7 = OpString "/work/source/main_shaders/color.slang"',
            '%9 = OpString "/sdk/shaders/scene_interface.slang"',
            '%Main = OpFunction %void None %5',
            '%6 = OpLabel',
            'OpLine %7 7 5',
            '%13 = OpLoad %v3uint %id    ; a comment',
            'OpLine %1 3 5',
            '%50 = OpFMul %float %18 %float_2',
            'OpBranch %8',
            '%8 = OpLabel',
            'OpLine %9 12 1',
            '%51 = OpFAdd %float %50 %float_1',
            'OpNoLine',
            '%52 = OpFAdd %float %51 %float_1',
            'OpLine %7 9 5',
            'OpReturn',
            'OpFunctionEnd',
            'OpLine %404 1 1',
            '%53 = OpUndef %float',
        ])
        files, lines = map_spirv_lines(text, self.root, self.editable)
        self.assertEqual([{'file': 'main_shaders/color.slang', 'label': 'main_shaders/color.slang'},
                          {'file': 'main_shaders/shared.slang', 'label': 'main_shaders/shared.slang'},
                          {'file': '', 'label': 'scene_interface.slang'}], files)
        self.assertEqual(len(text.split('\n')), len(lines))
        # Strings, OpLine/OpNoLine and lines before the first OpLine map nowhere.
        self.assertEqual([None] * 8, lines[:8])
        self.assertEqual([0, 7], lines[8])
        self.assertEqual([[1, 3], [1, 3]], lines[10:12])
        # The terminator ended the scope: the next label has no line.
        self.assertIsNone(lines[12])
        self.assertEqual([2, 12], lines[14])
        self.assertEqual([None, None], lines[15:17])
        self.assertEqual([0, 9], lines[18])
        self.assertIsNone(lines[19])
        # An OpLine naming no OpString maps nothing.
        self.assertIsNone(lines[21])

    def test_lines_past_the_end_of_an_editable_source_map_nowhere(self):
        text = '%7 = OpString "/work/source/main_shaders/shared.slang"\nOpLine %7 5 1\n%2 = OpUndef %float'
        files, lines = map_spirv_lines(text, self.root, self.editable)
        self.assertEqual([None, None, None], lines)


class StageLineMapTests(unittest.TestCase):
    """compile_graph_stage.write_line_map checks line information against the artifact."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.output = Path(self.temporary.name)
        self.interface = {'inputs': [], 'entries': []}

    def compile_variants(self, texts):
        calls = []

        def compile_variant(target, path, extra, debug):
            calls.append((target, path.name, extra, debug))
            path.write_text(texts[len(calls) - 1])
        return compile_variant, calls

    def test_spirv_instructions_ignore_line_information_comments_and_numbered_ids(self):
        plain = 'OpCapability Shader\n%4 = OpLabel ; id %4\nOpName %Main "a;b"\n%9 = OpFAdd %float %7 %8'
        lined = ('OpCapability Shader\n%1 = OpString "x.slang"\nOpSource Slang 1\n%6 = OpLabel\nOpLine %1 2 1\n'
                 'OpName   %Main "a;b"   ; comment\n%12 = OpFAdd %float %10 %11\nOpNoLine')
        self.assertEqual(spirv_instructions(plain), spirv_instructions(lined))
        self.assertEqual(['OpCapability Shader', '% = OpLabel', 'OpName %Main "a;b"', '% = OpFAdd %float % %'],
                         spirv_instructions(plain))
        self.assertNotEqual(spirv_instructions(plain), spirv_instructions(plain.replace('OpFAdd', 'OpFSub')))

    def test_binary_instruction_counts_skip_line_information(self):
        module = spirv_module((OP_CAPABILITY, 1), (OP_STRING, 0x78, 0), (OP_LINE, 1, 2, 1), (OP_RETURN,))
        self.assertEqual(2, count_spirv_instructions(module))
        zero_length = struct.pack('<6I', *SPIRV_HEADER, 0)
        cut_instruction = spirv_module((OP_LINE, 1, 2, 1))[:-4]
        for broken in (module[:-2], module[:12], zero_length, cut_instruction):
            with self.assertRaises(RuntimeError):
                count_spirv_instructions(broken)

    def test_spirv_line_information_must_keep_the_artifacts_instructions(self):
        artifact = self.output / 'artifact.spv'
        artifact.write_bytes(spirv_module((OP_CAPABILITY, 1), (OP_RETURN,)))
        plain = 'OpCapability Shader\nOpReturn'
        lined = '%1 = OpString "a.slang"\nOpCapability Shader\nOpLine %1 1 1\nOpReturn'
        compile_variant, calls = self.compile_variants([plain, lined])
        path = write_line_map('spirv', compile_variant, artifact, self.output, self.interface, 'compute')
        self.assertEqual(self.output / 'artifact.lines.spvasm', path)
        self.assertEqual([('spirv-asm', 'line-map-plain.spvasm', [], None),
                          ('spirv-asm', 'artifact.lines.spvasm', [], '-g1')], calls)
        self.assertFalse((self.output / 'line-map-plain.spvasm').exists())
        for plain_text, lined_text in ((plain, lined.replace('OpReturn', 'OpKill')),
                                       (plain + '\nOpReturn', lined + '\nOpReturn')):
            compile_variant, _ = self.compile_variants([plain_text, lined_text])
            with self.assertRaises(RuntimeError):
                write_line_map('spirv', compile_variant, artifact, self.output, self.interface, 'compute')

    def test_wgsl_with_directives_must_match_the_artifact_apart_from_blank_lines(self):
        artifact = self.output / 'artifact.wgsl'
        artifact.write_text('fn a() -> f32\n{\n    return 1.0f;\n}\n')
        lined = '#line 1 "a.slang"\nfn a() -> f32\n{\n\n#line 3\n    return 1.0f;\n}\n'
        compile_variant, calls = self.compile_variants([lined])
        path = write_line_map('wgsl', compile_variant, artifact, self.output, self.interface, 'compute')
        self.assertEqual(self.output / 'artifact.lines.wgsl', path)
        self.assertEqual([('wgsl', 'artifact.lines.wgsl', ['-line-directive-mode', 'standard'], None)], calls)
        compile_variant, _ = self.compile_variants([lined.replace('1.0f', '2.0f')])
        with self.assertRaises(RuntimeError):
            write_line_map('wgsl', compile_variant, artifact, self.output, self.interface, 'compute')


class TargetExportTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.graph = graph.new_workspace(self.root / 'source')
        self.manifest = build.new_build_sources(self.graph, profiles=('metal',))
        self.source = 'main_shaders/color.slang'
        self.output = self.root / 'target'

    def test_unmapped_targets_are_refused_before_compiling(self):
        for target in ('glsl', 'dxil'):
            with self.assertRaises(ToolingError) as raised:
                export_target(self.manifest, self.output, self.source, helper=self.root, compiler='slangc',
                              target=target)
            self.assertIn('Metal, WGSL and SPIR-V', raised.exception.message)
        self.assertFalse(self.output.exists())


@unittest.skipUnless(os.environ.get('LUDUS_RG1_HELPER') and os.environ.get('LUDUS_RG1_SLANG'),
                     'set LUDUS_RG1_HELPER and LUDUS_RG1_SLANG for real target code export')
class TargetCompileAcceptance(unittest.TestCase):
    def test_shared_include_contexts_compile_distinct_metal_mapped_to_the_draft(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest = build.new_build_sources(graph.new_workspace(root / 'source'), profiles=('metal',))
            shaders = manifest.parent / 'main_shaders'
            source = 'main_shaders/shared.slang'
            # Both fragment programs include the helper; only Color calls it.
            (shaders / 'shared.slang').write_text('float3 Lift(float3 value)\n{\n    return value * 0.5;\n}\n')
            (shaders / 'color.slang').write_text(
                '#include "shared.slang"\nfloat4 PSMain(RasterVarying value)\n{\n'
                '    return float4(Lift(material.tint * material.gain), 1);\n}\n')
            depth = (shaders / 'depth.slang').read_text()
            (shaders / 'depth.slang').write_text('#include "shared.slang"\n' + depth)
            output = root / 'target'
            options = {'helper': os.environ['LUDUS_RG1_HELPER'], 'compiler': os.environ['LUDUS_RG1_SLANG']}
            color = export_target(manifest, output, source, context='Color', **options)
            depth_result = export_target(manifest, output, source, context='Depth', **options)
            self.assertEqual({'Color', 'Depth'}, {item['id'] for item in color['contexts']})
            self.assertEqual(('Color', 'Depth'), (color['context'], depth_result['context']))
            self.assertEqual(('metal', 'fragment'), (color['target'], color['stage']))
            self.assertNotEqual(color['text'], depth_result['text'])
            self.assertEqual(len(color['text'].split('\n')), len(color['lines']))

            def mapped(result):
                indices = {index for index, item in enumerate(result['files']) if item['file'] == source}
                return [entry[1] for entry in result['lines'] if entry is not None and entry[0] in indices]

            # Lift's body reaches Color's Metal; Depth compiles the include but emits none of it.
            self.assertTrue(mapped(color))
            self.assertTrue(all(1 <= line <= 4 for line in mapped(color)))
            self.assertEqual([], mapped(depth_result))
            # Each export removes its compile work directory.
            self.assertEqual([], [path for path in output.iterdir() if path.name.startswith(TARGET_DIRECTORY_PREFIX)])

def stage_checkout_helper(directory, validator=None):
    """The checkout's stage helper, as an SDK installs it, so the tests see this change's helper.

    With `validator`, its lock pins that file as the SPIR-V validator, so a stand-in that accepts
    every module replaces the Linux-only pinned spirv-val.
    """
    directory.mkdir()
    for path in (ROOT / 'cmake/shaders').glob('*.py'):
        shutil.copy(path, directory / path.name)
    for name in ('shader_toolchain.json', 'spirv_cross_toolchain.json'):
        shutil.copy(ROOT / 'config' / name, directory / name)
    if validator is not None:
        lock = json.loads((directory / 'shader_toolchain.json').read_text())
        lock['spirv_tools']['val_sha256'] = hashlib.sha256(validator.read_bytes()).hexdigest()
        (directory / 'shader_toolchain.json').write_text(json.dumps(lock))
    return directory


@unittest.skipUnless(os.environ.get('LUDUS_RG1_SLANG'), 'set LUDUS_RG1_SLANG for real WGSL and SPIR-V target code export')
class MappedTargetCompileAcceptance(unittest.TestCase):
    """WGSL and SPIR-V target code from the pinned Slang through this checkout's stage helper."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.validator = self.root / 'spirv-val'
        self.validator.write_text('#!/bin/sh\nexit 0\n')
        self.validator.chmod(self.validator.stat().st_mode | stat.S_IXUSR)
        self.helper = stage_checkout_helper(self.root / 'helper', self.validator)
        self.manifest = build.new_build_sources(graph.new_workspace(self.root / 'source'),
                                                profiles=('metal', 'wgsl', 'spirv'))
        self.source = 'main_shaders/color.slang'
        self.output = self.root / 'target'
        self.options = {'helper': str(self.helper), 'compiler': os.environ['LUDUS_RG1_SLANG']}

    def mapped(self, result):
        source_lines = (self.manifest.parent / self.source).read_text().split('\n')
        indices = {index for index, item in enumerate(result['files']) if item['file'] == self.source}
        self.assertEqual(len(result['text'].split('\n')), len(result['lines']))
        return [entry[1] for entry in result['lines'] if entry is not None and entry[0] in indices
                and 1 <= entry[1] <= len(source_lines)]

    def test_wgsl_shows_the_artifact_mapped_through_its_directive_copy(self):
        result = export_target(self.manifest, self.output, self.source, context='Color', target='wgsl', **self.options)
        self.assertEqual(('wgsl', 'fragment'), (result['target'], result['stage']))
        self.assertEqual(['metal', 'wgsl', 'spirv'], result['profiles'])
        self.assertNotIn('#line', result['text'])
        mapped = self.mapped(result)
        self.assertTrue(mapped)
        # The PSMain signature line maps to the source's signature line.
        text_lines = result['text'].split('\n')
        signature = next(index for index, line in enumerate(text_lines) if line.startswith('fn PSMain'))
        file_index, line = result['lines'][signature]
        self.assertEqual(self.source, result['files'][file_index]['file'])
        self.assertIn('PSMain', (self.manifest.parent / self.source).read_text().split('\n')[line - 1])
        self.assertEqual([], [path for path in self.output.iterdir() if path.name.startswith(TARGET_DIRECTORY_PREFIX)])

    def test_spirv_shows_assembly_whose_oplines_map_to_the_draft(self):
        result = export_target(self.manifest, self.output, self.source, context='Color', target='spirv',
                               validator=str(self.validator), **self.options)
        self.assertEqual('spirv', result['target'])
        self.assertIn('OpLine', result['text'])
        self.assertIn('OpEntryPoint Fragment', result['text'])
        self.assertTrue(self.mapped(result))
        # Only instructions map: OpLine itself never does.
        for line, entry in zip(result['text'].split('\n'), result['lines']):
            if line.strip().startswith(('OpLine', 'OpNoLine', ';')) or 'OpString' in line:
                self.assertIsNone(entry)

    def test_spirv_needs_the_validator_and_a_target_the_package_builds(self):
        with self.assertRaises(ToolingError) as raised:
            export_target(self.manifest, self.output, self.source, context='Color', target='spirv', **self.options)
        self.assertIn('validator', raised.exception.message)
        manifest = build.new_build_sources(graph.new_workspace(self.root / 'metal-only'), profiles=('metal',))
        with self.assertRaises(ToolingError) as raised:
            export_target(manifest, self.output, self.source, context='Color', target='wgsl', **self.options)
        self.assertIn('choose metal, or add wgsl', raised.exception.message)


@unittest.skipUnless(os.environ.get('LUDUS_RG1_SLANG') and os.environ.get('LUDUS_LUSLC'),
                     'set LUDUS_RG1_SLANG and LUDUS_LUSLC for real LUSL target code export')
class LuslTargetCompileAcceptance(unittest.TestCase):
    """LUSL programs compile their lowered module, whose line directives name the LUSL files."""

    COLOR = ('#include "graph_schemas.luslh"\n'
             '#include "tint.luslh"\n'
             '\n'
             'float32x4 PSMain(in RasterVarying value)\n'
             '{\n'
             '    float32x3 tint = Tint(material.tint * material.gain);\n'
             '    return float32x4(tint, 1.0);\n'
             '}\n')
    DEPTH = ('#include "graph_schemas.luslh"\n'
             '#include "tint.luslh"\n'
             'void DepthMain(in RasterVarying value)\n'
             '{\n'
             '    if (Tint(value.position.xyz).x < 0.0)\n'
             '    {\n'
             '        discard;\n'
             '    }\n'
             '}\n')
    TINT = ('float32x3 Tint(in float32x3 value)\n'
            '{\n'
            '    return value * 0.5;\n'
            '}\n')

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.validator = self.root / 'spirv-val'
        self.validator.write_text('#!/bin/sh\nexit 0\n')
        self.validator.chmod(self.validator.stat().st_mode | stat.S_IXUSR)
        self.helper = stage_checkout_helper(self.root / 'helper', self.validator)
        self.manifest = build.new_build_sources(graph.new_workspace(self.root / 'source'),
                                                profiles=('metal', 'wgsl', 'spirv'))
        shaders = self.manifest.parent / 'main_shaders'
        sources = {'color.slang': self.COLOR, 'depth.slang': self.DEPTH}
        (shaders / 'tint.luslh').write_text(self.TINT)
        value = json.loads(self.manifest.read_text())
        for program in value['programs']:
            name = Path(program['source']).name
            if name in sources:
                (shaders / name).unlink()
                path = Path(program['source']).with_suffix('.lusl')
                (self.manifest.parent / path).write_text(sources[name])
                program['source'] = path.as_posix()
        self.manifest.write_text(json.dumps(value, indent=2))
        self.output = self.root / 'target'
        self.options = {'helper': str(self.helper), 'compiler': os.environ['LUDUS_RG1_SLANG']}

    def mapped(self, result, source):
        indices = {index for index, item in enumerate(result['files']) if item['file'] == source}
        self.assertEqual(len(result['text'].split('\n')), len(result['lines']))
        return {entry[1] for entry in result['lines'] if entry is not None and entry[0] in indices}

    def test_each_target_maps_to_the_lusl_source(self):
        for target, extra in (('metal', {}), ('wgsl', {}), ('spirv', {'validator': str(self.validator)})):
            with self.subTest(target=target):
                result = export_target(self.manifest, self.output, 'main_shaders/color.lusl', context='Color',
                                       target=target, **extra, **self.options)
                self.assertEqual((target, 'fragment'), (result['target'], result['stage']))
                self.assertEqual(['Color'], [item['id'] for item in result['contexts']])
                self.assertEqual(['Color'], result['contexts'][0]['programs'])
                # PSMain's body reaches every target; the lowered module never appears as a source.
                self.assertTrue(self.mapped(result, 'main_shaders/color.lusl') & {6, 7})
                self.assertTrue(self.mapped(result, 'main_shaders/color.lusl') <= set(range(1, 9)))
                self.assertNotIn('main_shaders/color.lusl.slang', [item['file'] for item in result['files']])
                self.assertEqual([], [path for path in self.output.iterdir()
                                      if path.name.startswith(TARGET_DIRECTORY_PREFIX)])

    def test_shared_lusl_header_maps_its_statement_in_both_metal_contexts(self):
        source = 'main_shaders/tint.luslh'
        color = export_target(self.manifest, self.output, source, **self.options)
        output = StringIO()
        with redirect_stdout(output):
            status = main(['--json', 'render-graph', 'shader-target', str(self.manifest), str(self.output),
                           '--source', source, '--context', 'Depth', '--helper', str(self.helper),
                           '--compiler', self.options['compiler']])
        self.assertEqual(0, status, output.getvalue())
        depth = json.loads(output.getvalue())
        self.assertEqual(('Color', 'Depth'), (color['context'], depth['context']))
        self.assertIn('return float4(', color['text'])
        self.assertIn('discard_fragment()', depth['text'])
        for result in (color, depth):
            self.assertEqual(['Color', 'Depth'], [item['id'] for item in result['contexts']])
            self.assertIn(3, self.mapped(result, source))
            mapped_statements = [text for text, entry in zip(result['text'].split('\n'), result['lines'])
                                 if entry is not None and entry[1] == 3 and result['files'][entry[0]]['file'] == source]
            self.assertTrue(any('return value_' in text for text in mapped_statements))
            self.assertIn('generated wrapper', [item['label'] for item in result['files'] if item['file'] == ''])

    def test_metal_shows_the_normal_artifact_and_debug_preserves_more_statement_lines(self):
        source = 'main_shaders/color.lusl'
        normal = export_target(self.manifest, self.output, source, **self.options)
        snapshot, _, schemas, programs, _, _, closures, *_ = build.prepare_sources(
            self.manifest, self.helper, compiler=self.options['compiler'])
        tools = {'tool/slangc': Path(self.options['compiler']).resolve()}
        for should_debug in (False, True):
            with self.subTest(should_debug=should_debug):
                work = self.root / ('debug' if should_debug else 'normal')
                program = {**programs['Color'], 'shader_debug': should_debug}
                artifact, result = build.compile_program(program, schemas, closures['Color'], snapshot, work,
                                                         self.helper, tools, 'metal', None)
                text = (artifact / result['artifact']).read_text()
                if not should_debug:
                    self.assertEqual(text, normal['text'])
                    self.assertIn('shader debug off', normal['line_mapping_note'])
                    self.assertNotIn(6, self.mapped(normal, source))
                    self.assertIn(7, self.mapped(normal, source))
                    continue
                self.assertNotEqual(text, normal['text'])
                files, lines = map_line_directives(text, work / 'source', {source: len(self.COLOR.splitlines())},
                                                  skip_blank_lines=True)
                self.assertTrue({6, 7} <= self.mapped({'files': files, 'lines': lines, 'text': text}, source))

    def test_lowered_module_cannot_be_selected_as_package_source(self):
        with self.assertRaises(ToolingError) as raised:
            export_target(self.manifest, self.output, 'main_shaders/color.lusl.slang', **self.options)
        self.assertIn('authored package shader source', raised.exception.message)


if __name__ == '__main__':
    unittest.main()
