"""Wave-tracing source/SDK templates and signed spatial shader settings."""
import json
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph
from ludus_tools import render_graph_build as build
from ludus_tools import render_graph_ray as ray
from ludus_tools import render_graph_settings as settings
from ludus_tools import render_graph_templates as templates
from ludus_tools.cli import build_parser
from ludus_tools.errors import ToolingError


class WaveTracingTemplateTests(unittest.TestCase):
    def test_template_exports_wave_geometric_and_transmission_using_compute(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = graph.new_workspace(Path(temporary) / 'Wave', output='offscreen', renderer_static=True,
                                       profiles=('metal',), template='wave-tracing')
            plan = graph.compile_graph(root)
            passes = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
            self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in passes],
                             ['primary', 'shadeWave', 'shadeGeometric', 'measureTransmission'])
            self.assertFalse(ray.requires_native_queries(plan))
            self.assertTrue(all(operation['pipeline']['invocation']['traversal'] == 'ComputeBvh' for operation in passes))
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            build.validate_manifest(manifest)
            # The optical profile's light subpaths and their connections need 24 surface and 16 visibility queries.
            # Each pass gets its own kernel, so the shade program alone stays under the 2 MiB artifact limit (#2626).
            self.assertEqual(next(t for t in manifest['techniques'] if t['id'] == ray.TECHNIQUE)['scene_interface'],
                             {'version': 1, 'surface_queries': 24, 'visibility_queries': 16,
                              'kernel_linking': 'PerProgram'})
            self.assertNotIn('tone_mapping', passes[-1])
            # The shade program connects through the wave operators along a connection chain (#2534).
            shade = root.parent.joinpath('main_shaders/shade.lusl').read_text()
            self.assertIn('EvaluateWaveChainConnection', shade)
            self.assertIn('EvaluateWaveEdgeBoundaryChain', shade)

    def test_comparison_configurations_select_one_transport_on_the_same_graph(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = graph.new_workspace(Path(temporary) / 'Wave', output='offscreen', renderer_static=True,
                                       profiles=('metal',), template='wave-ray-tracing')
            document = json.loads(root.read_text())
            self.assertEqual(document['default'], 'GeometricRgb')
            self.assertEqual(document['light_transport'],
                             {'rgb': 'GeometricRgb', 'wave': 'SingleWavelengthWave'})
            self.assertEqual([configuration['id'] for configuration in document['configurations']],
                             ['GeometricRgb', 'SingleWavelengthWave'])
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            programs = {program['id']: program for program in manifest['programs']}
            for configuration, shader in (
                ('GeometricRgb', 'ShadeGeometricRgb'),
                ('SingleWavelengthWave', 'ShadeSingleWavelengthWave'),
            ):
                with self.subTest(configuration=configuration):
                    plan = graph.compile_graph(root, configuration=configuration)
                    passes = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                    self.assertEqual([operation['pipeline']['shaders'][0]['program'] for operation in passes],
                                     ['Primary', shader])
                    self.assertEqual(programs[shader]['function'], shader)
                    self.assertFalse(ray.requires_native_queries(plan))
                    self.assertEqual(len([operation for operation in plan['passes']
                                          if 'tone_mapping' in operation]), 1)

    def test_transport_declaration_accepts_authored_configuration_ids_and_rejects_invalid_pairs(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = graph.new_workspace(Path(temporary) / 'Wave', output='offscreen', renderer_static=True,
                                       profiles=('metal',), template='wave-ray-tracing')
            asset = json.loads(root.read_text())
            authored_modes = {'rgb': 'StudioLighting', 'wave': 'DiffractedLighting'}
            for mode, identity in authored_modes.items():
                previous = asset['light_transport'][mode]
                next(item for item in asset['configurations'] if item['id'] == previous)['id'] = identity
            asset['default'] = authored_modes['rgb']
            asset['light_transport'] = authored_modes
            root.write_bytes(graph.canonical_asset(asset))
            for identity in authored_modes.values():
                self.assertEqual(graph.compile_graph(root, configuration=identity)['configuration'], identity)
            for invalid in ({'rgb': 'StudioLighting'}, {'rgb': 'StudioLighting', 'wave': 'StudioLighting'},
                            {'rgb': 'StudioLighting', 'wave': 'Missing'}):
                with self.subTest(invalid=invalid), self.assertRaises(ToolingError):
                    graph.canonical_asset({**asset, 'light_transport': invalid})
            del asset['light_transport']
            root.write_bytes(graph.canonical_asset(asset))
            self.assertEqual(graph.compile_graph(root)['configuration'], 'StudioLighting')

    def test_editor_catalog_snippet_names_the_actual_library_configuration(self):
        root = Path(__file__).resolve().parents[2]
        entries = json.loads((root / 'apps/editor/resources/render_graph_templates.json').read_text())['templates']
        wave = [entry for entry in entries if entry['identity'] == 'wave-tracing']
        self.assertEqual({entry['kind'] for entry in wave}, {'graph', 'snippet'})
        snippet = next(entry for entry in wave if entry['kind'] == 'snippet')
        library = json.loads((root / 'modules/graphics/renderer/render_graphs/wave_tracing/library.lurender.json').read_text())
        self.assertIn(snippet['defaultConfiguration'], [configuration['id'] for configuration in library['configurations']])
        self.assertEqual(snippet['requirements'], ['compute-ray-tracing'])
        comparison = next(entry for entry in entries if entry['identity'] == 'wave-ray-tracing')
        self.assertEqual(comparison['kind'], 'graph')
        self.assertEqual(comparison['requirements'], ['compute-ray-tracing'])

    def test_relocated_sdk_has_complete_editable_shader_closure(self):
        with tempfile.TemporaryDirectory() as temporary:
            installed = Path(temporary) / 'sdk'
            module = installed / 'ludus_tools/render_graph_templates.py'
            module.parent.mkdir(parents=True)
            source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/wave_tracing'
            shutil.copytree(source, installed / 'templates/wave_tracing')
            with patch.object(templates, '__file__', str(module)):
                files = templates.template_files('wave-tracing', ('spirv',), graph)
                comparison = templates.template_files('wave-ray-tracing', ('spirv',), graph)
            self.assertEqual(json.loads(comparison['main.lurender.json'])['default'], 'GeometricRgb')
            self.assertEqual(comparison['main_shaders/shade.lusl'], files['main_shaders/shade.lusl'])
            self.assertIn('main_shaders/shade.lusl', files)
            self.assertNotIn('main_shaders/wave.slang', files)
            self.assertNotIn('main_shaders/wave.luslh', files)
            build.validate_manifest(json.loads(files['main.lushader.json']))
            arguments = build_parser().parse_args(['render-graph', 'new', 'Wave', '--template', 'wave-tracing',
                                                   '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
            self.assertEqual(arguments.template, 'wave-tracing')
            with self.assertRaises(ToolingError):
                templates.template_files('wave-tracing', ('wgsl',), graph)

    def test_spatial_float_settings_allow_negative_coordinates_but_uints_do_not(self):
        signed = dict(id='POSITION_WORLD', label='Position (m)', type='Float32', minimum=-10, value=-2, maximum=10)
        settings.validate([signed], build)
        self.assertIn('-2.0f', settings.shader_source([signed]))
        for change in ({'type': 'UInt32'}, {'value': float('nan')}, {'minimum': -settings.MAX_NUMERIC_VALUE - 1}):
            with self.subTest(change=change), self.assertRaises(ToolingError):
                settings.validate([{**signed, **change}], build)


if __name__ == '__main__':
    unittest.main()
