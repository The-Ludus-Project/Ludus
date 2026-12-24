"""The Algorithm Library inventory and engine provider references (issue 3695)."""
import base64
from copy import deepcopy
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from ludus_tools import render_graph_build as build, render_graph_provider_library as library
from ludus_tools import render_graph_language as language
from ludus_tools import render_graph_query_catalog as catalog, render_graph_query_slots as query_slots
from ludus_tools.errors import ToolingError
from test_render_graph_query_slots import HAS_COMPILERS, PROJECT_COPIES, ROOT, SDK_SHADERS, QuerySlotFixture

BVH = 'Ludus.ComputeBvh'
LOOP = 'Ludus.TriangleLoop'
HAS_LUSLC = bool(os.environ.get('LUDUS_LUSLC'))


class ProviderLibraryFixture(QuerySlotFixture):
    """The shipped fixture, whose providers reference the SDK, with a helper directory like an SDK's."""

    uses_project_copies = False

    def setUp(self):
        super().setUp()
        self.helper = self.root / 'helper'
        self.helper.mkdir()
        for path in SDK_SHADERS.iterdir():
            if path.name in (catalog.CATALOG_FILE, catalog.TRAVERSAL_HEADER, 'triangle_loop_queries.luslh',
                             'compute_bvh_queries.luslh', *catalog.TRAVERSAL_SOURCES):
                shutil.copy(path, self.helper)

    def describe(self, **options):
        self.write()
        return library.describe(self.manifest_path, helper=self.helper, **options)

    def describe_unchecked(self, **options):
        """The inventory without luslc, for cases that do not depend on lowering."""
        with mock.patch.object(language, 'find_luslc', return_value=None):
            return self.describe(**options)

    @staticmethod
    def find(inventory, identity):
        return next(item for item in inventory['implementations'] if item['id'] == identity)

    def fit(self, inventory, identity, slot='SceneTriangles'):
        return next(item for item in self.find(inventory, identity)['compatibility'] if item['slot'] == slot)

    def use_project_copies(self):
        self.slot['providers'] = [self.copy_provider(*item) for item in PROJECT_COPIES]


class CatalogTests(ProviderLibraryFixture):
    def test_shipped_catalog_names_installed_sources_and_types(self):
        implementations = catalog.load(SDK_SHADERS, build)
        self.assertEqual({BVH, LOOP}, set(implementations))
        for identity, item in implementations.items():
            with self.subTest(identity=identity):
                name = item['source'].removeprefix(language.SDK_DIRECTORY + '/')
                self.assertRegex((SDK_SHADERS / name).read_text(),
                                 rf"struct {item['type']} : {item['interface']}\b")
                self.assertIn(name, language.PROVIDED_HEADERS)
                self.assertIn(item['role'], query_slots.ROLES)
                self.assertTrue(set(item['resources']) <= set(query_slots.RESOURCES))
                self.assertTrue((ROOT / item['fixture']).is_dir())

    def test_damaged_or_absent_catalog_names_the_repair(self):
        path = self.helper / catalog.CATALOG_FILE
        value = json.loads(path.read_text())
        value['implementations'][0]['source'] = 'absent.luslh'
        path.write_text(json.dumps(value))
        with self.assertRaisesRegex(ToolingError, 'does not install its source absent.luslh.*reinstall it'):
            catalog.load(self.helper, build)
        path.unlink()
        self.assertFalse(catalog.is_available(self.helper))
        with self.assertRaisesRegex(ToolingError, 'has no query provider catalog. Select an SDK that installs'):
            catalog.load(self.helper, build)

    def test_revision_follows_source_and_engine_traversal_but_not_line_endings(self):
        def revision():
            return catalog.compute_revision(build.Snapshot(self.source), self.helper, build,
                                            '_ludus_ray/compute_bvh_queries.luslh')
        first = revision()
        header = self.helper / 'compute_bvh_queries.luslh'
        stock = header.read_bytes()
        header.write_bytes(stock.replace(b'\n', b'\r\n'))
        self.assertEqual(first, revision())
        header.write_bytes(stock + b'// Revised.\n')
        self.assertNotEqual(first, revision())
        header.write_bytes(stock)
        traversal = self.helper / 'ray_bvh_traversal.slang'
        traversal.write_bytes(traversal.read_bytes() + b'// Revised.\n')
        self.assertNotEqual(first, revision())


