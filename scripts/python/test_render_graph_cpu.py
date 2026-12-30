"""CPU2 offline artifact build, whole-plan admission, reflection and trust tests (#4171)."""
from __future__ import annotations

import contextlib
import copy
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph_build as build
from ludus_tools import render_graph_cpu as cpu
from ludus_tools import render_graph_executors as executors
from ludus_tools.cli import main
from ludus_tools.errors import ToolingError
import test_render_graph_ray as ray_fixtures

ROOT = Path(__file__).resolve().parents[2]
SDK_FIXTURES = ROOT / 'tests/sdk_consumer/rg2'
MATH_SHADERS = ROOT / 'modules/foundation/math/shaders'
CPU_HEADER = ROOT / 'modules/content/render_graph_format/include/ludus/content/render_graph_format/cpu_artifact.h'
TEST_SIGNING_KEY = b'ludus-cpu2-test-key-0123456789ab'
ALT_SIGNING_KEY = b'ludus-cpu2-alt-key-fedcba987654321'
TEST_DOWNSTREAM_COMPILER = {
    'family': 'clang',
    'version': '17.0.0',
    'description': 'Apple clang version 17.0.0 (clang-1700.0.13.5)',
    'target': 'arm64-apple-darwin24.5.0',
}


def _copy_helpers(destination):
    return ray_fixtures.stage_helper(destination)


def _find_pinned_slangc():
    candidates = [
        Path(os.environ['LUDUS_SLANG_COMPILER']) if os.environ.get('LUDUS_SLANG_COMPILER') else None,
        ROOT / 'out/shader-tools/slang/bin/slangc',
        ROOT.parents[2] / 'out/shader-tools/slang/bin/slangc',
    ]
    pin = json.loads((ROOT / 'config/shader_toolchain.json').read_text())['slang']['version']
    for candidate in candidates:
        if candidate is not None and candidate.is_file():
            try:
                version = subprocess.check_output([str(candidate), '-version'], stderr=subprocess.STDOUT, text=True).strip()
            except (OSError, subprocess.CalledProcessError):
                continue
            if version == pin:
                return candidate
    return None


def _find_luslc():
    candidates = [
        Path(os.environ['LUDUS_LUSLC']) if os.environ.get('LUDUS_LUSLC') else None,
        ROOT / 'out/build/host-luslc/tools/luslc/luslc',
    ]
    install_root = ROOT.parents[2] / 'out/install'
    if install_root.is_dir():
        for entry in sorted(install_root.iterdir()):
            candidates.append(entry / 'bin/luslc')
    for candidate in candidates:
        if candidate is not None and candidate.is_file():
            return candidate
    return None


def _coverage_parameter(offset, pointer_bytes):
    """Reflect the per-fragment word that the raster wrapper clears after `discard`."""
    return {
        'name': 'coverageValues',
        'binding': {'kind': 'uniform', 'offset': offset, 'size': pointer_bytes * 2, 'elementStride': 0},
        'type': {
            'kind': 'resource',
            'baseShape': 'structuredBuffer',
            'access': 'readWrite',
            'resultType': {'kind': 'scalar', 'scalarType': 'uint32'},
        },
    }


def _make_fake_reflection(entry, workgroup_size, *, parameters=None, stage='compute', pointer_bytes=8):
    if parameters is None:
        parameters = [
            {
                'name': 'inputValues',
                'binding': {'kind': 'uniform', 'offset': 0, 'size': pointer_bytes * 2, 'elementStride': 0},
                'type': {
                    'kind': 'resource',
                    'baseShape': 'structuredBuffer',
                    'resultType': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}},
                },
            },
            {
                'name': 'outputValues',
                'binding': {'kind': 'uniform', 'offset': pointer_bytes * 2, 'size': pointer_bytes * 2, 'elementStride': 0},
                'type': {
                    'kind': 'resource',
                    'baseShape': 'structuredBuffer',
                    'access': 'readWrite',
                    'resultType': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}},
                },
            },
        ]
    return {
        'parameters': parameters,
        'entryPoints': [{
            'name': entry,
            'stage': stage,
            'parameters': [{
                'name': 'index',
                'semanticName': 'SV_DISPATCHTHREADID',
                'type': {'kind': 'vector', 'elementCount': 3, 'elementType': {'kind': 'scalar', 'scalarType': 'uint32'}},
            }],
            'threadGroupSize': list(workgroup_size),
            'bindings': [{key: copy.deepcopy(item[key]) for key in ('name', 'binding', 'format') if key in item}
                         for item in parameters],
        }],
    }


def _material_reflection(pointer_bytes=8):
    return _make_fake_reflection('EvaluateStage', [1, 1, 1], pointer_bytes=pointer_bytes, parameters=[
        {
            'name': 'material',
            'binding': {'kind': 'uniform', 'offset': 0, 'size': pointer_bytes, 'elementStride': 0},
            'type': {
                'kind': 'constantBuffer',
                'elementType': {
                    'kind': 'struct',
                    'name': 'Material',
                    'fields': [
                        {
                            'name': 'Tint',
                            'binding': {'kind': 'uniform', 'offset': 0, 'size': 12, 'elementStride': 0},
                            'type': {'kind': 'vector', 'elementCount': 3, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}},
                        },
                        {
                            'name': 'Gain',
                            'binding': {'kind': 'uniform', 'offset': 12, 'size': 4, 'elementStride': 0},
                            'type': {'kind': 'scalar', 'scalarType': 'float32'},
                        },
                    ],
                },
            },
        },
        {
            'name': 'inputValues',
            'binding': {'kind': 'uniform', 'offset': pointer_bytes, 'size': pointer_bytes * 2, 'elementStride': 0},
            'type': {
                'kind': 'resource',
                'baseShape': 'structuredBuffer',
                'resultType': {
                    'kind': 'struct',
                    'name': 'RasterVarying',
                    'fields': [
                        {
                            'name': 'PositionClip',
                            'binding': {'kind': 'uniform', 'offset': 0, 'size': 16, 'elementStride': 0},
                            'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}},
                        },
                        {
                            'name': 'Color',
                            'binding': {'kind': 'uniform', 'offset': 16, 'size': 16, 'elementStride': 0},
                            'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}},
                        },
                    ],
                },
            },
        },
        {
            'name': 'outputValues',
            'binding': {'kind': 'uniform', 'offset': pointer_bytes * 3, 'size': pointer_bytes * 2, 'elementStride': 0},
            'type': {
                'kind': 'resource',
                'baseShape': 'structuredBuffer',
                'access': 'readWrite',
                'resultType': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}},
            },
        },
        _coverage_parameter(pointer_bytes * 5, pointer_bytes),
    ])


