"""Exercise the authored Antialias node through graph validation, numeric lowering and the runtime package."""
import json
from pathlib import Path
import struct
import tempfile
import unittest

from ludus_tools import render_graph as graph, render_graph_execution as execution
from ludus_tools.errors import ToolingError

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_GRAPH = ROOT / 'modules/graphics/renderer/render_graphs/default/main.lurender.json'


class AntialiasingTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = graph.new_workspace(Path(self.directory.name) / 'raster', output='offscreen',
                                        renderer_static=True, profiles=('metal',))
        self.document = json.loads(self.path.read_text())
        self.configuration = self.document['configurations'][0]

    def compile(self):
        self.path.write_bytes(graph.canonical_asset(self.document))
        return graph.compile_graph(self.path)

    def node(self, identity):
        return next(node for node in self.configuration['nodes'] if node['id'] == identity)

    def raster(self, plan):
        return next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')

    def package(self, plan, **recipe):
        raster = self.raster(plan)
        state = {'color': 'RGBA8Unorm', 'depth': 'Depth32Float', **raster['pipeline']['state']}
        return {'plans': [plan], 'recipes': [{'technique': raster['technique'], 'state': state, **recipe}]}

    def lowered(self, plan):
        package = self.package(plan, clustered_forward=True, clustered_deferred=True)
        return execution.lower_plan(package, plan['configuration'])[2]

    def runtime(self, plan, **contents):
        return execution.encode_runtime_package({
            'plan': plan, 'generation': 'a' * 64, 'interface_identity': 'b' * 64, 'resources': [],
            'camera_targets': [], 'passes': self.lowered(plan), 'bindings': [], 'blocks': [], 'fields': [],
            'artifacts': {}, 'uniform_values': 0, 'storage_buffers': [], 'point_shadow_face_refinement': True,
            **contents})

    def test_shipped_default_graph_filters_the_tone_mapped_image_with_fast(self):
        for configuration in ('Default', 'ZPrepass'):
            with self.subTest(configuration=configuration):
                plan = graph.compile_graph(DEFAULT_GRAPH, configuration=configuration)
                raster = next(operation for operation in plan['passes']
                              if operation['kind'] == 'Raster' and operation['configuration'] == 'ColorAndDepth')
                self.assertEqual({'id': 'Main/antialias', 'mode': 'Fast'}, raster['antialiasing'])
                self.assertEqual('Main/tonemap', raster['tone_mapping']['id'])
                antialias = next(operation for operation in plan['passes'] if operation['kind'] == 'Antialias')
                self.assertEqual(['Main/tonemap'], antialias['dependencies'])
                self.assertEqual(plan['roots'][0]['version'], antialias['attachments']['color']['output_version'])
                self.assertIn('FXAA; mode: Fast', graph.dump_plan(plan))

    def test_each_mode_lowers_to_one_pass_record_and_package_word(self):
        for code, mode in enumerate(graph.ANTIALIASING_MODES):
            with self.subTest(mode=mode):
                self.node('antialias')['mode'] = mode
                plan = self.compile()
                lowered = self.lowered(plan)
                self.assertEqual(1, len(lowered))  # The filter is fused; it adds no graph operation.
                self.assertEqual(mode, lowered[0].get('Antialiasing', 'Off'))
                runtime = self.runtime(plan)
                # Off leaves the package as older runtimes read it.
                self.assertEqual(execution.SPATIAL_ANTIALIASING_PACKAGE_VERSION if code else
                                 execution.POINT_SHADOW_FACE_PACKAGE_VERSION, struct.unpack_from('<I', runtime, 4)[0])
                self.assertEqual(code, struct.unpack_from('<I', runtime, len(runtime) - 4)[0])

    def test_a_generation_before_per_face_point_shadows_is_rejected(self):
        with self.assertRaisesRegex(ToolingError, 'build the graph again'):
            self.runtime(self.compile(), point_shadow_face_refinement=False)

    def test_disabled_node_lowers_like_a_graph_without_it(self):
        self.node('antialias')['enabled'] = False
        plan = self.compile()
        self.assertFalse(any(operation['kind'] == 'Antialias' for operation in plan['passes']))
        self.assertNotIn('Antialiasing', self.lowered(plan)[0])

    def test_filter_may_follow_a_disabled_tone_map(self):
        self.node('tonemap')['enabled'] = False
        self.assertEqual('Fast', self.lowered(self.compile())[0]['Antialiasing'])

    def test_filter_follows_the_selected_switch_input(self):
        expected = self.compile()['passes']
        source = next(edge for edge in self.configuration['edges'] if edge['to'] == 'antialias.color')
        self.configuration['nodes'].append({'id': 'choice', 'kind': 'Switch', 'input_count': 2, 'selected': 1})
        self.configuration['edges'].append({'from': source['from'], 'to': 'choice.input1'})
        source['from'] = 'choice.color'
        self.assertEqual(expected, self.compile()['passes'])

    def test_only_the_clustered_deferred_profile_filters(self):
        self.node('tonemap')['enabled'] = False
        plan = self.compile()
        with self.assertRaisesRegex(ToolingError, 'Antialias requires the ClusteredDeferred scene profile'):
            execution.lower_plan(self.package(plan, clustered_forward=True), plan['configuration'])

    def test_mode_is_a_closed_required_choice(self):
        self.node('antialias')['mode'] = 'Temporal'
        with self.assertRaises(ToolingError):
            self.compile()
        del self.node('antialias')['mode']
        with self.assertRaises(ToolingError):
            self.compile()

    def append_after_antialias(self, node):
        self.configuration['nodes'].append(node)
        next(edge for edge in self.configuration['edges']
             if edge['to'] == 'output.texture')['from'] = node['id'] + '.color'
        self.configuration['edges'].append({'from': 'antialias.color', 'to': node['id'] + '.color'})

    def test_a_second_filter_is_rejected(self):
        self.append_after_antialias({'id': 'again', 'kind': 'Antialias', 'mode': 'Fast'})
        with self.assertRaisesRegex(ToolingError, 'already filtered by Main/antialias'):
            self.compile()

    def test_tone_mapping_after_the_filter_is_rejected(self):
        self.node('tonemap')['enabled'] = False
        self.append_after_antialias({'id': 'display', 'kind': 'ToneMap', 'exposure': 1})
        with self.assertRaisesRegex(ToolingError, 'already antialiased by Main/antialias'):
            self.compile()

    def test_ray_images_pass_through_unfiltered(self):
        self.document = json.loads((ROOT / 'tests/sdk_consumer/rg2/raytracing/main.lurender.json').read_text())
        self.path = Path(self.directory.name) / 'main.lurender.json'
        self.configuration = self.document['configurations'][0]
        expected = self.compile()
        self.configuration['nodes'].append({'id': 'antialias', 'kind': 'Antialias', 'mode': 'Fast'})
        sink = next(edge for edge in self.configuration['edges'] if edge['to'] == 'output.texture')
        self.configuration['edges'].append({'from': sink['from'], 'to': 'antialias.color'})
        sink['from'] = 'antialias.color'
        self.assertEqual(expected['passes'], self.compile()['passes'])


if __name__ == '__main__':
    unittest.main()
