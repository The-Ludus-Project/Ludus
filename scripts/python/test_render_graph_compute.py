"""Scene compute passes: ComputePipeline nodes lowered into the ordered ray sequence."""
from copy import deepcopy
import json
import struct as struct_module
from unittest import mock
import os
import re
import runpy
import shutil
from pathlib import Path
import tempfile
import unittest

from ludus_tools import render_graph as graph, render_graph_build as build, render_graph_ray as ray
from ludus_tools import render_graph_compute as compute, render_graph_execution as execution
from ludus_tools import render_graph_reload as reload, shader_context, render_graph_authoring
from ludus_tools.errors import ToolingError
from test_render_graph_ray import find_ray_compute

ROOT = Path(__file__).resolve().parents[2]
SCENE_COMPUTE = ROOT / 'tests/sdk_consumer/rg2/scene_compute'
COMPUTE_MIXED = ROOT / 'tests/sdk_consumer/rg2/compute_mixed'
NATIVE_EDGE_TABLE = ROOT / 'tests/sdk_consumer/rg2/native_edge_table'
NATIVE_TOOLS = ('LUDUS_RG1_SLANG', 'LUDUS_RG1_HELPER', 'LUDUS_RG1_CROSS')



class NamedBufferBoundaryTests(unittest.TestCase):
    def test_rejects_private_bindings_in_authored_sources_and_shared_headers(self):
        for name in ('GraphBuffer0', 'GraphBuffer1', 'LudusPrivateGraphBuffer0'):
            for source in ('shade.slang', 'shade.lusl', 'shared.luslh', 'helper.slang'):
                with self.subTest(name=name, source=source):
                    snapshot = build.Snapshot(ROOT)
                    snapshot.buffer_ports[source] = {0: 'Hits', 1: 'History'}
                    member = 'Hits' if name.endswith('0') else 'History'
                    with self.assertRaisesRegex(ToolingError, 'resources[.]' + member) as error:
                        snapshot.capture(source, f'// {name}\n    {name}[pixel] = value;'.encode())
                    self.assertEqual(error.exception.code, 'RenderGraphBuildShaderInterface')
                    self.assertEqual(error.exception.location, {'source': source, 'line': 2, 'column': 5})
                    self.assertNotIn(source, snapshot.files)

    def test_comments_paths_and_generated_bindings_remain_valid(self):
        snapshot = build.Snapshot(ROOT)
        snapshot.capture('shade.slang', b'/* GraphBuffer0 */\n#include "GraphBuffer1.slang"\n'
                                        b'uint GraphBuffer0Count = resources.Hits.GetCount();')
        snapshot.capture('wrapper.slang', b'RWStructuredBuffer<uint4> LudusPrivateGraphBuffer0;', generated=True)

    def test_named_callback_cannot_bypass_port_access_through_an_include(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'shade.slang').write_text('#include "helper.slang"\nvoid Shade(ShadeResources resources) {}')
            (root / 'helper.slang').write_text('uint4 ReadHistory() { return GraphBuffer1[0]; }')
            with self.assertRaisesRegex(ToolingError, 'helper.slang.*GraphBuffer1.*named Buffer'):
                build.Snapshot(root).shader_closure('shade.slang')


class SceneComputeFixture(unittest.TestCase):
    fixture = SCENE_COMPUTE

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.source = self.root / 'source'
        shutil.copytree(self.fixture, self.source)
        self.path = self.source / 'main.lurender.json'
        self.document = json.loads(self.path.read_text())
        self.configuration = self.document['configurations'][0]

    def node(self, identity):
        return next(node for node in self.configuration['nodes'] if node['id'] == identity)

    def compile(self):
        self.path.write_bytes(graph.canonical_asset(self.document))
        return graph.compile_graph(self.path)

    def fails(self, code, pattern=''):
        with self.assertRaisesRegex(ToolingError, pattern) as failure:
            self.compile()
        self.assertEqual('RenderGraph' + code, failure.exception.code)
        return failure.exception


class SceneComputeLoweringTests(SceneComputeFixture):
    def test_storage_launch_is_independent_of_viewport_extent(self):
        self.configuration = next(config for config in self.document['configurations'] if config['id'] == 'ColorInput')
        self.document['default'] = self.configuration['id']
        plan = self.compile()
        producer = next(operation for operation in plan['passes'] if operation['id'] == 'Main/utd')
        texture = plan['resources'][producer['attachments']['color']['resource']]
        self.assertEqual([8, 8, 1], producer['dimensions'])
        self.assertEqual([1, 1], texture['view_scale'])
        self.assertNotEqual(producer['dimensions'][:2], texture['extent'])
        self.node('utd')['invocation']['dimensions'] = 'ColorTarget'
        matched_plan = self.compile()
        matched_producer = next(operation for operation in matched_plan['passes'] if operation['id'] == 'Main/utd')
        self.assertTrue(matched_producer['storage_texture'])
        self.assertEqual(texture['extent'], matched_producer['dimensions'][:2])
        self.node('utd')['invocation']['dimensions'] = [8, 8, 1]
        self.node('utd')['invocation'].pop('storage_texture')
        self.node('utd')['outputs'][0]['load'] = 'Clear'
        image_plan = self.compile()
        image_producer = next(operation for operation in image_plan['passes'] if operation['id'] == 'Main/utd')
        self.assertEqual([8, 8, 1], image_producer['dimensions'])
        self.assertNotIn('storage_texture', image_producer)

    def test_named_shader_texture_clear_keeps_the_pass_and_dispatch_size(self):
        self.configuration = next(config for config in self.document['configurations'] if config['id'] == 'NamedColorInputs')
        self.document['default'] = self.configuration['id']
        plan = self.compile()
        producer = next(operation for operation in plan['passes'] if operation['id'] == 'Main/write')
        self.assertEqual([8, 8, 1], producer['dimensions'])
        self.assertEqual([('diffraction', 'Clear'), ('weights', 'Load'), ('mask', 'Load')],
                         [(texture['port'], texture.get('load', 'Load')) for texture in producer['storage_textures']])
        self.node('write')['outputs'][0]['load'] = 'Discard'
        self.fails('Capability', 'requires Load/Store or Clear/Store')

    def test_scene_compute_node_lowers_to_a_ray_sequence_member(self):
        before = deepcopy(self.document)
        plan = self.compile()
        member = next(operation for operation in plan['passes'] if operation['id'] == 'Main/info')
        self.assertEqual('RayTracing', member['kind'])
        self.assertEqual(compute.SOURCE_KIND, member['source_kind'])
        self.assertEqual(ray.TECHNIQUE, member['technique'])
        self.assertEqual(('SceneInfo',), ray.program_tuple(member['pipeline']))
        self.assertTrue(ray.is_compute_variant(ray.program_tuple(member['pipeline'])))
        self.assertEqual([96, 64, 1], member['dimensions'])
        # Post-processing fuses into the compute producer exactly as for a ray producer.
        self.assertEqual(2, member['accumulation']['samples'])
        self.assertEqual(1, member['tone_mapping']['exposure'])
        self.assertIn('source: ComputePipeline', graph.dump_plan(plan))
        self.assertEqual(before, json.loads(self.path.read_text()))

    def test_existing_compute_kernel_can_select_triangle_loop_without_callbacks(self):
        node = self.node('info')
        node['invocation']['traversal'] = 'TriangleLoop'
        operation = next(item for item in self.compile()['passes'] if item['kind'] == 'RayTracing')
        variant = ray.program_tuple(operation['pipeline'])
        self.assertEqual(('SceneInfo', ray.TRIANGLE_LOOP_TAG), variant)
        self.assertEqual(('SceneInfo',), ray.callback_programs(variant))
        self.assertTrue(ray.is_compute_variant(variant))

    def test_ray_members_keep_their_plan_records(self):
        plan = graph.compile_graph(ROOT / 'tests/sdk_consumer/rg2/ordered_ray/main.lurender.json')
        self.assertFalse(any('source_kind' in operation for operation in plan['passes']))
        self.assertNotIn('source:', graph.dump_plan(plan))

    def test_numeric_plan_keeps_the_ray_tracing_record(self):
        plan = self.compile()
        package = {'plans': [plan], 'recipes': [{'technique': ray.TECHNIQUE, 'ray_programs': [['SceneInfo']]}]}
        _, _, records, _ = execution.lower_plan(package, 'Default')
        self.assertEqual(['RayTracing'], [record['Program'] for record in records])
        self.assertEqual([0], [record['RayProgram'] for record in records])
        self.assertEqual([2], [record['AccumulationSamples'] for record in records])
        self.assertEqual([1.0], [record['ToneMappingExposure'] for record in records])

    def test_generic_compute_without_scene_keeps_the_capability_error(self):
        info = self.node('info')
        info['inputs'] = [port for port in info['inputs'] if port['type'] != 'Scene']
        self.configuration['edges'] = [edge for edge in self.configuration['edges'] if edge['to'] != 'info.scene']
        info['state'] = {'group_size': [1, 1, 1]}
        info['invocation'] = {'dimensions': [96, 64, 1]}
        error = self.fails('Capability', 'without a Scene input')
        self.assertIn('Add a Scene input', error.details['repair'])

    def test_generic_compute_drafts_still_require_explicit_group_and_dimensions(self):
        info = self.node('info')
        info['inputs'] = [port for port in info['inputs'] if port['type'] != 'Scene']
        self.configuration['edges'] = [edge for edge in self.configuration['edges'] if edge['to'] != 'info.scene']
        with self.assertRaisesRegex(ToolingError, 'group_size'):
            graph.canonical_asset(self.document)

    def test_ports_follow_the_shared_ray_contract(self):
        cases = {
            'missing view': (lambda node: node['inputs'].remove(next(p for p in node['inputs'] if p['type'] == 'View')),
                             'IncompletePipeline', 'exactly one View input'),
            'extra value input': (lambda node: node['inputs'].append({'id': 'roughness', 'type': 'Float32', 'required': False}),
                                  'Capability', 'Unsupported scene compute pipeline inputs'),
            'color load': (lambda node: node['outputs'][0].update(load='Load'),
                           'Capability', 'scene compute output must Clear/Store'),
        }
        original = deepcopy(self.document)
        for name, (change, code, pattern) in cases.items():
            with self.subTest(name):
                self.document = deepcopy(original)
                self.configuration = self.document['configurations'][0]
                info = self.node('info')
                change(info)
                if name == 'missing view':
                    self.configuration['edges'] = [e for e in self.configuration['edges'] if e['to'] != 'info.view']
                self.fails(code, pattern)

    def test_scene_compute_requires_its_compute_program(self):
        self.node('info')['shaders'] = []
        error = self.fails('IncompletePipeline', 'missing its compute shader')
        self.assertEqual('shaders', error.target['field'])

    def test_launch_size_preserves_explicit_dimensions_in_the_numeric_plan(self):
        info = self.node('info')
        for dimensions, expected in (('ColorTarget', [96, 64, 1]), ([32, 32, 1], [32, 32, 1])):
            with self.subTest(dimensions=dimensions):
                info['invocation']['dimensions'] = dimensions
                plan = self.compile()
                member = next(p for p in plan['passes'] if p['id'] == 'Main/info')
                self.assertEqual(expected, member['dimensions'])
                package = {'plans': [plan], 'recipes': [{'technique': ray.TECHNIQUE, 'ray_programs': [['SceneInfo']]}]}
                _, resources, passes, _ = execution.lower_plan(package, 'Default')
                self.assertEqual((96, 64), (resources[passes[0]['Color']]['Width'], resources[passes[0]['Color']]['Height']))
                fixed_size = (0, 0) if dimensions == 'ColorTarget' else tuple(expected[:2])
                self.assertEqual(fixed_size, (passes[0].get('ImageLaunchWidth', 0), passes[0].get('ImageLaunchHeight', 0)))
        info['invocation']['dimensions'] = [32, 32, 2]
        self.assertEqual('invocation.dimensions', self.fails('Capability', '2D ray launch').target['field'])

    def test_group_size_is_the_wrapper_workgroup(self):
        info = self.node('info')
        info['state'] = {'group_size': list(compute.GROUP_SIZE)}
        self.compile()
        info['state'] = {'group_size': [8, 8, 1]}
        self.compile()
        info['state'] = {'group_size': [32, 2, 1]}
        before = graph.canonical_asset(self.document)
        error = self.fails('Capability', 'support')
        self.assertEqual('state.group_size', error.target['field'])
        self.assertEqual('[[64, 1, 1], [8, 8, 1]]', error.details['expected'])
        self.assertIn('Clear group_size', error.details['repair'])
        self.assertEqual(before, self.path.read_bytes())
        for state in ({'group_size': [0, 1, 1]}, {'max_recursion': 1}):
            with self.subTest(state=state):
                info['state'] = state
                with self.assertRaises(ToolingError):
                    graph.canonical_asset(self.document)

    def test_shader_bundle_inherits_one_override_and_rejects_conflicts(self):
        self.chain_compute_passes(2)
        self.node('pass0')['state'] = {'group_size': [8, 8, 1]}
        plan = self.compile()
        profiles = ray.group_profiles([plan], {}, build)
        self.assertTrue(profiles)
        self.assertTrue(all(profile['workgroup'] == [8, 8, 1] for profile in profiles))
        self.node('pass1')['state'] = {'group_size': [64, 1, 1]}
        with self.assertRaisesRegex(ToolingError, 'one workgroup shape'):
            ray.group_profiles([self.compile()], {}, build)

    def test_post_processing_accepts_compute_producers(self):
        self.configuration['nodes'].append({'id': 'denoise', 'kind': 'Denoise', 'quality': 'Balanced'})
        edges = [edge for edge in self.configuration['edges'] if edge['to'] != 'tonemap.color']
        edges += [{'from': 'accumulate.color', 'to': 'denoise.color'}, {'from': 'denoise.color', 'to': 'tonemap.color'}]
        self.configuration['edges'] = edges
        member = next(operation for operation in self.compile()['passes'] if operation['id'] == 'Main/info')
        self.assertEqual({'id': 'Main/denoise', 'quality': 'Balanced'}, member['denoising'])
        self.assertIn('tone_mapping', member)

    def chain_compute_passes(self, count):
        """Replace the single pass by `count` consecutive scene compute passes on one color target."""
        info = self.node('info')
        nodes = [node for node in self.configuration['nodes'] if node['id'] != 'info']
        edges = [edge for edge in self.configuration['edges'] if not edge['to'].startswith('info.') and
                 not edge['from'].startswith('info.')]
        previous = 'color.texture'
        for index in range(count):
            node = deepcopy(info)
            node['id'] = f'pass{index}'
            nodes.append(node)
            edges += [{'from': 'scene.scene', 'to': node['id'] + '.scene'},
                      {'from': 'camera.view', 'to': node['id'] + '.view'},
                      {'from': previous, 'to': node['id'] + '.color'}]
            previous = node['id'] + '.color'
        edges.append({'from': previous, 'to': 'accumulate.color'})
        self.configuration['nodes'] = nodes
        self.configuration['edges'] = edges

    def test_ray_pass_limit_counts_compute_members(self):
        for count, admitted in ((ray.MAX_RAY_PASSES, True), (ray.MAX_RAY_PASSES + 1, False)):
            with self.subTest(count=count):
                self.chain_compute_passes(count)
                plan = self.compile()
                package = {'plans': [plan], 'recipes': [{'technique': ray.TECHNIQUE, 'ray_programs': [['SceneInfo']]}]}
                if admitted:
                    _, _, records, _ = execution.lower_plan(package, 'Default')
                    self.assertEqual(count, len(records))
                else:
                    with self.assertRaisesRegex(ToolingError, f'at most {ray.MAX_RAY_PASSES} triangle ray passes'):
                        execution.lower_plan(package, 'Default')
                self.setUp()


