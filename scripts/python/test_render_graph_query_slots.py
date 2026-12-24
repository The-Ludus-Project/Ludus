"""Typed LUSL query providers resolved during the offline render-graph build (issue 3683)."""
from copy import deepcopy
import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path

from ludus_tools import render_graph as graph, render_graph_build as build, render_graph_ray as ray
from ludus_tools import render_graph_execution as execution
from ludus_tools import render_graph_query_slots as query_slots
from ludus_tools.errors import ToolingError

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests/sdk_consumer/rg2/query_providers'
HAS_COMPILERS = all(name in os.environ for name in ('LUDUS_RG1_HELPER', 'LUDUS_RG1_SLANG', 'LUDUS_RG1_CROSS'))
PROVIDER_CONFIGURATIONS = ('ProviderDefault', 'ProviderBvh')
SDK_SHADERS = ROOT / 'modules/graphics/renderer/shaders'
# The fixture binds engine implementations. Most tests change provider source, so they start from
# project-owned copies: the same headers under another type name, as the Algorithm Library makes them.
PROJECT_COPIES = (('Loop', 'LoopTriangleQueries', 'main_shaders/loop_queries.luslh', 'triangle_loop_queries.luslh',
                   'TriangleLoopQueries', ('Triangles',)),
                  ('Bvh', 'BvhTriangleQueries', 'main_shaders/bvh_queries.luslh', 'compute_bvh_queries.luslh',
                   'ComputeBvhQueries', ('Triangles', 'BvhNodes')))


class QuerySlotFixture(unittest.TestCase):
    """A copy of the query provider fixture whose manifest and graph each test may change."""

    uses_project_copies = True

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.source = self.root / 'source'
        shutil.copytree(FIXTURE, self.source)
        self.manifest_path = self.source / 'main.lushader.json'
        self.manifest = json.loads((self.source / 'main.lushader.json.in').read_text().replace(
            '@RG2_TEST_PROFILES@', '["metal"]'))
        self.graph_path = self.source / 'main.lurender.json'
        self.graph = json.loads(self.graph_path.read_text())
        if self.uses_project_copies:
            self.slot['providers'] = [self.copy_provider(*item) for item in PROJECT_COPIES]
        self.write()

    def copy_provider(self, identity, type_name, source, engine_source, engine_type, resources):
        """Write a project-owned copy of an engine provider and return its declaration."""
        text = (SDK_SHADERS / engine_source).read_text().replace(engine_type, type_name)
        (self.source / source).write_text(text)
        return {'id': identity, 'type': type_name, 'source': source, 'resources': list(resources)}

    def write(self):
        self.manifest_path.write_text(json.dumps(self.manifest, indent=2))
        self.graph_path.write_bytes(graph.canonical_asset(self.graph))

    @property
    def slot(self):
        return self.manifest['query_slots'][0]

    def trace(self, configuration):
        return next(node for node in next(item for item in self.graph['configurations']
                                          if item['id'] == configuration)['nodes'] if node['id'] == 'trace')

    def capture(self, helper=None):
        return build.capture_graph_shader_inputs(self.manifest_path, helper=helper or self.root)

    def assert_slot_failure(self, pattern, field='invocation.query_provider', configuration=None):
        self.write()
        with self.assertRaises(ToolingError) as failed:
            self.capture()
        error = failed.exception
        self.assertEqual('RenderGraphBuildQuerySlot', error.code)
        self.assertRegex(error.message, pattern)
        self.assertEqual(field, error.location['field'])
        self.assertEqual('trace', error.location['node'])
        self.assertEqual('main.lurender.json', error.location['source'])
        if configuration is not None:
            self.assertEqual(configuration, error.location['configuration'])
        return error


