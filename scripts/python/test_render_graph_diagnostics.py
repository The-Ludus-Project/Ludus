"""Production validator/CLI batches, exact repair targets and cascade suppression."""
import copy
import io
import json
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import tempfile
import unittest

from ludus_tools import cli, render_graph as graph
from ludus_tools.errors import ToolingError
from ludus_tools.render_graph_diagnostics import MAX_DIAGNOSTICS, SourceLocations


class ActionableDiagnosticTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.path = graph.new_workspace(Path(self.temporary.name) / 'graphs', output='offscreen')
        self.document = json.loads(self.path.read_bytes())
        self.config = self.document['configurations'][0]

    def fail(self):
        self.path.write_text(json.dumps(self.document))
        before = self.path.read_bytes()
        with self.assertRaises(ToolingError) as caught:
            graph.compile_graph(self.path)
        self.assertEqual(before, self.path.read_bytes())
        return caught.exception

    def test_independent_wiring_errors_are_ordered_and_execution_cascades_are_suppressed(self):
        for edge in self.config['edges']:
            if edge['to'] in ('raster.scene', 'raster.depth'):
                edge['from'] = 'camera.view'
        error = self.fail()
        self.assertEqual('RenderGraphTypeMismatch', error.code)
        self.assertEqual(2, len(error.diagnostics))
        self.assertEqual(['scene', 'depth'], [issue['location']['port'] for issue in error.diagnostics])
        for issue in error.diagnostics:
            self.assertEqual('raster', issue['location']['node'])
            self.assertEqual('input', issue['location']['direction'])
            self.assertEqual('View', issue['actual'])
            self.assertIn('Connect a', issue['repair'])
            self.assertNotEqual('RenderGraphUnboundInput', issue['code'])

    def test_missing_ports_across_parent_and_nested_subgraph_report_exact_owners(self):
        # Keep the observable raster output; remove bindings in both configurations.
        self.config['edges'] = [edge for edge in self.config['edges'] if edge['to'] != 'raster.scene']
        library = self.path.parent / 'rasterize.lurender.json'
        child = json.loads(library.read_bytes())
        child['configurations'][0]['edges'] = []
        library.write_text(json.dumps(child))
        error = self.fail()
        self.assertGreater(len(error.diagnostics), 1)
        self.assertEqual('scene', error.diagnostics[0]['location']['port'])
        nested = [issue for issue in error.diagnostics if issue['location']['source'] == library.name]
        self.assertEqual({'scene', 'view', 'color', 'depth'}, {issue['location']['port'] for issue in nested})
        self.assertTrue(all(issue['location']['instance'] == 'Main/raster/draw' for issue in nested))

    def test_batch_is_bounded_with_an_explicit_omission_notice(self):
        self.config['nodes'] = [{'id': f'export{i}', 'kind': 'Export', 'type': 'ColorTexture'}
                                for i in range(MAX_DIAGNOSTICS + 5)]
        self.config['edges'] = []
        error = self.fail()
        self.assertEqual(MAX_DIAGNOSTICS, len(error.diagnostics))
        self.assertEqual('RenderGraphDiagnosticLimit', error.diagnostics[-1]['code'])
        self.assertIn('validate again', error.diagnostics[-1]['message'])
        self.assertLess(len(json.dumps(error.diagnostics).encode()), 256 * 1024)

    def test_structural_errors_in_independent_configurations_are_collected(self):
        second = copy.deepcopy(self.config)
        second['id'] = 'Other'
        self.document['configurations'].append(second)
        for config in self.document['configurations']:
            config['edges'][0]['from'] = 'missing.texture'
        error = self.fail()
        self.assertEqual(['Default', 'Other'], [issue['location']['configuration'] for issue in error.diagnostics])
        self.assertTrue(all(issue['code'] == 'RenderGraphPort' for issue in error.diagnostics))

    def test_disabled_node_checks_both_authored_wires_before_forwarding(self):
        self.config['nodes'].append({'id': 'skip', 'kind': 'ToneMap', 'exposure': 1, 'enabled': False})
        edge = next(item for item in self.config['edges'] if item['to'] == 'raster.scene')
        edge['from'] = 'skip.color'
        self.config['edges'].insert(0, {'from': 'camera.view', 'to': 'skip.color'})
        incoming, outgoing = self.fail().diagnostics
        producer, input_site = incoming['sites']
        output_site, consumer = outgoing['sites']
        self.assertEqual(input_site['path'], '/configurations/0/edges/0/to')
        self.assertEqual(output_site['path'], f"/configurations/0/edges/{self.config['edges'].index(edge)}/from")
        self.assertEqual(producer['path'], '/configurations/0/edges/0/from')
        self.assertEqual(consumer['path'], f"/configurations/0/edges/{self.config['edges'].index(edge)}/to")
        data = self.path.read_bytes()
        for site, expected in ((producer, 'camera.view'), (consumer, 'raster.scene')):
            start = site['byteOffset']
            self.assertEqual(json.loads(data[start:start + site['byteLength']]), expected)

    def test_schema_occurrences_revalidate_independently_and_keep_legal_alternate(self):
        def validate():
            with redirect_stdout(io.StringIO()) as response:
                self.assertNotEqual(0, cli.main(['--json', 'render-graph', 'validate', str(self.path)]))
            return json.loads(response.getvalue())['error']['diagnostics']

        for name, kind in [('First', 'Invalid'), ('Second', 'Invalid'), ('Third', 'DepthTexture')]:
            self.document['configurations'].append({
                'id': name, 'inputs': [{'id': 'unused', 'type': kind}], 'nodes': [], 'edges': [], 'outputs': []})
        error = self.fail()
        self.assertEqual([item['location']['configuration'] for item in error.diagnostics], ['First', 'Second'])
        self.assertEqual([item['group'] for item in error.diagnostics], ['inputs[].type'] * 2)
        self.assertEqual(validate(), error.diagnostics)
        data = self.path.read_bytes()
        site = error.diagnostics[0]['sites'][0]
        offset = site['byteOffset']
        self.path.write_bytes(data[:offset] + b'"ColorTexture"' + data[offset + site['byteLength']:])
        remaining, = validate()
        self.assertEqual(remaining['location']['configuration'], 'Second')
        self.assertEqual(remaining['sites'][0]['path'], '/configurations/2/inputs/0/type')
        self.assertNotEqual(remaining['sites'][0]['sha256'], site['sha256'])
        self.assertEqual(json.loads(self.path.read_bytes())['configurations'][-1]['inputs'][0]['type'], 'DepthTexture')

    def test_unavailable_value_keeps_escaped_property_path_without_a_range(self):
        site = SourceLocations(b'{"a/b": {}}').site('main.lurender.json', ('a/b', '~missing'), 'Port type')
        self.assertEqual('/a~1b/~0missing', site['path'])
        self.assertNotIn('byteOffset', site)
        self.assertNotIn('line', site)

    def test_json_cli_exposes_the_same_batch_and_stable_first_error(self):
        self.config['edges'] = []
        error = self.fail()
        output = io.StringIO()
        with redirect_stdout(output):
            self.assertNotEqual(0, cli.main(['--json', 'render-graph', 'validate', str(self.path)]))
        response = json.loads(output.getvalue())['error']
        self.assertEqual(error.code, response['code'])
        self.assertEqual(error.diagnostics, response['diagnostics'])
        self.assertTrue(all('expected' in issue and 'actual' in issue and 'repair' in issue
                            for issue in response['diagnostics']))

    def test_text_cli_prints_every_issue_and_repair_without_a_duplicate_summary(self):
        self.config['edges'] = []
        error = self.fail()
        output = io.StringIO()
        with redirect_stderr(output):
            self.assertNotEqual(0, cli.main(['render-graph', 'validate', str(self.path)]))
        text = output.getvalue()
        self.assertEqual(len(error.diagnostics), sum(line.startswith('error [') for line in text.splitlines()))
        self.assertIn('Expected:', text)
        self.assertIn('Actual:', text)
        self.assertIn('Repair:', text)


if __name__ == '__main__':
    unittest.main()
