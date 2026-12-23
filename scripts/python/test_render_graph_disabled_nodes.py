"""Exercise disabled nodes through production graph validation/lowering."""
import json
from pathlib import Path
import tempfile
import unittest

from ludus_tools import render_graph as graph, render_graph_execution as execution
from ludus_tools.errors import ToolingError

ROOT = Path(__file__).resolve().parents[2]


class DisabledNodeTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / 'main.lurender.json'
        self.document = json.loads((ROOT / 'tests/sdk_consumer/rg2/raytracing/main.lurender.json').read_text())
        self.configuration = self.document['configurations'][0]

    def compile(self):
        self.path.write_bytes(graph.canonical_asset(self.document))
        return graph.compile_graph(self.path)

    def insert_before_output(self, node):
        self.configuration['nodes'].append(node)
        sink = next(edge for edge in self.configuration['edges'] if edge['to'] == 'output.texture')
        source = sink['from']
        sink['from'] = node['id'] + '.color'
        self.configuration['edges'].append({'from': source, 'to': node['id'] + '.color'})

    def lowered(self, plan):
        operation = execution.lower_plan({'plans': [plan]}, 'Default')[2][0]
        return operation['AccumulationSamples'], operation['ToneMappingExposure']

    def test_disabled_chain_lowers_like_the_unconnected_graph(self):
        raw = self.compile()
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 8, 'enabled': False})
        self.insert_before_output({'id': 'display', 'kind': 'ToneMap', 'exposure': 2, 'enabled': False})
        plan = self.compile()
        self.assertEqual(raw['passes'], plan['passes'])
        self.assertEqual(raw['roots'], plan['roots'])
        self.assertEqual((0, 0), self.lowered(plan))
        self.assertNotIn('Accumulate', graph.dump_plan(plan))

    def test_disabling_one_node_keeps_the_other(self):
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 8, 'enabled': False})
        self.insert_before_output({'id': 'display', 'kind': 'ToneMap', 'exposure': 2})
        plan = self.compile()
        display = next(operation for operation in plan['passes'] if operation['kind'] == 'ToneMap')
        ray = next(operation for operation in plan['passes'] if operation['kind'] == 'RayTracing')
        self.assertEqual([ray['id']], display['dependencies'])
        self.assertEqual((0, 2), self.lowered(plan))

    def test_disabled_denoise_leaves_accumulation_and_mapping_connected(self):
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 8})
        self.insert_before_output({'id': 'denoise', 'kind': 'Denoise', 'quality': 'High', 'enabled': False})
        self.insert_before_output({'id': 'display', 'kind': 'ToneMap', 'exposure': 2})
        plan = self.compile()
        self.assertEqual(['RayTracing', 'Accumulate', 'ToneMap', 'Export'],
                         [operation['kind'] for operation in plan['passes']])
        ray, average, display = (next(operation for operation in plan['passes'] if operation['kind'] == kind)
                                 for kind in ('RayTracing', 'Accumulate', 'ToneMap'))
        self.assertNotIn('denoising', ray)
        self.assertEqual([average['id']], display['dependencies'])
        self.assertEqual((8, 2), self.lowered(plan))

    def test_enabled_true_and_absent_field_are_equivalent(self):
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 8})
        absent = self.compile()
        self.configuration['nodes'][-1]['enabled'] = True
        self.assertEqual(absent['passes'], self.compile()['passes'])
        self.assertEqual((8, 0), self.lowered(absent))

    def test_source_keeps_the_disabled_node_and_its_settings(self):
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 8, 'enabled': False})
        saved = json.loads(graph.canonical_asset(self.document))
        self.assertIn({'id': 'average', 'kind': 'Accumulate', 'samples': 8, 'enabled': False},
                      saved['configurations'][0]['nodes'])
        self.assertIn({'from': 'average.color', 'to': 'output.texture'}, saved['configurations'][0]['edges'])

    def test_consumed_output_needs_a_connected_input(self):
        self.insert_before_output({'id': 'display', 'kind': 'ToneMap', 'exposure': 1, 'enabled': False})
        self.configuration['edges'] = [edge for edge in self.configuration['edges'] if edge['to'] != 'display.color']
        with self.assertRaisesRegex(ToolingError, "Disabled node 'display' would pass its color input") as raised:
            self.compile()
        self.assertEqual('RenderGraphUnboundInput', raised.exception.code)

    def test_unused_disabled_draft_is_accepted(self):
        self.configuration['nodes'].append({'id': 'draft', 'kind': 'ToneMap', 'exposure': 1, 'enabled': False})
        self.assertFalse(any(operation['kind'] == 'ToneMap' for operation in self.compile()['passes']))

    def test_disabled_settings_are_still_validated(self):
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 0, 'enabled': False})
        with self.assertRaisesRegex(ToolingError, 'integer must be'):
            self.compile()

    def test_switch_requires_a_boolean_even_on_specialized_node_schemas(self):
        for node in [*self.configuration['nodes'], {'kind': 'RenderSize'}, {'kind': 'Upscale'},
                     {'kind': 'StructuredBuffer'}, {'kind': 'Subgraph'}, {'kind': 'Present'}]:
            with self.subTest(kind=node['kind']), self.assertRaisesRegex(ToolingError, 'Boolean required'):
                graph._validate_node({**node, 'enabled': 0}, 'test')

    def test_explicit_true_keeps_the_same_lowered_pipeline(self):
        raw = self.compile()
        for node in self.configuration['nodes']:
            node['enabled'] = True
        self.assertEqual(raw['passes'], self.compile()['passes'])

    def test_disabled_sinks_camera_and_unused_resources_have_no_obligations(self):
        raw = self.compile()
        self.configuration['nodes'] += [
            {'id': 'screen', 'kind': 'Present', 'enabled': False},
            {'id': 'other', 'kind': 'Camera', 'role': 'Presentation', 'target_type': 'ColorTexture',
             'active': True, 'enabled': False},
            {'id': 'scratch', 'kind': 'Buffer', 'bytes': 64, 'enabled': False},
            {'id': 'size', 'kind': 'RenderSize', 'extent': 'Texture', 'enabled': False}]
        plan = self.compile()
        for key in ('passes', 'cameras', 'resources', 'activity'):
            self.assertEqual(raw[key], plan[key])

    def test_used_source_nodes_cannot_produce_a_value_while_disabled(self):
        for identity in ('scene', 'camera', 'color'):
            self.disable(identity)
            with self.subTest(identity=identity), self.assertRaisesRegex(ToolingError, 'no matching input') as raised:
                self.compile()
            self.assertEqual('RenderGraphUnboundOutput', raised.exception.code)
            self.assertIn('reconnect', raised.exception.diagnostics[0]['repair'])

    def test_unused_branch_can_keep_a_disabled_source(self):
        raw = self.compile()
        self.configuration['nodes'] += [
            {'id': 'scratch', 'kind': 'ToneMap', 'exposure': 1},
            {'id': 'other', 'kind': 'Export', 'type': 'ColorTexture', 'enabled': False},
            {'id': 'draft', 'kind': 'ToneMap', 'exposure': 1, 'enabled': False}]
        self.configuration['edges'] += [{'from': 'draft.color', 'to': 'scratch.color'},
                                        {'from': 'scratch.color', 'to': 'other.texture'}]
        self.assertEqual(raw['passes'], self.compile()['passes'])

    def test_pipeline_uses_explicit_target_and_ignores_other_inputs(self):
        raw = self.compile()
        trace = next(node for node in self.configuration['nodes'] if node['id'] == 'trace')
        update = {**trace, 'id': 'update', 'enabled': False,
                  'inputs': [*trace['inputs'], {'id': 'image', 'type': 'ColorTexture', 'required': True}],
                  'outputs': [{**trace['outputs'][0], 'target': 'image'}]}
        self.configuration['nodes'].append(update)
        edges = self.configuration['edges']
        next(edge for edge in edges if edge['to'] == 'output.texture')['from'] = 'update.color'
        self.configuration['edges'] += [{'from': 'trace.color', 'to': 'update.image'},
                                        {'from': 'color.texture', 'to': 'update.color'}]
        self.assertEqual(raw['passes'], self.compile()['passes'])
        next(edge for edge in edges if edge['to'] == 'update.image')['from'] = 'color.texture'
        with self.assertRaisesRegex(ToolingError, 'uninitialized'):
            self.compile()

    def test_disabled_compute_pipeline_does_not_require_executable_stages(self):
        raw = self.compile()
        update = graph.pipeline.new_node('ComputePipeline', 'update')
        update.update(enabled=False, inputs=[{'id': 'color', 'type': 'ColorTexture', 'required': True}],
                      outputs=[{'id': 'color', 'type': 'ColorTexture', 'target': 'color',
                                'format': 'RGBA8Unorm', 'load': 'Load', 'store': 'Store'}])
        self.insert_before_output(update)
        self.assertEqual(raw['passes'], self.compile()['passes'])

    def test_raster_bypass_preserves_versions_and_survives_pipeline_conversion(self):
        raw = self.compile()
        fixture = ROOT / 'tests/sdk_consumer/rg2/offscreen'
        raster = json.loads((fixture / 'rasterize.lurender.json').read_text())
        manifest = json.loads((fixture / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["metal"]'))
        draw = raster['configurations'][0]['nodes'][0]
        draw['enabled'] = False
        self.insert_before_output(draw)
        self.assertEqual(raw['passes'], self.compile()['passes'])
        converted = graph.pipeline.migrate_document(raster, manifest)
        self.configuration['nodes'][-1] = converted['configurations'][0]['nodes'][0]
        self.assertEqual(raw['passes'], self.compile()['passes'])

    def test_disabled_size_scale_passes_the_output_extent(self):
        self.configuration['nodes'] += [
            {'id': 'outputSize', 'kind': 'OutputSize', 'extent': [96, 64]},
            {'id': 'size', 'kind': 'RenderSize', 'extent': 'OutputSize', 'scale': [1, 2], 'enabled': False}]
        self.configuration['edges'] += [{'from': 'outputSize.size', 'to': 'size.output'},
                                        {'from': 'size.size', 'to': 'color.size'}]
        next(node for node in self.configuration['nodes'] if node['id'] == 'color')['extent'] = 'RenderSize'
        self.assertEqual([96, 64], self.compile()['resources']['Main/color']['extent'])
        self.disable()
        self.assertEqual([48, 32], self.compile()['resources']['Main/color']['extent'])

    def test_duplicate_and_cyclic_wires_are_checked_before_bypass(self):
        self.insert_before_output({'id': 'display', 'kind': 'ToneMap', 'exposure': 1, 'enabled': False})
        edges = self.configuration['edges']
        edges.append({'from': 'color.texture', 'to': 'display.color'})
        with self.assertRaises(ToolingError) as raised:
            self.compile()
        self.assertEqual('RenderGraphMultipleWriters', raised.exception.code)
        edges.pop()
        edges[-1]['from'] = 'display.color'
        with self.assertRaises(ToolingError) as raised:
            self.compile()
        self.assertEqual('RenderGraphCycle', raised.exception.code)

    def test_disabled_upscale_skips_unsupported_backend_and_destination(self):
        raw = self.compile()
        self.insert_before_output({'id': 'scale', 'kind': 'Upscale', 'algorithm': 'dlss-sr', 'enabled': False})
        self.configuration['edges'].append({'from': 'color.texture', 'to': 'scale.destination'})
        self.assertEqual(raw['passes'], self.compile()['passes'])

    def test_disabled_subgraph_skips_nested_passes_and_effects(self):
        raw = self.compile()
        library = self.path.parent / 'post.lurender.json'
        library.write_bytes(graph.canonical_asset({
            'version': 1, 'id': 'Post', 'default': 'Default', 'configurations': [{
                'id': 'Default', 'inputs': [{'id': 'color', 'type': 'ColorTexture'}],
                'outputs': [{'id': 'color', 'type': 'ColorTexture', 'required': True, 'source': 'display.color'}],
                'nodes': [{'id': 'display', 'kind': 'ToneMap', 'exposure': 2},
                          {'id': 'inspect', 'kind': 'Export', 'type': 'ColorTexture'}],
                'edges': [{'from': 'input.color', 'to': 'display.color'},
                          {'from': 'display.color', 'to': 'inspect.texture'}]}]}))
        post = {'id': 'post', 'kind': 'Subgraph', 'asset': library.name, 'configuration': 'Default', 'overrides': {}}
        self.insert_before_output(post)
        enabled = self.compile()
        self.assertIn('Main/post/inspect', [root['id'] for root in enabled['roots']])
        post['enabled'] = False
        plan = self.compile()
        for key in ('passes', 'roots', 'resources', 'activity'):
            self.assertEqual(raw[key], plan[key])
        self.assertEqual(self.document, json.loads(self.path.read_text()))
        del post['enabled']
        self.assertEqual(enabled, self.compile())

    def add_parallel_transports(self):
        trace = next(node for node in self.configuration['nodes'] if node['id'] == 'trace')
        self.configuration['nodes'].remove(trace)
        library = self.path.parent / 'transport.lurender.json'
        inputs = [{key: port[key] for key in ('id', 'type')} for port in trace['inputs']]
        library.write_bytes(graph.canonical_asset({
            'version': 2, 'id': 'Transport', 'default': 'Main', 'configurations': [{
                'id': 'Main', 'inputs': inputs,
                'outputs': [{'id': 'color', 'type': 'ColorTexture', 'source': 'trace.color', 'required': True}],
                'nodes': [trace], 'edges': [{'from': 'input.' + port['id'], 'to': 'trace.' + port['id']}
                                            for port in inputs]}]}))
        for name in ('first', 'second'):
            self.configuration['nodes'].append({'id': name, 'kind': 'Subgraph', 'asset': library.name,
                                                'configuration': 'Main'})
        edges = self.configuration['edges']
        for edge in list(edges):
            if edge['to'].startswith('trace.'):
                edge['to'] = edge['to'].replace('trace.', 'first.')
                edges.append({**edge, 'to': edge['to'].replace('first.', 'second.')})
            elif edge['to'] == 'output.texture':
                edge['from'] = 'first.color'
        self.insert_before_output({'id': 'average', 'kind': 'Accumulate', 'samples': 8})
        return edges

    def test_parallel_transports_require_explicit_switch_from_uninitialized_target(self):
        edges = self.add_parallel_transports()
        self.disable('first')
        with self.assertRaisesRegex(ToolingError, 'uninitialized') as raised:
            self.compile()
        issue = raised.exception.diagnostics[0]
        self.assertEqual('first', issue['location']['node'])
        self.assertIn('reconnect average.color', issue['repair'])
        self.disable('first', 'average')
        with self.assertRaisesRegex(ToolingError, "Enable 'first'"):
            self.compile()
        self.disable('first')
        next(edge for edge in edges if edge['to'] == 'average.color')['from'] = 'second.color'
        plan = self.compile()
        self.assertEqual(['Main/second/trace', 'Main/average', 'Main/output'], [p['id'] for p in plan['passes']])
        self.assertEqual((8, 0), self.lowered(plan))

    def add_switch(self):
        edges = self.add_parallel_transports()
        switch = {'id': 'compare', 'kind': 'Switch', 'input_count': 3, 'selected': 1}
        self.configuration['nodes'].append(switch)
        next(edge for edge in edges if edge['to'] == 'average.color')['from'] = 'compare.color'
        edges.extend([{'from': 'first.color', 'to': 'compare.input1'},
                      {'from': 'second.color', 'to': 'compare.input2'}])
        return switch

    def test_switch_selects_only_one_nested_producer_without_changing_accumulation(self):
        switch = self.add_switch()
        edges = self.configuration['edges']
        third = next(node for node in self.configuration['nodes'] if node['id'] == 'second')
        self.configuration['nodes'].append({**third, 'id': 'third'})
        edges.extend([{**edge, 'to': edge['to'].replace('second.', 'third.')} for edge in edges
                      if edge['to'].startswith('second.')])
        edges.append({'from': 'third.color', 'to': 'compare.input3'})
        for number, name in [(1, 'first'), (2, 'second'), (3, 'third'), (1, 'first')]:
            switch['selected'] = number
            plan = self.compile()
            producer = f'Main/{name}/trace'
            self.assertEqual([producer, 'Main/average', 'Main/output'], [p['id'] for p in plan['passes']])
            self.assertEqual([producer], plan['passes'][1]['dependencies'])
            self.assertEqual(['Main', 'Main/' + name], [item['instance'] for item in plan['activity']])
            self.assertEqual((8, 0), self.lowered(plan))
            self.assertEqual(edges, json.loads(self.path.read_bytes())['configurations'][0]['edges'])

    def test_switch_requires_only_the_chosen_color_and_never_guesses(self):
        switch = self.add_switch()
        self.compile()
        switch['selected'] = 3
        with self.assertRaisesRegex(ToolingError, 'compare.input3') as raised:
            self.compile()
        self.assertEqual('RenderGraphUnboundInput', raised.exception.code)
        self.assertIn('select another input', raised.exception.diagnostics[0]['repair'])
        self.configuration['edges'].append({'from': 'color.texture', 'to': 'compare.input3'})
        with self.assertRaisesRegex(ToolingError, 'uninitialized'):
            self.compile()
        switch['selected'] = 1
        self.compile()
        switch['enabled'] = False
        with self.assertRaisesRegex(ToolingError, 'ambiguous'):
            self.compile()

    def test_switch_checks_inactive_wires_and_bounds(self):
        switch = self.add_switch()
        for count, selection in [(1, 1), (graph.MAX_SWITCH_INPUTS + 1, 1), (2, True), (2, 0), (2, 3)]:
            switch.update(input_count=count, selected=selection)
            with self.assertRaisesRegex(ToolingError, 'integer must be'):
                self.compile()
        switch.update(input_count=graph.MAX_SWITCH_INPUTS, selected=1)
        self.compile()
        edge = {'from': 'scene.scene', 'to': 'compare.input3'}
        self.configuration['edges'].append(edge)
        for endpoint, code in [('scene.scene', 'TypeMismatch'), ('compare.color', 'Cycle')]:
            edge['from'] = endpoint
            with self.assertRaises(ToolingError) as raised:
                self.compile()
            self.assertEqual('RenderGraph' + code, raised.exception.code)

    def test_subgraph_interface_pairing_and_configuration_output(self):
        library = self.path.parent / 'pair.lurender.json'
        self.configuration['nodes'].append({'id': 'pair', 'kind': 'Subgraph', 'enabled': False,
                                            'asset': library.name, 'configuration': 'Main'})
        self.configuration['edges'].append({'from': 'trace.color', 'to': 'pair.image'})
        self.configuration['outputs'] = [{'id': 'copy', 'type': 'ColorTexture', 'required': False,
                                          'source': 'pair.color'}]

        def compile_with_inputs(*names):
            library.write_bytes(graph.canonical_asset({
                'version': 1, 'id': 'Pair', 'default': 'Main', 'configurations': [{
                    'id': 'Main', 'inputs': [{'id': name, 'type': 'ColorTexture'} for name in names],
                    'outputs': [{'id': 'color', 'type': 'ColorTexture', 'source': 'input.image', 'required': False}],
                    'nodes': [], 'edges': []}]}))
            return self.compile()

        self.assertEqual(2, len(compile_with_inputs('image')['roots']))
        with self.assertRaisesRegex(ToolingError, 'ambiguous inputs'):
            compile_with_inputs('image', 'other')
        with self.assertRaisesRegex(ToolingError, 'input is unconnected'):
            compile_with_inputs('image', 'color')
        self.configuration['edges'].append({'from': 'trace.color', 'to': 'pair.color'})
        self.assertEqual(2, len(compile_with_inputs('image', 'color')['roots']))

    def add_alternative_route(self):
        """Add trace -> ToneMap -> Export beside the raw trace -> Export route; both write one target."""
        self.configuration['nodes'] += [{'id': 'display', 'kind': 'ToneMap', 'exposure': 2},
                                        {'id': 'mapped', 'kind': 'Export', 'type': 'ColorTexture'}]
        self.configuration['edges'] += [{'from': 'trace.color', 'to': 'display.color'},
                                        {'from': 'display.color', 'to': 'mapped.texture'}]

    def disable(self, *identities):
        for node in self.configuration['nodes']:
            node.pop('enabled', None)
            if node['id'] in identities:
                node['enabled'] = False

    def test_disabled_export_selects_the_other_route(self):
        raw = self.compile()
        self.add_alternative_route()
        with self.assertRaises(ToolingError) as raised:
            self.compile()
        self.assertEqual('RenderGraphStaleVersion', raised.exception.code)
        self.disable('output')
        mapped = self.compile()
        self.assertEqual(['RayTracing', 'ToneMap', 'Export'], [operation['kind'] for operation in mapped['passes']])
        self.assertEqual(['Main/mapped'], [root['id'] for root in mapped['roots']])
        self.disable('mapped')
        plan = self.compile()
        self.assertEqual(raw['passes'], plan['passes'])
        self.assertEqual(raw['roots'], plan['roots'])
        self.assertNotIn('ToneMap', graph.dump_plan(plan))

    def test_disabled_export_needs_no_input(self):
        raw = self.compile()
        self.configuration['nodes'].append({'id': 'depth', 'kind': 'Export', 'type': 'DepthTexture'})
        with self.assertRaises(ToolingError) as raised:
            self.compile()
        self.assertEqual('RenderGraphUnboundInput', raised.exception.code)
        self.configuration['nodes'][-1]['enabled'] = False
        plan = self.compile()
        self.assertEqual(raw['passes'], plan['passes'])
        self.assertEqual(raw['roots'], plan['roots'])
        saved = json.loads(graph.canonical_asset(self.document))
        self.assertIn({'id': 'depth', 'kind': 'Export', 'type': 'DepthTexture', 'enabled': False},
                      saved['configurations'][0]['nodes'])

    def test_disabled_export_still_checks_its_wire_type(self):
        self.configuration['nodes'].append({'id': 'depth', 'kind': 'Export', 'type': 'DepthTexture', 'enabled': False})
        self.configuration['edges'].append({'from': 'trace.color', 'to': 'depth.texture'})
        with self.assertRaises(ToolingError) as raised:
            self.compile()
        self.assertEqual('RenderGraphTypeMismatch', raised.exception.code)

    def test_active_camera_still_needs_an_enabled_route(self):
        self.disable('output')
        with self.assertRaisesRegex(ToolingError, 'active camera has no rendered route') as raised:
            self.compile()
        self.assertEqual('RenderGraphCameraRouteMissing', raised.exception.code)
        for node in self.configuration['nodes']:
            if node['kind'] == 'Camera':
                node['active'] = False
        with self.assertRaisesRegex(ToolingError, 'needs an enabled Export or Present root') as raised:
            self.compile()
        self.assertEqual('RenderGraphUnboundOutput', raised.exception.code)

    def test_disabled_library_export_leaves_no_effect(self):
        library = self.path.parent / 'debug.lurender.json'
        export = {'id': 'debug', 'kind': 'Export', 'type': 'ColorTexture', 'enabled': False}
        self.configuration['nodes'].append({'id': 'inspect', 'kind': 'Subgraph', 'asset': 'debug.lurender.json',
                                            'configuration': 'Main'})
        self.configuration['edges'].append({'from': 'trace.color', 'to': 'inspect.color'})

        def roots():
            library.write_bytes(graph.canonical_asset({
                'version': 1, 'id': 'debug', 'default': 'Main', 'configurations': [{
                    'id': 'Main', 'inputs': [{'id': 'color', 'type': 'ColorTexture'}], 'outputs': [],
                    'nodes': [export], 'edges': [{'from': 'input.color', 'to': 'debug.texture'}]}]}))
            return [root['id'] for root in self.compile()['roots']]

        self.assertEqual(['Main/output'], roots())
        del export['enabled']
        self.assertIn('Main/inspect/debug', roots())

    def test_library_output_forwards_through_a_disabled_node(self):
        library = self.path.parent / 'library.lurender.json'
        library.write_bytes(graph.canonical_asset({
            'version': 1, 'id': 'library', 'default': 'Main', 'configurations': [{
                'id': 'Main', 'inputs': [{'id': 'color', 'type': 'ColorTexture'}],
                'outputs': [{'id': 'color', 'type': 'ColorTexture', 'source': 'display.color', 'required': False}],
                'nodes': [{'id': 'display', 'kind': 'ToneMap', 'exposure': 1, 'enabled': False}],
                'edges': [{'from': 'input.color', 'to': 'display.color'}]}]}))
        interface = graph.load_library(library)
        self.assertEqual('color', interface['configurations'][0]['outputs'][0]['id'])
        self.insert_before_output({'id': 'post', 'kind': 'Subgraph', 'asset': 'library.lurender.json',
                                   'configuration': 'Main'})
        self.configuration['edges'] = [{**edge, 'from': 'post.color'} if edge['from'] == 'post.color' else
                                       {**edge, 'to': 'post.color'} if edge['to'] == 'post.color' else edge
                                       for edge in self.configuration['edges']]
        plan = self.compile()
        self.assertFalse(any(operation['kind'] == 'ToneMap' for operation in plan['passes']))
        self.assertEqual((0, 0), self.lowered(plan))

    def test_post_process_configurations_keep_the_same_parent_wiring(self):
        # Thanks to Tobias Persson, "High-Level Rendering Using Render Graphs",
        # Modules and Sub-Modules (2017). Use a typed child configuration for
        # the authored insertion point. See docs/architecture/render-graph-authoring.md.
        raw = self.compile()
        library = self.path.parent / 'post.lurender.json'
        color_input = {'id': 'color', 'type': 'ColorTexture'}
        color_output = {'id': 'color', 'type': 'ColorTexture', 'required': True}
        library.write_bytes(graph.canonical_asset({
            'version': 1, 'id': 'Post', 'default': 'Bypass', 'configurations': [{
                'id': 'Bypass', 'inputs': [color_input],
                'outputs': [{**color_output, 'source': 'input.color'}],
                'nodes': [], 'edges': [],
            }, {
                'id': 'Mapped', 'inputs': [color_input],
                'outputs': [{**color_output, 'source': 'display.color'}],
                'nodes': [{'id': 'display', 'kind': 'ToneMap', 'exposure': 2}],
                'edges': [{'from': 'input.color', 'to': 'display.color'}],
            }],
        }))
        post = {'id': 'post', 'kind': 'Subgraph', 'asset': library.name, 'configuration': 'Bypass'}
        self.insert_before_output(post)

        bypass = self.compile()
        self.assertEqual(raw['passes'], bypass['passes'])
        self.assertEqual(raw['roots'], bypass['roots'])
        self.assertEqual(self.lowered(raw), self.lowered(bypass))

        post['configuration'] = 'Mapped'
        mapped = self.compile()
        self.assertEqual(['Main/trace', 'Main/post/display', 'Main/output'],
                         [operation['id'] for operation in mapped['passes']])
        self.assertEqual(['Main/trace'], mapped['passes'][1]['dependencies'])
        self.assertEqual(['Main/post/display'], mapped['passes'][2]['dependencies'])
        self.assertEqual([{**raw['roots'][0], 'version': raw['roots'][0]['version'] + 1}], mapped['roots'])
        self.assertEqual((0, 2), self.lowered(mapped))


if __name__ == '__main__':
    unittest.main()