class QuerySlotDeclarationTests(QuerySlotFixture):
    def test_fixture_declares_one_traversal_slot_with_two_providers(self):
        slots = query_slots.validate(self.manifest, build)
        self.assertEqual(['SceneTriangles'], list(slots))
        self.assertEqual(['Loop', 'Bvh'], [provider['id'] for provider in slots['SceneTriangles']['providers']])

    def test_declarations_reject_malformed_or_inconsistent_slots(self):
        cases = {
            'duplicate query slot': lambda value: value['query_slots'].append(deepcopy(value['query_slots'][0])),
            "expected \\('SceneTraversal'": lambda value: value['query_slots'][0].update(role='Shading'),
            'expected \\(\'compute\'': lambda value: value['query_slots'][0].update(stage='fragment'),
            'resources are unique names': lambda value: value['query_slots'][0].update(resources=['Lights']),
            'the slot does not admit BvhNodes': lambda value: value['query_slots'][0].update(resources=['Triangles']),
            'default names no provider': lambda value: value['query_slots'][0].update(default='Absent'),
            'duplicate query provider': lambda value: value['query_slots'][0]['providers'].append(
                dict(value['query_slots'][0]['providers'][0], type='OtherQueries')),
            'two providers name one type': lambda value: value['query_slots'][0]['providers'][1].update(
                type='LoopTriangleQueries'),
            'package-relative .luslh': lambda value: value['query_slots'][0]['providers'][0].update(
                source='../loop_queries.luslh'),
            'set interface_source': lambda value: value['query_slots'][0].update(interface='SurfaceQueries'),
            'profiles are a nonempty, unique subset': lambda value: value['query_slots'][0]['providers'][0].update(
                profiles=['spirv']),
            "'SceneTriangles' is not a declared Component": lambda value: value['query_slots'][0]['providers'][0]
                .update(requires=['SceneTriangles']),
        }
        for message, change in cases.items():
            with self.subTest(message=message):
                value = deepcopy(self.manifest)
                change(value)
                with self.assertRaisesRegex(ToolingError, message):
                    build.validate_manifest(value)

    def test_generated_entry_is_deterministic_and_checks_conformance(self):
        slots = query_slots.validate(self.manifest, build)
        slot = slots['SceneTriangles']
        binding = [(slot, slot['providers'][1])]
        text = query_slots.entry_source(binding)
        self.assertEqual(text, query_slots.entry_source(deepcopy(binding)))
        self.assertIn('#include "scene_triangle_queries.luslh"', text)
        self.assertIn('#define QUERY_SLOT_SceneTriangles BvhTriangleQueries', text)
        self.assertIn('#include "main_shaders/bvh_queries.luslh"', text)
        self.assertIn('static_assert(ProviderConforms0<BvhTriangleQueries> == true', text)
        self.assertIn('static_assert(SceneTraversalConforms<BvhTriangleQueries> == true', text)
        self.assertIn('Hit TraceWorld(in float32x3 originWorld,', text)

    def test_reflected_uses_ignore_comments_and_line_directives(self):
        lowered = (b'#line 3 "TraceComputeBvh.luslh"\n// TraceComputeBvh in a comment\n'
                   b'Hit Closest() { return TraceTriangleLoop(o, d, n, f, false); }\n')
        self.assertEqual({query_slots.TRIANGLES}, query_slots.reflected_uses(lowered))
        self.assertEqual({query_slots.TRIANGLES, query_slots.BVH_NODES},
                         query_slots.reflected_uses(b'return TraceComputeBvh(o, d, n, f, true);'))

    def test_provider_traversal_requires_a_slot_and_excludes_custom_fields(self):
        stock = self.trace('ProviderDefault')['invocation']
        for invocation, message in ((dict(stock, traversal_source='a.slang'), 'requires traversal_source'),
                                    ({key: value for key, value in stock.items() if key != 'query_slot'},
                                     'requires query_slot'),
                                    (dict(stock, traversal='TriangleLoop'), 'accept neither')):
            with self.subTest(message=message):
                self.trace('ProviderDefault')['invocation'] = invocation
                with self.assertRaisesRegex(ToolingError, message):
                    self.write()
                    graph.compile_graph(self.graph_path, configuration='ProviderDefault')
        self.trace('ProviderDefault')['invocation'] = stock

    def test_unresolved_provider_passes_record_a_custom_traversal(self):
        plan = graph.compile_graph(self.graph_path, configuration='ProviderBvh')
        operation = next(item for item in plan['passes'] if item['kind'] == 'RayTracing')
        variant = ray.program_tuple(operation['pipeline'])
        self.assertEqual(ray.PROVIDER_TRAVERSAL_TAG + 'SceneTriangles.Bvh', variant[-1])
        self.assertEqual('Custom', ray.get_traversal(variant))