class MixedSequenceTests(SceneComputeFixture):
    fixture = COMPUTE_MIXED

    def test_compute_and_ray_members_share_one_ordered_sequence(self):
        plan = self.compile()
        members = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual(['Main/primary', 'Main/shade'], [operation['id'] for operation in members])
        self.assertEqual([compute.SOURCE_KIND, None], [operation.get('source_kind') for operation in members])
        self.assertEqual([(0, 1), (1, 2)], [(member['persistent_buffers'][0]['input_version'],
                                             member['persistent_buffers'][0]['output_version']) for member in members])
        variants = sorted(ray.program_tuple(member['pipeline']) for member in members)
        self.assertEqual([('Primary',), ('Shade', 'Miss', 'Closest')], variants)
        package = {'plans': [plan], 'recipes': [{'technique': ray.TECHNIQUE, 'ray_programs': [list(v) for v in variants]}]}
        _, _, records, _ = execution.lower_plan(package, 'Default')
        self.assertEqual([0, 1], [record['RayProgram'] for record in records])
        self.assertTrue(all(record['Buffer0'] != execution.ABSENT for record in records))

    def test_profiles_force_the_persistent_wrapper_for_compute_members(self):
        technique = {'scene_interface': {'version': 1, 'surface_queries': 1, 'visibility_queries': 0}}
        for fixture in (COMPUTE_MIXED, SCENE_COMPUTE):
            with self.subTest(fixture=fixture.name):
                plan = graph.compile_graph(fixture / 'main.lurender.json')
                profiles = ray.group_profiles([plan], technique, build)
                self.assertEqual([True], [profile['persistent'] for profile in profiles])

    def test_structured_buffer_inputs_are_rejected_naming_buffer(self):
        hits = self.node('hits')
        hits.pop('bytes')
        hits.update(kind='StructuredBuffer', stride=16, count=1)
        error = self.fails('Capability', 'replace the StructuredBuffer with a Buffer node')
        self.assertIn('Buffer node', error.details['repair'])
        self.assertEqual('primary', error.location['node'])