def _vertex_reflection(pointer_bytes=8):
    return _make_fake_reflection('EvaluateStage', [1, 1, 1], pointer_bytes=pointer_bytes, parameters=[
        {
            'name': 'inputValues',
            'binding': {'kind': 'uniform', 'offset': 0, 'size': pointer_bytes * 2, 'elementStride': 0},
            'type': {
                'kind': 'resource',
                'baseShape': 'structuredBuffer',
                'resultType': {
                    'kind': 'struct',
                    'name': 'RendererStatic',
                    'fields': [
                        {'name': 'PositionMesh', 'binding': {'kind': 'uniform', 'offset': 0, 'size': 12, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 3, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'MeshToClipRow0', 'binding': {'kind': 'uniform', 'offset': 16, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'MeshToClipRow1', 'binding': {'kind': 'uniform', 'offset': 32, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'MeshToClipRow2', 'binding': {'kind': 'uniform', 'offset': 48, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'MeshToClipRow3', 'binding': {'kind': 'uniform', 'offset': 64, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'Color', 'binding': {'kind': 'uniform', 'offset': 80, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                    ],
                },
            },
        },
        {
            'name': 'outputValues',
            'binding': {'kind': 'uniform', 'offset': pointer_bytes * 2, 'size': pointer_bytes * 2, 'elementStride': 0},
            'type': {
                'kind': 'resource',
                'baseShape': 'structuredBuffer',
                'access': 'readWrite',
                'resultType': {
                    'kind': 'struct',
                    'name': 'RasterVarying',
                    'fields': [
                        {'name': 'PositionClip', 'binding': {'kind': 'uniform', 'offset': 0, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'Color', 'binding': {'kind': 'uniform', 'offset': 16, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                    ],
                },
            },
        },
    ])


def _depth_reflection(pointer_bytes=8):
    return _make_fake_reflection('EvaluateStage', [1, 1, 1], pointer_bytes=pointer_bytes, parameters=[
        {
            'name': 'inputValues',
            'binding': {'kind': 'uniform', 'offset': 0, 'size': pointer_bytes * 2, 'elementStride': 0},
            'type': {
                'kind': 'resource',
                'baseShape': 'structuredBuffer',
                'resultType': {
                    'kind': 'struct',
                    'name': 'RasterVarying',
                    'fields': [
                        {'name': 'PositionClip', 'binding': {'kind': 'uniform', 'offset': 0, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                        {'name': 'Color', 'binding': {'kind': 'uniform', 'offset': 16, 'size': 16, 'elementStride': 0},
                         'type': {'kind': 'vector', 'elementCount': 4, 'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}},
                    ],
                },
            },
        },
        _coverage_parameter(pointer_bytes * 2, pointer_bytes),
    ])


class CpuArtifactContractTests(unittest.TestCase):
    def test_abi_constants_match_cpp_header(self):
        text = CPU_HEADER.read_text(encoding='utf-8')
        for name, expected in (
            ('CPU_ARTIFACT_VERSION', cpu.CPU_ARTIFACT_VERSION),
            ('CPU_ADAPTER_VERSION', cpu.CPU_ADAPTER_VERSION),
            ('CPU_DISPATCH_VERSION', cpu.CPU_DISPATCH_VERSION),
            ('CPU_GROUP_RANGE_DIMENSIONS', cpu.CPU_GROUP_RANGE_DIMENSIONS),
            ('MAX_CPU_BINDINGS', cpu.MAX_CPU_BINDINGS),
            ('CPU_LAYOUT_VERSION', cpu.CPU_LAYOUT_VERSION),
            ('MAX_CPU_STAGE_LOCATIONS', cpu.MAX_CPU_STAGE_LOCATIONS),
            ('MAX_CPU_GLOBAL_BYTES', cpu.MAX_CPU_GLOBAL_BYTES),
        ):
            match = re.search(rf'inline constexpr foundation::uint32 {name}\s*=\s*(\d+);', text)
            self.assertIsNotNone(match, name)
            self.assertEqual(int(match[1]), expected, name)
        self.assertIn('MAX_CPU_ARTIFACT_BYTES = MAX_ARTIFACT_BYTES;', text)
        self.assertEqual(cpu.MAX_CPU_ARTIFACT_BYTES, build.MAX_ARTIFACT_BYTES)
        self.assertIn(f'CPU_LAYOUT_MAGIC = 0x{cpu.CPU_LAYOUT_MAGIC:X}U;', text)
        self.assertIn(f'CPU_KERNEL_FAILURE_SYMBOL = "{cpu.CPU_KERNEL_FAILURE_SYMBOL}";', text)
        for name, expected in (('CPU_PARAMETER_NAME_BYTES', cpu.CPU_PARAMETER_NAME_BYTES),
                               ('CPU_LAYOUT_HEADER_BYTES', cpu._LAYOUT_HEADER.size),
                               ('CPU_PARAMETER_RECORD_BYTES', cpu._PARAMETER_RECORD.size),
                               ('CPU_STAGE_FIELD_RECORD_BYTES', cpu._STAGE_FIELD_RECORD.size)):
            self.assertRegex(text, rf'inline constexpr foundation::usize {name} = {expected};')
        for enumeration, values in (('CpuParameterKind', cpu.CPU_PARAMETER_KINDS),
                                    ('CpuResourceAccess', {'Read': 0, 'ReadWrite': 1, 'Constant': 2}),
                                    ('CpuComponentType', {'None': 0, 'Float32': 1, 'Uint32': 2}),
                                    ('CpuStage', {'Compute': 0, 'Vertex': 1, 'Fragment': 2}),
                                    ('CpuStageDirection', {'Input': 0, 'Output': 1}),
                                    ('CpuInterpolation', cpu.CPU_INTERPOLATIONS)):
            body = re.search(rf'enum class {enumeration} : foundation::uint32\s*\{{(.*?)\}};', text, re.S)[1]
            self.assertEqual({key: int(value) for key, value in re.findall(r'^\s*(\w+) = (\d+),', body, re.M)}, values)
        guard = re.search(r'CPU_BUFFER_GUARD_BYTES = (\d+);', text)[1]
        prelude = (ROOT / 'cmake/shaders' / cpu.KERNEL_PRELUDE_NAME).read_text(encoding='utf-8')
        self.assertIn(f'BUFFER_GUARD_BYTES = {guard};', prelude)
        self.assertIn(f'uint32_t {cpu.CPU_KERNEL_FAILURE_SYMBOL}()', prelude)


class CpuReflectionTests(unittest.TestCase):
    """Global parameter shapes of compute kernels and their serialized layout."""

    PROGRAM = {'id': 'Kernel', 'stage': 'compute', 'input': 'RayDispatch', 'output': 'Color'}

    def setUp(self):
        self.host = cpu.host_profile(os_name='linux', architecture='x86_64', pointer_bytes=8)

    @staticmethod
    def _parameter(name, offset, size, kind, **extra):
        return {'name': name, 'binding': {'kind': 'uniform', 'offset': offset, 'size': size, 'elementStride': 0},
                'type': kind, **extra}

    @staticmethod
    def _float(count=4, scalar='float32'):
        element = {'kind': 'scalar', 'scalarType': scalar}
        return element if count == 1 else {'kind': 'vector', 'elementCount': count, 'elementType': element}

    def _verify(self, parameters):
        return cpu.verify_host_reflection(
            _make_fake_reflection('rgEntry', [8, 8, 1], parameters=parameters), entry='rgEntry',
            workgroup_size=[8, 8, 1], schemas={}, program=self.PROGRAM, host=self.host)

    def _texture(self, **extra):
        return {'kind': 'resource', 'baseShape': 'texture2D', 'resultType': self._float(), **extra}

    def test_layout_records_every_supported_global_shape(self):
        fields = [
            {'name': 'Rows', 'binding': {'kind': 'uniform', 'offset': 0, 'size': 64},
             'type': {'kind': 'matrix', 'rowCount': 4, 'columnCount': 4, 'elementType': self._float(1)}},
            {'name': 'Weights', 'binding': {'kind': 'uniform', 'offset': 64, 'size': 24},
             'type': {'kind': 'array', 'elementCount': 3, 'uniformStride': 8, 'elementType': self._float(2)}},
        ]
        layout, digest = self._verify([
            self._parameter('constants', 0, 8, {'kind': 'constantBuffer', 'elementType':
                                                {'kind': 'struct', 'name': 'Constants', 'fields': fields}}),
            self._parameter('words', 8, 16, {'kind': 'resource', 'baseShape': 'byteAddressBuffer',
                                             'access': 'readWrite'}),
            self._parameter('source', 24, 8, self._texture()),
            self._parameter('target', 32, 8, self._texture(access='readWrite'), format='rgba8'),
            self._parameter('linearClamp', 40, 8, {'kind': 'samplerState'}),
        ])
        self.assertEqual(layout['global_bytes'], 48)
        data = cpu.encode_cpu_layout(layout, digest)
        self.assertEqual(len(data), cpu.CPU_LAYOUT_HEADER_BYTES + 5 * cpu.CPU_PARAMETER_RECORD_BYTES)
        header = cpu._LAYOUT_HEADER.unpack_from(data)
        self.assertEqual(header[:11], (cpu.CPU_LAYOUT_MAGIC, cpu.CPU_LAYOUT_VERSION, cpu.CPU_ADAPTER_VERSION,
                                       8, 5, 48, 8, 8, 1, 0, 0))
        self.assertEqual(header[11].hex(), digest)
        records = list(cpu._PARAMETER_RECORD.iter_unpack(data[cpu.CPU_LAYOUT_HEADER_BYTES:]))
        self.assertEqual([record[:8] for record in records], [
            (0, 2, 0, 8, 88, 0, 0, 0), (2, 1, 8, 16, 1, 0, 0, 0), (3, 0, 24, 8, 0, 1, 4, 0),
            (4, 1, 32, 8, 0, 1, 4, 1), (5, 0, 40, 8, 0, 0, 0, 0)])
        self.assertEqual(records[4][8].rstrip(b'\0'), b'linearClamp')

    def test_unsupported_global_shapes_are_rejected(self):
        cases = (
            ('array texture', self._parameter('t', 0, 8, self._texture(array=True)), 'unsupported global resource'),
            ('cube', self._parameter('t', 0, 8, {**self._texture(), 'baseShape': 'textureCube'}), 'unsupported global'),
            ('signed texel', self._parameter('t', 0, 8, {**self._texture(), 'resultType': self._float(4, 'int32')}),
             'unsupported texel component'),
            ('format', self._parameter('t', 0, 8, self._texture(access='readWrite'), format='r11f_g11f_b10f'),
             'unsupported storage format'),
            ('comparison', self._parameter('s', 0, 8, {'kind': 'samplerComparisonState'}), 'unsupported global'),
            ('slot size', self._parameter('t', 0, 16, self._texture()), 'texture global must have size 8'),
            ('long name', self._parameter('n' * 64, 0, 8, self._texture()), 'exceeds 63 bytes'),
        )
        for label, parameter, message in cases:
            with self.subTest(label), self.assertRaises(ToolingError) as caught:
                self._verify([parameter])
            self.assertIn(message, caught.exception.message)

    def test_binding_and_global_limits_are_rejected(self):
        parameters = [self._parameter(f'b{index}', index * 8, 8, self._texture()) for index in range(33)]
        with self.assertRaises(ToolingError) as caught:
            self._verify(parameters)
        self.assertIn('exceed the limit of 32 bindings', caught.exception.message)

    def _requirements(self, source):
        snapshot = type('Snapshot', (), {'files': {'kernel.slang': source.encode('utf-8')}})()
        return cpu._scan_reachable_requirements(['Main'], ['kernel.slang'], snapshot, stage='compute')

    def test_atomic_storage_classes_are_distinguished(self):
        buffer = 'RWStructuredBuffer<uint> counters;\n'
        typed = 'RWStructuredBuffer<Atomic<uint> > counters;\n'
        shared = 'groupshared uint tile[4];\n'
        cases = (
            (buffer + 'void Main()\n{\n InterlockedAdd(counters[0], 1);\n}\n', True, False),
            (typed + 'void Main()\n{\n counters[0].add(1);\n}\n', True, False),
            ('RWByteAddressBuffer raw;\nvoid Main()\n{\n raw.InterlockedAdd(0, 1);\n}\n', True, False),
            (shared + 'void Main()\n{\n InterlockedAdd(tile[0], 1);\n}\n', True, True),
            ('groupshared Atomic<uint> tile[4];\nvoid Main()\n{\n tile[0].add(1);\n}\n', False, True),
            # Lane-local scratch needs neither, and unreachable storage adds no requirement.
            (shared + 'void Main()\n{\n tile[0] = 1;\n}\n', False, False),
            (shared + buffer + 'void Main()\n{\n InterlockedAdd(counters[0], 1);\n}\n', True, False),
        )
        for source, has_storage_atomics, has_group_atomics in cases:
            with self.subTest(source):
                requirements = self._requirements(source)
                self.assertEqual(requirements['storage_atomics'], has_storage_atomics)
                self.assertEqual(requirements['group_atomics'], has_group_atomics)

    def test_scene_callbacks_are_scanned_through_the_generated_wrapper(self):
        # Only the wrapper, which is not a captured source, calls an authored scene callback.
        callback = ('float3 Measure(uint index)\n{\n    return float3(float(double(index) * 0.5));\n}\n'
                    'float3 Unused(uint index)\n{\n    InterlockedAdd(counters[0], 1);\n    return 0;\n}\n')
        wrapper = 'switch (program) { case 0: return GraphSource0::Measure(index); }'
        entries = cpu._program_entry_names({'ray_wrapper': wrapper, 'function': 'rgEntry'})
        self.assertIn('Measure', entries)
        self.assertNotIn('Unused', entries)
        files = {
            'main_shaders/measure.lusl.slang':
                f'uint LudusHelper()\n{{\n    return 0;\n}}\n#line 41 "main_shaders/measure.lusl"\n{callback}',
            # The kernel file names the wrapper's own function, so its tokens still count.
            '_ludus_ray/renderer.slang': 'RWStructuredBuffer<uint> counters;\n// EvaluateGraphRay\n',
        }
        snapshot = type('Snapshot', (), {'files': {name: text.encode() for name, text in files.items()}})()
        requirements = cpu._scan_reachable_requirements(entries, list(files), snapshot, stage='compute')
        self.assertTrue(requirements['float64'])
        self.assertFalse(requirements['storage_atomics'])
        self.assertEqual({'source': 'main_shaders/measure.lusl', 'line': 43, 'symbol': 'double'},
                         requirements['evidence']['float64'])


class CpuArtifactBuildTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.helper = self.root / 'sdk'
        _copy_helpers(self.helper)
        self.compiler = self.root / 'slangc'
        self.compiler.write_text('fake slangc 1')
        self.output = self.root / 'cpu-build'
        self.compile_calls = []
        self.compile_hook = None
        self.host = cpu.host_profile(os_name='darwin', architecture='arm64', isa='aarch64-neon', pointer_bytes=8)

        # The stand-in slangc cannot run, so tests choose the host compiler it would resolve.
        self.downstream_compiler = dict(TEST_DOWNSTREAM_COMPILER)
        self.downstream_path = None
        resolver = patch.object(cpu, 'resolve_downstream_compiler',
                                side_effect=lambda *_, **__: (dict(self.downstream_compiler), self.downstream_path))
        resolver.start()
        self.addCleanup(resolver.stop)

        # Copy the SDK bound fixture with WGSL-only profile so GPU compilation cannot satisfy FP64.
        self.package_root = self.root / 'bound'
        shutil.copytree(SDK_FIXTURES / 'bound', self.package_root)
        self.manifest = self.package_root / 'main.lushader.json'
        self.manifest.write_text(
            (self.package_root / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["wgsl"]'),
            encoding='utf-8',
        )

    def tearDown(self):
        self.temp.cleanup()

    def _fake_compile(self, program, wrapper_source, entry, workgroup_size, closure, snapshot, work, compiler,
                      host, cancel, prelude):
        self.compile_calls.append((program['id'], program['stage'], entry, host['fp_mode'], host['optimization']))
        if self.compile_hook is not None:
            self.compile_hook(program, wrapper_source, host, cancel)
        build.checkpoint(cancel)
        output_dir = work / 'artifact'
        output_dir.mkdir(parents=True)
        artifact_name = 'stage' + cpu.library_suffix(host['os'])
        payload = f"cpu-lib:{program['id']}:{host['os']}:{host['architecture']}:{host['fp_mode']}:{host['optimization']}:{wrapper_source}"
        (output_dir / artifact_name).write_bytes(payload.encode('utf-8'))
        if program['stage'] == 'vertex':
            reflection = _vertex_reflection(host['pointer_bytes'])
        elif program['stage'] == 'fragment' and program['output'] == 'Color':
            reflection = _material_reflection(host['pointer_bytes'])
        else:
            reflection = _depth_reflection(host['pointer_bytes'])
        reflection_path = output_dir / 'reflection.json'
        reflection_path.write_bytes(build.encoded(reflection))
        (output_dir / 'wrapper.slang').write_text(wrapper_source, encoding='utf-8')
        return output_dir, artifact_name, reflection_path

    def _run_build(self, **kwargs):
        options = {'helper': self.helper, 'compiler': self.compiler, 'host': self.host}
        options.update(kwargs)
        with patch.object(cpu, '_compile_cpu_stage', side_effect=self._fake_compile):
            return cpu.build_cpu_package(self.manifest, self.output, **options)

    def test_executor_plan_accepts_only_current_authenticated_host_stages_without_gpu_artifacts(self):
        options = dict(helper=self.helper, host=self.host, view=(96, 64))
        before = executors.describe_executor_plan(self.manifest, **options)
        raster, present = before['passes']
        self.assertEqual(raster['programs'], ['Geometry', 'Color'])
        self.assertFalse(raster['cpu_artifact'])
        self.assertEqual(present['operation'], 'Present')
        self.assertFalse(present['requirements']['CanRunOnCpu'])
        generation = Path(self._run_build()['package'])
        with self.assertRaisesRegex(ToolingError, 'denied by default'):
            executors.describe_executor_plan(self.manifest, **options, cpu_package=generation)
        cpu.sign_cpu_package(generation, key_id='release', signing_key=TEST_SIGNING_KEY)
        options.update(cpu_package=generation, trust_policy={'mode': 'authenticated',
                                                            'trusted_keys': {'release': TEST_SIGNING_KEY}})
        result = executors.describe_executor_plan(self.manifest, **options)
        self.assertNotEqual(before['identity'], result['identity'])
        self.assertEqual(result, executors.describe_executor_plan(self.manifest, **options))
        self.assertTrue(result['passes'][0]['cpu_artifact'])
        self.assertEqual(result['passes'][0]['artifact_mask'], 0)
        self.assertIn('GraphOperation::Present', executors.executor_header(result))
        result['passes'][0]['artifact_mask'] = 1
        with self.assertRaisesRegex(ToolingError, 'requirements changed'):
            executors.executor_header(result)
        source = self.package_root / 'main_shaders/color.slang'
        source.write_text(source.read_text() + '\n// new revision\n')
        with self.assertRaisesRegex(ToolingError, 'stale'):
            executors.describe_executor_plan(self.manifest, **options)

    def test_executor_stage_set_preserves_the_whole_cpu_generation(self):
        complete = self._run_build()
        raster = executors.describe_executor_plan(self.manifest, helper=self.helper, view=(96, 64))['passes'][0]
        for nodes in ([], ['missing'], [raster['node']] * 2):
            with self.subTest(nodes=nodes), self.assertRaisesRegex(ToolingError, 'unique live shader'):
                self._run_build(stage_nodes=nodes)
        subset = self._run_build(stage_nodes=[raster['node']])
        self.assertNotEqual(complete['generation'], subset['generation'])
        self.assertEqual(cpu.resolve_cpu_generation(self.output).name, complete['generation'])
        self.assertEqual(cpu.verify_cpu_package(subset['package'])['target'], cpu.CPU_STAGE_TARGET)
        with self.assertRaisesRegex(ToolingError, 'stage packages'):
            cpu.admit_cpu_package(subset['package'], host=self.host)

    def test_executor_precision_and_limits_are_local_to_each_pass(self):
        source = self.package_root / 'main_shaders/color.slang'
        source.write_text(source.read_text().replace('return ', 'double phase = 1.0; return float(phase) * '))
        host = cpu.host_profile(float64=False, max_texture_extent=32)
        description = executors.describe_executor_plan(self.manifest, helper=self.helper, view=(1, 1), host=host)
        raster, present = description['passes']
        self.assertTrue(raster['requirements']['IsFloat64Required'])
        self.assertFalse(raster['requirements']['CanRunOnCpu'])
        self.assertEqual(raster['requirements']['TextureExtent'], 96)
        self.assertFalse(present['requirements']['IsFloat64Required'])
        self.assertEqual(self.compile_calls, [])

    def test_executor_raster_targets_keep_their_format_and_samples(self):
        prepare = build.prepare_sources
        for changes, is_hdr, samples in (({}, False, 1), ({'format': 'RGBA16Float'}, True, 1),
                                         ({'samples': 4}, False, 4)):
            def prepare_target(*arguments, **options):
                prepared = prepare(*arguments, **options)
                resources = prepared[7][0]['resources'].values()
                next(item for item in resources if item['type'] == 'ColorTexture').update(changes)
                return prepared

            with self.subTest(changes=changes), patch.object(build, 'prepare_sources', side_effect=prepare_target):
                description = executors.describe_executor_plan(self.manifest, helper=self.helper, view=(96, 64))
                requirements = description['passes'][0]['requirements']
                self.assertEqual((requirements['IsHdrTargetRequired'], requirements['SampleCount']), (is_hdr, samples))
                self.assertEqual(requirements['CanRunOnCpu'], samples == 1)
                self.assertFalse(requirements['IsDeferredRequired'])
                self.assertFalse(requirements['IsDenoisingRequired'])

    def test_build_separates_portable_plan_and_caches_deterministically(self):
        first = self._run_build()
        self.assertEqual(first['cache_misses'], 2)
        self.assertEqual(first['cache_hits'], 0)
        self.assertEqual(sorted(first['artifact_keys']), ['Color', 'Geometry'])

        # Separate portable plan carries requirements, source mappings and artifact keys with no machine paths.
        generation = Path(first['package'])
        plan = cpu.verify_cpu_package(generation)
        self.assertEqual(plan['kind'], cpu.CPU_PACKAGE_KIND)
        self.assertEqual(plan['target'], 'cpu')
        self.assertEqual(plan['configuration'], 'Default')
        self.assertEqual(plan['host_target'], cpu.host_target_identity(self.host))
        self.assertNotIn(str(self.root), (generation / 'plan.json').read_text(encoding='utf-8'))
        self.assertEqual({item['id'] for item in plan['programs']}, {'Color', 'Geometry'})
        manifest_programs = {item['id']: item for item in json.loads(self.manifest.read_text())['programs']}
        for item in plan['programs']:
            # Each program records its own constants, not those of whichever program compiled last.
            self.assertEqual(item['bindings'], manifest_programs[item['id']].get('bindings', []))
            stage = generation / 'programs' / item['key']
            self.assertEqual((stage / cpu.LAYOUT_FILE_NAME).read_bytes()[44:76].hex(), item['layout_digest'])
            self.assertIn('source_map', item)
            self.assertIn('requirements', item)
            self.assertIn('layout_digest', item)
        raster = next(item for item in plan['passes'] if item['kind'] == 'Raster')['raster']
        self.assertEqual(raster['recipes'], [{
            'id': 'Default', 'color': 'RGBA8Unorm', 'depth': 'Depth32Float', 'samples': 1, 'topology': 'TriangleList',
            'cull': 'None', 'front': 'CounterClockwise', 'depth_compare': 'Less', 'depth_write': True,
            'blend': 'Opaque'}])
        self.assertEqual(raster['attachments']['depth']['load'], 'Clear')
        for pass_item in plan['passes']:
            self.assertIn('artifact_keys', pass_item)
            self.assertIn('requirements', pass_item)
            self.assertEqual(pass_item['requirements']['float64'], False)

        # Warm build hits every stage cache entry without invoking the compiler.
        self.compile_calls.clear()
        second = self._run_build()
        self.assertEqual(self.compile_calls, [])
        self.assertEqual(second['cache_hits'], 2)
        self.assertEqual(second['cache_misses'], 0)
        self.assertEqual(second['artifact_keys'], first['artifact_keys'])
        self.assertEqual(second['generation'], first['generation'])

    def test_cache_identity_tracks_flags_host_settings_sources_and_tools(self):
        base = self._run_build()

        # Different floating-point mode invalidates cache keys.
        fast_host = cpu.host_profile(os_name='darwin', architecture='arm64', isa='aarch64-neon',
                                     pointer_bytes=8, fp_mode='fast')
        fast = self._run_build(host=fast_host)
        self.assertNotEqual(fast['artifact_keys'], base['artifact_keys'])

        # Different optimization level invalidates cache keys.
        opt0_host = cpu.host_profile(os_name='darwin', architecture='arm64', isa='aarch64-neon',
                                     pointer_bytes=8, optimization='0')
        opt0 = self._run_build(host=opt0_host)
        self.assertNotEqual(opt0['artifact_keys'], base['artifact_keys'])

        # Different ISA / ABI / OS invalidates cache keys.
        linux_host = cpu.host_profile(os_name='linux', architecture='x86_64', isa='x86_64-avx2', pointer_bytes=8)
        linux = self._run_build(host=linux_host)
        self.assertNotEqual(linux['artifact_keys'], base['artifact_keys'])

        # Manifest setting change invalidates cache keys.
        manifest_data = json.loads(self.manifest.read_text(encoding='utf-8'))
        manifest_data['settings'] = [{'id': 'GAIN_SCALE', 'label': 'Gain Scale', 'type': 'Float32',
                                      'minimum': 0.0, 'value': 1.5, 'maximum': 4.0}]
        self.manifest.write_text(json.dumps(manifest_data), encoding='utf-8')
        settings_report = self._run_build()
        self.assertNotEqual(settings_report['artifact_keys'], base['artifact_keys'])

        # Authored source change invalidates only the affected stage.
        color_source = self.package_root / 'main_shaders/color.slang'
        color_source.write_text(color_source.read_text(encoding='utf-8') + '\n// edit\n', encoding='utf-8')
        source_report = self._run_build()
        self.assertEqual(source_report['artifact_keys']['Geometry'], settings_report['artifact_keys']['Geometry'])
        self.assertNotEqual(source_report['artifact_keys']['Color'], settings_report['artifact_keys']['Color'])
        self.assertEqual(source_report['cache_hits'], 1)
        self.assertEqual(source_report['cache_misses'], 1)

        # Tool binary change invalidates cache keys.
        self.compiler.write_text('fake slangc 2')
        tool_report = self._run_build()
        self.assertNotEqual(tool_report['artifact_keys']['Geometry'], source_report['artifact_keys']['Geometry'])

    def test_cache_identity_tracks_downstream_compiler(self):
        base = self._run_build()
        previous = base
        seen_keys = set(base['artifact_keys'].values())

        # A changed family, version, vendor revision or target misses every stage, with slangc unchanged.
        for change in (
            {'description': 'Apple clang version 17.0.0 (clang-1700.3.19.1)'},
            {'version': '17.0.1', 'description': 'Apple clang version 17.0.1 (clang-1700.0.13.5)'},
            {'target': 'x86_64-apple-darwin24.5.0'},
            {'family': 'gcc', 'version': '15.1.0', 'description': 'gcc version 15.1.0 (Homebrew GCC 15.1.0)'},
        ):
            with self.subTest(change=change):
                self.downstream_compiler = {**TEST_DOWNSTREAM_COMPILER, **change}
                self.compile_calls.clear()
                report = self._run_build()
                self.assertEqual((report['cache_hits'], report['cache_misses']), (0, 2))
                self.assertEqual(len(self.compile_calls), 2)
                self.assertTrue(seen_keys.isdisjoint(report['artifact_keys'].values()))
                self.assertNotEqual(report['generation'], previous['generation'])
                seen_keys.update(report['artifact_keys'].values())
                previous = report

                # The package and each stage record the compiler that produced the library.
                generation = Path(report['package'])
                self.assertEqual(cpu.verify_cpu_package(generation)['downstream_compiler'], self.downstream_compiler)
                for key in report['artifact_keys'].values():
                    descriptor = json.loads((generation / 'programs' / key / 'stage.json').read_text(encoding='utf-8'))
                    self.assertEqual(descriptor['downstream_compiler'], self.downstream_compiler)

        # The original compiler still reuses its own libraries, wherever its driver is installed.
        self.downstream_compiler = dict(TEST_DOWNSTREAM_COMPILER)
        self.downstream_path = self.root / 'clang++'
        self.downstream_path.write_text('driver')
        restored = self._run_build()
        self.assertEqual((restored['cache_hits'], restored['cache_misses']), (2, 0))
        self.assertEqual(restored['generation'], base['generation'])

    def test_unresolved_downstream_compiler_preserves_last_good(self):
        self._run_build()
        prior_pointer = (self.output / 'current.json').read_bytes()
        self.compile_calls.clear()
        with patch.object(cpu, 'resolve_downstream_compiler',
                          side_effect=ToolingError('RenderGraphCpuCompiler', 'no host C++ compiler')):
            with self.assertRaisesRegex(ToolingError, 'no host C'):
                self._run_build()
        self.assertEqual(self.compile_calls, [])
        self.assertEqual((self.output / 'current.json').read_bytes(), prior_pointer)

    def test_late_downstream_compiler_change_discards_cache(self):
        self.downstream_path = self.root / 'clang++'
        self.downstream_path.write_text('driver 1')

        def replace_driver(program, wrapper_source, host, cancel):
            self.downstream_path.write_text('driver 2')

        self.compile_hook = replace_driver
        with self.assertRaisesRegex(ToolingError, 'toolchain changed'):
            self._run_build()
        self.assertFalse((self.output / 'current.json').exists())
        self.assertEqual(list((self.output / 'cache').iterdir()), [])

    def test_fp64_semantic_reachability_rejects_live_use_and_ignores_dead_code(self):
        color_source = self.package_root / 'main_shaders/color.slang'
        original = color_source.read_text(encoding='utf-8')

        # Comments, strings and unreachable helper functions mentioning double/float64 do NOT require FP64.
        color_source.write_text(
            original + '\n// double ignoredComment = 1.0;\n'
            'double UnusedHelper(double x)\n{\n    return x * 2.0;\n}\n',
            encoding='utf-8',
        )
        no_fp64_host = cpu.host_profile(os_name='darwin', architecture='arm64', pointer_bytes=8, float64=False)
        report = self._run_build(host=no_fp64_host)
        self.assertFalse(report['requirements']['float64'])

        # Reachable FP64 call fails whole-plan admission BEFORE any stage compiles.
        self.compile_calls.clear()
        color_source.write_text(
            'double PhaseFactor(double x)\n{\n    return x + 1.0;\n}\n'
            + original.replace('return ', 'double phase = PhaseFactor(1.0); return float4(float(phase - 1.0), 0.0, 0.0, 0.0) + '),
            encoding='utf-8',
        )
        with self.assertRaises(ToolingError) as caught:
            self._run_build(host=no_fp64_host)
        self.assertEqual(self.compile_calls, [])
        self.assertEqual(caught.exception.code, 'RenderGraphCpuAdmission')
        self.assertIn('float64', caught.exception.message)
        self.assertIn('Color', caught.exception.message)
        self.assertIn('color.slang', caught.exception.message)
        self.assertIn('Repair:', caught.exception.message)
        violation = caught.exception.diagnostics[0]
        self.assertEqual(violation['missing_requirement'], 'float64')
        self.assertEqual(violation['program'], 'Color')
        self.assertTrue(violation['node'])
        self.assertTrue(violation['repair'])

    def test_rejects_barriers_atomics_and_derivatives_before_compile(self):
        color_source = self.package_root / 'main_shaders/color.slang'
        original = color_source.read_text(encoding='utf-8')
        cases = (
            ('group_barriers', 'GroupMemoryBarrierWithGroupSync();'),
            ('group_atomics', 'InterlockedAdd(sharedCounter, 1u);'),
            ('derivatives', 'float dx = ddx(value.Color.x);'),
            ('derivatives', 'float width = fwidth_fine(value.Color.x);'),
            ('derivatives', 'float4 texel = image.Sample(linearClamp, value.Color.xy);'),
            ('derivatives', 'float4 texel = image.SampleBias (linearClamp, value.Color.xy, 1);'),
        )
        for expected_feature, snippet in cases:
            with self.subTest(feature=expected_feature):
                self.compile_calls.clear()
                color_source.write_text(
                    'groupshared uint sharedCounter;\n' + original.replace('return ', snippet + ' return '),
                    encoding='utf-8',
                )
                with self.assertRaises(ToolingError) as caught:
                    self._run_build()
                self.assertEqual(self.compile_calls, [])
                self.assertEqual(caught.exception.diagnostics[0]['missing_requirement'], expected_feature)
                self.assertIn('color.slang', caught.exception.message)
                self.assertIn('Repair:', caught.exception.message)

    def test_explicit_levels_and_authored_sample_methods_are_not_derivatives(self):
        def scan(source):
            snapshot = type('Snapshot', (), {'files': {'color.slang': source.encode('utf-8')}})()
            return cpu._scan_reachable_requirements(['Shade'], ['color.slang'], snapshot, stage='fragment')
        for call in ('image.SampleLevel(s, uv, 0)', 'image.SampleGrad(s, uv, dx, dy)', 'Sample(uv)'):
            with self.subTest(call):
                self.assertFalse(scan(f'float4 Shade(V v)\n{{\n return {call};\n}}\n')['derivatives'])
        self.assertFalse(scan('struct Lobe\n{\nfloat4 Sample(float2 u)\n{\n return u.xyxy;\n}\n};\n'
                              'float4 Shade(V v)\n{\n Lobe lobe;\n return lobe.Sample(v.Uv);\n}\n')['derivatives'])
        self.assertTrue(scan('float4 Shade(V v)\n{\n return image.Sample(s, v.Uv);\n}\n')['derivatives'])

    def test_forward_scene_programs_name_the_missing_interface(self):
        plan = {'configuration': 'Default', 'asset': 'main.lurender.json', 'passes': [
            {'id': 'Main/forward', 'kind': 'Raster', 'technique': 'Forward', 'source': 'library.lurender.json'}]}
        programs = {'Vertex': {'id': 'Vertex', 'stage': 'vertex', 'forward_wrapper': '', 'function': 'rgEntry'}}
        analysis = cpu.analyze_plan(plan, programs, {'Forward': {'vertex': 'Vertex'}}, {}, {'Vertex': ()}, None,
                                    host=self.host)
        self.assertEqual([item['missing_requirement'] for item in analysis['violations']], ['forward_scene_interface'])
        self.assertEqual(analysis['violations'][0]['node'], 'Main/forward')
        self.assertIn('GPU target', analysis['violations'][0]['repair'])

    def test_compute_admits_shared_atomics_and_respects_host_limits(self):
        snapshot = build.Snapshot(self.package_root)
        snapshot.files = {'compute.slang': b'groupshared Atomic<uint> count;\n'
                          b'void Main() { count.add(1); GroupMemoryBarrierWithGroupSync(); }\n'}
        program = {'id': 'Reduce', 'stage': 'compute', 'source': 'compute.slang', 'function': 'Main',
                   'input': 'RayDispatch', 'output': 'Color', 'workgroup': [8, 1, 1]}
        pipeline = {'kind': 'ComputePipeline', 'state': {'group_size': [8, 1, 1]},
                    'invocation': {'type': 'Compute', 'traversal': 'ComputeBvh'},
                    'shaders': [{'stage': 'compute', 'program': 'Reduce'}]}
        plan = {'configuration': 'Default', 'passes': [{'id': 'Pass', 'kind': 'RayTracing', 'pipeline': pipeline}]}

        def analyze(host):
            return cpu.analyze_plan(plan, {'Reduce': program}, {}, {}, {'Reduce': ['compute.slang']},
                                    snapshot, host=host)

        enabled = analyze(self.host)
        self.assertEqual(enabled['violations'], [])
        for feature in ('group_barriers', 'group_atomics'):
            with self.subTest(feature=feature):
                self.assertTrue(enabled['requirements'][feature])
                disabled = analyze(cpu.host_profile(supported_features={feature: False}))
                self.assertEqual([item['missing_requirement'] for item in disabled['violations']], [feature])

    def test_range_uses_the_host_function_pointer_signature(self):
        output = ('void rgEntry(ComputeVaryingInput* varyingInput, void* entryPointParams, void* globalParams)\n'
                  '{\n    ComputeVaryingInput vi = *varyingInput;\n}\n')
        adapted = cpu._adapt_cpu_range(output, 'rgEntry', 'Reduce')
        self.assertIn('void rgEntry(void* groupRange, void* entryPointParams, void* globalParams)', adapted)
        self.assertIn('memcpy(&vi, groupRange, sizeof(vi))', adapted)
        with self.assertRaisesRegex(ToolingError, 'range entry ABI'):
            cpu._adapt_cpu_range(output.replace('ComputeVaryingInput', 'Unknown'), 'rgEntry', 'Reduce')

    def test_workgroup_lowering_fails_closed_on_unsupported_emitter_shapes(self):
        for output, reason in (
            ('struct KernelContext_0\n{\n    uint32_t * tile_0;\n};', 'storage'),
            ('    (&kernelContext_0)->tile_0 = &tile_1;', 'storage'),
            ('void Helper() { ::ludus_cpu_kernel::Sync(); }\n', 'lane signature'),
        ):
            with self.subTest(output=output), self.assertRaisesRegex(ToolingError, reason):
                cpu._lower_cpu_group(output, 'rgEntry', [8, 1, 1], 'Reduce', self.host)

    def test_rejects_hardware_ray_queries_and_resource_limits_without_fallback(self):
        snapshot = build.Snapshot(self.package_root)
        snapshot.files = {'main_shaders/ray.slang': b'float3 Shade() { return float3(0, 0, 0); }\n'}
        programs = {
            'RayProg': {'id': 'RayProg', 'stage': 'ray_generation', 'source': 'main_shaders/ray.slang',
                        'function': 'Shade', 'input': 'RayLaunch', 'output': 'Radiance', 'bindings': []},
        }
        closures = {'RayProg': ['main_shaders/ray.slang']}
        techniques = {
            'RendererTriangles.RayTracing': {
                'id': 'RendererTriangles.RayTracing',
                'configuration': 'RayTracing',
                'scene_interface': {'version': 1, 'surface_queries': 20000, 'visibility_queries': 4, 'local_payload_bytes': 8192},
                'recipes': [{'id': 'Triangles'}],
            }
        }
        plan = {
            'configuration': 'Default',
            'asset': 'main.lurender.json',
            'resources': {
                'HugeColor': {'type': 'ColorTexture', 'width': 32768, 'height': 1024},
                'HugeBuffer': {'type': 'Buffer', 'width': 512 * 1024 * 1024},
            },
            'passes': [
                {
                    'id': 'HwInlinePass',
                    'kind': 'RayTracing',
                    'source': 'main.lurender.json',
                    'technique': 'RendererTriangles.RayTracing',
                    'pipeline': {
                        'kind': 'ComputePipeline',
                        'invocation': {'type': 'Compute', 'traversal': 'NativeQuery'},
                        'state': {'group_size': [16, 16, 1]},
                        'shaders': [{'stage': 'compute', 'program': 'RayProg'}],
                    },
                },
                {
                    'id': 'HwPipelinePass',
                    'kind': 'RayTracing',
                    'source': 'main.lurender.json',
                    'technique': 'RendererTriangles.RayTracing',
                    'pipeline': {
                        'kind': 'RayTracingPipeline',
                        'invocation': {'type': 'RayTracing'},
                        'state': {},
                        'shaders': [{'stage': 'ray_generation', 'program': 'RayProg'}],
                    },
                },
                {
                    'id': 'MetalFxPass',
                    'kind': 'Upscale',
                    'source': 'main.lurender.json',
                    'technique': 'MetalFxSpatialUpscale',
                },
            ],
        }
        analysis = cpu.analyze_plan(plan, programs, techniques, {}, closures, snapshot, host=self.host)
        missing = {item['missing_requirement'] for item in analysis['violations']}
        self.assertIn('hardware_ray_queries', missing)
        self.assertIn('hardware_ray_pipeline', missing)
        self.assertIn('metalfx_spatial', missing)
        self.assertIn('resource_limit.max_texture_extent', missing)
        self.assertIn('resource_limit.max_storage_bytes', missing)
        self.assertIn('resource_limit.max_workgroup_invocations', missing)
        self.assertIn('resource_limit.max_local_payload_bytes', missing)
        self.assertIn('resource_limit.max_surface_queries', missing)
        for item in analysis['violations']:
            self.assertEqual(item['configuration'], 'Default')
            self.assertTrue(item['node'])
            self.assertTrue(item['source'])
            self.assertTrue(item['repair'])

        # Portable ComputeBvh / TriangleLoop passes are admitted cleanly.
        plan['resources'] = {'OkColor': {'type': 'ColorTexture', 'width': 512, 'height': 512}}
        techniques['RendererTriangles.RayTracing']['scene_interface'] = {
            'version': 1, 'surface_queries': 4, 'visibility_queries': 4, 'local_payload_bytes': 64
        }
        plan['passes'] = [{
            'id': 'PortableRay',
            'kind': 'RayTracing',
            'source': 'main.lurender.json',
            'technique': 'RendererTriangles.RayTracing',
            'pipeline': {
                'kind': 'ComputePipeline',
                'invocation': {'type': 'Compute', 'traversal': 'ComputeBvh'},
                'state': {'group_size': [64, 1, 1]},
                'shaders': [{'stage': 'compute', 'program': 'RayProg'}],
            },
        }]
        portable = cpu.analyze_plan(plan, programs, techniques, {}, closures, snapshot, host=self.host)
        self.assertEqual(portable['violations'], [])
        # No CPU host can publish into a graph, so an external input never reads as an empty set by accident.
        plan['passes'][0]['external_inputs'] = [{'port': 'edges', 'slot': 0, 'resource': 'Main/edges'}]
        external = cpu.analyze_plan(plan, programs, techniques, {}, closures, snapshot, host=self.host)['violations']
        self.assertEqual(['external_input'], [item['missing_requirement'] for item in external])
        self.assertIn("port 'edges'", external[0]['repair'])
        del plan['passes'][0]['external_inputs']
        self.assertTrue(portable['requirements']['software_ray_queries'])
        self.assertFalse(portable['requirements']['hardware_ray_queries'])

    def test_checked_host_reflection_rejects_mismatches(self):
        schemas = {
            'Material': {'id': 'Material', 'role': 'Uniform', 'fields': [
                {'id': 'Tint', 'type': 'Float3'}, {'id': 'Gain', 'type': 'Float32'}]},
            'RasterVarying': {'id': 'RasterVarying', 'role': 'Varying', 'fields': [
                {'id': 'PositionClip', 'type': 'Float4', 'semantic': 'SV_Position', 'location': 0},
                {'id': 'Color', 'type': 'Float4', 'semantic': 'COLOR0', 'location': 3, 'interpolation': 'Flat'}]},
        }
        program = {
            'id': 'Color', 'stage': 'fragment', 'input': 'RasterVarying', 'output': 'Color',
            'bindings': [{'id': 'material', 'schema': 'Material', 'slot': 0}],
        }
        layout, digest = cpu.verify_host_reflection(
            _material_reflection(), entry='EvaluateStage', workgroup_size=[1, 1, 1],
            schemas=schemas, program=program, host=self.host)
        self.assertEqual(len(digest), 64)
        self.assertEqual(layout['parameters'][0]['access'], 'constant')
        self.assertEqual([item['kind'] for item in layout['parameters']],
                         ['ConstantBuffer', 'StageInput', 'StageOutput', 'StageCoverage'])
        data = cpu.encode_cpu_layout(layout, digest)
        self.assertEqual(cpu._LAYOUT_HEADER.unpack_from(data)[9:11], (2, 2))
        self.assertEqual(list(cpu._STAGE_FIELD_RECORD.iter_unpack(data[-2 * cpu.CPU_STAGE_FIELD_RECORD_BYTES:])),
                         [(0, 3, 0, 0, 4), (0, 2, 3, 16, 4)])

        # A fragment kernel without its coverage result, and one that writes a storage resource.
        no_coverage = _material_reflection()
        no_coverage['parameters'].pop()
        no_coverage['entryPoints'][0]['bindings'].pop()
        with self.assertRaisesRegex(ToolingError, 'stage buffers do not match'):
            cpu.verify_host_reflection(no_coverage, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)
        writes_storage = _material_reflection()
        writes_storage['parameters'][-1]['name'] = 'counters'
        writes_storage['entryPoints'][0]['bindings'][-1]['name'] = 'counters'
        with self.assertRaisesRegex(ToolingError, 'fragment stage cannot write a storage resource'):
            cpu.verify_host_reflection(writes_storage, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)

        # Wrong field offset.
        bad_offset = _material_reflection()
        bad_offset['parameters'][0]['type']['elementType']['fields'][1]['binding']['offset'] = 8
        with self.assertRaisesRegex(ToolingError, 'overlap|mismatch'):
            cpu.verify_host_reflection(bad_offset, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)

        # Wrong scalar size and wrong scalar type.
        bad_size = _material_reflection()
        bad_size['parameters'][0]['type']['elementType']['fields'][1]['type']['scalarType'] = 'float64'
        with self.assertRaisesRegex(ToolingError, 'size/offset mismatch'):
            cpu.verify_host_reflection(bad_size, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)

        bad_type = _material_reflection()
        bad_type['parameters'][0]['type']['elementType']['fields'][1]['binding']['offset'] = 16
        bad_type['parameters'][0]['type']['elementType']['fields'][1]['binding']['size'] = 8
        bad_type['parameters'][0]['type']['elementType']['fields'][1]['type']['scalarType'] = 'float64'
        with self.assertRaisesRegex(ToolingError, 'float32'):
            cpu.verify_host_reflection(bad_type, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)

        # Wrong entry name / workgroup size / stage.
        bad_entry = _material_reflection()
        bad_entry['entryPoints'][0]['threadGroupSize'] = [8, 1, 1]
        with self.assertRaisesRegex(ToolingError, 'threadGroupSize'):
            cpu.verify_host_reflection(bad_entry, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)

        # Disagreeing entry point bindings.
        bad_bindings = copy.deepcopy(_material_reflection())
        bad_bindings['entryPoints'][0]['bindings'][0]['binding']['offset'] = 99
        with self.assertRaisesRegex(ToolingError, 'disagree'):
            cpu.verify_host_reflection(bad_bindings, entry='EvaluateStage', workgroup_size=[1, 1, 1],
                                       schemas=schemas, program=program, host=self.host)

        # Pointer width mismatch (32-bit host vs 64-bit reflection).
        host32 = cpu.host_profile(os_name='linux', architecture='x86', pointer_bytes=4)
        with self.assertRaisesRegex(ToolingError, 'constant buffer global'):
            cpu.verify_host_reflection(_material_reflection(pointer_bytes=8), entry='EvaluateStage',
                                       workgroup_size=[1, 1, 1], schemas=schemas, program=program, host=host32)

    def test_trust_authentication_stale_incompatible_and_last_good_preservation(self):
        first = self._run_build()
        generation = Path(first['package'])
        policy = {'mode': 'authenticated', 'trusted_keys': {'release-1': TEST_SIGNING_KEY}}
        state = cpu.CpuAdmissionState()

        # Default deny_all and untrusted_project reject even intact packages.
        with self.assertRaisesRegex(ToolingError, 'denied by default'):
            cpu.admit_cpu_package(generation, host=self.host)
        with self.assertRaisesRegex(ToolingError, 'untrusted project'):
            cpu.admit_cpu_package(generation, host=self.host, trust_policy={'mode': 'untrusted_project'})
        with self.assertRaisesRegex(ToolingError, 'missing trust.json'):
            cpu.admit_cpu_package(generation, host=self.host, trust_policy=policy)

        # Authenticate package for project A and admit cleanly.
        cpu.sign_cpu_package(generation, key_id='release-1', signing_key=TEST_SIGNING_KEY, project_id='project-a')
        admitted = state.admit_and_replace(generation, host=self.host, trust_policy=policy, expected_project_id='project-a')
        self.assertEqual(admitted['generation'], first['generation'])
        self.assertTrue(admitted['authentication']['verified'])

        # Project trust replacement rejects old project's package and preserves last-good.
        with self.assertRaisesRegex(ToolingError, 'project trust mismatch'):
            state.admit_and_replace(generation, host=self.host, trust_policy=policy, expected_project_id='project-b')
        self.assertEqual(state.current['generation'], first['generation'])

        # Revoked key is rejected and preserves last-good.
        revoked_policy = {'mode': 'authenticated', 'trusted_keys': {'release-1': TEST_SIGNING_KEY},
                          'revoked_key_ids': ['release-1']}
        with self.assertRaisesRegex(ToolingError, 'unknown or revoked'):
            state.admit_and_replace(generation, host=self.host, trust_policy=revoked_policy, expected_project_id='project-a')
        self.assertEqual(state.current['generation'], first['generation'])

        # Forged signature is rejected and preserves last-good.
        trust_path = generation / cpu.TRUST_FILE_NAME
        envelope = json.loads(trust_path.read_text(encoding='utf-8'))
        tampered_envelope = dict(envelope, signature='0' * 64)
        trust_path.write_text(json.dumps(tampered_envelope), encoding='utf-8')
        with self.assertRaisesRegex(ToolingError, 'invalid trust envelope signature'):
            state.admit_and_replace(generation, host=self.host, trust_policy=policy, expected_project_id='project-a')
        self.assertEqual(state.current['generation'], first['generation'])

        # Restore valid envelope, verify wrong signing key fails.
        trust_path.write_text(json.dumps(envelope), encoding='utf-8')
        wrong_key_policy = {'mode': 'authenticated', 'trusted_keys': {'release-1': ALT_SIGNING_KEY}}
        with self.assertRaisesRegex(ToolingError, 'invalid trust envelope signature'):
            state.admit_and_replace(generation, host=self.host, trust_policy=wrong_key_policy, expected_project_id='project-a')

        # Stale plan digest and stale source digest are rejected.
        with self.assertRaisesRegex(ToolingError, 'plan digest'):
            state.admit_and_replace(generation, host=self.host, trust_policy=policy,
                                    expected_project_id='project-a', expected_plan_digest='0' * 64)
        with self.assertRaisesRegex(ToolingError, 'stale'):
            state.admit_and_replace(generation, host=self.host, trust_policy=policy,
                                    expected_project_id='project-a',
                                    expected_sources={'main_shaders/color.slang': '0' * 64})

        # Incompatible host target is rejected.
        other_host = cpu.host_profile(os_name='linux', architecture='x86_64', pointer_bytes=8)
        with self.assertRaisesRegex(ToolingError, 'host target mismatch'):
            state.admit_and_replace(generation, host=other_host, trust_policy=policy, expected_project_id='project-a')

        # Tampered artifact bytes fail integrity check.
        stage_key = first['artifact_keys']['Color']
        artifact = generation / 'programs' / stage_key / ('stage' + cpu.library_suffix(self.host['os']))
        original_bytes = artifact.read_bytes()
        artifact.write_bytes(original_bytes + b'corrupt')
        with self.assertRaisesRegex(ToolingError, 'digest mismatch'):
            state.admit_and_replace(generation, host=self.host, trust_policy=policy, expected_project_id='project-a')
        self.assertEqual(state.current['generation'], first['generation'])
        artifact.write_bytes(original_bytes)

        # Symlink inside package is rejected.
        link = generation / 'evil-link'
        link.symlink_to(artifact)
        with self.assertRaisesRegex(ToolingError, 'symlink'):
            cpu.verify_cpu_package(generation)
        link.unlink()

    def test_cancellation_and_build_failure_preserve_last_good_pointer(self):
        first = self._run_build()
        prior_pointer = (self.output / 'current.json').read_bytes()

        # Modify source so next build compiles.
        color_source = self.package_root / 'main_shaders/color.slang'
        color_source.write_text(color_source.read_text(encoding='utf-8') + '\n// cancel test\n', encoding='utf-8')

        # Cancel mid-build.
        ticks = {'count': 0}

        def cancel_later():
            ticks['count'] += 1
            return ticks['count'] >= 3

        with self.assertRaises(ToolingError) as caught:
            self._run_build(cancel=cancel_later)
        self.assertEqual(caught.exception.code, 'RenderGraphBuildCancelled')
        self.assertEqual((self.output / 'current.json').read_bytes(), prior_pointer)

        # Compiler failure preserves last-good.
        def fail_compile(program, wrapper_source, host, cancel):
            raise ToolingError('RenderGraphCpuCompiler', 'simulated failure')

        self.compile_hook = fail_compile
        with self.assertRaisesRegex(ToolingError, 'simulated failure'):
            self._run_build()
        self.compile_hook = None
        self.assertEqual((self.output / 'current.json').read_bytes(), prior_pointer)

        # Previous generation stays intact and verifiable.
        verified = cpu.verify_cpu_package(self.output)
        self.assertEqual(verified['configuration'], 'Default')
        self.assertEqual(cpu.resolve_cpu_generation(self.output).name, first['generation'])

    def test_cli_build_and_verify_cpu_package(self):
        first = self._run_build()
        verify_stdout = io.StringIO()
        with contextlib.redirect_stdout(verify_stdout):
            code = main(['--json', 'render-graph', 'verify-cpu-package', first['package']])
        self.assertEqual(code, 0)
        verify_payload = json.loads(verify_stdout.getvalue())
        self.assertEqual(verify_payload['cpu_package']['configuration'], 'Default')

        cli_output = self.root / 'cli-cpu-out'
        build_stdout = io.StringIO()
        with patch.object(cpu, '_compile_cpu_stage', side_effect=self._fake_compile), \
                patch.object(cpu, 'host_profile', return_value=self.host), \
                contextlib.redirect_stdout(build_stdout):
            build_code = main([
                '--json', 'render-graph', 'build-cpu', str(self.manifest), str(cli_output),
                '--helper', str(self.helper), '--compiler', str(self.compiler),
                '--configuration', 'Default',
            ])
        self.assertEqual(build_code, 0)
        build_payload = json.loads(build_stdout.getvalue())
        self.assertEqual(build_payload['cpu_build']['generation'], first['generation'])
        self.assertTrue((cli_output / 'current.json').is_file())

    def test_multi_configuration_selection_ignores_unreachable_hardware_ray_config(self):
        # scene_compute carries Default (NativeQuery hardware ray) alongside Raster (portable).
        scene_root = self.root / 'scene_compute'
        shutil.copytree(SDK_FIXTURES / 'scene_compute', scene_root)
        scene_manifest = scene_root / 'main.lushader.json'
        scene_manifest.write_text(
            (scene_root / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["wgsl"]'),
            encoding='utf-8',
        )
        scene_output = self.root / 'scene-cpu-out'
        # Selecting the portable Raster config builds cleanly without touching Default's hardware ray pass.
        with patch.object(cpu, '_compile_cpu_stage', side_effect=self._fake_compile):
            report = cpu.build_cpu_package(
                scene_manifest, scene_output, helper=self.helper, compiler=self.compiler,
                configuration='Raster', host=self.host)
        self.assertEqual(report['configuration'], 'Raster')
        self.assertEqual(sorted(report['artifact_keys']), ['Color', 'Geometry'])

        # Selecting Default rejects hardware_ray_queries before any stage compiles.
        self.compile_calls.clear()
        luslc = _find_luslc()
        if luslc is None:
            stand_in = ray_fixtures.stand_in_luslc(self.root)
            luslc = Path(stand_in['LUDUS_LUSLC']) if stand_in is not None else None
        with patch.object(cpu, '_compile_cpu_stage', side_effect=self._fake_compile):
            with self.assertRaises(ToolingError) as caught:
                cpu.build_cpu_package(
                    scene_manifest, scene_output, helper=self.helper, compiler=self.compiler,
                    luslc=luslc, configuration='Default', host=self.host)
        self.assertEqual(self.compile_calls, [])
        self.assertEqual(caught.exception.code, 'RenderGraphCpuAdmission')
        self.assertTrue(any(item['missing_requirement'] == 'hardware_ray_queries'
                            for item in caught.exception.diagnostics))

    def test_module_never_loads_native_code_or_enumerates_gpu_devices(self):
        source = (ROOT / 'scripts/python/ludus_tools/render_graph_cpu.py').read_text(encoding='utf-8')
        for forbidden in ('import ctypes', 'CDLL(', 'dlopen(', 'MTLCreateSystemDefaultDevice', 'vkEnumeratePhysicalDevices'):
            self.assertNotIn(forbidden, source)

    def test_late_tool_change_discards_cache_and_preserves_last_good(self):
        first = self._run_build()
        prior_pointer = (self.output / 'current.json').read_bytes()
        prior_cache_keys = {entry.name for entry in (self.output / 'cache').iterdir()}
        color_source = self.package_root / 'main_shaders/color.slang'
        color_source.write_text(color_source.read_text(encoding='utf-8') + '\n// stale tool\n', encoding='utf-8')

        def mutate_tool(program, wrapper_source, host, cancel):
            self.compiler.write_text('fake slangc mutated mid-build')

        self.compile_hook = mutate_tool
        with self.assertRaisesRegex(ToolingError, 'toolchain changed'):
            self._run_build()
        self.compile_hook = None
        self.assertEqual((self.output / 'current.json').read_bytes(), prior_pointer)
        self.assertEqual({entry.name for entry in (self.output / 'cache').iterdir()}, prior_cache_keys)

    def test_extra_file_and_admit_time_fp64_incompatibility(self):
        color_source = self.package_root / 'main_shaders/color.slang'
        original = color_source.read_text(encoding='utf-8')
        color_source.write_text(
            'double ComputePhase(double x)\n{\n    return x + 1.0;\n}\n'
            + original.replace('return ', 'double phase = ComputePhase(1.0); return float4(float(phase - 1.0), 0.0, 0.0, 0.0) + '),
            encoding='utf-8',
        )
        first = self._run_build()
        generation = Path(first['package'])
        policy = {'mode': 'authenticated', 'trusted_keys': {'release-1': TEST_SIGNING_KEY}}
        cpu.sign_cpu_package(generation, key_id='release-1', signing_key=TEST_SIGNING_KEY)

        # Admitting an FP64 package on a CPU without FP64 rejects without fallback.
        no_fp64_host = cpu.host_profile(os_name='darwin', architecture='arm64', isa='aarch64-neon',
                                        pointer_bytes=8, float64=False)
        with self.assertRaises(ToolingError) as caught:
            cpu.admit_cpu_package(generation, host=no_fp64_host, trust_policy=policy)
        self.assertEqual(caught.exception.diagnostics[0]['missing_requirement'], 'float64')

        # Extra unindexed file fails package integrity verification.
        extra = generation / 'unexpected.bin'
        extra.write_bytes(b'injected')
        with self.assertRaisesRegex(ToolingError, 'inventory mismatch'):
            cpu.verify_cpu_package(generation)
        extra.unlink()

        # Unknown key ID and stale settings/tools are rejected.
        with self.assertRaisesRegex(ToolingError, 'unknown or revoked'):
            cpu.admit_cpu_package(generation, host=self.host,
                                  trust_policy={'mode': 'authenticated', 'trusted_keys': {'other': TEST_SIGNING_KEY}})
        with self.assertRaisesRegex(ToolingError, 'settings digest'):
            cpu.admit_cpu_package(generation, host=self.host, trust_policy=policy,
                                  expected_settings_digest='0' * 64)
        with self.assertRaisesRegex(ToolingError, 'changed since CPU package'):
            cpu.admit_cpu_package(generation, host=self.host, trust_policy=policy,
                                  expected_tools={'tool/slangc': '0' * 64})


class DownstreamCompilerResolutionTests(unittest.TestCase):
    """Resolve the compiler from what slangc ran, using simulated process output."""

    GCC_OUTPUT = ('COLLECT_GCC=/opt/private/bin/g++\nTarget: x86_64-linux-gnu\n'
                  'Configured with: ../src/configure --prefix=/opt/private\nThread model: posix\n'
                  'gcc version 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.2) \n')
    CLANG_OUTPUT = ('Ubuntu clang version 18.1.3 (1ubuntu1)\nTarget: x86_64-pc-linux-gnu\n'
                    'Thread model: posix\nInstalledDir: /opt/private/bin\n')

    def _resolve(self, record, drivers, *, returncode=0, stderr=''):
        def run(command, **_):
            if command[-1] == '-v':
                return subprocess.CompletedProcess(command, 0, '', drivers[Path(command[0]).name])
            if record is not None:
                Path(command[command.index('-o') + 1]).write_bytes(b'\x7fELF\0' + record + b'\0')
            return subprocess.CompletedProcess(command, returncode, '', stderr)

        with patch.object(cpu.subprocess, 'run', side_effect=run), \
                patch.object(cpu.shutil, 'which', side_effect=lambda name: f'/opt/{name}' if name in drivers else None):
            return cpu.resolve_downstream_compiler(Path('slangc'), cpu.host_profile(os_name='linux'))

    def test_follows_the_compiler_slangc_ran_and_omits_paths(self):
        drivers = {'g++': self.GCC_OUTPUT, 'clang++': self.CLANG_OUTPUT}
        identity, path = self._resolve(b'ludus-downstream-compiler:gcc 13.3.0;', drivers)
        self.assertEqual(identity, {
            'family': 'gcc',
            'version': '13.3.0',
            'description': 'gcc version 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.2)',
            'target': 'x86_64-linux-gnu',
        })
        self.assertEqual(path, Path('/opt/g++'))
        identity, path = self._resolve(b'ludus-downstream-compiler:clang 18.1.3;', drivers)
        self.assertEqual((identity['family'], identity['target']), ('clang', 'x86_64-pc-linux-gnu'))
        self.assertEqual(path, Path('/opt/clang++'))
        self.assertNotIn('/opt', json.dumps(identity))

    def test_msvc_is_identified_by_the_probe_alone(self):
        identity, path = self._resolve(b'ludus-downstream-compiler:msvc 194435207.1 x64;', {})
        self.assertEqual((identity['family'], identity['version'], identity['target']), ('msvc', '194435207.1', 'x64'))
        self.assertIsNone(path)

    def test_unresolved_compilers_fail_with_a_repair(self):
        gcc_record = b'ludus-downstream-compiler:gcc 13.3.0;'
        for name, arguments, message in (
            ('slangc found no compiler', {'record': None, 'drivers': {}, 'returncode': 255,
                                          'stderr': "error 52002: could not find a suitable pass-through compiler"},
             'error 52002'),
            ('slangc crashed', {'record': None, 'drivers': {}, 'returncode': -11}, 'exited with -11'),
            ('probe has no record', {'record': b'', 'drivers': {'g++': self.GCC_OUTPUT}}, 'does not identify'),
            ('driver missing', {'record': gcc_record, 'drivers': {}}, 'gcc 13.3.0, but no'),
            ('driver differs', {'record': gcc_record, 'drivers': {'g++': self.GCC_OUTPUT.replace('13.3.0', '14.2.0')}},
             'gcc 13.3.0, but no'),
            ('driver unreadable', {'record': gcc_record, 'drivers': {'g++': 'unexpected'}}, 'gcc 13.3.0, but no'),
        ):
            with self.subTest(name), self.assertRaisesRegex(ToolingError, message) as caught:
                self._resolve(**arguments)
            self.assertEqual(caught.exception.code, 'RenderGraphCpuCompiler')
            self.assertIn('install the C++ compiler', str(caught.exception))


class CpuArtifactRealToolchainTests(unittest.TestCase):
    def setUp(self):
        self.slangc = _find_pinned_slangc()
        if self.slangc is None:
            self.skipTest('pinned slangc 2026.1.2 not available locally')
        self.luslc = _find_luslc()
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.helper = self.root / 'sdk'
        _copy_helpers(self.helper)
        self.host = cpu.host_profile()

    def tearDown(self):
        self.temp.cleanup()

    def test_lowered_lusl_group_fixtures_compile_with_the_cpu_adapter(self):
        if self.luslc is None:
            self.skipTest('luslc not available locally')
        fixtures = ROOT / 'modules/graphics/renderer/tests/lusl_shared_memory'
        for name in ('barriers', 'atomics'):
            with self.subTest(name=name):
                lowered = self.root / (name + '.slang')
                subprocess.run([sys.executable, ROOT / 'cmake/shaders/lower_lusl.py', '--luslc', self.luslc,
                                '--root', fixtures, '--source', name + '.lusl', '--name', name,
                                '--include-directory', MATH_SHADERS, '--output', lowered,
                                '--slots', lowered.with_suffix('.h'), '--depfile', lowered.with_suffix('.d')],
                               check=True, timeout=120)
                # These standalone Renderer fixtures use Main for the graph's rgEntry.
                source = cpu.cpu_atomic_source() + '#define Main rgEntry\n' + lowered.read_text(encoding='utf-8')
                program = {'id': name, 'stage': 'compute', 'source': name + '.lusl'}
                _, _, reflection = cpu._compile_cpu_stage(
                    program, source, 'rgEntry', [64, 1, 1], (), None, self.root / name,
                    self.slangc, self.host, None, self.helper / cpu.KERNEL_PRELUDE_NAME)
                cpu.verify_host_reflection(json.loads(reflection.read_text(encoding='utf-8')), entry='rgEntry',
                                           workgroup_size=[64, 1, 1], schemas={}, program=program, host=self.host)

    def test_out_of_line_barrier_cannot_produce_an_executable(self):
        source = cpu.cpu_atomic_source() + '''
RWStructuredBuffer<uint> words;
[noinline] void Exchange(uint index)
{
    words[index] = index;
    GroupMemoryBarrierWithGroupSync();
    words[index] = words[index ^ 1];
}
[numthreads(8, 1, 1)]
void rgEntry(uint lane : SV_GroupIndex) { Exchange(lane); }
'''
        program = {'id': 'Exchange', 'stage': 'compute', 'source': 'exchange.slang'}
        with self.assertRaisesRegex(ToolingError, 'out-of-line helper') as caught:
            cpu._compile_cpu_stage(program, source, 'rgEntry', [8, 1, 1], (), None, self.root / 'stage',
                                   self.slangc, self.host, None, self.helper / cpu.KERNEL_PRELUDE_NAME)
        self.assertEqual(caught.exception.code, 'RenderGraphCpuAdmission')
        self.assertFalse(list((self.root / 'stage/artifact').glob('stage.*')))

    def test_hidden_implicit_level_is_rejected_from_the_emitted_code(self):
        source = cpu.cpu_atomic_source() + '''
#define FETCH(image, state, uv) image.Sample(state, uv)
Texture2D<float4> image;
SamplerState state;
RWStructuredBuffer<float4> outputValues;
[numthreads(1, 1, 1)]
void EvaluateStage(uint3 index : SV_DispatchThreadID) { outputValues[index.x] = FETCH(image, state, float2(0.5)); }
'''
        program = {'id': 'Hidden', 'stage': 'fragment', 'source': 'hidden.slang'}
        with self.assertRaisesRegex(ToolingError, 'Sample selects its level from derivatives') as caught:
            cpu._compile_cpu_stage(program, source, 'EvaluateStage', [1, 1, 1], (), None, self.root / 'stage',
                                   self.slangc, self.host, None, self.helper / cpu.KERNEL_PRELUDE_NAME)
        self.assertEqual(caught.exception.code, 'RenderGraphCpuDerivatives')
        self.assertFalse(list((self.root / 'stage/artifact').glob('stage.*')))

    def test_real_bound_slang_and_lusl_build_without_gpu_compilation(self):
        packages = ['bound']
        if self.luslc is not None:
            packages.append('bound_lusl')
        for package in packages:
            with self.subTest(package=package):
                package_root = self.root / package
                shutil.copytree(SDK_FIXTURES / package, package_root)
                manifest = package_root / 'main.lushader.json'
                manifest.write_text(
                    (package_root / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["wgsl"]'),
                    encoding='utf-8',
                )
                output = self.root / (package + '-out')
                report = cpu.build_cpu_package(
                    manifest, output, helper=self.helper, compiler=self.slangc,
                    luslc=self.luslc, host=self.host)
                self.assertEqual(report['cache_misses'], 2)
                self.assertEqual(sorted(report['artifact_keys']), ['Color', 'Geometry'])

                generation = Path(report['package'])
                plan = cpu.verify_cpu_package(generation)
                self.assertEqual(plan['target'], 'cpu')
                for item in plan['programs']:
                    stage_json = generation / 'programs' / item['key'] / 'stage.json'
                    descriptor = json.loads(stage_json.read_text(encoding='utf-8'))
                    library = generation / 'programs' / item['key'] / descriptor['artifact']
                    self.assertTrue(library.is_file())
                    self.assertGreater(library.stat().st_size, 0)

                # Sign and admit with real reflection verification.
                policy = {'mode': 'authenticated', 'trusted_keys': {'ci': TEST_SIGNING_KEY}}
                cpu.sign_cpu_package(generation, key_id='ci', signing_key=TEST_SIGNING_KEY, project_id=package)
                admitted = cpu.admit_cpu_package(
                    generation, host=self.host, trust_policy=policy, expected_project_id=package)
                self.assertEqual(len(admitted['programs']), 2)

                # Warm rebuild hits cache deterministically.
                warm = cpu.build_cpu_package(
                    manifest, output, helper=self.helper, compiler=self.slangc,
                    luslc=self.luslc, host=self.host)
                self.assertEqual(warm['cache_hits'], 2)
                self.assertEqual(warm['cache_misses'], 0)
                self.assertEqual(warm['artifact_keys'], report['artifact_keys'])

    def _build_scene_fixture(self, name, configuration):
        # The engine's scene recipes are LUSL.
        if self.luslc is None:
            self.skipTest('luslc not available locally')
        source = self.root / name
        shutil.copytree(SDK_FIXTURES / name, source)
        manifest = source / 'main.lushader.json'
        manifest.write_text((source / 'main.lushader.json.in').read_text(encoding='utf-8')
                            .replace('@RG2_TEST_PROFILES@', '["wgsl"]'), encoding='utf-8')
        report = cpu.build_cpu_package(manifest, self.root / f'{name}-{configuration}', helper=self.helper,
                                       compiler=self.slangc, luslc=self.luslc, configuration=configuration)
        generation = Path(report['package'])
        return generation, json.loads((generation / 'plan.json').read_text(encoding='utf-8'))

    def test_executor_requires_the_deferred_profile_of_the_default_graph(self):
        if self.luslc is None:
            self.skipTest('luslc is not available locally')
        source = ROOT / 'modules/graphics/renderer/render_graphs/default'
        package = self.root / 'default'
        shutil.copytree(source, package)
        manifest = package / 'main.lushader.json'
        manifest.write_text((package / 'main.lushader.json.in').read_text(encoding='utf-8').replace(
            '@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', '["metal"]'), encoding='utf-8')
        description = executors.describe_executor_plan(manifest, helper=self.helper, compiler=self.slangc,
                                                       luslc=self.luslc, view=(64, 48))
        rows = {row['node']: row for row in description['passes']}
        # Tone mapping and the filter run inside the draw, so they need the same device.
        for node in ('Main/raster/draw', 'Main/tonemap', 'Main/antialias'):
            self.assertTrue(rows[node]['requirements']['IsDeferredRequired'])
        self.assertFalse(rows['Main/output']['requirements']['IsDeferredRequired'])
        self.assertIn('.IsDeferredRequired = true', executors.executor_header(description))

    def test_executor_inventory_keeps_native_queries_local_to_the_visibility_consumer(self):
        if self.luslc is None:
            self.skipTest('luslc not available locally')
        root = self.root / 'visibility'
        shutil.copytree(SDK_FIXTURES / 'visibility', root)
        manifest = root / 'main.lushader.json'
        manifest.write_text((root / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["metal"]'))
        description = executors.describe_executor_plan(manifest, helper=self.helper, compiler=self.slangc,
                                                        luslc=self.luslc, view=(1, 1))
        raster, trace, tone, export = description['passes']
        self.assertTrue(raster['requirements']['CanRunOnCpu'])
        self.assertFalse(raster['requirements']['IsInlineQueryRequired'])
        self.assertEqual(trace['operation'], 'Compute')
        self.assertEqual(trace['requirements']['StorageBytes'], 96 * 64 * 16)
        self.assertTrue(trace['requirements']['IsInlineQueryRequired'])
        self.assertFalse(trace['requirements']['CanRunOnCpu'])
        self.assertEqual(tone['fused_with'], trace['node'])
        self.assertEqual(tone['requirements'], trace['requirements'])
        header = executors.executor_header(description, groups={tone['node']: 'lighting'})
        self.assertEqual(header.count('{"lighting", 8}'), 2)
        self.assertIn('GraphStorage::Depth32Float', header)
        self.assertIn('GraphTopology TOPOLOGY', header)
        with self.assertRaisesRegex(ToolingError, 'fused passes'):
            executors.executor_header(description, groups={tone['node']: 'tone', trace['node']: 'lighting'})
        with self.assertRaisesRegex(ToolingError, 'live pass'):
            executors.executor_header(description, groups={'stale': 'lighting'})
        self.assertEqual(export['operation'], 'BuiltIn')
        self.assertIn(raster['node'], description['plan']['passes'][1]['dependencies'])

        options = dict(helper=self.helper, compiler=self.slangc, luslc=self.luslc)
        with self.assertRaisesRegex(ToolingError, 'hardware_ray_queries'):
            cpu.build_cpu_package(manifest, self.root / 'host', **options)
        subset = cpu.build_cpu_package(manifest, self.root / 'host', stage_nodes=[raster['node']], **options)
        with self.assertRaisesRegex(ToolingError, 'denied by default'):
            executors.describe_executor_plan(manifest, view=(96, 64), cpu_package=subset['package'], **options)
        cpu.sign_cpu_package(subset['package'], key_id='release', signing_key=TEST_SIGNING_KEY)
        partial = executors.describe_executor_plan(
            manifest, view=(96, 64), cpu_package=subset['package'], **options,
            trust_policy={'mode': 'authenticated', 'trusted_keys': {'release': TEST_SIGNING_KEY}})
        self.assertTrue(partial['passes'][0]['cpu_artifact'])
        self.assertFalse(partial['passes'][1]['cpu_artifact'])

    def test_scene_compute_passes_name_their_kernel_launch_and_traversal(self):
        for configuration, traversal in (('Bvh', 'ComputeBvh'), ('Loop', 'TriangleLoop')):
            with self.subTest(configuration=configuration):
                shutil.rmtree(self.root / 'scene_query_v2', ignore_errors=True)
                generation, plan = self._build_scene_fixture('scene_query_v2', configuration)
                rays = {operation['node'].rsplit('/', 1)[-1]: operation['ray'] for operation in plan['passes']
                        if 'ray' in operation}
                self.assertEqual({'cases', 'resolve'}, set(rays))
                self.assertEqual({'work_items': 50}, rays['cases']['launch'])
                self.assertEqual({'dimensions': [96, 64, 1]}, rays['resolve']['launch'])
                self.assertNotEqual(rays['cases']['program'], rays['resolve']['program'])
                workgroups = {program['id']: program['workgroup_size'] for program in plan['programs']}
                for ray in rays.values():
                    self.assertEqual(traversal, ray['traversal'])
                    self.assertEqual(cpu.CPU_TARGET, ray['device'])
                    # A pass records the shape its shared kernel was compiled with, not its own unset state.
                    self.assertEqual(workgroups[ray['kernel']], ray['group_size'])
                    self.assertEqual(4, ray['query_budgets']['surface_queries'])
                    self.assertEqual(2, ray['query_budgets']['visibility_queries'])
                # The resolve pass reads the version that the case pass wrote.
                (written,), (read,) = rays['cases']['buffers'], rays['resolve']['buffers']
                self.assertEqual(written['resource'], read['resource'])
                self.assertEqual(written['output_version'], read['input_version'])

    def test_binary64_scene_graph_is_rejected_by_a_host_without_it(self):
        if self.luslc is None:
            self.skipTest('luslc not available locally')
        source = self.root / 'optical_path'
        shutil.copytree(SDK_FIXTURES / 'optical_path', source)
        manifest = source / 'main.lushader.json'
        # The WGSL profile has no binary64 either. The CPU build must not depend on it.
        manifest.write_text((source / 'main.lushader.json.in').read_text(encoding='utf-8')
                            .replace('@RG2_TEST_PROFILES@', '["wgsl"]'), encoding='utf-8')
        with patch.object(cpu, '_compile_cpu_stage') as compile_stage, self.assertRaises(ToolingError) as caught:
            cpu.build_cpu_package(manifest, self.root / 'optical_path-out', helper=self.helper, compiler=self.slangc,
                                  luslc=self.luslc, host=cpu.host_profile(float64=False))
        compile_stage.assert_not_called()
        self.assertEqual('RenderGraphCpuAdmission', caught.exception.code)
        for diagnostic in caught.exception.diagnostics:
            self.assertEqual('float64', diagnostic['missing_requirement'])
            self.assertEqual('main_shaders/optical_path.lusl', diagnostic['source'])
            self.assertIn('binary64', diagnostic['repair'])
        self.assertEqual(['OpticalPath/measure', 'OpticalPath/display'],
                         [diagnostic['node'] for diagnostic in caught.exception.diagnostics])

    def test_scene_record_accessors_come_from_reflection(self):
        # The editor's placeholder accessors load zeros and store nothing, so a kernel that kept them would build and
        # silently lose every record.
        generation, plan = self._build_scene_fixture('scene_query_v2', 'Bvh')
        wrappers = [path.read_text(encoding='utf-8') for path in generation.glob('programs/*/wrapper.slang')]
        self.assertTrue(wrappers)
        for wrapper in wrappers:
            self.assertNotIn('placeholders in this editor context', wrapper)
            self.assertIn('SceneQueryCaseRecord record; record.Diagnostics', wrapper)

    @unittest.skipIf(os.name == 'nt', 'uses POSIX shell drivers')
    def test_real_downstream_compiler_change_misses_cache(self):
        identity, driver = cpu.resolve_downstream_compiler(self.slangc, self.host)
        self.assertNotIn(str(driver.parent), json.dumps(identity))
        package_root = self.root / 'bound'
        shutil.copytree(SDK_FIXTURES / 'bound', package_root)
        manifest = package_root / 'main.lushader.json'
        manifest.write_text(
            (package_root / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["wgsl"]'),
            encoding='utf-8',
        )
        output = self.root / 'downstream-out'

        def run_build(path):
            with patch.dict(os.environ, {'PATH': path}):
                return cpu.build_cpu_package(manifest, output, helper=self.helper, compiler=self.slangc, host=self.host)

        def stage_driver(name, version_filter):
            directory = self.root / name
            directory.mkdir()
            shim = directory / driver.name
            shim.write_text(f'#!/bin/sh\nif [ "$*" = -v ]; then "{driver}" -v 2>&1 | {version_filter} >&2; exit 0; fi\n'
                            f'exec "{driver}" "$@"\n', encoding='utf-8')
            shim.chmod(0o755)
            return f'{directory}{os.pathsep}{os.environ["PATH"]}'

        base = run_build(os.environ['PATH'])
        self.assertEqual(base['cache_misses'], 2)

        # The same compiler at another path reuses the libraries.
        moved = run_build(stage_driver('moved', 'cat'))
        self.assertEqual((moved['cache_hits'], moved['generation']), (2, base['generation']))

        # A vendor revision that keeps the numeric version rebuilds them.
        revised = run_build(stage_driver('revised', "sed 's/ version [0-9.]*/& revised/'"))
        self.assertEqual((revised['cache_hits'], revised['cache_misses']), (0, 2))
        self.assertTrue(set(revised['artifact_keys'].values()).isdisjoint(base['artifact_keys'].values()))

        # Without any host compiler the build fails and keeps the last package.
        prior_pointer = (output / 'current.json').read_bytes()
        empty = self.root / 'empty'
        empty.mkdir()
        with self.assertRaisesRegex(ToolingError, 'host C.. compiler') as caught:
            run_build(str(empty))
        self.assertEqual(caught.exception.code, 'RenderGraphCpuCompiler')
        self.assertEqual((output / 'current.json').read_bytes(), prior_pointer)

    def test_real_float64_builds_for_cpu_even_when_manifest_profile_is_wgsl(self):
        package_root = self.root / 'bound_fp64'
        shutil.copytree(SDK_FIXTURES / 'bound', package_root)
        manifest = package_root / 'main.lushader.json'
        manifest.write_text(
            (package_root / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["wgsl"]'),
            encoding='utf-8',
        )
        color_source = package_root / 'main_shaders/color.slang'
        color_source.write_text(
            'double PhaseResidual(double value)\n{\n    double a = value + 1.0;\n    return a - 1.0;\n}\n\n'
            + color_source.read_text(encoding='utf-8').replace(
                'return float4(',
                'double residual = PhaseResidual(double(0.0009765625));\n    return float4(float(residual) + ',
            ),
            encoding='utf-8',
        )
        # Note: preserve exact valid return expression.
        color_source.write_text(
            'double PhaseResidual(double value)\n{\n    double a = value + 1.0;\n    return a - 1.0;\n}\n\n'
            'float4 PSMain(RasterVarying value)\n{\n'
            '    double residual = PhaseResidual(1.0 / 1048576.0);\n'
            '    return float4(material.Tint * material.Gain + float3(float(residual), 0.0, 0.0), value.Color.a);\n}\n',
            encoding='utf-8',
        )
        output = self.root / 'fp64-out'
        # Rejected on a CPU without FP64.
        no_fp64 = cpu.host_profile(float64=False)
        with self.assertRaises(ToolingError) as caught:
            cpu.build_cpu_package(manifest, output, helper=self.helper, compiler=self.slangc, host=no_fp64)
        self.assertEqual(caught.exception.diagnostics[0]['missing_requirement'], 'float64')

        # Built and admitted cleanly on a CPU with FP64 despite WGSL-only manifest profile.
        report = cpu.build_cpu_package(manifest, output, helper=self.helper, compiler=self.slangc, host=self.host)
        self.assertTrue(report['requirements']['float64'])
        generation = Path(report['package'])
        policy = {'mode': 'authenticated', 'trusted_keys': {'ci': TEST_SIGNING_KEY}}
        cpu.sign_cpu_package(generation, key_id='ci', signing_key=TEST_SIGNING_KEY)
        admitted = cpu.admit_cpu_package(generation, host=self.host, trust_policy=policy)
        self.assertTrue(admitted['requirements']['float64'])


class DownstreamCommandTests(unittest.TestCase):
    def test_prelude_comes_before_the_generated_code_without_compiler_options(self):
        prelude = Path(tempfile.gettempdir()) / 'a directory' / cpu.KERNEL_PRELUDE_NAME
        include = f'#include "{prelude.resolve().as_posix()}"\n'
        self.assertEqual(cpu._include_prelude('int kernel;\n', prelude, phased=False), include + 'int kernel;\n')
        self.assertEqual(cpu._include_prelude('int kernel;\n', prelude, phased=True),
                         '#define LUDUS_CPU_PHASED\n' + include + 'int kernel;\n')

    def test_windows_enables_coroutines_through_the_compiler_environment(self):
        # slangc fixes /std:c++17 and gives cl.exe no other option before /link.
        with patch.dict(cpu.os.environ, {'CL': '/W3'}):
            self.assertEqual(cpu._downstream_environment({'os': 'windows'}, phased=True)['CL'], '/await:strict /W3')
        self.assertIsNone(cpu._downstream_environment({'os': 'windows'}, phased=False))
        self.assertIsNone(cpu._downstream_environment({'os': 'linux'}, phased=True))


if __name__ == '__main__':
    unittest.main(verbosity=2)
