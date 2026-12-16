"""Reject incomplete or contradictory S6 execution evidence."""
import hashlib
from pathlib import Path
import tempfile
import unittest
from physical_browser import ARTIFACTS, check_artifacts, compare_report
from verify_safety import CASES, inspect_output


def completed_output(target='os=Linux arch=x86_64 pointer_bits=64'):
    """Log lines of a complete passing run on the given target."""
    output = f'S6 TARGET {target}\n'
    output += ''.join(f'S6 PASS {case}\n' for case in CASES)
    output += ''.join(f'S6 METRIC {name}-allocation-points=3\n' for name in ('invoke', 'debug', 'replacement'))
    output += 'S6 ISOLATION provider=A tick=3 status=Interrupted\n'
    output += 'S6 BINDING stage=execution call=valid status=Completed\n'
    output += ('S6 INJECTION scenario=invoke-allocation-denial point=2/4 status=AllocationFailure '
               'published=unchanged:yes recovery=Completed\n')
    return output


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.output = completed_output()

    def test_completed_run_identifies_actual_target_and_sweeps(self):
        record = inspect_output(self.output)
        self.assertEqual(record['system'], 'Linux')
        self.assertEqual(record['allocation_points']['debug'], 3)
        ios = self.output.replace('os=Linux', 'os=iOS').replace('arch=x86_64', 'arch=arm64')
        self.assertEqual(inspect_output(ios)['system'], 'iOS')
        wasm = self.output.replace('os=Linux arch=x86_64 pointer_bits=64', 'os=Emscripten arch=wasm32 pointer_bits=32')
        self.assertEqual(inspect_output(wasm)['pointer_bits'], 32)

    def test_missing_duplicate_unknown_cases_and_failure_are_rejected(self):
        line = f'S6 PASS {CASES[0]}\n'
        for output in (self.output.replace(line, ''), self.output + line,
                       self.output + 'S6 PASS unknown\n', self.output + 'S6 FAIL fault\n',
                       self.output.replace(line, line.rstrip() + '-suffix\n')):
            with self.subTest(output=output), self.assertRaises(ValueError):
                inspect_output(output)

    def test_unexecuted_or_ambiguous_sweeps_are_rejected(self):
        for output in (self.output.replace('debug-allocation-points=3', 'debug-allocation-points=0'),
                       self.output.replace('S6 METRIC debug-allocation-points=3\n', ''),
                       self.output + 'S6 METRIC debug-allocation-points=3\n'):
            with self.subTest(output=output), self.assertRaises(ValueError):
                inspect_output(output)

    def test_observed_outcomes_are_recorded_and_required(self):
        record = inspect_output(self.output)
        self.assertEqual(record['observations']['isolation'], ['provider=A tick=3 status=Interrupted'])
        self.assertEqual(len(record['observations']['binding']), 1)
        for kind in ('ISOLATION', 'BINDING', 'INJECTION'):
            lines = ''.join(line + '\n' for line in self.output.splitlines() if f'S6 {kind} ' not in line)
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                inspect_output(lines)

    def test_unadmitted_or_ambiguous_target_is_rejected(self):
        marker = 'S6 TARGET os=Linux arch=x86_64 pointer_bits=64\n'
        for output in (self.output.replace(marker, ''), self.output + marker,
                       self.output.replace('os=Linux', 'os=Android'),
                       self.output.replace('pointer_bits=64', 'pointer_bits=32')):
            with self.subTest(output=output), self.assertRaises(ValueError):
                inspect_output(output)


class PhysicalBrowserTests(unittest.TestCase):
    """A physical browser report must match the Node record of the same artifact."""

    def setUp(self):
        self.wasm = completed_output('os=Emscripten arch=wasm32 pointer_bits=32')
        record = inspect_output(self.wasm)
        self.evidence = {'execution': 'node-wasm', 'system': 'Emscripten', 'architecture': 'wasm32',
                         'cases': list(CASES), 'allocation_points': record['allocation_points'],
                         'observations': record['observations'], 'artifacts': {}}
        self.report = {'exitCode': '0', 'logs': self.wasm.splitlines(), 'errors': []}

    def test_matching_report_records_the_selected_denial(self):
        _, selected = compare_report(self.report, self.evidence)
        self.assertIn('status=AllocationFailure', selected)

    def test_failed_or_divergent_reports_are_rejected(self):
        reports = [dict(self.report, exitCode='1'), dict(self.report, abort='OOM'),
                   dict(self.report, errors=['RangeError']),
                   dict(self.report, logs=[line.replace('debug-allocation-points=3', 'debug-allocation-points=4')
                                           for line in self.report['logs']]),
                   dict(self.report, logs=[line.replace('recovery=Completed', 'recovery=NotReady')
                                           for line in self.report['logs']]),
                   dict(self.report, logs=[line.replace('os=Emscripten arch=wasm32 pointer_bits=32',
                                                        'os=Linux arch=x86_64 pointer_bits=64')
                                           for line in self.report['logs']])]
        for report in reports:
            with self.subTest(report=report.get('exitCode')), self.assertRaises(ValueError):
                compare_report(report, self.evidence)

    def test_changed_artifact_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ARTIFACTS:
                (root / name).write_bytes(name.encode())
                self.evidence['artifacts'][name] = hashlib.sha256(name.encode()).hexdigest()
            check_artifacts(root, self.evidence)
            (root / ARTIFACTS[1]).write_bytes(b'changed')
            with self.assertRaises(ValueError):
                check_artifacts(root, self.evidence)


if __name__ == '__main__':
    unittest.main()
