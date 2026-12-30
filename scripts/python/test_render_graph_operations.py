"""Exclusive proposal operations through the public graph builder and runtime cook."""
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest

from ludus_tools import render_graph_build as build, render_graph_execution as execution
from ludus_tools.errors import ToolingError

FIXTURE = Path(__file__).resolve().parents[2] / 'tests/sdk_consumer/rg2/direction_proposals'
HAS_COMPILERS = all(os.environ.get(key) for key in ('LUDUS_RG1_HELPER', 'LUDUS_RG1_SLANG', 'LUDUS_RG1_CROSS'))


class DirectionProposalTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / 'project'
        shutil.copytree(FIXTURE, self.source)
        self.manifest = self.source / 'main.lushader.json'
        self.value = json.loads((self.source / 'main.lushader.json.in').read_text().replace(
            '@RG2_TEST_PROFILES@', '["metal"]'))
        self.output = self.root / 'build'

    def cook(self):
        self.manifest.write_text(json.dumps(self.value))
        return build.build_package(self.manifest, self.output, helper=os.environ['LUDUS_RG1_HELPER'],
                                   compiler=os.environ['LUDUS_RG1_SLANG'], spirv_cross=os.environ['LUDUS_RG1_CROSS'])

    def test_closed_contract_and_explicit_tuple(self):
        build.validate_manifest(self.value)
        for message, change in (
            ('version 2 with operations', lambda v: v.update(version=1)),
            ('version 1 or 2', lambda v: v.update(version=3)),
            ('unsupported version', lambda v: v['operations'][0].update(version=True)),
            ('set measure to SolidAngle', lambda v: v['operations'][0]['providers'][1].update(measure='Area')),
            ('estimate.luslh requires a scene compute', lambda v: v['programs'][1].update(stage='fragment')),
            ('Set stage to', lambda v: v['operations'][0].update(stage='fragment')),
            ('Set effects to', lambda v: v['operations'][0].update(effects=['Write'])),
            ('Set resources to', lambda v: v['operations'][0].update(resources=['Lights'])),
            ('Set capabilities to', lambda v: v['operations'][0].update(capabilities=[])),
            ('distinct provider id', lambda v: v['operations'][0]['providers'][1].update(id='Uniform')),
            ('choose a provider', lambda v: v['programs'][0]['operation'].update(provider='Missing')),
            ('select version 1', lambda v: v['programs'][0]['operation'].update(version=2)),
            ('optional', lambda v: v['programs'][0]['operation'].update(roughness=0.5)),
            ('package-relative', lambda v: v['operations'][0]['providers'][1].update(source='../other.luslh')),
            ('supporting spirv', lambda v: v.update(profiles=['metal', 'spirv'])),
        ):
            with self.subTest(message=message):
                value = deepcopy(self.value)
                change(value)
                with self.assertRaisesRegex(ToolingError, message):
                    build.validate_manifest(value)

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_generated_entries_discover_the_estimator_resources_parameter(self):
        estimator = self.source / 'main_shaders/estimate.luslh'
        estimator.write_text(estimator.read_text().replace(
            'RayQueryContext queries)', 'RayQueryContext queries, in EstimateResources resources)'))
        self.value['programs'][1]['graph_resources'] = False
        self.manifest.write_text(json.dumps(self.value))
        snapshot, _, _, programs, *_ = build.capture_graph_shader_inputs(
            self.manifest, helper=os.environ['LUDUS_RG1_HELPER'], compiler=os.environ['LUDUS_RG1_SLANG'])
        headers = snapshot.language_resource_headers
        self.assertIn(b'struct EstimateResources', headers[programs['EstimateUniform']['source']])
        self.assertNotIn(programs['EstimateCosine']['source'], headers)

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_one_estimator_two_paired_implementations_and_unchanged_reflection(self):
        # Sibling shadow files must not replace the checked package-relative header.
        (self.source / 'cosine.luslh').write_text('#error Wrong provider\n')
        report = self.cook()
        package = Path(report['package'])
        descriptor = json.loads((package / 'package.json').read_text())
        records = report['operation_bindings']
        self.assertEqual(['EstimateCosine', 'EstimateUniform'], [record['program'] for record in records])
        self.assertEqual({'main_shaders/estimate.luslh'}, {record['estimator'] for record in records})
        kernels = {program['descriptor']['source_map']['function']: program['descriptor']['interface']
                   for program in descriptor['programs'] if program['descriptor']['stage'] == 'compute'}
        self.assertEqual({record['entry'] + '.slang' for record in records}, set(kernels))
        first, second = kernels.values()
        self.assertEqual(first, second)
        self.assertEqual({'Parameters', 'sceneWords', 'accumulation', 'colors', 'textureWords', 'graphFailures',
                          'LudusPrivateGraphBuffer0', 'LudusPrivateGraphBuffer1'},
                         {entry['name'] for entry in first['entries']})
        for record in records:
            choice = record['program'].removeprefix('Estimate')
            self.assertEqual('ProposalStudy.Bounce.' + choice, record['implementation'])
            module = (package / 'sources' / (record['entry'] + '.slang')).read_text()
            self.assertIn('proposal.Sample(', module)
            self.assertIn('proposal.EvaluateDensity(', module)
            self.assertIn('struct ' + choice + 'Hemisphere', module)
            runtime = self.root / (choice + '.lurgrt')
            execution.cook_runtime(str(package), runtime, configuration=choice)
            self.assertTrue(runtime.is_file())
        self.assertNotEqual((self.root / 'Uniform.lurgrt').read_bytes(), (self.root / 'Cosine.lurgrt').read_bytes())
        self.value['operations'][0]['providers'].reverse()
        self.assertEqual(records, self.cook()['operation_bindings'])

    @unittest.skipUnless(HAS_COMPILERS, 'requires SDK shader tools')
    def test_rejected_replacement_keeps_current_package(self):
        self.cook()
        pointer = self.output / 'current.json'
        published = pointer.read_bytes()
        shader = self.source / 'main_shaders/cosine.luslh'
        stock = shader.read_text()
        for pattern, replacement in (
            ('EvaluateDensity', stock.replace('EvaluateDensity', 'OtherMethod')),
            ('Sample', stock.replace('Sample(', 'OtherMethod(')),
            ('undeclared binding', 'Texture2D<float32x4> image;\n' + stock),
            ('Move includes', stock.replace('return result;', 'barrier; return result;')),
            ('Move includes', '#include "scene_shader.luslh"\n' + stock),
        ):
            with self.subTest(pattern=pattern):
                shader.write_text(replacement)
                with self.assertRaisesRegex(ToolingError, pattern) as failed:
                    self.cook()
                self.assertEqual('main_shaders/cosine.luslh', failed.exception.location['source'])
                self.assertEqual(published, pointer.read_bytes())
        shader.write_text(stock)
        for field, invalid in (('version', 2), ('stage', 'fragment'), ('measure', 'Area')):
            with self.subTest(field=field):
                operation = self.value['operations'][0]
                prior = operation[field]
                operation[field] = invalid
                with self.assertRaisesRegex(ToolingError, 'Set ' + field) as failed:
                    self.cook()
                self.assertEqual('main.lushader.json', failed.exception.location['source'])
                self.assertEqual(published, pointer.read_bytes())
                operation[field] = prior
        self.cook()
        self.assertEqual(published, pointer.read_bytes())


if __name__ == '__main__':
    unittest.main()
