"""Controls for source attribution in an offline DXC listing."""

import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest

FIXTURE = Path(__file__).resolve().parents[2] / 'tests/sdk_consumer/shader_debug/qualify.py'
SPEC = importlib.util.spec_from_file_location('capture_shader_debug_qualification', FIXTURE)
qualify = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(qualify)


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