class ManifestTests(unittest.TestCase):
    def manifest(self, fixture):
        text = (fixture / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["metal"]')
        return json.loads(text)

    def test_compute_programs_require_the_kernel_signature_and_no_bindings(self):
        build.validate_manifest(self.manifest(SCENE_COMPUTE))
        for field, value in (('input', 'Ray'), ('output', 'ScenePayload'),
                             ('bindings', [{'id': 'data', 'schema': 'RasterVarying', 'slot': 0}])):
            with self.subTest(field=field):
                manifest = self.manifest(SCENE_COMPUTE)
                next(program for program in manifest['programs'] if program['stage'] == 'compute')[field] = value
                with self.assertRaises(ToolingError):
                    build.validate_manifest(manifest)

    def test_ray_technique_default_callbacks_are_all_or_none(self):
        manifest = self.manifest(COMPUTE_MIXED)
        build.validate_manifest(manifest)
        technique = next(item for item in manifest['techniques'] if item['id'] == ray.TECHNIQUE)
        del technique['miss']
        with self.assertRaisesRegex(ToolingError, 'all three default ray callbacks'):
            build.validate_manifest(manifest)
        for stage in ('ray_generation', 'closest_hit'):
            del technique[stage]
        build.validate_manifest(manifest)
        del technique['scene_interface']
        with self.assertRaises(ToolingError):
            build.validate_manifest(manifest)

    def test_a_technique_without_callbacks_needs_a_node_owned_pass(self):
        technique = {'scene_interface': {'version': 1, 'surface_queries': 1, 'visibility_queries': 0}}
        plan = graph.compile_graph(SCENE_COMPUTE / 'main.lurender.json', configuration='Raster')
        with self.assertRaisesRegex(ToolingError, 'without default callbacks'):
            ray.group_profiles([plan], technique, build)

    def test_default_callbacks_without_a_ray_pass_link_no_visibility_inputs(self):
        # A route without ray passes links the default callbacks, which no visibility pass dispatches.
        technique = {'ray_generation': 'Generate', 'miss': 'Miss', 'closest_hit': 'Hit',
                     'scene_interface': {'version': 1, 'surface_queries': 1, 'visibility_queries': 0,
                                         'visibility_buffer': True}}
        plan = graph.compile_graph(SCENE_COMPUTE / 'main.lurender.json', configuration='Raster')
        profiles = ray.group_profiles([plan], technique, build)
        self.assertEqual([(False, True, ray.COMPUTE_ID)],
                         [(profile['visibility_buffer'], profile['native_ray_queries'], profile['compute'])
                          for profile in profiles])


@unittest.skipUnless(all(os.environ.get(name) for name in NATIVE_TOOLS), 'requires pinned native shader tools')
class NativeSceneComputeTests(unittest.TestCase):
    def test_world_record_rebuild_changes_identity_and_rolls_back_invalid_layout(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'source'
            output = root / 'build'
            prepare = runpy.run_path(str(ROOT / 'tests/sdk_consumer/world_records/prepare.py'))['prepare']
            prepare(source, ['metal'])
            declaration = source / 'main_shaders/records.luslh'
            original = declaration.read_text()

            def compile_records():
                result = build.build_package(source / 'main.lushader.json', output,
                                             helper=os.environ['LUDUS_RG1_HELPER'],
                                             compiler=os.environ['LUDUS_RG1_SLANG'],
                                             spirv_cross=os.environ['LUDUS_RG1_CROSS'])
                package = Path(result['package'])
                runtime = execution.emit_runtime(package, root / 'World.h', name='World')
                return package, runtime['interface_identity']

            old, identity = compile_records()
            _, wrapper = find_ray_compute(old, 'main_shaders/shade.lusl.slang', profile='metal')
            self.assertIn('record.CoveredDirectionWorld[2] = asfloat(Words[((index * 12u) + 8u + 2u)', wrapper)
            self.assertIn('record.Sign = asint(Words[((index * 4u) + 3u + 0u)', wrapper)
            accepted = [output / 'current.json', root / 'World.h']
            before = [file.read_bytes() for file in accepted]
            declaration.write_text(original.replace('int32 Sign;', 'int32 Sign; KnifeEdgeData Extra;'))
            with self.assertRaisesRegex(ToolingError, 'Extra.*scalar or vector'):
                compile_records()
            self.assertEqual(before, [file.read_bytes() for file in accepted])
            # A reorder preserves stride and every type. The old host must still reject the replacement.
            declaration.write_text(original.replace('    float32x3 OriginWorld;\n    float32x3 DirectionWorld;',
                                                    '    float32x3 DirectionWorld;\n    float32x3 OriginWorld;'))
            new, changed = compile_records()
            self.assertNotEqual(identity, changed)
            diff = render_graph_authoring.compare_packages(old, new)
            self.assertEqual(diff['cpu_interface'], 'RestartRequired')
            self.assertEqual(diff['world_record_changes'], [{'configuration': 'Default', 'resource': 'Main/hits'}])
            declaration.write_text(original)
            self.assertEqual(compile_records(), (old, identity))


    def build(self, fixture, root, kernel_source, *, native_output=None, image_launch=None, lit_consumer=False):
        """Build fixture and return its package, ray recipe and wrapper for the kernel compiled from kernel_source."""
        source = root / fixture.name
        shutil.copytree(fixture, source)
        manifest = source / 'main.lushader.json'
        manifest.write_text((source / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["metal","wgsl"]'))
        if native_output is not None:
            path = source / 'main.lurender.json'
            document = json.loads(path.read_text())
            config = next(config for config in document['configurations'] if config['id'] == 'ColorInput')
            producer = next(node for node in config['nodes'] if node['id'] == 'utd')
            producer['invocation'].pop('traversal')
            producer['invocation']['type'] = 'RayTracing'
            if lit_consumer:
                next(row for row in producer['shaders'] if row['stage'] == 'ray_generation')['program'] = 'TraceDiffraction'
            if native_output == 'matched_storage':
                producer['invocation']['dimensions'] = 'ColorTarget'
            if native_output == 'image':
                producer['invocation'].pop('storage_texture')
                producer['outputs'][0]['load'] = 'Clear'
                shader = source / kernel_source
                callbacks = shader.read_text().split('void DiffractionMiss', 1)[1]
                shader.write_text('float3 ProduceDiffraction(SceneContext scene, RayLaunch launch, '
                                  'inout RayQueryContext queries, ProduceDiffractionResources resources) '
                                  '{ return float3(1, 0, 0); }\n'
                                  'void DiffractionMiss' + callbacks)
            path.write_bytes(graph.canonical_asset(document))
        if lit_consumer:
            value = json.loads(manifest.read_text())
            next(item for item in value['programs'] if item['id'] == 'ProduceDiffraction')['id'] = 'TraceDiffraction'
            technique = next(item for item in value['techniques'] if item['id'] == ray.TECHNIQUE)
            technique['scene_interface']['polygonal_light_sampling'] = True
            manifest.write_text(json.dumps(value))
            shader = source / 'main_shaders/read_diffraction.slang'
            original = shader.read_text()
            lit = original.replace('return diffraction.bgr;',
                                   'return diffraction.bgr * LookupSpecularLtc(0.5, float3(0, 0, 1), float3(0.04)).Norm;')
            self.assertNotEqual(original, lit)
            shader.write_text(lit)
        if image_launch is not None:
            path = source / 'main.lurender.json'
            document = json.loads(path.read_text())
            node = next(node for node in document['configurations'][0]['nodes'] if node['kind'] == 'ComputePipeline')
            node['invocation']['dimensions'] = image_launch
            path.write_bytes(graph.canonical_asset(document))
        result = build.build_package(manifest, root / (fixture.name + '-build'), helper=os.environ['LUDUS_RG1_HELPER'],
                                     compiler=os.environ['LUDUS_RG1_SLANG'], spirv_cross=os.environ['LUDUS_RG1_CROSS'])
        package = Path(result['package'])
        recipe, wrapper = find_ray_compute(package, kernel_source)
        return package, recipe, wrapper

    @staticmethod
    def cases(wrapper, callback_arguments):
        """Return the case labels of the pass-index switch that dispatches one callback kind."""
        match = re.search(r'switch \(GetGraphPassIndex\(\)\) \{\n((?:case \d+: [^\n]*' + re.escape(callback_arguments) +
                          r'[^\n]*\n)*)default:', wrapper)
        return re.findall(r'case (\d+):', match[1]) if match else None

    def test_shared_buffer_stride_is_available_when_callback_compilation_fails(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'source'
            shutil.copytree(SCENE_COMPUTE, source)
            graph_path = source / 'main.lurender.json'
            document = json.loads(graph_path.read_text())
            configuration = next(item for item in document['configurations'] if item['id'] == 'WorkItems')
            buffer = next(node for node in configuration['nodes'] if node['id'] == 'hits')
            header = 'main_shaders/edge_table.slang'
            buffer['shader_struct'] = {'source': header, 'type': 'EdgeTable', 'count': 3}
            graph_path.write_bytes(graph.canonical_asset(document))
            manifest = source / 'main.lushader.json'
            manifest.write_text((source / 'main.lushader.json.in').read_text().replace(
                '@RG2_TEST_PROFILES@', '["metal"]'))
            shader = source / 'main_shaders/work_items.slang'
            shader.write_text('#include "edge_table.slang"\n' + shader.read_text()
                              + '\nuint Broken() { return undefinedIdentifier; }\n')
            options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'])
            output = Path(temporary) / 'build'
            (source / header).write_text('struct EdgeTable { uint Count; };\n')
            with self.assertRaisesRegex(ToolingError, 'undefinedIdentifier'):
                build.build_package(manifest, output, **options, spirv_cross=os.environ['LUDUS_RG1_CROSS'])
            self.assertEqual(4, build.inspect_buffer_stride(manifest, header, 'EdgeTable', root=source, **options))
            (source / header).write_text('struct EdgeTable { uint4 Header; uint4 Edges[2]; };\n')
            self.assertEqual(48, build.inspect_buffer_stride(manifest, header, 'EdgeTable', root=source, **options))
            with self.assertRaisesRegex(ToolingError, 'MissingRecord'):
                build.inspect_buffer_stride(manifest, header, 'MissingRecord', root=source, **options)
            self.assertFalse((output / 'current.json').exists())

    def test_ordered_buffer_capacity_tracks_shared_slang_struct(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'source'
            shutil.copytree(SCENE_COMPUTE, source)
            graph_path = source / 'main.lurender.json'
            document = json.loads(graph_path.read_text())
            configuration = next(item for item in document['configurations'] if item['id'] == 'WorkItems')
            buffer = next(node for node in configuration['nodes'] if node['id'] == 'hits')
            header = 'main_shaders/edge_table.slang'
            buffer['shader_struct'] = {'source': header, 'type': 'EdgeTable', 'count': 1}
            graph_path.write_bytes(graph.canonical_asset(document))
            pending = graph.compile_graph(graph_path, configuration='WorkItems')
            self.assertIn('size resolved by Build Graph', graph.dump_plan(pending))
            manifest = source / 'main.lushader.json'
            manifest.write_text((source / 'main.lushader.json.in').read_text().replace(
                '@RG2_TEST_PROFILES@', '["metal"]'))
            shader = source / 'main_shaders/work_items.slang'
            # This layout test replaces WorkItemRecord with unrelated types, including
            # a single scalar. Keep its callbacks independent of the selected record.
            original = ''.join(f'float3 {function}(SceneContext scene, RayLaunch launch, '
                               'inout RayQueryContext queries) { return float3(0); }\n'
                               for function in ('TraceWorkItems', 'ResolveWorkItems'))
            options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                           spirv_cross=os.environ['LUDUS_RG1_CROSS'])
            output = Path(temporary) / 'build'
            inline_source = 'main_shaders/work_items.slang'
            # Preview an inline struct while the Buffer is still sized in fixed bytes.
            record = buffer.pop('shader_struct')
            buffer['bytes'] = 16
            graph_path.write_bytes(graph.canonical_asset(document))
            shader.write_text('struct EdgeTable { uint4 Header; uint4 Edges[2]; };\n' + original)
            self.assertEqual(48, build.inspect_buffer_stride(
                manifest, inline_source, 'EdgeTable', root=source,
                helper=options['helper'], compiler=options['compiler']))
            del buffer['bytes']
            buffer['shader_struct'] = {**record, 'source': inline_source}
            graph_path.write_bytes(graph.canonical_asset(document))
            inline = build.build_package(manifest, output, **options)
            self.assertIn({'node': 'hits', 'graph': 'main.lurender.json', 'configuration': 'WorkItems',
                           'stride': 48, 'bytes': 48}, inline['shader_buffer_layouts'])
            shader.write_text(original)
            buffer['shader_struct']['source'] = header
            graph_path.write_bytes(graph.canonical_asset(document))
            with self.assertRaisesRegex(ToolingError, "quoted #include for shared file 'main_shaders/edge_table.slang'"):
                build.build_package(manifest, output, **options)
            shader.write_text('#include "edge_table.slang"\n' + original)
            for count in (256, 16):
                (source / header).write_text(
                    '#pragma once\nstruct EdgeRecord { float4 BeginWorldAndLength; float4 EndWorldAndCumulativeLength; };\n'
                    f'struct EdgeTable {{ uint4 Header; EdgeRecord Edges[{count}]; }};\n')
                built = build.build_package(manifest, output, **options)
                package = Path(built['package'])
                descriptor = json.loads((package / 'package.json').read_text())
                plan = next(plan for plan in descriptor['plans'] if plan['configuration'] == 'WorkItems')
                resource = plan['resources']['Main/hits']
                expected = 16 + count * 32
                self.assertEqual(expected, resource['shader_struct']['stride'])
                self.assertEqual([expected, 1], resource['extent'])
                self.assertEqual([0, 0], [entry['persistent_buffers'][0]['slot'] for entry in plan['passes']
                                          if entry['kind'] == 'RayTracing'])
                _, resources, _, _ = execution.lower_plan(descriptor, 'WorkItems')
                self.assertIn(expected, [entry['Width'] for entry in resources if entry['Kind'] == 'Buffer'])
                self.assertIn({'node': 'hits', 'graph': 'main.lurender.json', 'configuration': 'WorkItems',
                               'stride': expected, 'bytes': expected}, built['shader_buffer_layouts'])
            buffer['shader_struct']['count'] = 3
            graph_path.write_bytes(graph.canonical_asset(document))
            (source / header).write_text('struct EdgeTable { uint Count; };\n')
            built = build.build_package(manifest, output, **options)
            self.assertIn({'node': 'hits', 'graph': 'main.lurender.json', 'configuration': 'WorkItems',
                           'stride': 4, 'bytes': 16}, built['shader_buffer_layouts'])
            accepted_pointer = (output / 'current.json').read_bytes()
            (source / header).write_text('struct RenamedEdgeTable { uint4 Header; };\n')
            with self.assertRaisesRegex(ToolingError, 'EdgeTable'):
                build.build_package(manifest, output, **options)
            self.assertEqual(accepted_pointer, (output / 'current.json').read_bytes())

    def check_resource_completion(self, context, server, language, text,
                                  expression='Edge edge = resources.', expected=('Edges', 'Scratch')):
        from test_shader_context import ShaderLanguagePeer
        from urllib.parse import unquote, urlparse

        workspace = Path(unquote(urlparse(context['uri']).path)).parents[1]
        peer = ShaderLanguagePeer(server, workspace, context.get('server_arguments', ()))
        try:
            before = text[:text.index(expression) + len(expression)]
            peer.notify('textDocument/didOpen', {'textDocument': {
                'uri': context['uri'], 'languageId': language, 'version': 1, 'text': text}})
            completion = peer.call('textDocument/completion', {
                'textDocument': {'uri': context['uri']},
                'position': {'line': before.count('\n'), 'character': len(before.rsplit('\n', 1)[-1])}})
            items = completion if isinstance(completion, list) else completion.get('items', [])
            self.assertTrue(set(expected) <= {item['label'] for item in items})
        finally:
            peer.close()

    def stage_external_inputs(self, root, profiles):
        source = root / 'source'
        runpy.run_path(str(ROOT / 'tests/sdk_consumer/external_inputs/prepare.py'))['prepare'](source, profiles)
        return source / 'main.lushader.json', dict(
            helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
            spirv_cross=os.environ['LUDUS_RG1_CROSS'], validator=os.environ.get('LUDUS_RG1_VALIDATOR'))

    def test_external_input_members_complete_in_both_languages(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest_path, options = self.stage_external_inputs(root, ['metal'])
            tools = {name: options[name] for name in ('helper', 'compiler')}
            members = ('HasProvider', 'GetActiveCount', 'GetCount', 'Load', 'LoadWord', 'GetByteSize')
            shader = manifest_path.parent / 'main_shaders/directions.lusl'
            context = shader_context.export_context(manifest_path, root / 'editor', 'main_shaders/directions.lusl', **tools)
            expected = {'name': 'Edges', 'type': 'KnifeEdgeData', 'writable': False, 'byte_access': True, 'external': True}
            self.assertEqual([expected], context['resources'][0]['fields'])
            text = shader.read_text().replace('KnifeEdgeData edge = resources.Edges.Load(index);',
                                              'KnifeEdgeData edge = resources.Edges.')
            self.check_resource_completion(context, build.language.find_luslc(options['helper']), 'lusl', text,
                                           'KnifeEdgeData edge = resources.Edges.', members)
            # The same port from a Slang consumer.
            manifest = json.loads(manifest_path.read_text())
            next(row for row in manifest['programs'] if row['id'] == 'Directions')['source'] = 'main_shaders/directions.slang'
            manifest_path.write_text(json.dumps(manifest))
            consumer = ('float3 ShadeDirections(SceneContext scene, RayLaunch launch, inout RayQueryContext queries,\n'
                        '                       ShadeDirectionsResources resources)\n{\n'
                        '    return resources.Edges.Load(0).DirectionWorld;\n}\n')
            shader.with_suffix('.slang').write_text(consumer)
            context = shader_context.export_context(manifest_path, root / 'editor', 'main_shaders/directions.slang', **tools)
            self.assertEqual([expected], context['resources'][0]['fields'])
            slangd = Path(options['compiler']).with_name('slangd.exe' if os.name == 'nt' else 'slangd')
            if slangd.is_file():
                text = (context['prefix'] + consumer.replace('resources.Edges.Load(0).DirectionWorld', 'resources.Edges.') +
                        context['suffix'])
                self.check_resource_completion(context, slangd, 'slang', text, 'return resources.Edges.', members)

    def test_external_input_cook_shares_layouts_and_bounds_every_target(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest_path, options = self.stage_external_inputs(root, ['metal'])
            package = Path(build.build_package(manifest_path, root / 'build', **options)['package'])
            contents = {name: execution._runtime_contents(package, name) for name in ('Directions', 'Probe', 'Pair')}
            rows = {name: value['external_inputs'] for name, value in contents.items()}
            self.assertEqual(rows['Directions'], rows['Probe'])
            self.assertEqual(rows['Directions'][0], rows['Pair'][0])
            self.assertNotEqual(rows['Pair'][0]['keys'], rows['Pair'][1]['keys'])
            # A running host admits every configuration, whatever external records it was compiled with.
            self.assertEqual(1, len({value['interface_identity'] for value in contents.values()}))
            cooked = root / 'Directions.lurgrt'
            execution.cook_runtime(package, cooked, configuration='Directions')
            self.assertEqual(execution.EXTERNAL_INPUT_PACKAGE_VERSION, struct_module.unpack_from('<I', cooked.read_bytes(), 4)[0])

    def test_reflected_layout_matches_the_external_input_of_the_built_graph(self):
        """The Editor packs records from the reflected draft, so its keys must be the ones that the package compares."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest_path, options = self.stage_external_inputs(root, ['metal'])
            package = Path(build.build_package(manifest_path, root / 'build', **options)['package'])
            expected = execution._runtime_contents(package, 'Pair')['external_inputs']
            tools = {name: options[name] for name in ('helper', 'compiler')}
            inspect = lambda type_name: build.inspect_buffer_layout(
                manifest_path, 'main_shaders/records.luslh', type_name, root=manifest_path.parent, **tools)
            for row, type_name in zip(expected, ('KnifeEdgeData', 'Measurement'), strict=True):
                with self.subTest(type_name=type_name):
                    layout = inspect(type_name)
                    self.assertEqual(row['stride'], layout['stride'])
                    self.assertEqual(row['keys']['metal'], layout['world_data']['keys']['metal'])
                    self.assertEqual(set(execution.TARGET_CODES), set(layout['world_data']['keys']))
            self.assertEqual([('SampleUv', 'float32', 2), ('Index', 'uint32', 1), ('Sign', 'int32', 1)],
                             [(field['name'], field['scalar'], field['lanes']) for field in layout['world_data']['fields']])
            # A struct that records cannot fill still has a stride, and says what to change.
            header = manifest_path.parent / 'main_shaders/records.luslh'
            header.write_text(header.read_text() + '\nstruct Nested\n{\n    Measurement Inner;\n};\n')
            nested = inspect('Nested')
            self.assertGreater(nested['stride'], 0)
            self.assertIn('Nested', nested['world_data']['problem'])
            self.assertNotIn('keys', nested['world_data'])

    def test_webgpu_admits_one_external_input_per_pass(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest_path, options = self.stage_external_inputs(root, ['wgsl'])
            build.build_package(manifest_path, root / 'build', **options)
            accepted = (root / 'build/current.json').read_bytes()
            # The fixture omits Pair for WebGPU, so restore it from another profile's graph.
            other, _ = self.stage_external_inputs(root / 'pair', ['metal'])
            for name in ('main.lurender.json', 'main.lushader.json', 'main_shaders/pair.lusl'):
                shutil.copyfile(other.parent / name, manifest_path.parent / name)
            manifest = json.loads(manifest_path.read_text())
            manifest['profiles'] = ['wgsl']
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ToolingError, 'WebGPU guarantees 8 per stage'):
                build.build_package(manifest_path, root / 'build', **options)
            self.assertEqual(accepted, (root / 'build/current.json').read_bytes())

    def test_lusl_typed_array_element_access_uses_reflected_edge_table_layout(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            shutil.copytree(COMPUTE_MIXED, source)
            graph_path = source / 'main.lurender.json'
            document = json.loads(graph_path.read_text())
            configuration = document['configurations'][0]
            nodes = {node['id']: node for node in configuration['nodes']}
            nodes['hits'].pop('bytes')
            nodes['hits']['shader_struct'] = {'source': 'main_shaders/edges.luslh', 'type': 'EdgesData', 'count': 1}
            nodes['shade']['outputs'] = [port for port in nodes['shade']['outputs'] if port['id'] != 'hits']
            graph_path.write_bytes(graph.canonical_asset(document))
            manifest_path = source / 'main.lushader.json'
            validator = os.environ.get('LUDUS_RG1_VALIDATOR')
            profiles = ['metal', 'spirv'] if validator else ['metal']
            manifest = json.loads((source / 'main.lushader.json.in').read_text().replace(
                '@RG2_TEST_PROFILES@', json.dumps(profiles)))
            for program in manifest['programs']:
                if program['id'] in ('Primary', 'Shade'):
                    program['source'] = program['source'].replace('.slang', '.lusl')
            manifest_path.write_text(json.dumps(manifest))
            shaders = source / 'main_shaders'
            (shaders / 'edges.luslh').write_text(
                '#pragma once\n'
                'static const uint32 MAX_EDGE_COUNT = 256;\n'
                'struct Edge { float32x4 Begin; float32x3 End; float32 Weight; };\n'
                'struct EdgesData { uint32 EdgesCount; float32 TotalWeight; Edge Edges[MAX_EDGE_COUNT]; };\n')
            includes = '#include "scene_shader.luslh"\n#include "graph_resources.luslh"\n'
            producer = (
                includes +
                'float32x3 TracePrimary(in SceneContext scene, in RayLaunch launch, '
                'inout RayQueryContext queries, in TracePrimaryResources resources)\n'
                '{\n'
                '    Edge edge = resources.Hits.LoadEdges(0, 1);\n'
                '    edge.Weight = 9.0;\n'
                '    resources.Hits.StoreEdges(0, 1, edge);\n'
                '    return float32x3(0);\n'
                '}\n')
            (shaders / 'primary.lusl').write_text(producer)
            consumer = (
                includes +
                'float32x3 ShadeRecordedHit(in SceneContext scene, in RayLaunch launch, '
                'inout RayQueryContext queries, in ShadeRecordedHitResources resources)\n'
                '{\n'
                '    Edge edge = resources.Hits.LoadEdges(0, 1);\n'
                '    return float32x3(edge.Weight);\n'
                '}\n')
            shade = shaders / 'shade.lusl'
            shade.write_text(consumer)
            options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                           spirv_cross=os.environ['LUDUS_RG1_CROSS'], validator=validator)
            luslc = build.language.find_luslc(options['helper'])
            arrays = [{'name': 'Edges', 'element_type': 'Edge', 'capacity': 256}]
            for file, text, writable in (('primary', producer, True), ('shade', consumer, False)):
                with self.subTest(file=file):
                    context = shader_context.export_context(manifest_path, root / 'editor', f'main_shaders/{file}.lusl',
                                                            helper=options['helper'], compiler=options['compiler'])
                    field = context['resources'][0]['fields'][0]
                    self.assertEqual(arrays, field['record_arrays'])
                    self.assertEqual(writable, field['writable'])
                    unfinished = text.replace('resources.Hits.LoadEdges(0, 1)', 'resources.Hits.')
                    expected = ('LoadEdges', 'StoreEdges') if writable else ('LoadEdges',)
                    self.check_resource_completion(context, luslc, 'lusl', unfinished,
                                                   'Edge edge = resources.Hits.', expected)
            output = root / 'build'
            built = build.build_package(manifest_path, output, **options)
            self.assertIn({'node': 'hits', 'graph': 'main.lurender.json', 'configuration': configuration['id'],
                           'stride': 8208, 'bytes': 8208}, built['shader_buffer_layouts'])
            _, wrapper = find_ray_compute(Path(built['package']), 'main_shaders/primary.lusl.slang', profile='metal')
            self.assertIn('Edge LoadEdges(uint recordIndex, uint elementIndex)', wrapper)
            self.assertIn('void StoreEdges(uint recordIndex, uint elementIndex, Edge element)', wrapper)
            self.assertIn('recordIndex * 2052u + 4u + elementIndex * 8u', wrapper)
            self.assertEqual(1, wrapper.count('void StoreEdges('))
            accepted = (output / 'current.json').read_bytes()
            shade.write_text(consumer.replace('return float32x3', 'resources.Hits.StoreEdges(0, 1, edge); return float32x3'))
            with self.assertRaisesRegex(ToolingError, 'StoreEdges'):
                build.build_package(manifest_path, output, **options)
            self.assertEqual(accepted, (output / 'current.json').read_bytes())

    def test_native_edge_table_shares_the_cooked_buffer_between_passes(self):
        self.check_shared_native_edge_table('metal', is_hardware_reader=True)

    def test_ordered_compute_shares_one_native_edge_table_on_metal(self):
        self.check_shared_native_edge_table('metal')

    @unittest.skipUnless(os.environ.get('LUDUS_RG1_VALIDATOR'), 'requires pinned SPIR-V validator')
    def test_ordered_compute_shares_one_native_edge_table_on_vulkan(self):
        self.check_shared_native_edge_table('spirv')

    def test_ordered_compute_shares_one_native_edge_table_on_webgpu(self):
        self.check_shared_native_edge_table('wgsl')

    def test_ordered_compute_shares_native_edge_table_with_a_named_texture(self):
        self.check_shared_native_edge_table('metal', has_named_texture=True)

    def test_an_unscheduled_pass_keeps_its_record_and_texture_types(self):
        for access in ('Structured', 'PackedWords'):
            with self.subTest(access=access), tempfile.TemporaryDirectory() as temporary:
                source = Path(temporary) / 'source'
                shutil.copytree(COMPUTE_MIXED, source)
                graph_path = source / 'main.lurender.json'
                document = json.loads(graph_path.read_text())
                configuration = document['configurations'][0]
                nodes = {node['id']: node for node in configuration['nodes']}
                # No route from the output reaches this pass, but lowering checks its program.
                draft = json.loads(json.dumps(nodes['primary']))
                draft['id'] = 'draft'
                draft['shaders'][0]['program'] = 'Draft'
                draft['inputs'].append({'id': 'extent', 'type': 'ColorTexture', 'required': True})
                draft['outputs'].append({'id': 'extent', 'type': 'ColorTexture', 'target': 'extent', 'format': 'RGBA8Unorm',
                                         'load': 'Load', 'store': 'Store', 'access': 'ShaderReadWrite'})
                record = {'source': 'main_shaders/edges.luslh', 'type': 'EdgesData', 'count': 1, 'access': access}
                configuration['nodes'] += [draft, {'id': 'edges', 'kind': 'Buffer', 'shader_struct': record},
                                           {**nodes['color'], 'id': 'extent'}, {**nodes['color'], 'id': 'draftColor'}]
                configuration['edges'] += [
                    {'from': 'scene.scene', 'to': 'draft.scene'}, {'from': 'camera.view', 'to': 'draft.view'},
                    {'from': 'draftColor.texture', 'to': 'draft.color'}, {'from': 'edges.buffer', 'to': 'draft.hits'},
                    {'from': 'extent.texture', 'to': 'draft.extent'}]
                graph_path.write_bytes(graph.canonical_asset(document))
                manifest_path = source / 'main.lushader.json'
                manifest = json.loads((source / 'main.lushader.json.in').read_text().replace(
                    '@RG2_TEST_PROFILES@', json.dumps(['metal', 'wgsl'])))
                programs = {program['id']: program for program in manifest['programs']}
                programs['Primary']['source'] = programs['Primary']['source'].replace('.slang', '.lusl')
                manifest['programs'].append({**programs['Primary'], 'id': 'Draft', 'function': 'WriteEdges'})
                manifest_path.write_text(json.dumps(manifest))
                shaders = source / 'main_shaders'
                (shaders / 'edges.luslh').write_text(
                    '#pragma once\n'
                    'struct EdgesData { uint32 EdgesCount; float32 TotalWeight; uint32x2 Padding; };\n')
                write = ('resources.Hits[0].EdgesCount = 1;' if access == 'Structured' else
                         'EdgesData edges = resources.Hits.Load(0); edges.EdgesCount = 1; resources.Hits.Store(0, edges);')
                (shaders / 'primary.lusl').write_text('''#include "scene_shader.luslh"
#include "graph_resources.luslh"

float32x3 TracePrimary(in SceneContext scene, in RayLaunch launch, inout RayQueryContext queries,
                       in TracePrimaryResources resources)
{
    resources.Hits.Store(0, uint32x4(1));
    return float32x3(0);
}

float32x3 WriteEdges(in SceneContext scene, in RayLaunch launch, inout RayQueryContext queries,
                     in WriteEdgesResources resources)
{
    ''' + write + '''
    resources.Extent.Store(uint32x2(0), float32x4(1.0));
    return float32x3(0);
}
''')
                options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                               spirv_cross=os.environ['LUDUS_RG1_CROSS'])
                built = build.build_package(manifest_path, Path(temporary) / 'build', **options)
                contents = execution._runtime_contents(str(Path(built['package'])), configuration['id'])
                self.assertEqual(2, sum(entry.get('RayProgram') is not None for entry in contents['passes'][:2]))
                self.assertEqual(0, contents['native_record_stride'])
                # A diagnostic build links the saved generation again, including the unscheduled pass's lowered record.
                _, sources, saved, layouts = reload.ray_path_capture_sources(Path(temporary) / 'build')
                self.assertEqual({'main_shaders/edges.luslh'}, layouts)
                build.build_package(saved, Path(temporary) / 'capture', root=sources, ray_path_capture=True,
                                    saved_buffer_layouts=layouts, **options)

    def check_shared_native_edge_table(self, target, *, is_hardware_reader=False, has_named_texture=False):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            shutil.copytree(COMPUTE_MIXED, source)
            graph_path = source / 'main.lurender.json'
            document = json.loads(graph_path.read_text())
            configuration = document['configurations'][0]
            nodes = {node['id']: node for node in configuration['nodes']}
            nodes['hits'].pop('bytes')
            nodes['hits']['shader_struct'] = {
                'source': 'main_shaders/edges.luslh', 'type': 'EdgesData',
                'count': 1, 'access': 'Structured',
            }
            if is_hardware_reader:
                nodes['shade']['invocation']['type'] = 'RayTracing'
            if target == 'wgsl':
                for node in (nodes['primary'], nodes['shade']):
                    node['invocation']['traversal'] = 'ComputeBvh'
            nodes['shade']['outputs'] = [port for port in nodes['shade']['outputs'] if port['id'] != 'hits']
            if has_named_texture:
                name = 'diffraction'
                color = next(node for node in nodes.values() if node['kind'] == 'Target')
                configuration['nodes'].append({**color, 'id': name, 'extent': [8, 8]})
                writer = nodes['primary']
                writer['inputs'].append({'id': name, 'type': 'ColorTexture', 'required': True})
                writer['outputs'].append({'id': name, 'type': 'ColorTexture', 'target': name,
                                          'format': 'RGBA8Unorm', 'load': 'Load', 'store': 'Store',
                                          'access': 'ShaderReadWrite'})
                configuration['edges'].append({'from': f'{name}.texture', 'to': f'primary.{name}'})
            graph_path.write_bytes(graph.canonical_asset(document))
            manifest_path = source / 'main.lushader.json'
            profiles = {'metal': ['metal', 'wgsl'], 'spirv': ['metal', 'spirv', 'wgsl'], 'wgsl': ['wgsl']}[target]
            manifest = json.loads((source / 'main.lushader.json.in').read_text().replace(
                '@RG2_TEST_PROFILES@', json.dumps(['metal'] if has_named_texture else profiles)))
            for program in manifest['programs']:
                if program['id'] in ('Primary', 'Shade'):
                    program['source'] = program['source'].replace('.slang', '.lusl')
            manifest_path.write_text(json.dumps(manifest))
            shaders = source / 'main_shaders'
            (shaders / 'edges.luslh').write_text(
                '#pragma once\n'
                'static const uint32 MAX_EDGE_COUNT = 256;\n'
                'struct Edge { float32x4 Begin; float32x4 End; };\n'
                'struct EdgesData { uint32 EdgesCount; float32 TotalWeight; uint32x2 Padding; '
                'Edge Edges[MAX_EDGE_COUNT]; float32 Weights[MAX_EDGE_COUNT]; };\n')
            includes = '#include "scene_shader.luslh"\n#include "graph_resources.luslh"\n'
            (shaders / 'primary.lusl').write_text(includes + '''
float32x3 TracePrimary(in SceneContext scene, in RayLaunch launch,
                       inout RayQueryContext queries, in TracePrimaryResources resources)
{
    if (launch.PositionPixel.x == 0 && launch.PositionPixel.y == 0)
    {
        resources.Hits[0].Edges[0].Begin = float32x4(0.0, 1.0, 0.0, 0.0);
        resources.Hits[0].Weights[42] = 1.0;
    }
    return float32x3(0);
}
''')
            (shaders / 'shade.lusl').write_text(includes + '''
float32x3 ShadeRecordedHit(in SceneContext scene, in RayLaunch launch,
                           inout RayQueryContext queries, in ShadeRecordedHitResources resources)
{
    EdgesData edges = resources.Hits[0];
    Edge first = edges.Edges[0];
    uint32 index = SampleSceneWeightedIndex(queries <=> queries, weights = edges.Weights);
    return index == 42 ? first.Begin.xyz : float32x3(0);
}
''')
            options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                           spirv_cross=os.environ['LUDUS_RG1_CROSS'])
            if target == 'spirv':
                options['validator'] = os.environ['LUDUS_RG1_VALIDATOR']
            context = shader_context.export_context(manifest_path, root / 'editor', 'main_shaders/shade.lusl',
                                                    helper=options['helper'], compiler=options['compiler'])
            self.assertEqual({'name': 'Hits', 'type': 'StructuredBuffer<EdgesData>', 'writable': False,
                              'native_structured': True}, context['resources'][0]['fields'][0])
            built = build.build_package(manifest_path, root / 'build', **options)
            package = Path(built['package'])
            contents = execution._runtime_contents(str(package), configuration['id'])
            writer, reader = contents['passes'][:2]
            self.assertEqual(writer['Buffer1'], reader['Buffer1'])
            self.assertNotEqual(execution.ABSENT, writer['Buffer1'])
            self.assertEqual(9232, contents['resources'][writer['Buffer1']]['Width'])
            writer_entries = contents['artifacts'][('RayTracing', 'compute', target)]['descriptor']['interface']['entries']
            reader_role = 'NativeRayStages' if is_hardware_reader else 'RecordReadCompute'
            reader_artifact = contents['artifacts'][(reader_role, 'compute', target)]
            reader_entries = reader_artifact['descriptor']['interface']['entries']
            self.assertIn((7, 'StorageReadWrite', 9232),
                          [(entry['binding'], entry['kind'], entry['size']) for entry in writer_entries])
            self.assertIn((7, 'StorageRead', 9232),
                          [(entry['binding'], entry['kind'], entry['size']) for entry in reader_entries])
            if is_hardware_reader:
                metal = reader_artifact['bytes'].decode()
                self.assertRegex(metal, r'const EdgesData_\d+ device\* LudusPrivateGraphBuffer1_\d+ \[\[buffer\(7\)\]\]')
                self.assertNotRegex(metal, r'(?<!const )\bEdgesData_\d+ device\*')
            self.assertEqual(0 if is_hardware_reader else 1 << reader['RayProgram'], contents['record_reader_mask'])
            self.assertEqual(9232, contents['native_record_stride'])
            runtime = root / 'native-edges.lurgrt'
            execution.cook_runtime(package, runtime)
            # Named stages select a newer layout than the record and texture extensions.
            # Decode their payloads to verify each feature independently of version selection.
            from test_render_graph_authoring import parse_runtime
            parsed = parse_runtime(runtime.read_bytes())
            self.assertEqual(execution.PROGRAM_NAME_PACKAGE_VERSION, parsed['version'])
            self.assertEqual(9232, parsed['native_record_stride'])
            self.assertEqual(0 if is_hardware_reader else 1 << reader['RayProgram'], parsed['record_reader_mask'])
            self.assertTrue(any(stage['program_id'] for stage in parsed['stages']))
            if has_named_texture:
                self.assertEqual(writer['ShaderTextures'], list(parsed['shader_textures'][0][:1]))
                self.assertIn((ray.buffers.FIRST_TEXTURE_SLOT, 'StorageTexture2DReadWrite'),
                              [(entry['binding'], entry['kind']) for entry in writer_entries])

            if not is_hardware_reader:
                header = root / 'native-edges.h'
                execution.emit_runtime(package, header, configuration=configuration['id'])
                self.assertIn(f"result.RecordReaderMask = {1 << reader['RayProgram']};", header.read_text())
            if target == 'wgsl':
                fields = next(entry['fields'] for entry in reader_entries if entry['binding'] == 7)
                self.assertEqual([('EdgesCount', 0), ('TotalWeight', 4), ('Padding', 8),
                                  ('Edges', 16), ('Weights', 8208)],
                                 [(field['name'], field['offset']) for field in fields])
                self.assertEqual((256, 32), (fields[3]['count'], fields[3]['stride']))
                self.assertEqual((256, 4), (fields[4]['count'], fields[4]['stride']))
                self.assertEqual(['wgsl'], contents['package']['capability_profiles']['ray_tracing'])
                accepted = (root / 'build/current.json').read_bytes()
                nodes['shade']['invocation']['traversal'] = 'NativeQuery'
                graph_path.write_bytes(graph.canonical_asset(document))
                with self.assertRaisesRegex(ToolingError, 'WebGPU requires.*software traversal') as rejected:
                    build.build_package(manifest_path, root / 'build', **options)
                self.assertNotIn('Direct3D 12', str(rejected.exception))
                self.assertEqual(accepted, (root / 'build/current.json').read_bytes())
            if target == 'spirv':
                self.assertIn(('RecordReadCompute', 'compute', 'metal'), contents['artifacts'])
                schemas = [schema for schema in contents['package']['schemas'] if schema['id'] == 'RendererStatic']
                metal_stages = {key: item for key, item in contents['artifacts'].items() if key[2] != 'spirv'}
                interface = {'version': 2, 'scene_shader': 'SceneShaderInputsV1',
                             **execution._cpu_vertex_interface(schemas[0], metal_stages),
                             'uniform_schemas': contents['uniform_interface']}
                self.assertEqual(build.identity(interface), contents['interface_identity'])
            if is_hardware_reader:
                accepted = (root / 'build/current.json').read_bytes()
                layout = shaders / 'edges.luslh'
                layout.write_text(layout.read_text().replace('float32x4 Begin', 'float32x3 Begin'))
                writer = shaders / 'primary.lusl'
                writer.write_text(writer.read_text().replace('float32x4(0.0, 1.0, 0.0, 0.0)', 'float32x3(0.0, 1.0, 0.0)'))
                with self.assertRaisesRegex(ToolingError, r'Metal native structured buffer.*EdgesData\.Edges\[\]\.Begin') as failure:
                    build.build_package(manifest_path, root / 'build', **options)
                error = failure.exception
                self.assertIn('size 16 bytes. Expected offset 0 and size 12 bytes', error.message)
                self.assertIn('Use float4 in Slang or float32x4 in LUSL', error.message)
                self.assertEqual({'source': 'main_shaders/edges.luslh', 'line': 4}, error.location)
                self.assertEqual(error.location, error.diagnostics[0]['location'])
                self.assertEqual(accepted, (root / 'build/current.json').read_bytes())

    def test_named_edge_records_cross_compute_and_ray_passes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            shutil.copytree(COMPUTE_MIXED, source)
            graph_path = source / 'main.lurender.json'
            document = json.loads(graph_path.read_text())
            configuration = document['configurations'][0]
            nodes = {node['id']: node for node in configuration['nodes']}
            nodes['hits'].pop('bytes')
            nodes['hits']['shader_struct'] = {'source': 'main_shaders/edge.slang', 'type': 'Edge', 'count': 16}
            for identity in ('primary', 'shade'):
                next(port for port in nodes[identity]['inputs'] if port['id'] == 'hits')['id'] = 'edges'
                if identity == 'primary':
                    next(port for port in nodes[identity]['outputs'] if port['id'] == 'hits')['target'] = 'edges'
                else:
                    nodes[identity]['outputs'] = [port for port in nodes[identity]['outputs'] if port['id'] != 'hits']
            nodes['primary']['inputs'] = [port for port in nodes['primary']['inputs']
                                           if port['type'] in ('Scene', 'Buffer')]
            nodes['primary']['outputs'] = [port for port in nodes['primary']['outputs'] if port['type'] == 'Buffer']
            nodes['primary']['invocation'] = {'work_items': 16, 'traversal': 'ComputeBvh'}
            configuration['edges'] = [edge for edge in configuration['edges']
                                      if edge['to'] not in ('primary.view', 'primary.color')]
            for edge in configuration['edges']:
                if edge['to'] in ('primary.hits', 'shade.hits'):
                    edge['to'] = edge['to'].replace('.hits', '.edges')
                if edge['from'] == 'primary.color':
                    edge['from'] = 'color.texture'
            configuration['nodes'].append({'id': 'scratch', 'kind': 'Buffer', 'bytes': 16})
            nodes['shade']['inputs'].insert(0, {'id': 'scratch', 'type': 'Buffer', 'required': True})
            nodes['shade']['outputs'].append({'id': 'scratch', 'type': 'Buffer', 'target': 'scratch',
                                              'format': 'Bytes', 'load': 'Load', 'store': 'Store'})
            configuration['edges'].append({'from': 'scratch.buffer', 'to': 'shade.scratch'})
            graph_path.write_bytes(graph.canonical_asset(document))
            manifest_path = source / 'main.lushader.json'
            validator = os.environ.get('LUDUS_RG1_VALIDATOR')
            profiles = ['metal', 'spirv'] if validator else ['metal']
            manifest = json.loads((source / 'main.lushader.json.in').read_text().replace(
                '@RG2_TEST_PROFILES@', json.dumps(profiles)))
            manifest_path.write_text(json.dumps(manifest))
            shaders = source / 'main_shaders'
            (shaders / 'edge.slang').write_text(
                '#pragma once\nstruct Edge { float3 BeginWorld; float3 EndWorld; };\n')
            (shaders / 'primary.slang').write_text(
                'void StoreEndX(in GraphWritableEdgeView edges, uint index, float value) {\n'
                '    edges.StoreWord(index * 32 + 16, asuint(value));\n}\n'
                'float3 TracePrimary(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, '
                'TracePrimaryResources resources) {\n'
                '    uint index = launch.WorkItemIndex;\n'
                '    if (index >= resources.Edges.GetCount()) return float3(0);\n'
                '    Edge edge; edge.BeginWorld = float3(index); edge.EndWorld = float3(index + 1);\n'
                '    resources.Edges[index] = edge;\n'
                '    StoreEndX(resources.Edges, index, float(index + 2));\n'
                '    return float3(0);\n}\n')
            consumer = (
                'float3 ShadeRecordedHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, '
                'ShadeRecordedHitResources resources) {\n'
                '    Edge edge = resources.Edges[0];\n'
                '    if (resources.Edges.GetByteSize() < 32) return float3(0);\n'
                '    float endX = asfloat(resources.Edges.LoadWord(16));\n'
                '    return float3(endX, edge.EndWorld.yz) - edge.BeginWorld;\n}\n')
            shade = shaders / 'shade.slang'
            shade.write_text(consumer)
            options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                           spirv_cross=os.environ['LUDUS_RG1_CROSS'], validator=validator)
            legacy = ('float3 ShadeRecordedHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries) '
                      '{ return float3(0); }\n')
            shade.write_text(legacy)
            pending = shader_context.export_context(manifest_path, root / 'editor', 'main_shaders/shade.slang',
                                                    helper=options['helper'])['resources'][0]
            self.assertTrue(pending['needs_upgrade'])
            edges_api = {'name': 'Edges', 'type': 'Edge', 'writable': False, 'byte_access': True}
            self.assertEqual(edges_api, pending['fields'][0])
            self.assertEqual(legacy, shade.read_text())
            with self.assertRaisesRegex(ToolingError, 'Add Resource Access') as failure:
                build.build_package(manifest_path, root / 'build', **options)
            self.assertEqual('main_shaders/shade.slang', failure.exception.location['source'])
            self.assertEqual('add_buffer_access', failure.exception.location['repair'])
            shade.write_text(consumer)
            context = shader_context.export_context(manifest_path, root / 'editor', 'main_shaders/shade.slang',
                                                    helper=options['helper'])
            self.assertIn('GraphReadOnlyEdgeView Edges;', context['prefix'])
            self.assertEqual(edges_api, context['resources'][0]['fields'][0])
            self.assertIn('Layout-dependent accessors are placeholders', context['prefix'])
            self.assertIn('uint LoadWord(uint byteOffset)', context['prefix'])
            slangd = Path(options['compiler']).with_name('slangd.exe' if os.name == 'nt' else 'slangd')
            if slangd.is_file():
                text = context['prefix'] + consumer.replace('resources.Edges[0]', 'resources.') + context['suffix']
                self.check_resource_completion(context, slangd, 'slang', text)
            output = root / 'build'
            built = build.build_package(manifest_path, output, **options)
            package = Path(built['package'])
            _, wrapper = find_ray_compute(package, 'main_shaders/primary.slang', profile='metal')
            self.assertIn('#include "main_shaders/edge.slang"', wrapper)
            self.assertIn('GraphWritableEdgeView Edges;', wrapper)
            self.assertIn('GraphReadOnlyEdgeView Edges;', wrapper)
            self.assertIn('GraphWritableEdgeView(LudusPrivateGraphBuffer0, 16u)', wrapper)
            self.assertIn('GraphReadOnlyEdgeView(LudusPrivateGraphBuffer1, 16u)', wrapper)
            self.assertIn('index * 8u', wrapper)
            self.assertIn('uint GetByteSize() { return Count * 32u; }', wrapper)
            self.assertNotIn('Layout-dependent accessors are placeholders', wrapper)
            execution.cook_runtime(str(package), root / 'named.lurgrt')
            nodes['shade']['inputs'].append(nodes['shade']['inputs'].pop(0))
            graph_path.write_bytes(graph.canonical_asset(document))
            rebuilt = build.build_package(manifest_path, output, **options)
            _, reordered = find_ray_compute(Path(rebuilt['package']), 'main_shaders/primary.slang', profile='metal')
            self.assertIn('GraphReadOnlyEdgeView(LudusPrivateGraphBuffer0, 16u)', reordered)
            self.assertEqual(consumer, shade.read_text())

            # Bind the same typed read-only port through the native Metal ray-generation stage.
            shade_invocation = nodes['shade']['invocation']
            shade_invocation['type'] = 'RayTracing'
            graph_path.write_bytes(graph.canonical_asset(document))
            built = build.build_package(manifest_path, output, **options)
            package = Path(built['package'])
            contents = execution._runtime_contents(str(package), configuration['id'])
            producer, native_pass = contents['passes']
            self.assertEqual('HardwarePipeline', native_pass['Traversal'])
            self.assertEqual(producer['Buffer0'], native_pass['Buffer0'])
            self.assertNotEqual(execution.ABSENT, native_pass['Buffer0'])
            native_stage = contents['artifacts'][('NativeRayStages', 'compute', 'metal')]
            entries = native_stage['descriptor']['interface']['entries']
            self.assertIn((6, 'StorageReadWrite', 16),
                          [(entry['binding'], entry['kind'], entry['size']) for entry in entries])
            native_pipeline = next(recipe['native_pipeline'] for recipe in contents['package']['recipes']
                                   if recipe['profile'] == 'metal' and 'native_pipeline' in recipe)
            native_wrapper = (package / 'programs' / native_pipeline / 'wrapper.slang').read_text()
            self.assertIn('GraphReadOnlyEdgeView(LudusPrivateGraphBuffer0, 16u)', native_wrapper)
            self.assertIn('LudusNativeRayGeneration', native_wrapper)
            execution.cook_runtime(package, root / 'native-named.lurgrt')
            accepted_native = (output / 'current.json').read_bytes()

            binding_location = {'source': 'main.lurender.json', 'configuration': configuration['id'],
                                'node': 'shade', 'instance': 'Main/shade', 'port': 'edges', 'direction': 'input',
                                'field': 'invocation.type'}
            for unsupported_profile in ('spirv', 'wgsl'):
                with self.subTest(unsupported_profile=unsupported_profile):
                    manifest_path.write_text(json.dumps({**manifest, 'profiles': [unsupported_profile]}))
                    with self.assertRaisesRegex(ToolingError, r"Main/shade.*'edges'.*Hardware RT pipeline.*Metal") as failure:
                        build.build_package(manifest_path, output, **options)
                    self.assertEqual(binding_location, failure.exception.location)
                    self.assertEqual(accepted_native, (output / 'current.json').read_bytes())
            manifest_path.write_text(json.dumps(manifest))

            # A record declared in the compute producer is outside the native stage bundle.
            primary = shaders / 'primary.slang'
            producer_source = primary.read_text()
            primary.write_text((shaders / 'edge.slang').read_text() + producer_source)
            nodes['hits']['shader_struct']['source'] = 'main_shaders/primary.slang'
            graph_path.write_bytes(graph.canonical_asset(document))
            with self.assertRaisesRegex(
                    ToolingError, r"Main/shade.*'edges'.*Hardware RT pipeline.*Edge.*shared .slang") as failure:
                build.build_package(manifest_path, output, **options)
            self.assertEqual(binding_location, failure.exception.location)
            self.assertEqual(accepted_native, (output / 'current.json').read_bytes())
            primary.write_text(producer_source)
            nodes['hits']['shader_struct']['source'] = 'main_shaders/edge.slang'

            del shade_invocation['type']
            graph_path.write_bytes(graph.canonical_asset(document))
            accepted = (output / 'current.json').read_bytes()
            shade.write_text(consumer.replace('float endX', 'resources.Edges[0] = edge; float endX'))
            with self.assertRaisesRegex(ToolingError, 'set|l-value|assign'):
                build.build_package(manifest_path, output, **options)
            self.assertEqual(accepted, (output / 'current.json').read_bytes())
            shade.write_text(consumer.replace('float endX', 'resources.Edges.StoreWord(16, 0); float endX'))
            with self.assertRaisesRegex(ToolingError, 'StoreWord'):
                build.build_package(manifest_path, output, **options)
            self.assertEqual(accepted, (output / 'current.json').read_bytes())

            shade.write_text(consumer)
            primary = shaders / 'primary.slang'
            producer = primary.read_text()
            nodes['hits']['shader_struct']['source'] = 'main_shaders/primary.slang'
            graph_path.write_bytes(graph.canonical_asset(document))
            primary.write_text((shaders / 'edge.slang').read_text() + producer)
            built = build.build_package(manifest_path, output, **options)
            _, inline_wrapper = find_ray_compute(Path(built['package']), 'main_shaders/primary.slang', profile='metal')
            self.assertRegex(inline_wrapper, r'typedef GraphSource\d+::Edge Edge;')
            self.assertIn('index * 8u', inline_wrapper)
            primary.write_text(producer)

            # A LUSL header supplies the storage layout to both shader languages.
            nodes['hits']['shader_struct']['source'] = 'main_shaders/edge.luslh'
            (shaders / 'edge.luslh').write_text(
                '#pragma once\n#include "foundation_math.luslh"\n#include "endpoints.luslh"\n'
                'struct Edge { EDGE_VECTOR BeginWorld; EDGE_VECTOR EndWorld; };\n')
            endpoints = shaders / 'endpoints.luslh'
            endpoints.write_text('#pragma once\n#define EDGE_VECTOR float32x3\n')
            graph_path.write_bytes(graph.canonical_asset(document))
            built = build.build_package(manifest_path, output, **options)
            self.assertIn({'node': 'hits', 'graph': 'main.lurender.json', 'configuration': configuration['id'],
                           'stride': 32, 'bytes': 512}, built['shader_buffer_layouts'])
            _, wrapper = find_ray_compute(Path(built['package']), 'main_shaders/primary.slang', profile='metal')
            self.assertIn('#include "main_shaders/edge.luslh.slang"', wrapper)
            self.assertIn('index * 8u', wrapper)
            accepted = (output / 'current.json').read_bytes()
            endpoints.write_text('#pragma once\n#define EDGE_VECTOR MissingVector\n')
            with self.assertRaisesRegex(ToolingError, 'MissingVector'):
                build.build_package(manifest_path, output, **options)
            self.assertEqual(accepted, (output / 'current.json').read_bytes())
            endpoints.write_text('#pragma once\n#define EDGE_VECTOR float32x3\n')

            for program in manifest['programs']:
                if program['id'] in ('Primary', 'Shade'):
                    program['source'] = program['source'].replace('.slang', '.lusl')
            manifest_path.write_text(json.dumps(manifest))
            (shaders / 'primary.lusl').write_text(
                '#include "scene_shader.luslh"\n#include "graph_resources.luslh"\n'
                'float32x3 TracePrimary(in SceneContext scene, in RayLaunch launch, '
                'inout RayQueryContext queries, in TracePrimaryResources resources)\n'
                '{\n'
                '    uint32 index = launch.WorkItemIndex;\n'
                '    if (index < resources.Edges.GetCount())\n'
                '    {\n'
                '        Edge edge = 0;\n'
                '        edge.BeginWorld = float32x3(float32(index));\n'
                '        edge.EndWorld = edge.BeginWorld + 1;\n'
                '        resources.Edges.Store(index, edge);\n'
                '        resources.Edges.StoreWord(index * 32 + 16, resources.Edges.LoadWord(index * 32 + 16));\n'
                '    }\n'
                '    return float32x3(0);\n'
                '}\n')
            lusl_consumer = (
                '#include "scene_shader.luslh"\n#include "graph_resources.luslh"\n'
                'float32x3 ShadeRecordedHit(in SceneContext scene, in RayLaunch launch, '
                'inout RayQueryContext queries, in ShadeRecordedHitResources resources)\n'
                '{\n'
                '    Edge edge = resources.Edges.Load(0);\n'
                '    if (resources.Edges.GetByteSize() < 32 || resources.Edges.LoadWord(16) == 0)\n'
                '    {\n'
                '        return float32x3(0);\n'
                '    }\n'
                '    if (resources.Scratch.GetCount() > 0)\n'
                '    {\n'
                '        uint32x4 word = resources.Scratch.Load(0);\n'
                '        word.x = word.x + 1;\n'
                '        resources.Scratch.Store(0, word);\n'
                '    }\n'
                '    return edge.EndWorld - edge.BeginWorld;\n'
                '}\n')
            shade_lusl = shaders / 'shade.lusl'
            legacy_lusl = lusl_consumer.replace('#include "graph_resources.luslh"\n', '').replace(
                ', in ShadeRecordedHitResources resources', '').replace('resources.Edges.Load(0)', '0')
            shade_lusl.write_text(legacy_lusl)
            pending = shader_context.export_context(manifest_path, root / 'lusl-editor', 'main_shaders/shade.lusl',
                                                    helper=options['helper'], compiler=options['compiler'])['resources'][0]
            self.assertTrue(pending['needs_upgrade'])
            self.assertEqual(edges_api, pending['fields'][0])
            self.assertEqual(legacy_lusl, shade_lusl.read_text())
            shade_lusl.write_text(lusl_consumer.replace('resources.Edges.Load(0)', 'resources.'))
            context = shader_context.export_context(manifest_path, root / 'lusl-editor', 'main_shaders/shade.lusl',
                                                    helper=options['helper'], compiler=options['compiler'])
            self.assertEqual(edges_api, context['resources'][0]['fields'][0])
            from urllib.parse import unquote, urlparse
            staged_source = Path(unquote(urlparse(context['uri']).path))
            header = staged_source.parents[1] / '_ludus_graph' / 'graph_resources.luslh'
            self.assertIn('GraphReadOnlyEdgeView Edges;', header.read_text())
            self.assertIn('uint32 LoadWord(in uint32 byteOffset)', header.read_text())
            self.assertNotIn('void StoreWord(in uint32 byteOffset', header.read_text())
            self.assertNotIn('void Store(in uint32 index, in Edge record)', header.read_text())
            luslc = build.language.find_luslc(options['helper'])
            self.check_resource_completion(context, luslc, 'lusl', staged_source.read_text())
            shade_lusl.write_text(lusl_consumer)
            built = build.build_package(manifest_path, output, **options)
            execution.cook_runtime(built['package'], root / 'lusl-named.lurgrt')
            accepted = (output / 'current.json').read_bytes()
            shade_lusl.write_text(lusl_consumer.replace(
                'return edge.EndWorld', 'resources.Edges.Store(0, edge); return edge.EndWorld'))
            with self.assertRaisesRegex(ToolingError, 'Store'):
                build.build_package(manifest_path, output, **options)
            self.assertEqual(accepted, (output / 'current.json').read_bytes())

    def test_mixed_sequence_can_select_triangle_loop_for_one_kernel(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            shutil.copytree(COMPUTE_MIXED, source)
            path = source / 'main.lurender.json'
            document = json.loads(path.read_text())
            node = next(node for node in document['configurations'][0]['nodes'] if node['kind'] == 'ComputePipeline')
            node['invocation']['traversal'] = 'TriangleLoop'
            path.write_bytes(graph.canonical_asset(document))
            manifest = source / 'main.lushader.json'
            manifest.write_text((source / 'main.lushader.json.in').read_text().replace(
                '@RG2_TEST_PROFILES@', '["metal", "wgsl"]'))
            result = build.build_package(manifest, root / 'build', helper=os.environ['LUDUS_RG1_HELPER'],
                                         compiler=os.environ['LUDUS_RG1_SLANG'], spirv_cross=os.environ['LUDUS_RG1_CROSS'])
            package = Path(result['package'])
            descriptor = json.loads((package / 'package.json').read_text())
            recipe = next(recipe for recipe in descriptor['recipes'] if recipe['technique'] == ray.TECHNIQUE)
            self.assertEqual(1, sum(variant[-1] == ray.TRIANGLE_LOOP_TAG for variant in recipe['ray_programs']))
            execution.cook_runtime(str(package), root / 'mixed.lurgrt')

    def test_native_ray_writes_and_scene_compute_samples_named_textures_in_both_languages(self):
        from test_render_graph_authoring import parse_runtime
        for extension, has_image in (('slang', False), ('lusl', False), ('slang', True)):
            with self.subTest(language=extension, image=has_image), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                source = root / 'source'
                shutil.copytree(SCENE_COMPUTE, source)
                graph_path = source / 'main.lurender.json'
                document = json.loads(graph_path.read_text())
                config = next(item for item in document['configurations'] if item['id'] == 'ColorInput')
                producer = next(node for node in config['nodes'] if node['id'] == 'utd')
                target = next(node for node in config['nodes'] if node['id'] == 'diffraction')
                config['nodes'].append({**target, 'id': 'weights', 'extent': [4, 2]})
                producer['inputs'].append({**producer['inputs'][-1], 'id': 'weights'})
                producer['outputs'][0]['access'] = 'ShaderReadWrite'
                producer['outputs'].append({**producer['outputs'][0], 'id': 'weights', 'target': 'weights'})
                producer['invocation'] = {'type': 'RayTracing', 'dimensions': [8, 8, 1]}
                config['edges'].append({'from': 'weights.texture', 'to': 'utd.weights'})
                consumer = next(node for node in config['nodes'] if node['id'] == 'shade')
                consumer['inputs'].append({**consumer['inputs'][-1], 'id': 'weights'})
                config['edges'].append({'from': 'utd.weights', 'to': 'shade.weights'})
                if has_image:
                    producer['outputs'][0]['load'] = 'Clear'
                    config['nodes'].append({**target, 'id': 'preview', 'extent': [64, 32]})
                    producer['inputs'].append({**producer['inputs'][-1], 'id': 'preview'})
                    producer['outputs'].append({key: value for key, value in producer['outputs'][0].items()
                                                if key != 'access'})
                    producer['outputs'][-1].update(id='preview', target='preview', load='Clear')
                    producer['invocation']['dimensions'] = 'ColorTarget'
                    config['edges'].append({'from': 'preview.texture', 'to': 'utd.preview'})
                graph_path.write_bytes(graph.canonical_asset(document))

                manifest = source / 'main.lushader.json'
                value = json.loads((source / 'main.lushader.json.in').read_text().replace(
                    '@RG2_TEST_PROFILES@', '["metal"]'))
                program = next(item for item in value['programs'] if item['id'] == 'ProduceDiffraction')
                # Miss and closest-hit remain Slang in a file without the old storage callback.
                callbacks = source / program['source']
                callbacks.write_text('void DiffractionMiss' + callbacks.read_text().split('void DiffractionMiss', 1)[1])
                program['source'] = f'main_shaders/named_textures.{extension}'
                reader_program = next(item for item in value['programs'] if item['id'] == 'ReadDiffraction')
                reader_program['source'] = f'main_shaders/read_diffraction.{extension}'
                manifest.write_text(json.dumps(value))
                reader_source = source / reader_program['source']
                if extension == 'slang':
                    reader_source.write_text(
                        'float3 ReadDiffraction(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, '
                        'ReadDiffractionResources resources)\n'
                        '{\n'
                        '    return resources.Diffraction.Load(int3(0)).rgb + resources.Weights.Load(int3(0)).rgb;\n'
                        '}\n')
                else:
                    reader_source.write_text(
                        '#include "scene_shader.luslh"\n#include "graph_resources.luslh"\n'
                        'float32x3 ReadDiffraction(in SceneContext scene, in RayLaunch launch, '
                        'inout RayQueryContext queries, in ReadDiffractionResources resources)\n'
                        '{\n'
                        '    return resources.Diffraction.Load(uint32x2(0)).rgb + resources.Weights.Load(uint32x2(0)).rgb;\n'
                        '}\n')
                shader = source / program['source']
                if extension == 'slang':
                    shader.write_text(
                        'float3 ProduceDiffraction(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, '
                        'ProduceDiffractionResources resources)\n'
                        '{\n'
                        '    resources.Diffraction[uint2(0)] = resources.Weights[uint2(0)];\n'
                        '    resources.Weights[uint2(0)] = float4(1);\n'
                        '    return float3(0);\n'
                        '}\n')
                else:
                    shader.write_text(
                        '#include "scene_shader.luslh"\n#include "graph_resources.luslh"\n'
                        'float32x3 ProduceDiffraction(in SceneContext scene, in RayLaunch launch, '
                        'inout RayQueryContext queries, in ProduceDiffractionResources resources)\n'
                        '{\n'
                        '    resources.Diffraction.Store(uint32x2(0), resources.Weights.Load(uint32x2(0)));\n'
                        '    resources.Weights.Store(uint32x2(0), float32x4(1));\n'
                        '    return float32x3(0);\n'
                        '}\n')
                options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                               spirv_cross=os.environ['LUDUS_RG1_CROSS'])
                result = build.build_package(manifest, root / 'build', **options)
                package = Path(result['package'])
                contents = execution._runtime_contents(package, 'ColorInput')
                native = contents['artifacts'][('NativeRayStages', 'compute', 'metal')]
                named_slots = {entry['binding'] for entry in native['descriptor']['interface']['entries']}
                self.assertTrue({ray.buffers.FIRST_TEXTURE_SLOT, ray.buffers.FIRST_TEXTURE_SLOT + 1} <= named_slots)
                writer, reader = contents['passes']
                self.assertEqual(not has_image, writer['Color'] == execution.ABSENT)
                self.assertEqual((0, 0) if has_image else (8, 8),
                                 (writer.get('ImageLaunchWidth', 0), writer.get('ImageLaunchHeight', 0)))
                self.assertNotIn(writer['Color'], writer['ShaderTextures'])
                self.assertEqual(reader['SourceColor'], writer['ShaderTextures'][0])
                self.assertEqual([writer['ShaderTextures'][1]], reader['AdditionalSampledTextures'])
                compute_bindings = contents['artifacts'][('RayTracing', 'compute', 'metal')]['descriptor']['interface']['entries']
                self.assertTrue(set(ray.buffers.SAMPLED_TEXTURE_SLOTS[:2]) <=
                                {entry['binding'] for entry in compute_bindings})
                self.assertNotEqual(*writer['ShaderTextures'])
                destination = root / 'named-textures.lurgrt'
                execution.cook_runtime(package, destination, configuration='ColorInput')
                parsed = parse_runtime(destination.read_bytes())
                self.assertEqual(tuple(writer['ShaderTextures']), parsed['shader_textures'][0][:2])
                # Both named stages require the program-name layout. It carries a clear
                # mask for each pass even when every named texture loads its previous contents.
                self.assertEqual(execution.PROGRAM_NAME_PACKAGE_VERSION, parsed['version'])
                compute = contents['artifacts'][('RayTracing', 'compute', 'metal')]
                self.assertTrue(native['program_id'] and compute['program_id'])
                self.assertNotEqual(native['program_id'], compute['program_id'])
                for artifact in (native, compute):
                    self.assertEqual([artifact['program_id']], [stage['program_id'] for stage in parsed['stages']
                                                               if stage['artifact'] == artifact['bytes']])
                self.assertEqual([1, 0] if has_image else [0, 0], parsed['shader_texture_clear_masks'])
                self.assertEqual((writer['ShaderTextures'][1], execution.ABSENT),
                                 parsed['additional_sampled_textures'][1])
                header = root / 'named-textures.hpp'
                execution.emit_runtime(package, header, configuration='ColorInput')
                slots = ', '.join(str(slot) for slot in writer['ShaderTextures'])
                self.assertIn(f'.ShaderTextures = {{{slots}, format::ABSENT}}', header.read_text())
                api = shader_context.export_context(manifest, root / 'editor', program['source'],
                                                    helper=options['helper'], compiler=options['compiler'])
                resource_fields = next(item['fields'] for item in api['resources'] if item['program'] == program['id'])
                self.assertEqual(['Diffraction', 'Weights'], [field['name'] for field in resource_fields])
                self.assertTrue(all(field['texture'] and field['writable'] for field in resource_fields))
                api = shader_context.export_context(manifest, root / 'editor-read', reader_program['source'],
                                                    helper=options['helper'], compiler=options['compiler'])
                resource_fields = next(item['fields'] for item in api['resources'] if item['program'] == 'ReadDiffraction')
                self.assertEqual(['Diffraction', 'Weights'], [field['name'] for field in resource_fields])
                self.assertTrue(all(field['texture'] and not field['writable'] for field in resource_fields))

    def test_scene_compute_samples_an_earlier_ray_color_output(self):
        from test_render_graph_authoring import parse_runtime
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package, recipe, wrapper = self.build(SCENE_COMPUTE, root, 'main_shaders/produce_diffraction.slang')
            self.assertTrue(recipe['color_input'])
            # Direct3D 12 binds by register, so the declaration also names its DXIL register.
            self.assertRegex(wrapper, r'Texture2D<float4> GraphColorInput LUDUS_SHADER_DXIL_TEXTURE_REGISTER\(\d+\);')
            self.assertIn('RWTexture2D<float4> GraphStorageTexture;', wrapper)
            destination = root / 'color-input.lurgrt'
            execution.cook_runtime(package, destination, configuration='ColorInput')
            _, resources, passes, _ = execution.lower_plan(
                json.loads((package / 'package.json').read_text()), 'ColorInput')
            self.assertEqual(2, len(passes))
            self.assertEqual(passes[0]['Color'], passes[1]['SourceColor'])
            self.assertNotEqual(passes[1]['Color'], passes[1]['SourceColor'])
            self.assertEqual('Color', resources[passes[1]['SourceColor']]['Kind'])
            self.assertTrue(passes[0]['HasStorageTexture'])
            self.assertEqual((8, 8), (passes[0]['ImageLaunchWidth'], passes[0]['ImageLaunchHeight']))
            self.assertEqual((1, 1), (resources[passes[0]['Color']]['ViewNumerator'],
                                     resources[passes[0]['Color']]['ViewDenominator']))
            parsed = parse_runtime(destination.read_bytes())
            self.assertEqual(execution.PROGRAM_NAME_PACKAGE_VERSION, parsed['version'])
            self.assertEqual((1, 0, 8, 8), parsed['passes'][0][-4:])
            header = root / 'legacy-storage.h'
            execution.emit_runtime(package, header, configuration='ColorInput')
            self.assertIn('.ImageLaunchWidth = 8, .ImageLaunchHeight = 8, .HasStorageTexture = true',
                          header.read_text())

    def test_native_ray_stages_can_write_the_storage_texture(self):
        from test_render_graph_authoring import parse_runtime
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package, recipe, _ = self.build(SCENE_COMPUTE, root, 'main_shaders/read_diffraction.slang',
                                            native_output='storage', lit_consumer=True)
            self.assertTrue(recipe['storage_texture'])
            self.assertIn('native_pipeline', recipe)
            contents = execution._runtime_contents(str(package), 'ColorInput')
            self.assertTrue(contents['ltc_table'])
            native = contents['artifacts'][('NativeRayStages', 'compute', 'metal')]
            self.assertNotIn(ray.LTC_TABLE_SLOT, {entry['binding'] for entry in native['descriptor']['interface']['entries']})
            native_wrapper = (package / 'programs' / recipe['native_pipeline'] / 'wrapper.slang').read_text()
            self.assertNotIn('ReadDiffraction', native_wrapper)
            native_pass = next(item for item in contents['passes'] if item['Traversal'] == 'HardwarePipeline')
            self.assertGreater(native_pass['RayProgram'], 0)
            self.assertRegex(native_wrapper, rf"case {native_pass['RayProgram']}: .*ProduceDiffraction")
            destination = root / 'native-storage.lurgrt'
            execution.cook_runtime(package, destination, configuration='ColorInput')
            stages = parse_runtime(destination.read_bytes())['stages']
            stage = next(stage for stage in stages if stage['role'] == execution.NATIVE_RAY_STAGE_ROLE)
            self.assertEqual((8, 8, 1), stage['workgroup'])

    def test_native_ray_stages_can_write_a_target_sized_storage_texture(self):
        from test_render_graph_authoring import parse_runtime
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package, recipe, wrapper = self.build(SCENE_COMPUTE, root, 'main_shaders/read_diffraction.slang',
                                                 native_output='matched_storage', lit_consumer=True)
            self.assertTrue(recipe['storage_texture'])
            self.assertIn('RWTexture2D<float4> GraphStorageTexture;', wrapper)
            destination = root / 'matched-storage.lurgrt'
            execution.cook_runtime(package, destination, configuration='ColorInput')
            parsed = parse_runtime(destination.read_bytes())
            self.assertEqual((1, 0, 0, 0), parsed['passes'][0][-4:])
            self.assertTrue(any(stage['role'] == execution.NATIVE_RAY_STAGE_ROLE for stage in parsed['stages']))

    def test_native_ray_stages_can_return_a_fixed_image_sampled_by_scene_compute(self):
        from test_render_graph_authoring import parse_runtime
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package, recipe, _ = self.build(SCENE_COMPUTE, root, 'main_shaders/produce_diffraction.slang',
                                            native_output='image')
            self.assertIn('native_pipeline', recipe)
            self.assertFalse(recipe.get('storage_texture', False))
            self.assertTrue(recipe['color_input'])
            destination = root / 'native-image.lurgrt'
            execution.cook_runtime(package, destination, configuration='ColorInput')
            parsed = parse_runtime(destination.read_bytes())
            self.assertEqual((0, 0, 8, 8), parsed['passes'][0][-4:])
            self.assertTrue(any(stage['role'] == execution.NATIVE_RAY_STAGE_ROLE for stage in parsed['stages']))

    def test_compute_kernels_dispatch_only_from_ray_generation(self):
        from test_render_graph_authoring import parse_runtime
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            # The fixture's Default configuration runs scene_info.slang; WorkItems adds a second ray kernel.
            package, recipe, wrapper = self.build(SCENE_COMPUTE, root, 'main_shaders/scene_info.slang',
                                                 image_launch=[8, 8, 1])
            self.assertIn('case 0: return GraphSource0::ShadeSceneInfo(scene, launch, queries);', wrapper)
            self.assertIn('RWStructuredBuffer<uint4> LudusPrivateGraphBuffer0', wrapper)
            self.assertEqual([], self.cases(wrapper, '(scene, hit, queries, payload)'))
            self.assertEqual([], self.cases(wrapper, '(scene, ray, queries, payload)'))
            self.assertEqual([['SceneInfo']], recipe['ray_programs'])
            self.assertTrue(recipe['persistent_buffers'])
            destination = root / 'scene_compute.lurgrt'
            execution.cook_runtime(str(package), destination)
            parsed = parse_runtime(destination.read_bytes())
            self.assertEqual(execution.PROGRAM_NAME_PACKAGE_VERSION, parsed['version'])
            self.assertEqual((0, 0, 8, 8), parsed['passes'][0][-4:])

            _, _, wrapper = self.build(COMPUTE_MIXED, root, 'main_shaders/primary.slang')
            self.assertIn('case 0: { GraphSource2::TracePrimaryResources resources', wrapper)
            self.assertIn('return GraphSource2::TracePrimary(scene, launch, queries, resources);', wrapper)
            self.assertIn('case 1: { GraphSource3::ShadeRecordedHitResources resources', wrapper)
            self.assertIn('return GraphSource3::ShadeRecordedHit(scene, launch, queries, resources);', wrapper)
            self.assertEqual(['1'], self.cases(wrapper, '(scene, hit, queries, payload)'))
            self.assertEqual(['1'], self.cases(wrapper, '(scene, ray, queries, payload)'))


# EdgesData of tests/sdk_consumer/rg2/native_edge_table/main_shaders/edges.luslh, laid out by hand with the std430
# rules (a uint32x2 aligns to 8 bytes, an Edge is two float32x4, arrays keep their element size). The oracle owes
# nothing to the cooker's reflection.
EDGE_TABLE_ORACLE = {
    'EdgesData': (9232, {'EdgesCount': 0, 'TotalWeight': 4, 'Padding': 8, 'Edges': 16, 'Weights': 8208}),
    'Edge': (32, {'Begin': 0, 'End': 16}),
}
# The cooker's own limits, restored inside a test that forces byte-address storage.
STRUCTURED_STRIDE_LIMITS = dict(ray.buffers.STRUCTURED_STRIDE_LIMITS)
EDGE_TABLE_SLANG = ('struct Edge { float4 Begin; float4 End; };\n'
                    'struct EdgesData { uint EdgesCount; float TotalWeight; uint2 Padding; '
                    'Edge Edges[256]; float Weights[256]; };\n')


def parse_record_constants(definitions):
    """{struct: (stride, {field: offset}, record limit or None)} from byte_address_record_definitions."""
    records = {}
    for match in re.finditer(r'^extension (\w+) : _luslIRecordValue\n\{\n(.*?)^\}', definitions, re.S | re.M):
        constants = dict(re.findall(r'static const uint (_lusl\w+) = (\d+);', match[2]))
        if any(name.startswith('_luslOffset_') for name in constants):
            fields = {name.removeprefix('_luslOffset_'): int(value) for name, value in constants.items()
                      if name.startswith('_luslOffset_')}
            limit = constants.get('_luslRecordLimit')
            records[match[1]] = (int(constants['_luslStride']), fields, None if limit is None else int(limit))
    return records


def record_address(records, record_index, path):
    """The byte address luslc's byte-address lowering computes for Hits[record_index].<path>.

    path holds (field, element index or None) steps; the record index clamps to the record limit as in the
    emitted `min(uint(i), T._luslRecordLimit) * T._luslStride` prefix.
    """
    stride, _, limit = records['EdgesData']
    address = min(record_index, limit) * stride
    struct = 'EdgesData'
    for field, index in path:
        address += records[struct][1][field]
        if index is not None:
            element = 'Edge' if field == 'Edges' else None
            address += index * (records[element][0] if element else ray.buffers.WORD_BYTES)
            struct = element
    return address


def write_edge_table(address_of):
    """The bytes the fixture's primary.lusl stores into zeroed storage, placed by address_of(path)."""
    data = bytearray(EDGE_TABLE_ORACLE['EdgesData'][0])

    def store(path, form, *values):
        struct_module.pack_into('<' + form, data, address_of(path), *values)
    store((('EdgesCount', None),), 'I', 256)
    store((('TotalWeight', None),), 'f', 1.0)
    store((('Padding', None),), '2I', 7, 9)
    store((('Edges', 0), ('Begin', None)), '4f', 0.0, 1.0, 0.0, 0.0)
    store((('Edges', 255), ('End', None)), '4f', 0.25, 0.5, 0.75, 1.0)
    store((('Weights', 42),), 'f', 1.0)
    return bytes(data)


def oracle_address(path):
    """record_address computed from EDGE_TABLE_ORACLE for record 0."""
    address = 0
    struct = 'EdgesData'
    for field, index in path:
        address += EDGE_TABLE_ORACLE[struct][1][field]
        if index is not None:
            address += index * (EDGE_TABLE_ORACLE['Edge'][0] if field == 'Edges' else 4)
            struct = 'Edge' if field == 'Edges' else None
    return address


class ByteAddressRecordSelectionTests(unittest.TestCase):
    """Which records leave structured storage, and the address arithmetic their definitions bound."""

    def test_only_records_past_a_structured_limit_use_byte_address_storage(self):
        limit = ray.buffers.STRUCTURED_STRIDE_LIMITS['dxil'][1]
        self.assertEqual(2048, limit)
        # An ordinary record keeps its structured element on every target, Direct3D 12 included.
        self.assertIsNone(ray.buffers.byte_address_condition(32, 'dxil'))
        self.assertIsNone(ray.buffers.byte_address_condition(limit, 'dxil'))
        self.assertEqual('defined(LUDUS_DXIL)', ray.buffers.byte_address_condition(limit + 4, 'dxil'))
        self.assertEqual('defined(LUDUS_DXIL)', ray.buffers.byte_address_condition(9232, 'dxil'))
        for target in ('metal', 'spirv', 'wgsl'):
            self.assertIsNone(ray.buffers.byte_address_condition(9232, target))
        declaration = ray.buffers.native_record_declaration('EdgesData', False, 'LudusPrivateGraphBuffer1', ' : register(t7)')
        self.assertIn('#if defined(LUDUS_GRAPH_BYTE_ADDRESS_RECORDS)\nByteAddressBuffer LudusPrivateGraphBuffer1 : register(t7);',
                      declaration)
        self.assertIn('#else\nStructuredBuffer<EdgesData> LudusPrivateGraphBuffer1 : register(t7);', declaration)

    def test_record_limit_keeps_every_address_inside_32_bits(self):
        # Host admission: count × stride is capped at MAX_BUFFER_BYTES before allocation, and the emitted index
        # clamp keeps limit × stride + the last word of a record inside both that cap and an unsigned 32-bit word.
        for stride in (2052, 9232, ray.MAX_BUFFER_BYTES // 2 + 4, ray.MAX_BUFFER_BYTES):
            with self.subTest(stride=stride):
                limit = ray.MAX_BUFFER_BYTES // stride
                last = limit * stride + stride - ray.buffers.WORD_BYTES
                self.assertLessEqual(limit * stride, ray.MAX_BUFFER_BYTES)
                self.assertLess(last, 2 ** 32)
                self.assertGreater((limit + 1) * stride, ray.MAX_BUFFER_BYTES)

    def test_byte_address_definitions_match_the_independent_layout_oracle(self):
        shape = edge_table_shape()
        definitions = ray.buffers.byte_address_record_definitions('EdgesData', 9232, shape, build)
        records = parse_record_constants(definitions)
        self.assertEqual({name: (stride, fields) for name, (stride, fields) in EDGE_TABLE_ORACLE.items()},
                         {name: (stride, fields) for name, (stride, fields, _) in records.items()})
        self.assertEqual(ray.MAX_BUFFER_BYTES // 9232, records['EdgesData'][2])
        # The writer's stores land where the oracle puts them, and the reader decodes them from the same bytes.
        written = write_edge_table(lambda path: record_address(records, 0, path))
        self.assertEqual(write_edge_table(oracle_address), written)
        self.assertEqual(256, struct_module.unpack_from('<I', written, record_address(records, 0, (('EdgesCount', None),)))[0])
        self.assertEqual((0.25, 0.5, 0.75, 1.0), struct_module.unpack_from(
            '<4f', written, record_address(records, 0, (('Edges', 255), ('End', None)))))
        self.assertEqual(1.0, struct_module.unpack_from('<f', written, record_address(records, 0, (('Weights', 42),)))[0])
        self.assertEqual(0.0, struct_module.unpack_from('<f', written, record_address(records, 0, (('Weights', 41),)))[0])
        # The last valid edge ends exactly where the weights begin: the nested bound needs no slack.
        self.assertEqual(EDGE_TABLE_ORACLE['EdgesData'][1]['Weights'],
                         record_address(records, 0, (('Edges', 255), ('End', None))) + 16)
        # A record index past the largest allocation clamps instead of wrapping into another record.
        self.assertEqual(record_address(records, 0, ()) + records['EdgesData'][2] * 9232,
                         record_address(records, 2 ** 32 - 1, ()))
        self.assertLess(record_address(records, 2 ** 32 - 1, (('Weights', 255),)), 2 ** 32)

    def test_a_mutated_offset_fails_the_oracle(self):
        shape = edge_table_shape()
        weights = next(field for field in shape['fields'] if field['name'] == 'Weights')
        weights['binding']['offset'] += 4
        records = parse_record_constants(
            ray.buffers.byte_address_record_definitions('EdgesData', 9232, shape, build))
        self.assertNotEqual(write_edge_table(oracle_address),
                            write_edge_table(lambda path: record_address(records, 0, path)))

    def test_byte_address_records_reject_layouts_they_cannot_address(self):
        shape = edge_table_shape()
        weights = next(field for field in shape['fields'] if field['name'] == 'Weights')
        weights['type']['uniformStride'] = 16
        with self.assertRaisesRegex(ToolingError, '16-byte element stride'):
            ray.buffers.byte_address_record_definitions('EdgesData', 9232, shape, build)
        shape = edge_table_shape()
        shape['fields'][0]['binding']['offset'] = 2
        with self.assertRaisesRegex(ToolingError, 'word-aligned offsets'):
            ray.buffers.byte_address_record_definitions('EdgesData', 9232, shape, build)
        shape = edge_table_shape()
        shape['fields'][0]['type'] = {'kind': 'scalar', 'scalarType': 'float16'}
        with self.assertRaisesRegex(ToolingError, '32-bit float, int, uint'):
            ray.buffers.byte_address_record_definitions('EdgesData', 9232, shape, build)


def edge_table_shape():
    """EdgesData as SPIR-V std430 reflection describes it (the shape reflect_probe returns)."""
    def scalar(kind):
        return {'kind': 'scalar', 'scalarType': kind}

    def vector(kind, count):
        return {'kind': 'vector', 'elementCount': count, 'elementType': scalar(kind)}

    def field(name, offset, size, shape):
        return {'name': name, 'type': shape, 'binding': {'kind': 'uniform', 'offset': offset, 'size': size}}
    edge = {'kind': 'struct', 'name': 'Edge', 'fields': [field('Begin', 0, 16, vector('float32', 4)),
                                                          field('End', 16, 16, vector('float32', 4))]}
    return {'kind': 'struct', 'name': 'EdgesData', 'fields': [
        field('EdgesCount', 0, 4, scalar('uint32')),
        field('TotalWeight', 4, 4, scalar('float32')),
        field('Padding', 8, 8, vector('uint32', 2)),
        field('Edges', 16, 8192, {'kind': 'array', 'elementCount': 256, 'uniformStride': 32, 'elementType': edge}),
        field('Weights', 8208, 1024, {'kind': 'array', 'elementCount': 256, 'uniformStride': 4,
                                       'elementType': scalar('float32')}),
    ]}


@unittest.skipUnless(all(os.environ.get(name) for name in NATIVE_TOOLS), 'requires pinned native shader tools')
class NativeEdgeTableTests(unittest.TestCase):
    """tests/sdk_consumer/rg2/native_edge_table: the Sample UTD record shared by two ordered scene compute passes."""

    def cook(self, root, profiles, *, edit=None):
        source = root / 'source'
        shutil.copytree(NATIVE_EDGE_TABLE, source)
        if edit is not None:
            edit(source)
        manifest = source / 'main.lushader.json'
        manifest.write_text((source / 'main.lushader.json.in').read_text().replace(
            '@RG2_TEST_PROFILES@', json.dumps(profiles)))
        options = dict(helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'],
                       spirv_cross=os.environ['LUDUS_RG1_CROSS'])
        if 'spirv' in profiles:
            options['validator'] = os.environ['LUDUS_RG1_VALIDATOR']
        return build.build_package(manifest, root / 'build', **options)

    def check_record_interface(self, built, target, *, is_byte_addressed):
        contents = execution._runtime_contents(built['package'], 'Default')
        writer, reader = contents['passes'][:2]
        self.assertEqual(writer['Buffer1'], reader['Buffer1'])
        self.assertEqual(9232, contents['resources'][writer['Buffer1']]['Width'])
        self.assertEqual(9232, contents['native_record_stride'])
        for role, kind in (('RayTracing', 'StorageReadWrite'), ('RecordReadCompute', 'StorageRead')):
            entries = contents['artifacts'][(role, 'compute', target)]['descriptor']['interface']['entries']
            entry = next(entry for entry in entries if entry['binding'] == 7)
            self.assertEqual((kind, 9232), (entry['kind'], entry['size']))
            self.assertEqual(is_byte_addressed, entry.get('byte_address', False))
        return contents

    def force_byte_address_records(self):
        """Lower the native record to byte-address storage on every target slangc compiles, as on DXIL."""
        return mock.patch.dict(ray.buffers.STRUCTURED_STRIDE_LIMITS,
                               {target: ('__SLANG__', 2048) for target in ('spirv', 'wgsl')})

    def test_native_records_stay_structured_where_the_target_holds_them(self):
        for target, profiles in (('metal', ['metal']), ('spirv', ['spirv']), ('wgsl', ['wgsl'])):
            if target == 'spirv' and not os.environ.get('LUDUS_RG1_VALIDATOR'):
                continue
            with self.subTest(target=target), tempfile.TemporaryDirectory() as temporary:
                self.check_record_interface(self.cook(Path(temporary), profiles), target, is_byte_addressed=False)

    def test_byte_address_lowering_cooks_and_validates_on_every_slang_target(self):
        # DXC is Windows-only; forcing the lowering on Vulkan and WebGPU compiles, reflects and validates the same
        # generated definitions and luslc output that the Direct3D 12 kernels use. SPIR-V needs the pinned validator.
        for target, profiles in (('spirv', ['spirv']), ('wgsl', ['wgsl'])):
            if target == 'spirv' and not os.environ.get('LUDUS_RG1_VALIDATOR'):
                continue
            with self.subTest(target=target), tempfile.TemporaryDirectory() as temporary, \
                    self.force_byte_address_records():
                built = self.cook(Path(temporary), profiles)
                contents = self.check_record_interface(built, target, is_byte_addressed=True)
                runtime = Path(temporary) / 'native-edges.lurgrt'
                execution.cook_runtime(built['package'], runtime)
                version = int.from_bytes(runtime.read_bytes()[4:8], 'little')
                self.assertGreaterEqual(version, execution.RECORD_READER_PACKAGE_VERSION)
                # Byte-address storage changes shader code only: the runtime package keeps the structured cook's
                # version, stride and reader mask.
                with tempfile.TemporaryDirectory() as structured_temporary, \
                        mock.patch.dict(ray.buffers.STRUCTURED_STRIDE_LIMITS, STRUCTURED_STRIDE_LIMITS, clear=True):
                    structured = self.cook(Path(structured_temporary), profiles)
                    self.check_record_interface(structured, target, is_byte_addressed=False)
                    structured_runtime = Path(structured_temporary) / 'native-edges.lurgrt'
                    execution.cook_runtime(structured['package'], structured_runtime)
                    self.assertEqual(version, int.from_bytes(structured_runtime.read_bytes()[4:8], 'little'))
                self.assertEqual(1 << contents['passes'][1]['RayProgram'], contents['record_reader_mask'])

    def test_slang_callbacks_require_structured_storage_only_on_their_own_targets(self):
        def to_slang(source):
            shaders = source / 'main_shaders'
            (shaders / 'edges.slang').write_text(EDGE_TABLE_SLANG)
            graph_path = source / 'main.lurender.json'
            document = json.loads(graph_path.read_text())
            node = next(node for node in document['configurations'][0]['nodes'] if node['id'] == 'hits')
            node['shader_struct']['source'] = 'main_shaders/edges.slang'
            graph_path.write_bytes(graph.canonical_asset(document))
            (shaders / 'primary.slang').write_text(
                'float3 TracePrimary(SceneContext scene, RayLaunch launch, inout RayQueryContext queries,\n'
                '                    TracePrimaryResources resources)\n'
                '{\n    resources.Hits[0].EdgesCount = 1;\n    return float3(0);\n}\n')
            (shaders / 'shade.slang').write_text(
                'float3 ShadeRecordedHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries,\n'
                '                        ShadeRecordedHitResources resources)\n'
                '{\n    return resources.Hits[0].Edges[0].Begin.xyz;\n}\n')
            manifest = source / 'main.lushader.json.in'
            manifest.write_text(manifest.read_text().replace('.lusl"', '.slang"'))
        with tempfile.TemporaryDirectory() as temporary:
            built = self.cook(Path(temporary), ['metal', 'wgsl'], edit=to_slang)
            for target in ('metal', 'wgsl'):
                self.check_record_interface(built, target, is_byte_addressed=False)
        with tempfile.TemporaryDirectory() as temporary, self.force_byte_address_records():
            with self.assertRaisesRegex(ToolingError, 'only LUSL callbacks can address') as failure:
                self.cook(Path(temporary), ['wgsl'], edit=to_slang)
            self.assertIn('Packed words', failure.exception.message)

    def test_read_only_record_bindings_reject_stores(self):
        def store_in_reader(source):
            shade = source / 'main_shaders/shade.lusl'
            shade.write_text(shade.read_text().replace(
                '    EdgesData edges = resources.Hits[0];\n',
                '    resources.Hits[0].EdgesCount = 1;\n    EdgesData edges = resources.Hits[0];\n'))
        # The checker rejects the store before either lowering, so byte-address storage keeps the rule.
        read_only = r'shade\.lusl:29:5: error LUSL0509 not-assignable: StructuredBuffer<EdgesData> is read-only'
        for is_forced in (False, True):
            with self.subTest(byte_address=is_forced), tempfile.TemporaryDirectory() as temporary:
                if is_forced:
                    with self.force_byte_address_records(), self.assertRaisesRegex(ToolingError, read_only):
                        self.cook(Path(temporary), ['wgsl'], edit=store_in_reader)
                else:
                    with self.assertRaisesRegex(ToolingError, read_only):
                        self.cook(Path(temporary), ['wgsl'], edit=store_in_reader)

    def test_record_capacity_is_admitted_before_allocation(self):
        stride = 9232
        largest = ray.MAX_BUFFER_BYTES // stride
        # The 32-bit product of this count wraps to a small size; Python's exact product still exceeds the cap.
        wrapping = 2 ** 32 // stride + 1
        self.assertLess(wrapping * stride % 2 ** 32, ray.MAX_BUFFER_BYTES)

        def with_count(count):
            def edit(source):
                graph_path = source / 'main.lurender.json'
                document = json.loads(graph_path.read_text())
                node = next(node for node in document['configurations'][0]['nodes'] if node['id'] == 'hits')
                node['shader_struct']['count'] = count
                graph_path.write_bytes(graph.canonical_asset(document))
            return edit
        for count in (largest + 1, wrapping):
            with self.subTest(count=count), tempfile.TemporaryDirectory() as temporary:
                with self.assertRaisesRegex(ToolingError, 'exceeds the persistent buffer limit'):
                    self.cook(Path(temporary), ['wgsl'], edit=with_count(count))
                self.assertFalse((Path(temporary) / 'build/current.json').exists())
        with tempfile.TemporaryDirectory() as temporary:
            built = self.cook(Path(temporary), ['wgsl'], edit=with_count(largest))
            contents = execution._runtime_contents(built['package'], 'Default')
            self.assertEqual(largest * stride, contents['resources'][contents['passes'][0]['Buffer1']]['Width'])

if __name__ == '__main__':
    unittest.main()
