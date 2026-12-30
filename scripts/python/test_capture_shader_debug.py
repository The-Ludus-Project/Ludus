"""Controls for shader debug attribution, execution and validation evidence."""

import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

FIXTURE = Path(__file__).resolve().parents[2] / 'tests/sdk_consumer/shader_debug/qualify.py'
SPEC = importlib.util.spec_from_file_location('capture_shader_debug_qualification', FIXTURE)
qualify = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(qualify)
VALIDATION = importlib.util.spec_from_file_location('capture_vulkan_validation', FIXTURE.with_name('validate_vulkan.py'))
validation = importlib.util.module_from_spec(VALIDATION)
with patch.dict(sys.modules, qualify=qualify):
    VALIDATION.loader.exec_module(validation)


class VulkanValidationTests(unittest.TestCase):
    def test_only_the_dispatch_descriptor_range_error_qualifies(self):
        error = b'Validation Error: [ VUID-vkCmdDispatch-None-06935 ]\n'
        wrong = error.replace(b'None', b'uniformBuffers')
        self.assertEqual(validation.validation_result(0, b'', 0, error * 2)['status'], 'verified')
        for control, misuse in (
            (b'', b'out of bounds'),
            (b'', wrong),
            (b'', error.replace(b'Error', b'Warning')),
            (b'', error + wrong),
            (b'', error + b'Validation Error: missing ID'),
            (wrong, error),
            (b'out-of-bounds', error),
        ):
            with self.subTest(control=control, misuse=misuse):
                self.assertNotEqual(validation.validation_result(0, control, 0, misuse)['status'], 'verified')
        self.assertEqual(validation.validation_result(1, b'', 0, error)['status'], 'producer failed')

    def test_detached_report_requires_the_dispatch_error_and_successful_children(self):
        expected = 'VUID-vkCmdDispatch-storageBuffers-06936'
        error = f'Validation Error: [ {expected} ] | MessageID = 0x1234\n'.encode()
        wrong = error.replace(b'vkCmdDispatch', b'vkCmdDraw')
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            ordinary = root / 'off'
            trace = ordinary / 'trace'
            native = trace / 'frame.renderdoc'
            native.mkdir(parents=True)
            (native / 'frame.rdc').write_bytes(b'fixture')
            (trace / 'frame.manifest.json').write_bytes(qualify.capture.encode({
                'format': 'ludus-graphics-capture', 'version': 2, 'backend': 'Vulkan', 'tool': 'RenderDoc',
                'session': 1, 'request': 1, 'requestedFrame': 4, 'capturedFrame': 5, 'artifact': native.name}))
            (ordinary / qualify.SOURCE.name).write_bytes(qualify.SOURCE.read_bytes())
            for name in ('shader.spv', 'listing.txt', 'result.json', 'execution.u32le', 'execution.log'):
                (ordinary / name).write_bytes(b'fixture')
            qualify.pack_trace(ordinary, {'worker': 'fixture'}, ordinary / 'shader.spv')

            for case, misuse, exit_code, status in (
                ('expected', error, 0, 'verified'),
                ('draw', wrong, 0, 'unexpected validation error'),
                ('crash', error, -11, 'producer failed'),
            ):
                output = root / case
                arguments = ['validate_vulkan.py', 'worker', str(FIXTURE), str(ordinary), str(output),
                             '--vulkaninfo', 'vulkaninfo']
                variants = [[{'artifact': data.hex()}] for data in (b'fixture', b'misuse')]
                processes = [subprocess.CompletedProcess([], 0, validation.LAYER.encode(), b''),
                             subprocess.CompletedProcess([], 0, b'', b''),
                             subprocess.CompletedProcess([], exit_code, misuse, b'')]
                with self.subTest(case=case), patch.object(sys, 'platform', 'linux'), patch.object(sys, 'argv', arguments), \
                        patch.object(validation, 'worker_variants', side_effect=variants), \
                        patch.object(subprocess, 'run', side_effect=processes):
                    self.assertEqual(validation.main(), 0 if status == 'verified' else 1)
                    detached = output / 'detached'
                    qualify.capture.verify(detached)
                    evidence = detached / 'evidence/validation'
                    report = json.loads((evidence / 'report.json').read_bytes())
                    self.assertEqual(report['status'], status)
                    self.assertEqual((evidence / 'misuse.log').read_bytes(), misuse + b'\n')
                    observed = expected.replace('vkCmdDispatch', 'vkCmdDraw') if case == 'draw' else expected
                    self.assertEqual(report['misuseErrorIds'], [observed])
                    self.assertEqual(report['controlErrorIds'], [])


