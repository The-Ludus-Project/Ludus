"""The Algorithm Library presents compiler choices without publishing an edit."""
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph_build as build, render_graph_provider_library as library
from test_render_graph_operation_plan import make_study
from test_render_graph_operations import HAS_COMPILERS


class OperationChoiceTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.project = self.root / 'study'
        self.value = make_study(self.project)
        self.path = self.project / 'main.lushader.json'
        self.output = self.root / 'build'

    def inspect(self):
        self.path.write_text(json.dumps(self.value))
        with patch.object(library.language, 'find_luslc', return_value=None):
            return library.describe(self.path, helper=self.root, output=self.output)

    @staticmethod
    def find(inventory, provider='Cosine', domain='Analytic', program='EstimateUniform'):
        row, = [row for row in inventory['operation_choices']
                if row['program'] == program and row['class'] == domain and row['provider'] == provider]
        return row

    def test_repair_one_draft_selection_without_changing_the_other_callers_or_classes(self):
        result = self.inspect()
        self.assertFalse(result['diagnostics'])
        choice = self.find(result)
        self.assertFalse(choice['is_bound'])
        self.assertEqual('ProposalStudy.Project.Delegate -> ProposalStudy.Bounce.Cosine', choice['path'])
        self.assertEqual(['compute', 'SolidAngle', 'InverseSteradian', 'receiver'],
                         [choice[field] for field in ('stage', 'measure', 'units', 'role')])
        self.assertEqual([{'source': 'transport.lurender.json', 'configuration': 'Uniform', 'node': 'trace',
                           'root_configuration': 'Uniform', 'instance': 'ProposalStudy/trace/trace'}], choice['callers'])
        self.assertEqual('main_shaders/cosine.luslh', choice['source'])
        self.assertIn(choice['id'], library.format_inventory(result))
        program = self.value['programs'][0]
        program['operation'] = choice['after']
        bound = self.inspect()
        self.assertTrue(self.find(bound)['is_bound'])
        self.assertTrue(self.find(bound, 'Uniform', 'Opaque')['is_bound'])
        self.assertEqual(choice['key'], self.find(bound)['key'])
        program['operation']['selections'][0]['provider'] = 'Gone'
        broken = self.inspect()
        self.assertIn('receiver -> Analytic', broken['diagnostics'][0]['message'])
        self.assertIn('Select one of', broken['diagnostics'][0]['message'])
        repair = self.find(broken)
        self.assertTrue(repair['is_compatible'])
        self.assertFalse(self.find(broken, 'Delegate')['is_compatible'])
        program['operation'] = repair['after']
        self.assertFalse(self.inspect()['diagnostics'])
        self.assertFalse(self.output.exists())

    def test_repair_two_invalid_programs_independently(self):
        first, second = self.value['programs'][:2]
        second['operation']['selections'][0]['provider'] = 'Gone'
        result = self.inspect()
        self.assertTrue(self.find(result, 'Uniform')['is_bound'])
        self.assertTrue(self.find(result)['is_compatible'])
        self.assertIn('EstimateCosine', result['diagnostics'][0]['message'])

        first['operation'] = self.find(result)['after']
        first['operation']['selections'][0]['provider'] = 'Missing'
        broken = self.inspect()
        self.assertEqual(2, len(broken['diagnostics']))
        repair = self.find(broken, 'Uniform')
        self.assertTrue(repair['is_compatible'])
        first['operation'] = repair['after']
        remaining = self.inspect()
        self.assertEqual(1, len(remaining['diagnostics']))
        repair = self.find(remaining, program='EstimateCosine')
        self.assertTrue(repair['is_compatible'])
        second['operation'] = repair['after']
        self.assertFalse(self.inspect()['diagnostics'])

    def test_direct_provider_failure_does_not_disable_a_scoped_repair(self):
        first, second = self.value['programs'][:2]
        first['operation']['selections'] = [{'id': 'Bounce', 'provider': 'Missing', 'class': 'Analytic'}]
        second['operation'] = dict(id='Bounce', version=1, provider='Gone')
        result = self.inspect()
        self.assertTrue(self.find(result)['is_compatible'])
        self.assertTrue(self.find(result, 'Cosine', '', 'EstimateCosine')['is_compatible'])
        self.assertEqual(2, len(result['diagnostics']))

    def test_package_budget_counts_distinct_keys_across_programs(self):
        self.value['budgets']['operation_specializations'] = 2
        result = self.inspect()
        self.assertIn('4 operation specializations', result['diagnostics'][0]['message'])
        bound = self.find(result, 'Uniform')
        self.assertTrue(bound['is_bound'])
        self.assertFalse(bound['is_compatible'])
        repair = self.find(result, 'Uniform', program='EstimateCosine')
        self.assertTrue(repair['is_compatible'])
        self.value['programs'][1]['operation'] = repair['after']
        self.assertFalse(self.inspect()['diagnostics'])

    def test_rejection_includes_path_and_source_and_split_preserves_other_classes(self):
        self.value['programs'][0]['operation']['provider'] = 'Delegate'
        replacement = self.find(self.inspect(), 'Delegate')['after']
        self.assertNotIn('provider', replacement)
        self.assertEqual(['Analytic', 'Opaque'], [item['class'] for item in replacement['selections']])
        self.value['operations'][0]['providers'][1]['domains'] = {'receiver': ['Opaque']}
        self.value['programs'][1]['operation'].pop('selections')
        result = self.inspect()
        self.assertFalse(result['diagnostics'])
        row = self.find(result)
        self.assertFalse(row['is_compatible'])
        self.assertIn('Analytic', row['path'])
        self.assertIn('Select one of Uniform', row['message'])
        self.assertTrue(self.find(result, 'Cosine', 'Opaque')['is_compatible'])
        self.value['operations'] = [None]
        self.assertTrue(self.inspect()['diagnostics'])

    def test_collection_members_share_the_specialization_budget(self):
        interface = self.value['techniques'][-1]['scene_interface']
        providers = interface.pop('scene_query_providers')
        interface.update(query_collections={'surface': 'Closest', 'blocker': 'Visibility'})
        for role, reducer in [('surface', 'NearestSurface'), ('blocker', 'AnyBlocker')]:
            self.value['operations'].append(dict(id=interface['query_collections'][role], version=2, role=role,
                                                  cardinality='Collection', reducer=reducer, providers=providers))
        # Four scoped specializations fit on their own. The two distinct collection members also count.
        self.value['budgets']['operation_specializations'] = 5
        row = self.find(self.inspect())
        self.assertFalse(row['is_compatible'])
        self.assertIn('operation specializations', row['message'])
        self.value['budgets']['operation_specializations'] = 6
        self.assertTrue(self.find(self.inspect())['is_compatible'])

    def test_exclusive_binding_and_published_collection_are_separate(self):
        for program in self.value['programs'][:2]:
            program['operation'] = dict(id='Bounce', version=1, provider='Uniform')
        self.output.mkdir()
        collection = {'operations': {'blocker': {'id': 'Visibility', 'reducer': 'AnyBlocker',
                                                  'providers': ['Analytic', 'Field']}}}
        (self.output / 'current.json').write_text(json.dumps({'generation': 'g1'}))
        (self.output / 'build-report.json').write_text(json.dumps({'generation': 'g1', 'query_collections': collection}))
        result = self.inspect()
        self.assertEqual(collection, result['query_collections'])
        self.assertIn('Published blocker AnyBlocker: Analytic, Field', library.format_inventory(result))
        self.assertEqual(dict(id='Bounce', version=1, provider='Cosine'), self.find(result, 'Cosine', '')['after'])
        (self.output / 'current.json').write_text(json.dumps({'generation': 'g2'}))
        self.assertFalse(self.inspect()['query_collections'])

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_inventory_matches_real_target_keys_and_rejects_a_broken_dependency(self):
        helper = os.environ['LUDUS_RG1_HELPER']
        self.path.write_text(json.dumps(self.value))
        report = build.build_package(self.path, self.output, helper=helper, compiler=os.environ['LUDUS_RG1_SLANG'],
                                     spirv_cross=os.environ['LUDUS_RG1_CROSS'])
        inventory = report['operation_inventory']
        before = (self.output / 'current.json').read_bytes()
        row = self.find(library.describe(self.path, helper=helper, output=self.output), 'Uniform')
        self.assertEqual(row['id'], inventory['specializations'][row['key']]['implementation'])
        caller, = [item for item in inventory['callers'] if item['program'] == row['program']]
        self.assertEqual([caller['kernels']], row['compiled'][0]['kernels'])
        header = self.project / row['source']
        header.write_text(header.read_text().replace('EvaluateDensity(', 'Renamed('))
        rejected = self.find(library.describe(self.path, helper=helper, output=self.output), 'Uniform')
        self.assertFalse(rejected['is_compatible'])
        self.assertIn('EvaluateDensity', rejected['message'])
        self.assertFalse(rejected['compiled'])
        self.assertEqual(before, (self.output / 'current.json').read_bytes())
