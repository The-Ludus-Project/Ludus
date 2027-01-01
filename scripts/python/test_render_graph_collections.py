"""Exercise v2 collection binding through the source and installed graph compilers."""
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest

from ludus_tools import render_graph_build as build, render_graph_execution as execution
from ludus_tools.errors import ToolingError

FIXTURE = Path(__file__).resolve().parents[2] / 'tests/sdk_consumer/rg2/mixed_query'
PROVIDERS = ['TriangleBvh', 'Analytic', 'Field']


def stage(directory, surface, blocker, *, domains=None, profile='metal'):
    shutil.copytree(FIXTURE / 'main_shaders', directory / 'main_shaders')
    manifest = directory / 'main.lushader.json'
    value = json.loads((FIXTURE / 'main.lushader.json.in').read_text().replace(
        '@RG2_TEST_PROFILES@', json.dumps([profile])))
    interface = value['techniques'][-1]['scene_interface']
    if blocker is None:
        interface['scene_query_providers'] = surface
    else:
        del interface['scene_query_providers']
        interface['query_collections'] = {'surface': 'Closest', 'blocker': 'Visibility'}
        value['version'] = 2
        value['operations'] = [
            {'id': 'Closest', 'role': 'surface', 'version': 2, 'cardinality': 'Collection',
             'providers': surface, 'reducer': 'NearestSurface'},
            {'id': 'Visibility', 'role': 'blocker', 'version': 2, 'cardinality': 'Collection',
             'providers': blocker, 'reducer': 'AnyBlocker'}]
    manifest.write_text(json.dumps(value))
    graph = json.loads((FIXTURE / 'main.lurender.json').read_text())
    if domains is not None:
        graph['configurations'][0]['nodes'][0]['domains'] = domains
    (directory / 'main.lurender.json').write_text(json.dumps(graph))
    return manifest


def cook(manifest, output):
    report = build.build_package(manifest, output, helper=Path(os.environ['LUDUS_RG1_HELPER']),
                                 compiler=Path(os.environ['LUDUS_RG1_SLANG']),
                                 spirv_cross=Path(os.environ['LUDUS_RG1_CROSS']))
    runtime = execution.cook_runtime(output, output / 'mixed.lurgrt')
    return report, runtime, json.loads(Path(runtime['resource_names']).read_text())


class CollectionTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def test_invalid_collection_contract(self):
        manifest = stage(self.root, PROVIDERS, PROVIDERS)
        for edits, reason in [
                ({'reducer': 'AnyBlocker'}, 'NearestSurface'),
                ({'reducer': None}, 'NearestSurface'),
                ({'providers': ['TriangleBvh', 'TriangleScan']}, 'overlapping triangle'),
                ({'providers': ['TriangleScan']}, 'overlapping triangle'),
                ({'providers': ['Analytic', 'Analytic']}, 'overlapping ownership'),
                ({'id': 'Visibility'}, 'distinct operation')]:
            with self.subTest(edits=edits), self.assertRaisesRegex(ToolingError, reason):
                value = json.loads(manifest.read_text())
                value['operations'][0].update(edits)
                if edits.get('reducer', '') is None:
                    del value['operations'][0]['reducer']
                build.validate_manifest(value)
        value = json.loads(manifest.read_text())
        interface = value['techniques'][-1]['scene_interface']
        interface['query_collections']['blocker'] = 'Closest'
        with self.assertRaisesRegex(ToolingError, 'declared blocker'):
            build.validate_manifest(value)
        interface['scene_query_providers'] = PROVIDERS
        with self.assertRaisesRegex(ToolingError, 'remove scene_query_providers'):
            build.validate_manifest(value)

    @unittest.skipUnless(os.environ.get('LUDUS_RG1_HELPER'), 'set LUDUS_RG1_HELPER to installed graph helpers')
    def test_omitted_blocker_needs_explicit_scene_exclusion(self):
        helper = Path(os.environ['LUDUS_RG1_HELPER'])
        manifest = stage(self.root / 'limited', PROVIDERS, PROVIDERS)
        value = json.loads(manifest.read_text())
        value['budgets']['operation_specializations'] = 2
        manifest.write_text(json.dumps(value))
        with self.assertRaisesRegex(ToolingError, '3 operation specializations'):
            build.prepare_sources(manifest, helper)
        manifest = stage(self.root / 'missing', PROVIDERS, PROVIDERS[:-1])
        with self.assertRaisesRegex(ToolingError, 'missing blocker coverage for Field'):
            build.prepare_sources(manifest, helper)
        manifest = stage(self.root / 'empty', [], [])
        with self.assertRaisesRegex(ToolingError, 'declare Scene.domains'):
            build.prepare_sources(manifest, helper)
        manifest = stage(self.root / 'roles', PROVIDERS, PROVIDERS[:-1],
                         domains={'blocker': ['Opaque', 'Analytic']})
        plans = build.prepare_sources(manifest, helper)[7]
        service = plans[0]['passes'][0]['scene_service']
        self.assertIn('Field', service['surface']['classes'])
        self.assertNotIn('Field', service['blocker']['classes'])

    @unittest.skipUnless(all(os.environ.get('LUDUS_RG1_' + name) for name in ('HELPER', 'SLANG', 'CROSS')),
                         'supply the SDK helpers and shader tools')
    def test_reuse_built_in_kernels_and_verify_the_offline_inventory(self):
        output = self.root / 'compiled'
        baseline, runtime, _ = cook(stage(self.root / 'legacy', PROVIDERS, None), output)
        for name, members in [('ordered', PROVIDERS), ('reversed', PROVIDERS[::-1])]:
            manifest = stage(self.root / name, members, PROVIDERS[::-1])
            report, package, names = cook(manifest, output)
            self.assertEqual(report['cache_misses'], 0)
            self.assertEqual(report['counts'], baseline['counts'])
            self.assertEqual(package['stages'], runtime['stages'])
            table = report['query_collections']
            self.assertEqual(table, names['query_collections'])
            from ludus_tools import render_graph_provider_library as library
            inspected = library.describe(manifest, helper=os.environ['LUDUS_RG1_HELPER'], output=output)
            self.assertEqual(table, inspected['query_collections'])
            self.assertEqual(report['generation'], inspected['published_generation'])
            self.assertFalse(inspected['operation_choices'])
            self.assertEqual(table['specialization_count'], len(PROVIDERS))
            self.assertEqual(table['operations']['surface']['providers'], PROVIDERS)
            self.assertEqual(table['operations']['blocker']['empty'], 'Clear')
            self.assertEqual(len(table['callers']), 3)
            self.assertTrue(all(row['kernels']['metal'] for row in table['callers']))
            with self.assertRaisesRegex(ToolingError, 'compute-storage'):
                execution.cook_runtime(output, output / 'unavailable.lurgrt', available_capabilities=[])
            payload = build.verify_package(output / 'generations' / report['generation'])
            payload['query_collections']['callers'][0]['kernels']['metal'].clear()
            with self.assertRaisesRegex(ToolingError, 'inconsistent query collections'):
                build.collections.verify(payload, build)
