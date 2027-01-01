"""Role-scoped operation resolution at the graph compiler and offline loader boundaries."""
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest

from ludus_tools import render_graph_build as build, render_graph_execution as execution
from ludus_tools import render_graph_operation_plan as planning
from ludus_tools.errors import ToolingError
from test_render_graph_operations import FIXTURE, HAS_COMPILERS

DELEGATE = """#pragma once
struct ProjectProposal : ProjectInterface
{
    DirectionSample Sample(in float32x2 unitSample)
    {
        PROPOSAL_Bounce child = 0;
        return child.Sample(unitSample);
    }

    float32 EvaluateDensity(in float32x3 directionTangent)
    {
        PROPOSAL_Bounce child = 0;
        return child.EvaluateDensity(directionTangent);
    }
};
"""


def make_study(source, profile='metal'):
    """A subgraph with one estimator, two class wrappers and a shared nested provider."""
    shutil.copytree(FIXTURE, source)
    manifest = json.loads((source / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', json.dumps([profile])))
    leaf = manifest['operations'][0]
    leaf['default'] = 'Uniform'
    parent = deepcopy(leaf)
    parent.update(id='Project', interface='ProjectInterface', default='Delegate',
                  providers=[dict(id='Delegate', type='ProjectProposal', source='delegate.luslh',
                                  measure='SolidAngle', profiles=[profile], requires=[dict(id='Bounce', version=1)])])
    manifest['operations'].append(parent)
    (source / 'delegate.luslh').write_text(DELEGATE)
    for program in manifest['programs'][:2]:
        program['operation'] = dict(id='Project', version=1, scene_role='receiver')
    manifest['programs'][1]['operation']['selections'] = [
        {'id': 'Bounce', 'class': 'Analytic', 'provider': 'Cosine'}]
    graph_path = source / 'main.lurender.json'
    graph = json.loads(graph_path.read_text())
    child = dict(version=2, id='Transport', default='Uniform', configurations=[])
    for config in graph['configurations']:
        scene = next(node for node in config['nodes'] if node['kind'] == 'Scene')
        scene['domains'] = {'receiver': ['Opaque', 'Analytic']}
        trace = next(node for node in config['nodes'] if node['kind'] == 'ComputePipeline')
        config['nodes'].remove(trace)
        config['nodes'].append(dict(id='trace', kind='Subgraph', asset='transport.lurender.json',
                                    configuration=config['id']))
        inputs = [{'id': item['id'], 'type': item['type']} for item in trace['inputs']]
        edges = [{'from': 'input.' + item['id'], 'to': 'trace.' + item['id']} for item in inputs]
        child['configurations'].append(dict(id=config['id'], nodes=[trace], inputs=inputs, edges=edges,
            outputs=[dict(id='color', type='ColorTexture', source='trace.color', required=False)]))
    graph_path.write_text(json.dumps(graph))
    (source / 'transport.lurender.json').write_text(json.dumps(child))
    estimator = source / 'main_shaders/estimate.luslh'
    estimator.write_text(estimator.read_text().replace('SampleDirection(', 'SampleDirectionForAnalytic(')
                         .replace('EvaluateDirectionDensity(', 'EvaluateDirectionDensityForAnalytic('))
    return manifest


def cook_study(directory, profile):
    """Reproduce both runtime inputs for ludus_sdk_direction_proposals in a fresh directory."""
    root = Path(directory).resolve()
    source = root / 'project'
    manifest = make_study(source, profile)
    path = source / 'main.lushader.json'
    path.write_text(json.dumps(manifest))
    report = build.build_package(path, root / 'build', helper=os.environ['LUDUS_RG1_HELPER'],
                                 compiler=os.environ['LUDUS_RG1_SLANG'], spirv_cross=os.getenv('LUDUS_RG1_CROSS'),
                                 validator=os.getenv('LUDUS_RG1_VALIDATOR'))
    for name in ('Uniform', 'Cosine'):
        execution.cook_runtime(report['package'], root / (name + '.lurgrt'), configuration=name,
                               available_capabilities={'compute-storage'})
    return report


class OperationPlanTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / 'graph'
        self.value = make_study(self.source)
        self.manifest = self.source / 'main.lushader.json'
        self.output = self.root / 'build'

    def cook(self):
        self.manifest.write_text(json.dumps(self.value))
        return build.build_package(self.manifest, self.output, helper=os.environ.get('LUDUS_RG1_HELPER', ''),
                                   compiler=os.environ.get('LUDUS_RG1_SLANG'), spirv_cross=os.environ.get('LUDUS_RG1_CROSS'))

    def test_shortest_path_and_capacity_precede_shader_compilation(self):
        original = self.value
        for pattern, change in (
            ('missing operation', lambda leaf, parent: parent['requires'][0].update(id='Missing')),
            ('unsupported version', lambda leaf, parent: parent['requires'][0].update(version=2)),
            ('dependency cycle', lambda leaf, parent: parent['requires'][0].update(id='Project')),
            ('ambiguous providers Cosine, Uniform', lambda leaf, parent: leaf.pop('default')),
            ('unsupported inline-ray-queries', lambda leaf, parent: leaf['providers'][1].update(
                capabilities=['inline-ray-queries'])),
            ('does not cover', lambda leaf, parent: leaf['providers'][1].update(domains={'receiver': ['Opaque']})),
        ):
            with self.subTest(pattern=pattern):
                self.value = deepcopy(original)
                change(self.value['operations'][0], self.value['operations'][1]['providers'][0])
                with self.assertRaisesRegex(ToolingError, pattern) as failed:
                    self.cook()
                self.assertEqual('transport.lurender.json', failed.exception.location['source'])
                self.assertIn('ProposalStudy/trace/trace', failed.exception.binding_path)
        self.value = original
        self.value['budgets'][planning.BUDGET] = 3
        with self.assertRaisesRegex(ToolingError, 'exceed budgets.operation_specializations'):
            self.cook()

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_provider_error_points_at_authored_dependency(self):
        header = self.source / 'main_shaders/cosine.luslh'
        header.write_text(header.read_text().replace('sqrt(1 - unitSample.x)', 'unknownSymbol'))
        with self.assertRaises(ToolingError) as failed:
            self.cook()
        self.assertEqual('main_shaders/cosine.luslh', failed.exception.location['source'])

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_scoped_cook(self):
        report = self.cook()
        inventory = report['operation_inventory']
        self.assertEqual(4, len(inventory['specializations']))
        self.assertEqual(2, len(inventory['callers']))
        first = inventory['wrappers']['EstimateUniform']['roots']
        second = inventory['wrappers']['EstimateCosine']['roots']
        self.assertEqual(first['Opaque'], second['Opaque'])
        self.assertEqual(first['Opaque'], first['Analytic'])
        self.assertNotEqual(second['Opaque'], second['Analytic'])
        package = build.verify_package(report['package'])
        self.assertEqual(inventory, package['operation_inventory'])
        # This suite also runs against the relocated SDK. The Editor must recover the exact nested
        # implementation it could inspect from the selected offline generation.
        from ludus_tools import render_graph_provider_library as library
        inspected = library.describe(self.manifest, helper=os.environ['LUDUS_RG1_HELPER'], output=self.output)
        bound, = [row for row in inspected['operation_choices'] if row['is_bound'] and
                  row['program'] == 'EstimateCosine' and row['class'] == 'Analytic' and row['operation'] == 'Bounce']
        self.assertEqual(inventory['specializations'][second['Analytic']]['requires']['Bounce'], bound['key'])
        self.assertEqual(report['generation'], bound['compiled'][0]['generation'])
        runtime = self.root / 'cosine.lurgrt'
        execution.cook_runtime(report['package'], runtime, configuration='Cosine',
                               available_capabilities={'compute-storage'})
        names = execution.resource_names_path(runtime)
        saved = runtime.read_bytes(), names.read_bytes()
        sidecar = json.loads(saved[1])['operation_inventory']
        self.assertEqual(['EstimateCosine'], list(sidecar['wrappers']))
        self.assertEqual(['transport.lurender.json'], [row['source'] for row in sidecar['callers']])
        # The graph is cooked without a resident World. Even an empty class needs the capability.
        with self.assertRaisesRegex(ToolingError, 'requires compute-storage'):
            execution.cook_runtime(report['package'], runtime, configuration='Uniform', available_capabilities=set())
        self.assertEqual(saved, (runtime.read_bytes(), names.read_bytes()))
        for mutate in (lambda payload: payload['operation_inventory'].update(version=99),
                       lambda payload: payload['operation_inventory']['wrappers']['EstimateCosine'].update(profiles=[]),
                       lambda payload: payload['operation_inventory']['specializations'].pop(second['Analytic']),
                       lambda payload: payload['plans'][0]['operation_plan'][0]['roots'].pop('Opaque'),
                       lambda payload: payload['operation_inventory']['callers'][0].update(kernels={})):
            damaged = deepcopy(package)
            mutate(damaged)
            with self.assertRaisesRegex(ToolingError, 'operation_inventory'):
                planning.verify(damaged, build)
        pointer = self.output / 'current.json'
        prior = pointer.read_bytes()
        self.value['operations'][0].pop('default')
        with self.assertRaisesRegex(ToolingError, 'ambiguous providers'):
            self.cook()
        self.assertEqual(prior, pointer.read_bytes())
        self.assertEqual(package, build.verify_package(execution.resolve_generation(self.output)))

    def test_shortest_error_beats_deeper_branch_and_survives_reordering(self):
        leaf, parent = self.value['operations']
        # The lexically earlier branch leads to a missing operation two edges away.
        for provider in leaf['providers']:
            provider['requires'] = [dict(id='Deep', version=1)]
        parent['providers'][0]['requires'].append(dict(id='Near', version=1))
        paths = []
        for _ in range(2):
            with self.assertRaisesRegex(ToolingError, 'Near@1.*missing operation') as error:
                self.cook()
            paths.append(error.exception.binding_path)
            self.value['operations'].reverse()
            parent['providers'][0]['requires'].reverse()
        self.assertEqual(paths[0], paths[1])

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_permutation_and_stage_cache(self):
        initial = self.cook()['operation_inventory']
        self.value['operations'].reverse()
        self.value['programs'].reverse()
        for operation in self.value['operations']:
            operation['providers'].reverse()
        graph_path = self.source / 'main.lurender.json'
        graph = json.loads(graph_path.read_text())
        for config in graph['configurations']:
            camera = next(node for node in config['nodes'] if node['kind'] == 'Camera')
            camera['id'] = 'otherCamera'
            for edge in config['edges']:
                for endpoint in ('from', 'to'):
                    edge[endpoint] = edge[endpoint].replace('camera.', 'otherCamera.')
        graph_path.write_text(json.dumps(graph))
        warm = self.cook()
        self.assertEqual(initial, warm['operation_inventory'])
        self.assertEqual(0, warm['cache_misses'])

        def kernel(inventory, program):
            keys = [row['kernels']['metal'] for row in inventory['callers'] if row['program'] == program]
            self.assertEqual(1, len(keys))
            self.assertEqual(1, len(keys[0]))
            return keys[0][0]

        cosine = kernel(initial, 'EstimateCosine')
        uniform = kernel(initial, 'EstimateUniform')
        key = json.loads((self.output / 'cache' / cosine / 'cache.json').read_text())['identity']
        self.assertEqual(cosine, build.identity(key))
        self.assertNotEqual(cosine, build.identity({**key, 'target': 'spirv'}))
        # Change only the selected provider source. The other kernel remains reusable.
        header = self.source / 'main_shaders/cosine.luslh'
        header.write_text(header.read_text() + '\n// next source revision\n')
        changed = self.cook()['operation_inventory']
        self.assertNotEqual(cosine, kernel(changed, 'EstimateCosine'))
        self.assertEqual(uniform, kernel(changed, 'EstimateUniform'))
        program = next(p for p in self.value['programs'] if p['id'] == 'EstimateCosine')
        program['operation']['selections'][0]['provider'] = 'Uniform'
        rebound = self.cook()['operation_inventory']
        self.assertNotEqual(kernel(changed, 'EstimateCosine'), kernel(rebound, 'EstimateCosine'))
        self.assertEqual(2, len(rebound['specializations']))
        # Change the actual payload layout, not its admission limit.
        payload = self.source / 'payload.slang'
        self.value['techniques'][1]['scene_interface']['payload'] = payload.name
        payload.write_text('struct ScenePayload { float3 Radiance; };\n')
        layout = self.cook()['operation_inventory']
        payload.write_text('struct ScenePayload { float3 Radiance; uint SampleIndex; };\n')
        wider = self.cook()['operation_inventory']
        self.assertNotEqual(kernel(layout, 'EstimateUniform'), kernel(wider, 'EstimateUniform'))


if __name__ == '__main__':
    unittest.main()
