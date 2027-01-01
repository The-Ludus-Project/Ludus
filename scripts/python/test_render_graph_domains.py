"""Exercise per-role scene domains through authoring, build checks, numeric lowering, packages and their sidecar."""
import json
import os
from pathlib import Path
import shutil
import struct
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph, render_graph_build as build, render_graph_execution as execution
from ludus_tools import render_graph_domains as domains
from ludus_tools.errors import ToolingError
import test_render_graph_ray as ray_tests

RECEIVERS = {'receiver': ['Opaque'], 'blocker': ['Opaque']}


class SceneDomainTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def create(self, template='raster', **options):
        self.path = graph.new_workspace(self.root / 'sources', output='offscreen', renderer_static=True,
                                        template=template, **options)
        self.document = json.loads(self.path.read_text())
        self.configuration = self.document['configurations'][0]

    def declare(self, value):
        node = next(node for node in self.configuration['nodes'] if node['kind'] == 'Scene')
        node.pop('domains', None)
        if value is not None:
            node['domains'] = value
        self.path.write_bytes(graph.canonical_asset(self.document))

    def prepare(self):
        """Run the build up to shader compilation and return the plan of the first configuration."""
        environment = ray_tests.stand_in_luslc(self.root)
        if environment is None:
            self.skipTest('set LUDUS_LUSLC to lower the LUSL recipes')
        helper = self.root / 'helpers'
        if not helper.exists():
            ray_tests.stage_helper(helper)
        plans = []
        original = domains.check

        def record(plan, module):
            plans.append(plan)
            original(plan, module)

        manifest = self.path.with_suffix('').with_suffix('.lushader.json')
        with patch.object(domains, 'check', side_effect=record), patch.dict(os.environ, environment):
            build.prepare_sources(manifest, helper)
        return next(plan for plan in plans if plan['configuration'] == self.configuration['id'])

    def reject(self, value, *fragments):
        self.declare(value)
        with self.assertRaises(ToolingError) as raised:
            self.prepare()
        message = str(raised.exception)
        for fragment in ('SceneDomain', *fragments):
            self.assertIn(fragment, message)
        # The Editor opens the Scene's Details at this field.
        location = raised.exception.location
        self.assertEqual(('scene', 'domains'), (location['node'], location['field']))

    def test_words_mirror_the_runtime_layout(self):
        header = (ray_tests.ROOT / 'modules/content/render_graph_format/include/ludus/content/render_graph_format/'
                  'scene_domains.h').read_text()
        for name, values in (('SceneRole', [role.title() for role in domains.ROLES]),
                             ('SceneClass', list(domains.CLASSES))):
            body = header.split(f'enum class {name} : foundation::uint32')[1].split('};')[0]
            self.assertEqual(values, [line.split(',')[0].strip() for line in body.splitlines() if '///<' in line])
        self.assertEqual(0x00300021, domains.intent_word(RECEIVERS))
        self.assertEqual(1 << 22, domains.intent_word({'surface': []}))
        # Field's bits follow the flags, so the words of earlier packages keep their meaning.
        self.assertEqual(1 << 21 | 1 << 29, domains.intent_word({'blocker': ['Field']}))
        self.assertEqual(0x08200021, domains.service_word({
            'receiver': {'classes': ['Opaque'], 'quality': 'Exact'},
            'blocker': {'classes': ['Opaque'], 'quality': 'Approximate'},
            'boundary': {'classes': [], 'quality': 'Unproved'}}))

    def test_authoring_rejects_malformed_declarations(self):
        self.create(profiles=('metal',))
        for value in ({}, {'caster': []}, {'receiver': ['Solid']}, {'receiver': ['Masked', 'Opaque']},
                      {'receiver': ['Opaque', 'Opaque']}, {'receiver': 'Opaque'}):
            with self.subTest(value=value), self.assertRaises(ToolingError):
                self.declare(value)
                graph.compile_graph(self.path)

    def test_a_declaration_follows_the_scene_into_a_subgraph(self):
        self.create('hybrid-shadows', profiles=('metal',))
        self.declare(RECEIVERS)
        plan = self.prepare()
        self.assertEqual({'id': 'Main/scene', 'source': plan['scene_domains']['source'], 'configuration': 'Default',
                          'node': 'scene', 'domains': RECEIVERS}, plan['scene_domains'])
        ray = next(operation for operation in plan['passes'] if operation['kind'] == 'RayTracing')
        self.assertIn('transport', ray['id'])  # The pass is inside the nested graph.
        self.assertEqual({'classes': ['Opaque'], 'quality': 'Exact'}, ray['scene_service']['blocker'])
        self.assertNotIn('receiver', ray['scene_service'])  # The raster visibility image supplies primary hits.
        self.assertIn('receiver: Opaque', graph.dump_plan(plan))

    def test_shadow_maps_serve_blockers_approximately(self):
        self.create(profiles=('metal',))
        self.declare(RECEIVERS)
        raster = next(operation for operation in self.prepare()['passes'] if operation['kind'] == 'Raster'
                      and operation['configuration'] == 'ColorAndDepth')
        self.assertEqual({'receiver': {'classes': ['Opaque'], 'quality': 'Exact'},
                          'blocker': {'classes': ['Opaque'], 'quality': 'Approximate'}}, raster['scene_service'])

    def test_missing_coverage_names_the_class_role_and_repair(self):
        self.create(profiles=('metal',))
        self.reject({'receiver': ['Opaque', 'Transparent']}, 'missing receiver coverage', 'Transparent',
                    'Add a raster pass whose Coverage includes Transparent', "Scene's Receiver role")
        self.reject({'surface': ['Opaque']}, 'missing surface coverage')

    def test_excluding_a_served_class_is_a_conflict(self):
        self.create(profiles=('metal',))
        self.reject({'receiver': ['Opaque'], 'blocker': []}, 'conflicting blocker coverage', 'without shadow maps')

    def test_a_query_provider_serves_its_class(self):
        self.create('mixed-geometry', profiles=('metal',))
        served = ['Opaque', 'Analytic', 'Voxel', 'Field']
        self.declare({'receiver': served})
        tracing = next(operation for operation in self.prepare()['passes'] if operation['kind'] == 'RayTracing')
        self.assertEqual({'classes': served, 'quality': 'Exact'}, tracing['scene_service']['receiver'])
        self.reject({'receiver': ['Opaque', 'Analytic', 'Field']}, 'conflicting receiver coverage', 'Voxel',
                    'remove the Voxel scene query provider')
        self.reject({'receiver': ['Opaque', 'Analytic', 'Voxel']}, 'conflicting receiver coverage', 'Field',
                    'remove the Field scene query provider')

    def test_collections_add_procedural_receivers_to_a_raster_primary_hit(self):
        """A hybrid kernel resolves the raster first hit together with its collection's procedural classes."""
        environment = ray_tests.stand_in_luslc(self.root)
        if environment is None:
            self.skipTest('set LUDUS_LUSLC to lower the LUSL recipes')
        fixtures = ray_tests.ROOT / 'tests/sdk_consumer/rg2/shared_primary'
        sources, helper = self.root / 'hybrid', self.root / 'helpers'
        shutil.copytree(fixtures / 'main_shaders', sources / 'main_shaders')
        ray_tests.stage_helper(helper)
        graph_value = json.loads((fixtures / 'hybrid.lurender.json').read_text())
        scene = next(node for node in graph_value['configurations'][0]['nodes'] if node['id'] == 'scene')
        traced = ['Opaque', 'Analytic', 'Field']
        scene['domains'] = {'receiver': ['Opaque', 'Masked', 'Analytic', 'Field'], 'blocker': traced, 'surface': traced}
        manifest_value = json.loads((fixtures / 'hybrid.lushader.json.in').read_text().replace(
            '@RG2_TEST_PROFILES@', '["metal"]'))
        providers = manifest_value['techniques'][-1]['scene_interface'].pop('scene_query_providers')
        manifest_value['techniques'][-1]['scene_interface']['query_collections'] = {
            'surface': 'Closest', 'blocker': 'Visibility'}
        manifest_value.update(version=2, operations=[
            {'id': name, 'version': 2, 'cardinality': 'Collection', 'role': role, 'reducer': reducer,
             'providers': list(providers)}
            for name, role, reducer in (('Closest', 'surface', 'NearestSurface'),
                                        ('Visibility', 'blocker', 'AnyBlocker'))])
        manifest = sources / 'main.lushader.json'

        def prepare():
            (sources / 'main.lurender.json').write_text(json.dumps(graph_value))
            manifest.write_text(json.dumps(manifest_value))
            with patch.dict(os.environ, environment):
                return build.prepare_sources(manifest, helper)[7][0]

        plan = prepare()
        self.assertEqual(['Opaque', 'Masked', 'Analytic', 'Field'], plan['scene_domains']['domains']['receiver'])
        services = [operation['scene_service'] for operation in plan['passes'] if 'scene_service' in operation]
        self.assertEqual([['Opaque'], ['Masked']], [service['receiver']['classes'] for service in services[:2]])
        # No field of the manifest says whether the kernel merges them, so the runtime reports them unknown.
        self.assertEqual({'classes': [], 'quality': 'Unproved'}, services[-1]['receiver'])

        # The collection must still hold every procedural class that the Scene sends to the camera.
        for operation in manifest_value['operations']:
            operation['providers'] = ['TriangleBvh', 'Analytic']
        scene['domains']['blocker'] = scene['domains']['surface'] = ['Opaque', 'Analytic']
        with self.assertRaisesRegex(ToolingError, 'missing receiver coverage for Field'):
            prepare()

    def test_diffraction_from_fields_is_rejected_without_losing_their_other_roles(self):
        self.create('mixed-geometry', profiles=('metal',))
        receivers = ['Opaque', 'Analytic', 'Voxel', 'Field']
        # Every pass leaves the boundary role Unproved, which accepts any class that some pass could supply.
        self.reject({'receiver': receivers, 'blocker': receivers, 'boundary': ['Opaque', 'Field']},
                    'missing boundary coverage',
                    'no edge feature model', "Remove Field from the Scene's Boundary role", 'keep blocking light')
        self.declare({'receiver': receivers, 'blocker': receivers, 'boundary': ['Opaque']})
        tracing = next(operation for operation in self.prepare()['passes'] if operation['kind'] == 'RayTracing')
        self.assertEqual({'classes': receivers, 'quality': 'Exact'}, tracing['scene_service']['blocker'])

    def test_a_missing_query_provider_is_named(self):
        self.create('hybrid-shadows', profiles=('metal',))
        self.reject({'blocker': ['Opaque', 'Voxel']}, 'missing blocker coverage',
                    'Add the Voxel scene query provider')

    def test_an_unproved_role_accepts_either_declaration(self):
        self.create('hybrid-shadows', profiles=('metal',))
        for classes in (['Opaque'], []):
            with self.subTest(classes=classes):
                self.declare({'boundary': classes})
                self.prepare()

    def lowered(self, plan):
        return execution.lower_plan({'plans': [plan], 'recipes': [
            {'technique': operation['technique'], 'clustered_forward': True, 'clustered_deferred': True,
             'state': {'color': 'RGBA8Unorm', 'depth': 'Depth32Float', **operation['pipeline']['state']}}
            for operation in plan['passes'] if operation['kind'] == 'Raster']}, plan['configuration'])[2]

    def contents(self, plan, **changes):
        return {'plan': plan, 'generation': 'a' * 64, 'interface_identity': 'b' * 64, 'resources': [],
                'camera_targets': [], 'passes': self.lowered(plan), 'bindings': [], 'blocks': [], 'fields': [],
                'artifacts': {}, 'uniform_values': 0, 'storage_buffers': [], 'point_shadow_face_refinement': True,
                **changes}

    def test_only_declared_graphs_write_the_new_package_version(self):
        self.create(profiles=('metal',))
        for value, version in ((None, execution.SPATIAL_ANTIALIASING_PACKAGE_VERSION),
                               (RECEIVERS, execution.SCENE_DOMAIN_PACKAGE_VERSION)):
            with self.subTest(value=value):
                self.declare(value)
                plan = self.prepare()
                contents = self.contents(plan)
                runtime = execution.encode_runtime_package(contents)
                self.assertEqual(version, struct.unpack_from('<I', runtime, 4)[0])
                if value is not None:
                    self.assertEqual((domains.intent_word(value), domains.service_word(plan['passes'][0][
                        'scene_service'])), struct.unpack_from('<II', runtime, len(runtime) - 8))
                names = json.loads(execution.encode_resource_names(contents))
                self.assertEqual('Main/scene', names['scene']['id'])
                self.assertEqual(value, names['scene'].get('declaration', {}).get('domains'))
                self.assertEqual('Approximate', names['scene']['services'][-1]['roles']['blocker']['quality'])

    def test_a_deferred_generation_before_per_face_shadows_is_rejected(self):
        self.create(profiles=('metal',))
        self.declare(RECEIVERS)
        plan = self.prepare()
        with self.assertRaisesRegex(ToolingError, 'build the graph again'):
            execution.encode_runtime_package(self.contents(plan, clustered_deferred=True,
                                                           point_shadow_face_refinement=False))


if __name__ == '__main__':
    unittest.main()