class ShaderDebugEvidenceTests(unittest.TestCase):
    def test_launcher_success_requires_the_actual_producer_readback(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            receipt = root / 'execution.u32le'
            with self.assertRaisesRegex(RuntimeError, 'launcher success does not prove child success'):
                qualify.read_execution(root)
            receipt.write_bytes(struct.pack('<2I', 3, 5))
            with self.assertRaisesRegex(RuntimeError, 'differs from the known outputs'):
                qualify.read_execution(root)
            receipt.write_bytes(struct.pack('<I', 5))
            with self.assertRaisesRegex(RuntimeError, 'exactly two'):
                qualify.read_execution(root)
            receipt.write_bytes(struct.pack('<2I', 5, 13) + b'\0')
            with self.assertRaisesRegex(RuntimeError, 'exactly two'):
                qualify.read_execution(root)
            receipt.write_bytes(struct.pack('<2I', 5, 13))
            self.assertEqual(qualify.read_execution(root), [5, 13])

    def test_trace_manifest_requires_exactly_one_completed_capture(self):
        with tempfile.TemporaryDirectory() as directory:
            trace = Path(directory)
            first = trace / 'first.manifest.json'
            second = trace / 'second.manifest.json'
            with self.assertRaisesRegex(RuntimeError, r'found 0 \(none\)') as missing:
                qualify.find_trace_manifest(trace)
            self.assertIn(str(trace), str(missing.exception))
            first.touch()
            self.assertEqual(qualify.find_trace_manifest(trace), first)
            second.touch()
            with self.assertRaisesRegex(RuntimeError, r'found 2 \(first\.manifest\.json, second\.manifest\.json\)'):
                qualify.find_trace_manifest(trace)

    def test_instruction_scope_must_name_the_authored_file(self):
        metadata = '''!1 = !DIFile(filename: "qualified.lusl", directory: "virtual")
!2 = !DIFile(filename: "generated.hlsl", directory: "virtual")
!3 = distinct !DISubprogram(name: "ShaderDebugMain", file: !1)
!4 = !DILexicalBlock(scope: !3)
!5 = !DILocation(line: 17, column: 7, scope: !4)
!6 = distinct !DISubprogram(name: "Generated", file: !2)
!7 = !DILocation(line: 17, column: 7, scope: !6)
'''
        self.assertTrue(qualify.dxil_has_instruction_location('  %x = add i32 %a, 1, !dbg !5\n' + metadata, 17))
        self.assertFalse(qualify.dxil_has_instruction_location('  %x = add i32 %a, 1, !dbg !7\n' + metadata, 17))
        self.assertFalse(qualify.dxil_has_instruction_location('  call void @llvm.dbg.value(), !dbg !5\n' + metadata, 17))

    def test_debug_name_is_separate_from_debug_module(self):
        data = (b'\0' * 28 + struct.pack('<III', 2, 40, 52) +
                struct.pack('<4sI4s', b'ILDN', 4, b'name') + struct.pack('<4sI4s', b'DXIL', 4, b'code'))
        self.assertEqual(qualify.dxil_parts(data), {b'ILDN': b'name', b'DXIL': b'code'})
        overlap = bytearray(data)
        struct.pack_into('<I', overlap, 36, 48)
        with self.assertRaisesRegex(RuntimeError, 'Overlapping'):
            qualify.dxil_parts(overlap)


if __name__ == '__main__':
    unittest.main()