class EngineReferenceTests(ProviderLibraryFixture):
    def test_references_reject_mixed_or_malformed_declarations(self):
        cases = {'engine query provider': {'id': 'Bvh', 'implementation': BVH, 'resources': []},
                 'Package.Implementation': {'id': 'Bvh', 'implementation': 'ComputeBvh'},
                 'object with an id': {'implementation': BVH}}
        for message, provider in cases.items():
            with self.subTest(message=message):
                value = deepcopy(self.manifest)
                value['query_slots'][0]['providers'][1] = provider
                with self.assertRaisesRegex(ToolingError, message):
                    build.validate_manifest(value)

    def test_completion_rejects_unknown_mismatched_and_repeated_implementations(self):
        engine = catalog.load(self.helper, build)
        completed = query_slots.validate(self.manifest, build, engine)['SceneTriangles']['providers']
        self.assertEqual(['TriangleLoopQueries', 'ComputeBvhQueries'], [item['type'] for item in completed])
        self.assertNotIn('type', self.slot['providers'][0])
        cases = {
            "no implementation 'Ludus.Absent'. Choose one of Ludus.ComputeBvh, Ludus.TriangleLoop":
                lambda slot: slot['providers'][1].update(implementation='Ludus.Absent'),
            'the slot does not admit BvhNodes.*or bind another implementation':
                lambda slot: slot.update(resources=['Triangles']),
            'has interface TriangleQueries, but the slot needs SurfaceQueries':
                lambda slot: slot.update(interface='SurfaceQueries', interface_source='main_shaders/surface.luslh'),
            'has role SceneTraversal, but the slot needs Component': lambda slot: slot.update(role='Component'),
            'two providers name one type': lambda slot: slot['providers'][1].update(implementation=LOOP)}
        for message, change in cases.items():
            with self.subTest(message=message):
                value = deepcopy(self.manifest)
                change(value['query_slots'][0])
                with self.assertRaisesRegex(ToolingError, message):
                    query_slots.validate(value, build, engine)

    def test_generated_entry_includes_the_staged_sdk_header(self):
        slot = query_slots.validate(self.manifest, build, catalog.load(self.helper, build))['SceneTriangles']
        text = query_slots.entry_source([(slot, slot['providers'][1])])
        # A package file of the same name cannot shadow an engine implementation.
        self.assertIn('#include "_ludus_ray/compute_bvh_queries.luslh"', text)


