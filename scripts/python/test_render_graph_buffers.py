"""Structured buffer graph contracts, shader declarations and independent reflection checks."""
from copy import deepcopy
import json
from pathlib import Path
import runpy
import tempfile
import unittest

from ludus_tools import render_graph as graph, render_graph_build as build
from ludus_tools import render_graph_buffers as buffers, render_graph_execution as execution
from ludus_tools.errors import ToolingError
import test_render_graph_ray as fixtures

ROOT = Path(__file__).resolve().parents[2]


class DeclaredResourcePortTests(unittest.TestCase):
    RECORD = {'source': 'edges.luslh', 'type': 'EdgesData', 'count': 1, 'access': 'Structured'}

    def make_pass(self, name, *, program='Edges', kind='ComputePipeline', extra_inputs=(), extra_outputs=()):
        return {'id': name, 'kind': kind, 'shaders': [{'id': 'compute', 'stage': 'compute', 'program': program}],
                'inputs': [{'id': 'edges', 'type': 'Buffer'}, *extra_inputs],
                'outputs': [{'id': 'written', 'type': 'Buffer', 'target': 'edges'}, *extra_outputs]}

    def declare(self, nodes, edges, *, typed=('Edges', 'Reader'), sources=()):
        configuration = {'nodes': nodes, 'edges': [{'from': start, 'to': end} for start, end in edges]}
        return buffers.declared_resource_ports([{'configurations': [configuration]}], set(typed), set(sources))

    def storage(self):
        return {'id': 'storage', 'kind': 'Buffer', 'shader_struct': self.RECORD}

    def test_a_record_follows_the_connection_through_passes_that_write_in_place(self):
        nodes = [self.storage(), self.make_pass('writer'), self.make_pass('reader', program='Reader')]
        edges = [('storage.buffer', 'writer.edges'), ('writer.written', 'reader.edges')]
        expected = [{'field': 'Edges', 'slot': 0, 'record': self.RECORD, 'writable': True, 'word_view': False}]
        self.assertEqual({'Edges': expected, 'Reader': expected}, self.declare(nodes, edges))

    def test_unresolved_records_and_untyped_programs_keep_the_word_view(self):
        words = [{'field': 'Edges', 'slot': 0, 'record': None, 'writable': True, 'word_view': True}]
        connected = [('storage.buffer', 'writer.edges')]
        nodes = [self.storage(), self.make_pass('writer')]
        self.assertEqual({'Edges': words}, self.declare(nodes, [('input.edges', 'writer.edges')]))
        self.assertEqual({'Edges': words}, self.declare(nodes, [('writer.written', 'writer.edges')]))
        self.assertEqual({'Edges': words}, self.declare(nodes, connected, typed=()))
        self.assertEqual({'Edges': words}, self.declare(nodes, connected, sources=('edges.luslh',)))

    def test_one_resolved_use_types_a_program_and_conflicting_records_declare_nothing(self):
        other = {'id': 'other', 'kind': 'Buffer', 'shader_struct': {**self.RECORD, 'type': 'OtherData'}}
        nodes = [self.storage(), other, self.make_pass('first'), self.make_pass('second')]
        typed = self.declare(nodes, [('input.edges', 'first.edges'), ('storage.buffer', 'second.edges')])
        self.assertEqual(self.RECORD, typed['Edges'][0]['record'])
        conflict = self.declare(nodes, [('other.buffer', 'first.edges'), ('storage.buffer', 'second.edges')])
        self.assertEqual({'Edges': []}, conflict)

    def test_named_textures_keep_their_access(self):
        inputs = [{'id': name, 'type': 'ColorTexture'} for name in ('color', 'extent', 'history')]
        outputs = [{'id': 'color', 'type': 'ColorTexture', 'target': 'color'},
                   {'id': 'extent', 'type': 'ColorTexture', 'target': 'extent', 'access': 'ShaderReadWrite'}]
        for kind, expected in (('ComputePipeline', [('Extent', True), ('History', False)]),
                               ('RayTracingPipeline', [('Extent', True)])):
            node = self.make_pass('writer', kind=kind, extra_inputs=inputs, extra_outputs=outputs)
            fields = self.declare([self.storage(), node], [('storage.buffer', 'writer.edges')])['Edges']
            self.assertEqual(expected, [(field['field'], field['writable']) for field in fields if field.get('texture')])