class QuerySlotResolutionTests(QuerySlotFixture):
    """Failures that resolution reports before any shader is lowered or compiled."""

    def test_unknown_slot_lists_the_declared_slots(self):
        self.trace('ProviderDefault')['invocation']['query_slot'] = 'Absent'
        self.assert_slot_failure("declares no query slot 'Absent' \\(declared: SceneTriangles\\)",
                                 field='invocation.query_slot', configuration='ProviderDefault')

    def test_missing_provider_names_the_choices(self):
        node = self.trace('ProviderBvh')
        node['invocation']['query_provider'] = 'Absent'
        node.pop('options')
        node.pop('overrides')
        self.assert_slot_failure("query slot path SceneTriangles: no provider 'Absent'. Choose one of Loop, Bvh",
                                 configuration='ProviderBvh')

    def test_ambiguous_slot_without_default_needs_a_choice(self):
        self.slot.pop('default')
        self.assert_slot_failure('2 providers \\(Loop, Bvh\\) match and the slot has no default. Set '
                                 'query_slots.SceneTriangles.default, or choose one with invocation.query_provider',
                                 configuration='ProviderDefault')

    def test_single_provider_binds_without_a_default(self):
        self.slot.pop('default')
        self.slot['providers'] = self.slot['providers'][:1]
        self.trace('ProviderBvh').pop('options')
        self.trace('ProviderBvh').pop('overrides')
        self.trace('ProviderBvh')['invocation'].pop('query_provider')
        self.write()
        plans = [graph.compile_graph(self.graph_path, configuration=identity) for identity in PROVIDER_CONFIGURATIONS]
        slots = query_slots.validate(self.manifest, build)
        for plan in plans:
            operation = next(item for item in plan['passes'] if item['kind'] == 'RayTracing')
            binding = query_slots._bind(slots, 'SceneTriangles', None, operation, build)
            self.assertEqual(['Loop'], [provider['id'] for _, provider in binding])

    def test_dependency_cycle_reports_the_path(self):
        component = {'id': 'Intersection', 'interface': 'TriangleTest', 'interface_source': 'main_shaders/test.luslh',
                     'role': 'Component', 'stage': 'compute', 'resources': ['Triangles'],
                     'providers': [{'id': 'Edges', 'type': 'EdgeTest', 'source': 'main_shaders/edges.luslh',
                                    'resources': ['Triangles'], 'requires': ['Fallback']}]}
        fallback = {**deepcopy(component), 'id': 'Fallback',
                    'providers': [{'id': 'Loop', 'type': 'LoopTest', 'source': 'main_shaders/loop.luslh',
                                   'resources': ['Triangles'], 'requires': ['Intersection']}]}
        self.manifest['query_slots'] += [component, fallback]
        self.slot['providers'][0]['requires'] = ['Intersection']
        self.assert_slot_failure('query slot dependency cycle Intersection.Edges -> Fallback.Loop -> Intersection. '
                                 'Remove one requires entry', field='invocation.query_slot',
                                 configuration='ProviderDefault')

    def test_dependency_without_a_unique_provider_names_its_path(self):
        component = {'id': 'Intersection', 'interface': 'TriangleTest', 'interface_source': 'main_shaders/test.luslh',
                     'role': 'Component', 'stage': 'compute', 'resources': ['Triangles'],
                     'providers': [{'id': name, 'type': name + 'Test', 'source': 'main_shaders/test.luslh',
                                    'resources': ['Triangles']} for name in ('Edges', 'Plucker')]}
        self.manifest['query_slots'].append(component)
        self.slot['providers'][0]['requires'] = ['Intersection']
        error = self.assert_slot_failure('query slot path SceneTriangles.Loop -> Intersection: 2 providers',
                                         field='invocation.query_slot')
        self.assertNotIn('invocation.query_provider', error.message)

    def test_profile_mismatch_names_the_missing_profile_and_repair(self):
        self.manifest['profiles'] = ['metal', 'spirv']
        self.slot['providers'][1]['profiles'] = ['metal']
        self.assert_slot_failure('provider SceneTriangles.Bvh admits metal, but the package also builds spirv. '
                                 'Bind a provider that admits every package profile, or remove spirv',
                                 configuration='ProviderBvh')

    def test_component_slot_cannot_be_bound_by_a_pass(self):
        self.slot['role'] = 'Component'
        self.assert_slot_failure('has role Component; a pass binds only a SceneTraversal slot',
                                 field='invocation.query_slot')

    def test_missing_provider_source_is_located_at_the_node(self):
        (self.source / 'main_shaders/loop_queries.luslh').unlink()
        self.assert_slot_failure('names main_shaders/loop_queries.luslh, which does not exist',
                                 configuration='ProviderDefault')