class InventoryTests(ProviderLibraryFixture):
    def test_engine_implementations_report_owner_callers_and_declarations(self):
        inventory = self.describe_unchecked()
        self.assertEqual([], inventory['diagnostics'])
        self.assertEqual('Main', inventory['package'])
        self.assertEqual([BVH, LOOP], [item['id'] for item in inventory['implementations']])
        item = self.find(inventory, BVH)
        self.assertEqual(('Ludus', True), (item['package'], item['is_read_only']))
        self.assertIn('struct ComputeBvhQueries', item['text'])
        self.assertEqual([{'slot': 'SceneTriangles', 'provider': 'Bvh', 'is_default': False}], item['declarations'])
        self.assertEqual([('ProviderBvh', 'trace', 'Main/trace', 'Bvh')],
                         [(caller['configuration'], caller['node'], caller['instance'], caller['provider'])
                          for caller in item['callers']])
        self.assertEqual([], item['compiled'])
        fit = self.fit(inventory, BVH)
        self.assertEqual((True, 'Bvh', 'NotRun'), (fit['is_compatible'], fit['provider'], fit['state']))
        self.assertIn('luslc is not available', fit['message'])
        callers = {caller['configuration']: caller for caller in inventory['callers']}
        self.assertEqual({'TriangleLoop', 'ComputeBvh', 'ProviderDefault', 'ProviderBvh'}, set(callers))
        self.assertEqual('TriangleLoop', callers['TriangleLoop']['traversal'])
        # The authored choice and the option's override differ; the instance reports the one that binds.
        self.assertEqual('Loop', callers['ProviderBvh']['provider'])
        self.assertEqual('Bvh', callers['ProviderBvh']['instances'][0]['provider'])

    def test_package_without_a_slot_receives_a_proposal_and_bindable_declarations(self):
        self.manifest.pop('query_slots')
        for configuration in ('ProviderDefault', 'ProviderBvh'):
            node = self.trace(configuration)
            node['invocation'] = dict(self.trace('TriangleLoop')['invocation'])
            node.pop('options', None)
            node.pop('overrides', None)
        inventory = self.describe_unchecked()
        self.assertEqual([], inventory['diagnostics'])
        slot, = inventory['slots']
        self.assertEqual(('SceneTriangles', False), (slot['id'], slot['is_declared']))
        fit = self.fit(inventory, BVH)
        self.assertTrue(fit['is_compatible'])
        self.assertEqual({'id': 'ComputeBvh', 'implementation': BVH}, fit['declaration'])
        # The proposal and declaration together are a manifest the build accepts.
        self.manifest['query_slots'] = [{**{field: slot[field] for field in query_slots.SLOT_FIELDS},
                                         'providers': [fit['declaration']]}]
        self.trace('ProviderBvh')['invocation'].update(traversal='Provider', query_slot='SceneTriangles')
        bound = self.describe_unchecked()
        self.assertEqual([], bound['diagnostics'])
        self.assertEqual(['ProviderBvh'], [item['configuration'] for item in self.find(bound, BVH)['callers']])

    def test_rejections_name_the_missing_requirement_and_repair(self):
        self.slot['resources'] = ['Triangles']
        self.slot['providers'] = self.slot['providers'][:1]
        fit = self.fit(self.describe_unchecked(), BVH)
        self.assertEqual((False, 'resource', f'SceneTriangles -> {BVH}'),
                         (fit['is_compatible'], fit['requirement'], fit['path']))
        self.assertIn('Add BvhNodes to query_slots.SceneTriangles.resources', fit['message'])
        self.assertNotIn('declaration', fit)

        self.slot.update(interface='SurfaceQueries', interface_source='main_shaders/surface.luslh', providers=[])
        self.slot.pop('default')
        fit = self.fit(self.describe_unchecked(), BVH)
        self.assertEqual('interface', fit['requirement'])
        self.assertIn('needs SurfaceQueries from main_shaders/surface.luslh', fit['message'])

    def test_dependency_failures_report_the_shortest_path(self):
        self.use_project_copies()
        component = {'id': 'Intersection', 'interface': 'TriangleTest', 'interface_source': 'main_shaders/test.luslh',
                     'role': 'Component', 'stage': 'compute', 'resources': ['Triangles'],
                     'providers': [{'id': 'Edges', 'type': 'EdgeTest', 'source': 'main_shaders/edges.luslh',
                                    'resources': ['Triangles'], 'requires': ['Fallback']}]}
        fallback = {**deepcopy(component), 'id': 'Fallback', 'providers': []}
        self.manifest['query_slots'] += [component, fallback]
        self.slot['providers'][0]['requires'] = ['Intersection', 'Fallback']
        (self.source / 'main_shaders/edges.luslh').write_text('#pragma once\n')
        fit = self.fit(self.describe_unchecked(), 'Main.SceneTriangles.Loop')
        # Fallback is reachable through Intersection.Edges too; the direct edge is shorter.
        self.assertEqual(('dependency', 'SceneTriangles.Loop -> Fallback'), (fit['requirement'], fit['path']))
        self.assertIn('the slot has no provider. Add one to query_slots.Fallback.providers', fit['message'])
        self.assertEqual('interface', self.fit(self.describe_unchecked(), 'Main.Intersection.Edges')['requirement'])

    def test_target_and_source_failures_keep_the_implementation_inspectable(self):
        self.use_project_copies()
        self.manifest['profiles'] = ['metal', 'spirv']
        self.slot['providers'][1]['profiles'] = ['metal']
        (self.source / 'main_shaders/loop_queries.luslh').unlink()
        inventory = self.describe_unchecked()
        self.assertEqual('target', self.fit(inventory, 'Main.SceneTriangles.Bvh')['requirement'])
        fit = self.fit(inventory, 'Main.SceneTriangles.Loop')
        self.assertEqual('source', fit['requirement'])
        self.assertIn('Restore the header', fit['message'])

    def test_broken_choice_is_reported_on_the_caller_with_its_repair(self):
        node = self.trace('ProviderBvh')
        node['invocation']['query_provider'] = 'Absent'
        node.pop('options')
        node.pop('overrides')
        inventory = self.describe_unchecked()
        caller = next(item for item in inventory['callers'] if item['configuration'] == 'ProviderBvh')
        failure = caller['instances'][0]['failure']
        self.assertEqual('RenderGraphBuildQuerySlot', failure['code'])
        self.assertIn("no provider 'Absent'. Choose one of Loop, Bvh", failure['message'])
        self.assertEqual('invocation.query_provider', failure['location']['field'])
        self.assertEqual([], self.find(inventory, BVH)['callers'])
        self.assertTrue(self.fit(inventory, BVH)['is_compatible'])

    def test_uninstalled_engine_implementation_stays_listed_with_its_repair(self):
        self.slot['providers'][1]['implementation'] = 'Ludus.Absent'
        inventory = self.describe_unchecked()
        fit = self.fit(inventory, 'Ludus.Absent')
        self.assertEqual('installation', fit['requirement'])
        self.assertIn('or select the SDK that installs it', fit['message'])
        self.assertTrue(inventory['diagnostics'])
        self.assertTrue(self.fit(inventory, BVH)['is_compatible'])

    def test_hardware_nodes_are_listed_but_not_bindable(self):
        node = self.trace('ComputeBvh')
        node['kind'] = 'RayTracingPipeline'
        node['invocation'] = {'dimensions': node['invocation']['dimensions'], 'type': 'RayTracing'}
        inventory = self.describe_unchecked()
        caller = next(item for item in inventory['callers'] if item['configuration'] == 'ComputeBvh')
        self.assertFalse(caller['is_bindable'])
        self.assertIn('Set Invocation type to Compute', caller['message'])

    def test_invalid_draft_keeps_the_sdk_inventory(self):
        self.graph['configurations'][3]['edges'].append({'from': 'absent.scene', 'to': 'trace.scene'})
        self.write()
        self.graph_path.write_text(json.dumps(self.graph))
        with mock.patch.object(language, 'find_luslc', return_value=None):
            inventory = library.describe(self.manifest_path, helper=self.helper)
        self.assertTrue(inventory['diagnostics'])
        self.assertEqual([BVH, LOOP], [item['id'] for item in inventory['implementations']])
        self.assertEqual(4, len(inventory['callers']))

    def test_sdk_without_a_catalog_is_reported_and_project_providers_remain(self):
        self.use_project_copies()
        (self.helper / catalog.CATALOG_FILE).unlink()
        inventory = self.describe_unchecked()
        self.assertFalse(inventory['sdk']['is_available'])
        self.assertIn('Select an SDK that installs', inventory['sdk']['message'])
        self.assertEqual(['Main.SceneTriangles.Bvh', 'Main.SceneTriangles.Loop'],
                         [item['id'] for item in inventory['implementations']])

    def test_compiled_and_measured_evidence_name_their_revision(self):
        revision = self.find(self.describe_unchecked(), BVH)['revision']
        output = self.root / 'published'
        output.mkdir()

        def publish(generation, compiled):
            (output / 'build-report.json').write_text(json.dumps({'generation': generation, 'query_bindings': [
                {'revision': compiled, 'profiles': ['metal'], 'bindings': [
                    {'slot': 'SceneTriangles', 'provider': 'Bvh', 'implementation': BVH, 'revision': compiled}]}]}))
        (output / 'current.json').write_text(json.dumps({'version': 1, 'generation': 'g1'}))
        publish('g1', revision)
        path = self.helper / catalog.CATALOG_FILE
        value = json.loads(path.read_text())
        measured = {'backend': 'Metal', 'capability': 'compute-storage', 'device': 'Device', 'result': 'Passed',
                    'revision': 'f' * 64, 'date': '2026-12-23', 'record': 'docs/development/gpu-coverage-ledger.md'}
        next(item for item in value['implementations'] if item['id'] == 'ComputeBvh')['evidence'] = [measured]
        path.write_text(json.dumps(value))
        item = self.find(self.describe_unchecked(output=output), BVH)
        self.assertEqual([('g1', True)], [(record['generation'], record['is_current']) for record in item['compiled']])
        # A measurement of another source revision stays visible but does not qualify this one.
        self.assertEqual([False], [record['is_current'] for record in item['measured']])
        self.assertEqual([], self.find(self.describe_unchecked(output=output), LOOP)['compiled'])
        publish('g1', 'e' * 64)
        self.assertEqual([False], [record['is_current'] for record in
                                   self.find(self.describe_unchecked(output=output), BVH)['compiled']])
        # A report that does not describe the published generation proves nothing about it.
        publish('g2', revision)
        self.assertEqual([], self.find(self.describe_unchecked(output=output), BVH)['compiled'])

    def test_command_reads_an_unsaved_draft_without_touching_the_package(self):
        self.write()
        draft = deepcopy(self.manifest)
        draft['query_slots'][0]['default'] = 'Bvh'
        files = {'main.lushader.json': json.dumps(draft).encode(), 'main.lurender.json': self.graph_path.read_bytes()}
        wire = json.dumps({'version': 1, 'files': {name: base64.b64encode(data).decode()
                                                   for name, data in files.items()}}).encode()
        staged = self.root / 'draft'
        saved = self.manifest_path.read_bytes()
        environment = {name: value for name, value in os.environ.items() if name != 'LUDUS_LUSLC'}
        result = subprocess.run([sys.executable, '-m', 'ludus_tools', '--json', 'render-graph', 'providers',
                                 str(staged / 'main.lushader.json'), '--root', str(staged), '--draft-stdin',
                                 '--helper', str(self.helper)], input=wire, capture_output=True, env=environment,
                                cwd=ROOT / 'scripts/python')
        self.assertEqual(0, result.returncode, result.stderr.decode())
        inventory = json.loads(result.stdout)['provider_library']
        self.assertEqual({'ProviderBvh', 'ProviderDefault'},
                         {caller['configuration'] for caller in self.find(inventory, BVH)['callers']})
        self.assertEqual(saved, self.manifest_path.read_bytes())
        self.assertFalse(staged.exists())

    def test_text_output_lists_rejections_and_missing_measurements(self):
        self.slot['resources'] = ['Triangles']
        self.slot['providers'] = self.slot['providers'][:1]
        # The shipped catalog may record measurements; this case lists an implementation without any.
        path = self.helper / catalog.CATALOG_FILE
        value = json.loads(path.read_text())
        for item in value['implementations']:
            item['evidence'] = []
        path.write_text(json.dumps(value))
        text = library.format_inventory(self.describe_unchecked())
        self.assertIn('Ludus.ComputeBvh [SDK, read-only]', text)
        self.assertIn('SceneTriangles: rejected (resource)', text)
        self.assertIn('not measured', text)