class StructuredBufferTests(unittest.TestCase):
    setUp = fixtures.RayPipelineTests.setUp
    compile = fixtures.RayPipelineTests.compile

    def add_buffers(self):
        configuration = self.document['configurations'][0]
        for name in ('ReservoirA', 'ReservoirB'):
            configuration['nodes'].append({'id': name, 'kind': 'StructuredBuffer', 'stride': 32, 'count': 'ColorTarget'})
            self.node['inputs'].append({'id': name, 'type': 'Buffer', 'required': True})
            self.node['outputs'].append({'id': name, 'type': 'Buffer', 'target': name, 'format': 'Bytes', 'load': 'Load', 'store': 'Store'})
            configuration['edges'].append({'from': name + '.buffer', 'to': 'trace.' + name})
        return configuration

    def test_two_reservoirs_have_explicit_in_place_versions_and_do_not_become_images(self):
        self.add_buffers()
        plan = self.compile()
        storage = plan['passes'][0]['buffers']
        self.assertEqual({'ReservoirA', 'ReservoirB'}, set(storage))
        for name, use in storage.items():
            self.assertEqual({'resource': 'Main/' + name, 'input_version': 0, 'output_version': 1, 'access': 'ReadWrite'}, use)
        _, resources, passes, _ = execution.lower_plan({'plans': [plan]}, 'Default')
        self.assertEqual(1, len(resources))
        self.assertEqual(0, passes[0]['Color'])
        self.assertIn('ReservoirA', graph.dump_plan(plan))

    def test_storage_names_do_not_collide_with_internal_color_scene_or_view_roles(self):
        configuration = self.add_buffers()
        for port in self.node['inputs']:
            if port['id'] == 'color':
                port['id'] = 'target'
            elif port['id'] == 'ReservoirA':
                port['id'] = 'color'
        self.node['outputs'][0]['target'] = 'target'
        self.node['outputs'][1]['target'] = 'color'
        for edge in configuration['edges']:
            if edge['to'] == 'trace.color':
                edge['to'] = 'trace.target'
            elif edge['to'] == 'trace.ReservoirA':
                edge['to'] = 'trace.color'
        plan = self.compile()
        self.assertEqual('Main/ReservoirA', plan['passes'][0]['buffers']['color']['resource'])
        self.assertEqual('Main/color', plan['passes'][0]['attachments']['color']['resource'])

    def test_aliasing_and_discard_load_are_rejected(self):
        configuration = self.add_buffers()
        self.node['outputs'][-1]['load'] = 'Discard'
        with self.assertRaises(ToolingError):
            self.compile()
        self.node['outputs'][-1]['load'] = 'Load'
        configuration['edges'][-1]['from'] = 'ReservoirA.buffer'
        with self.assertRaisesRegex(ToolingError, 'one physical buffer'):
            self.compile()

    def test_stride_count_and_capacity_are_bounded(self):
        configuration = self.add_buffers()
        resource = configuration['nodes'][-1]
        for field, invalid in (('stride', 0), ('stride', 6), ('stride', 4100), ('count', 0), ('count', True), ('count', 2**32)):
            original = resource[field]
            resource[field] = invalid
            with self.subTest(field=field, invalid=invalid), self.assertRaises(ToolingError):
                self.compile()
            resource[field] = original
        self.node['inputs'].append({'id': 'third', 'type': 'Buffer', 'required': True})
        with self.assertRaises(ToolingError):
            self.compile()

    def test_read_only_binding_has_no_write_version_and_reflection_is_exact(self):
        self.add_buffers()
        self.node['outputs'].pop()
        plan = self.compile()
        self.assertEqual('Read', plan['passes'][0]['buffers']['ReservoirB']['access'])
        self.assertEqual(0, plan['passes'][0]['buffers']['ReservoirB']['output_version'])
        uses = {row['resource']: row['uses'] for row in graph.describe_resource_uses(plan)}
        self.assertEqual([{'operation': 0, 'read': 0, 'write': 1, 'defined': True}], uses['Main/ReservoirA'])
        self.assertEqual([{'operation': 0, 'read': 0}], uses['Main/ReservoirB'])
        entries = [{'name': name, 'binding': slot, 'kind': kind, 'size': 32}
                   for name, slot, kind in (('ReservoirA', 6, 'StorageReadWrite'), ('ReservoirB', 7, 'StorageRead'))]
        stages = {('RayTracing', 'compute', target): {'descriptor': {'interface': {'entries': deepcopy(entries)}}}
                  for target in ('metal', 'spirv')}
        records = buffers.lower_bindings(plan, stages, build)
        self.assertEqual([{'Slot': 6, 'Stride': 32, 'Count': 0, 'IsReadOnly': 0},
                          {'Slot': 7, 'Stride': 32, 'Count': 0, 'IsReadOnly': 1}], records)
        for field, invalid in (('size', 16), ('binding', 5), ('kind', 'UniformBuffer'), ('name', 'wrong')):
            changed = stages[('RayTracing', 'compute', 'spirv')]['descriptor']['interface']['entries'][0]
            original = changed[field]; changed[field] = invalid
            with self.subTest(field=field), self.assertRaises(ToolingError):
                buffers.lower_bindings(plan, stages, build)
            changed[field] = original

    def test_storage_schema_changes_do_not_require_a_new_host_uniform_interface(self):
        from unittest.mock import patch
        from ludus_tools import render_graph_authoring as authoring
        before = {'id': 'Before', 'schemas': [{'id': 'Reservoir', 'role': 'Storage',
                   'fields': [{'id': 'Sample', 'type': 'Float4'}]}], 'programs': []}
        after = deepcopy(before)
        after['id'] = 'After'
        after['schemas'][0]['fields'][0]['type'] = 'UInt4'
        with patch.object(authoring, '_package', side_effect=(before, after)):
            result = authoring.compare_packages('old', 'new')
        self.assertEqual('Compatible', result['cpu_interface'])
        self.assertEqual('Changed', result['schemas'][0]['fields'][0]['status'])

    def test_typed_storage_declarations_share_one_schema_and_validate_slots(self):
        manifest = json.loads((fixtures.FIXTURE / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["metal"]'))
        manifest['schemas'].append({'id': 'Reservoir', 'role': 'Storage', 'fields': [{'id': 'Sample', 'type': 'Float4'}]})
        program = next(value for value in manifest['programs'] if value['stage'] == 'ray_generation')
        program['bindings'] = [{'id': name, 'schema': 'Reservoir', 'slot': slot, 'access': access}
                               for name, slot, access in (('ReservoirA', 6, 'Read'), ('ReservoirB', 7, 'ReadWrite'))]
        schemas, _, _, _ = build.validate_manifest(manifest)
        text = buffers.declarations(program['bindings'], schemas, build)
        self.assertEqual(1, text.count('struct Reservoir'))
        self.assertIn('StructuredBuffer<Reservoir> ReservoirA;', text)
        self.assertIn('RWStructuredBuffer<Reservoir> ReservoirB;', text)
        program['bindings'][0]['slot'] = 5
        with self.assertRaises(ToolingError):
            build.validate_manifest(manifest)


class WorldRecordTests(unittest.TestCase):
    def setUp(self):
        self.record = {'type': 'Edge', 'source': 'edges.luslh', 'count': 2, 'world_data': True}
        self.fields = [{'name': name, 'scalar': 'float32', 'lanes': 3, 'offset': offset}
                       for name, offset in [('OriginWorld', 0), ('DirectionWorld', 16)]]
        self.value = {'shader_struct': {**self.record, 'stride': 32}, 'world_fields': self.fields, 'extent': [64, 1]}

    def layouts(self):
        return execution._world_records({'resources': {'Main/edges': self.value}},
                                        [{'profile': target} for target in ('metal', 'spirv', 'wgsl', 'dxil')])

    def test_world_data_uses_shared_packed_word_declarations(self):
        graph._validate_node({'kind': 'Buffer', 'id': 'edges', 'shader_struct': self.record}, 'edges')
        for change in ({'access': 'Structured'}, {'source': 'inline.slang'}, {'world_data': 1}):
            with self.subTest(change=change), self.assertRaises(ToolingError):
                graph._validate_node({'kind': 'Buffer', 'id': 'edges', 'shader_struct': {**self.record, **change}}, 'edges')
        self.value['shader_struct'].pop('world_data')
        self.assertEqual(self.layouts(), [])

    def test_keys_change_with_target_member_type_order_and_capacity(self):
        keys = self.layouts()[0]['keys']
        self.assertEqual(len(set(keys.values())), 4)
        for change in ({'name': 'Other'}, {'scalar': 'uint32'}, {'lanes': 2}):
            with self.subTest(change=change):
                self.value['world_fields'] = [{**self.fields[0], **change}, self.fields[1]]
                self.assertTrue(set(keys.values()).isdisjoint(self.layouts()[0]['keys'].values()))
        self.value['world_fields'] = self.fields
        self.value['shader_struct']['count'] = 1
        self.value['extent'][0] = 32
        self.assertNotEqual(keys, self.layouts()[0]['keys'])

    def test_external_layout_identity_names_the_record_and_not_its_graph(self):
        self.value['shader_struct']['external_input'] = {'version': 1}
        keys = self.layouts()[0]['keys']
        self.assertEqual(len(set(keys.values())), 4)
        # Two graphs can share a publication whatever they call it, wherever they declare it and however much it holds.
        other = deepcopy(self.value)
        other['shader_struct'].update(source='other/edges.luslh', count=1)
        other['extent'][0] = 32
        shared = execution._world_records({'resources': {'Other/lines': other}},
                                          [{'profile': target} for target in keys])
        self.assertEqual(keys, shared[0]['keys'])
        for change in ({'name': 'Other'}, {'scalar': 'uint32'}, {'lanes': 2}):
            with self.subTest(change=change):
                self.value['world_fields'] = [{**self.fields[0], **change}, self.fields[1]]
                self.assertTrue(set(keys.values()).isdisjoint(self.layouts()[0]['keys'].values()))
        self.value['world_fields'] = self.fields
        self.value['shader_struct'].pop('external_input')
        self.assertTrue(set(keys.values()).isdisjoint(self.layouts()[0]['keys'].values()))

    def test_rejects_corrupt_saved_fields_and_inconsistent_allocation(self):
        for change in ({'offset': 12}, {'offset': 32}, {'offset': -16}, {'lanes': 0}, {'lanes': 5},
                       {'name': 'OriginWorld'}, {'scalar': 'float64'}, {'name': '"'}):
            self.value['world_fields'] = [self.fields[0], {**self.fields[1], **change}]
            with self.subTest(change=change), self.assertRaises(ToolingError):
                self.layouts()
        self.value['world_fields'] = self.fields
        self.value['extent'][0] -= 1
        with self.assertRaisesRegex(ToolingError, 'allocation'):
            self.layouts()


class ExternalInputTests(unittest.TestCase):
    """Graph validation and wrapper declarations of host-published inputs, without shader tools."""

    def setUp(self):
        self.fixture = runpy.run_path(str(ROOT / 'tests/sdk_consumer/external_inputs/prepare.py'))
        self.edges = self.fixture['external_buffer']('edges', 'KnifeEdgeData')

    def compile(self, *externals, storage=None, change=None):
        configuration = self.fixture['configuration']('Read', externals or [self.edges], storage)
        shade = next(node for node in configuration['nodes'] if node['id'] == 'shade')
        if change is not None:
            change(configuration, shade)
        document = {'version': 2, 'id': 'Main', 'default': 'Read', 'configurations': [configuration]}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'main.lurender.json'
            path.write_text(json.dumps(document))
            return graph.compile_graph(path, configuration='Read')

    def test_a_read_only_port_selects_an_external_slot_beside_graph_storage(self):
        storage = {'kind': 'Buffer', 'id': 'records', 'bytes': 64}
        plan = self.compile(storage=storage)
        operation = next(row for row in plan['passes'] if row.get('external_inputs'))
        self.assertEqual([{'port': 'edges', 'slot': 0, 'resource': 'Main/edges'}], operation['external_inputs'])
        self.assertEqual(['Main/records'], [use['resource'] for use in operation['persistent_buffers']])
        self.assertTrue(plan['resources']['Main/edges']['imported'])
        self.assertEqual(['Main/edges'], buffers.get_plan_external_inputs(plan))

    def test_rejects_writable_aliases_unsupported_passes_and_excess_inputs(self):
        def write(configuration, shade):
            shade['outputs'].append({'id': 'edges', 'type': 'Buffer', 'target': 'edges', 'format': 'Bytes',
                                     'load': 'Load', 'store': 'Store'})

        def trace(configuration, shade):
            shade['kind'] = 'RayTracingPipeline'
            shade['invocation'] = {'dimensions': 'ColorTarget', 'type': 'RayTracing'}
            shade['shaders'] = [{'id': stage, 'stage': stage, 'program': 'Read'}
                                for stage in ('ray_generation', 'miss', 'closest_hit')]

        def alias(configuration, shade):
            shade['inputs'].append({'id': 'again', 'type': 'Buffer', 'required': True})
            configuration['edges'].append({'from': 'edges.buffer', 'to': 'shade.again'})

        for change, code in ((write, 'ReadOnlyInput'), (trace, 'Capability'), (alias, 'MultipleWriters')):
            with self.subTest(change=change.__name__), self.assertRaises(ToolingError) as error:
                self.compile(change=change)
            self.assertEqual('RenderGraph' + code, error.exception.code)
        inputs = [self.fixture['external_buffer'](name, 'KnifeEdgeData') for name in ('first', 'second', 'third')]
        self.assertEqual(2, len(buffers.get_plan_external_inputs(self.compile(*inputs[:2]))))
        with self.assertRaisesRegex(ToolingError, 'at most 2 external inputs per pass; received 3'):
            self.compile(*inputs)

    def test_declaration_requires_version_one_and_packed_world_data(self):
        for change, code in (({'external_input': {'version': 2}}, 'Version'), ({'external_input': {}}, 'Schema'),
                             ({'external_input': {'version': True}}, 'Version'),
                             ({'external_input': {'version': 1, 'access': 'Write'}}, 'Schema'),
                             ({'world_data': False}, 'Schema')):
            edges = deepcopy(self.edges)
            edges['shader_struct'].update(change)
            with self.subTest(change=change), self.assertRaises(ToolingError) as error:
                graph._validate_node(edges, 'edges')
            self.assertEqual('RenderGraph' + code, error.exception.code)

    def test_a_program_cannot_mix_host_published_and_graph_owned_records(self):
        ports = DeclaredResourcePortTests()
        owned = {**DeclaredResourcePortTests.RECORD, 'access': 'PackedWords', 'world_data': True}
        nodes = [{'id': 'storage', 'kind': 'Buffer', 'shader_struct': owned},
                 {'id': 'published', 'kind': 'Buffer', 'shader_struct': {**owned, 'external_input': {'version': 1}}},
                 ports.make_pass('first', program='Edges'), ports.make_pass('second', program='Edges')]
        edges = [('storage.buffer', 'first.edges'), ('published.buffer', 'second.edges')]
        self.assertEqual({'Edges': []}, ports.declare(nodes, edges))

    def test_loads_stop_at_the_active_count_and_the_view_has_no_store(self):
        view = buffers.external_view_definition('GraphExternalEdgeView', 'Edge', stride=32, loads=['record.X = 1;'])
        self.assertIn('uint GetCount() { return Count; }', view)
        self.assertIn('uint GetActiveCount() { return min(Words[0].x, Count); }', view)
        self.assertIn('if (index < GetActiveCount()) { record.X = 1; }', view)
        self.assertIn('if (byteOffset >= GetActiveCount() * 32u) return 0u;', view)
        self.assertNotIn('Store', view)
        self.assertNotIn('RWStructuredBuffer', view)

    def test_authored_sources_cannot_name_the_binding_and_skip_the_active_count(self):
        snapshot = build.Snapshot(ROOT)
        snapshot.buffer_ports['shade.slang'] = {0: 'Records', 'LudusExternalInput0': 'Edges'}
        with self.assertRaisesRegex(ToolingError, 'LudusExternalInput0 is private.*resources[.]Edges'):
            snapshot.capture('shade.slang', b'LudusExternalInput0[1]')