@unittest.skipUnless(HAS_COMPILERS, 'set LUDUS_RG1_HELPER, LUDUS_RG1_SLANG and LUDUS_RG1_CROSS')
class QuerySlotBuildTests(QuerySlotFixture):
    """Provider entries lowered with luslc and compiled with the pinned Slang compiler."""

    def build(self, output='build'):
        self.write()
        return build.build_package(self.manifest_path, self.root / output, helper=os.environ['LUDUS_RG1_HELPER'],
                                   compiler=os.environ['LUDUS_RG1_SLANG'], spirv_cross=os.environ['LUDUS_RG1_CROSS'])

    def report(self, output='build'):
        return json.loads((self.root / output / 'build-report.json').read_text())

    def kernels(self, result):
        descriptor = json.loads((Path(result['package']) / 'package.json').read_text())
        return {program['id']: program['key'] for program in descriptor['programs']}

    def test_both_choices_resolve_to_custom_traversals_of_generated_entries(self):
        result = self.build()
        package = Path(result['package'])
        descriptor = json.loads((package / 'package.json').read_text())
        bindings = {record['id']: record for record in self.report()['query_bindings']}
        self.assertEqual(['SceneTriangles.Bvh', 'SceneTriangles.Loop'], sorted(bindings))
        self.assertEqual(['BvhNodes', 'Triangles'], bindings['SceneTriangles.Bvh']['uses'])
        self.assertEqual(['Triangles'], bindings['SceneTriangles.Loop']['uses'])
        self.assertEqual([('ProviderBvh', 'Main/trace')], [(item['configuration'], item['instance'])
                                                     for item in bindings['SceneTriangles.Bvh']['passes']])
        self.assertEqual('_ludus_query/SceneTriangles/Bvh.lusl.slang', bindings['SceneTriangles.Bvh']['module'])
        traversals = {}
        for configuration in ('TriangleLoop', 'ComputeBvh', *PROVIDER_CONFIGURATIONS):
            _, _, passes, _ = execution.lower_plan(descriptor, configuration)
            traversals[configuration] = next(item['Traversal'] for item in passes if item['Program'] == 'RayTracing')
        self.assertEqual({'TriangleLoop': 'TriangleLoop', 'ComputeBvh': 'ComputeBvh', 'ProviderDefault': 'Custom',
                          'ProviderBvh': 'Custom'}, traversals)
        # The fixture links one kernel per ray program, so each software recipe holds one program.
        software = [program for recipe in descriptor['recipes']
                    if recipe['technique'] == ray.TECHNIQUE and not recipe['native_ray_queries']
                    for program in recipe['ray_programs']]
        for binding in ('SceneTriangles.Bvh', 'SceneTriangles.Loop'):
            self.assertIn(['Generate', 'Miss', 'Closest', ray.CUSTOM_TRAVERSAL_TAG + bindings[binding]['module']],
                          software)
        for configuration in PROVIDER_CONFIGURATIONS:
            destination = self.root / f'{configuration}.lurgrt'
            execution.cook_runtime(str(package), destination, configuration=configuration)
            self.assertTrue(destination.is_file())
        # A rebuild from the same sources reproduces the generation and its binding records.
        again = self.build()
        self.assertEqual(result['generation'], again['generation'])
        self.assertEqual(bindings, {record['id']: record for record in self.report()['query_bindings']})

    def test_changing_one_provider_rebuilds_only_its_kernel(self):
        self.manifest['techniques'][-1]['scene_interface']['kernel_linking'] = 'PerProgram'
        first = self.build()
        before = self.kernels(first)
        bvh = self.source / 'main_shaders/bvh_queries.luslh'
        stock = bvh.read_text()
        # A comment does not reach the lowered provider entry, so every kernel keeps its identity.
        bvh.write_text(stock + '\n// Provider revision.\n')
        self.assertEqual(before, self.kernels(self.build()))
        bvh.write_text(stock.replace('farDistanceWorld, true,', 'farDistanceWorld * float32(1), true,'))
        changed = self.build()
        after = self.kernels(changed)
        self.assertNotEqual(first['generation'], changed['generation'])
        self.assertGreater(changed['cache_hits'], 0)
        differing = sorted(identity for identity in before if before[identity] != after.get(identity))
        self.assertEqual(1, len(differing), differing)
        # Raster programs and every kernel without the BVH provider keep their artifact keys.
        self.assertTrue(all(before[identity] == after[identity] for identity in before if identity not in differing))

    def test_failures_name_slot_and_repair_and_preserve_the_generation(self):
        self.build()
        published = (self.root / 'build/current.json').read_bytes()
        bvh = self.source / 'main_shaders/bvh_queries.luslh'
        stock = bvh.read_text()

        self.slot['providers'][1]['resources'] = ['Triangles']
        self.write()
        with self.assertRaisesRegex(ToolingError, 'query provider SceneTriangles.Bvh calls engine queries that read '
                                    'BvhNodes, which its declaration omits'):
            self.build()
        self.assertEqual(published, (self.root / 'build/current.json').read_bytes())
        self.slot['providers'][1]['resources'] = ['Triangles', 'BvhNodes']

        bvh.write_text(stock.replace('struct BvhTriangleQueries : TriangleQueries', 'struct BvhTriangleQueries'))
        with self.assertRaises(ToolingError) as failed:
            self.build()
        self.assertIn('query slot SceneTriangles bound to provider Bvh', failed.exception.message)
        self.assertIn('does not implement TriangleQueries', failed.exception.message)
        self.assertEqual('_ludus_query/SceneTriangles/Bvh.lusl', failed.exception.location['source'])
        self.assertEqual(published, (self.root / 'build/current.json').read_bytes())

        specialized = stock.replace('struct BvhTriangleQueries', '''template <typename T>
uint32 CountSpecializedQuery(in T value)
{
    if constexpr (true)
    {
        return 1;
    }
    return 0;
}

struct BvhTriangleQueries''').replace(
            'return TraceComputeBvh(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, false,',
            'uint32 first = CountSpecializedQuery(nearDistanceWorld);\n'
            '        uint32 second = CountSpecializedQuery(first);\n'
            '        return TraceComputeBvh(originWorld, directionWorld, nearDistanceWorld + float32(first - second), '
            'farDistanceWorld, false,')
        self.assertNotEqual(stock, specialized)
        bvh.write_text(specialized)
        self.manifest['budgets']['specializations'] = 1
        with self.assertRaises(ToolingError) as failed:
            self.build()
        self.assertIn('query slot SceneTriangles bound to provider Bvh', failed.exception.message)
        self.assertIn('Increase budgets.specializations', failed.exception.message)
        self.assertEqual(published, (self.root / 'build/current.json').read_bytes())

        self.manifest['budgets'].pop('specializations')
        bvh.write_text(stock)
        self.build()


if __name__ == '__main__':
    unittest.main()