@unittest.skipUnless(HAS_LUSLC, 'set LUDUS_LUSLC')
class SourceCheckTests(ProviderLibraryFixture):
    """The inventory lowers each statically compatible provider with luslc, as the build does."""

    def test_engine_providers_pass_and_report_reflected_resources(self):
        inventory = self.describe()
        self.assertEqual(('Passed', ['Triangles']), (self.fit(inventory, LOOP)['state'], self.fit(inventory, LOOP)['uses']))
        self.assertEqual(['BvhNodes', 'Triangles'], self.fit(inventory, BVH)['uses'])

    def test_failed_sources_are_rejected_by_requirement(self):
        self.use_project_copies()
        header = self.source / 'main_shaders/bvh_queries.luslh'
        stock = header.read_text()
        cases = {'interface': (stock.replace('BvhTriangleQueries : TriangleQueries', 'BvhTriangleQueries'), None),
                 'resource': (stock, ['Triangles']),
                 'source': (stock.replace('return TraceComputeBvh', 'return TraceAbsent', 1), None)}
        for requirement, (text, resources) in cases.items():
            with self.subTest(requirement=requirement):
                header.write_text(text)
                self.slot['providers'][1]['resources'] = resources or ['Triangles', 'BvhNodes']
                inventory = self.describe()
                fit = self.fit(inventory, 'Main.SceneTriangles.Bvh')
                self.assertEqual((False, 'Failed', requirement), (fit['is_compatible'], fit['state'], fit['requirement']))
                self.assertTrue(self.fit(inventory, 'Main.SceneTriangles.Loop')['is_compatible'])


