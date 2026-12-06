"""Target code export and its `#line` source map (code editor M7)."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from ludus_tools import render_graph as graph, render_graph_build as build
from ludus_tools.errors import ToolingError
from ludus_tools.shader_target import TARGET_DIRECTORY_PREFIX, export_target, map_line_directives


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

    def test_text_without_directives_has_no_map(self):
        files, lines = map_line_directives('a\nb\n', self.root, self.editable)
        self.assertEqual([], files)
        self.assertEqual([None, None, None], lines)


class TargetExportTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.graph = graph.new_workspace(self.root / 'source')
        self.manifest = build.new_build_sources(self.graph, profiles=('metal',))
        self.source = 'main_shaders/color.slang'
        self.output = self.root / 'target'

    def test_binary_and_unmapped_targets_and_lusl_sources_are_refused_before_compiling(self):
        for target in ('wgsl', 'spirv', 'glsl'):
            with self.assertRaises(ToolingError) as raised:
                export_target(self.manifest, self.output, self.source, helper=self.root, compiler='slangc',
                              target=target)
            self.assertIn('Metal', raised.exception.message)
        with self.assertRaises(ToolingError) as raised:
            export_target(self.manifest, self.output, 'main_shaders/color.lusl', helper=self.root, compiler='slangc')
        self.assertIn('LUSL', raised.exception.message)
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

if __name__ == '__main__':
    unittest.main()