@unittest.skipUnless(HAS_COMPILERS, 'set LUDUS_RG1_HELPER, LUDUS_RG1_SLANG and LUDUS_RG1_CROSS')
class ProviderLibraryBuildTests(ProviderLibraryFixture):
    """The build, the inventory and the installed command agree on one selection."""

    def build(self):
        self.write()
        return build.build_package(self.manifest_path, self.root / 'build', helper=os.environ['LUDUS_RG1_HELPER'],
                                   compiler=os.environ['LUDUS_RG1_SLANG'], spirv_cross=os.environ['LUDUS_RG1_CROSS'])

    def bindings(self):
        report = json.loads((self.root / 'build/build-report.json').read_text())
        return {record['id']: record for record in report['query_bindings']}

    def test_references_build_and_become_current_compiled_evidence(self):
        self.build()
        record = self.bindings()['SceneTriangles.Bvh']
        self.assertEqual((BVH, 'Ludus', ['metal']), (record['implementation'], record['package'], record['profiles']))
        inventory = library.describe(self.manifest_path, helper=os.environ['LUDUS_RG1_HELPER'],
                                     output=self.root / 'build')
        item = self.find(inventory, BVH)
        self.assertEqual(record['revision'], item['revision'])
        self.assertEqual([True], [compiled['is_current'] for compiled in item['compiled']])

    def test_project_copy_binds_beside_the_engine_provider(self):
        first = self.build()
        copied = self.copy_provider('MyBvh', 'MyBvhQueries', 'main_shaders/my_bvh_queries.luslh',
                                    'compute_bvh_queries.luslh', 'ComputeBvhQueries', ('Triangles', 'BvhNodes'))
        self.slot['providers'].append(copied)
        self.slot['default'] = 'MyBvh'
        second = self.build()
        self.assertNotEqual(first['generation'], second['generation'])
        bindings = self.bindings()
        self.assertEqual('Main.SceneTriangles.MyBvh', bindings['SceneTriangles.MyBvh']['implementation'])
        self.assertEqual([('ProviderDefault', 'Main/trace')], [(item['configuration'], item['instance'])
                                                         for item in bindings['SceneTriangles.MyBvh']['passes']])
        self.assertEqual(BVH, bindings['SceneTriangles.Bvh']['implementation'])

    def test_unknown_implementation_keeps_the_published_generation(self):
        self.build()
        published = (self.root / 'build/current.json').read_bytes()
        self.slot['providers'][1]['implementation'] = 'Ludus.Absent'
        with self.assertRaisesRegex(ToolingError, "no implementation 'Ludus.Absent'"):
            self.build()
        self.assertEqual(published, (self.root / 'build/current.json').read_bytes())


if __name__ == '__main__':
    unittest.main()
