"""Regressions for per-target portable raster reflection and browser packing."""
import copy
import importlib.util
import json
from pathlib import Path
import os
import sys
import struct
import subprocess
import unittest
from unittest.mock import patch
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'cmake/shaders'))
import native_worker
from native_worker import capture_include_closure, MAX_SOURCE_BYTES, MAX_SOURCE_FILES
from compile_raster import verify_wgsl_compute_storage, spirv_array_indexing, verify_native_metal_arrays, raster_interface, wgsl_contract, glsl_interface, share_glsl_fetch_samplers, glsl_varyings, verify_varyings, uniform_shape, wgsl_uniform_type, external_text_source, emit_text_artifact, MAX_INLINE_TEXT_BYTES

class NativeWorkerSnapshotTests(unittest.TestCase):
    """The worker receives the source's include closure, not every file under its roots."""

    def write(self, root, name, text):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding='utf-8')

    def test_only_the_include_closure_is_captured(self):
        import tempfile
        with tempfile.TemporaryDirectory() as temporary:
            shaders, shared = Path(temporary, 'shaders'), Path(temporary, 'shared')
            self.write(shaders, 'root.slang', '#include "local.slang"\n#include "detail/near.h"\n')
            self.write(shaders, 'local.slang', '#include "shared.slang"\n#if 0\n#include "guarded.h"\n#endif\n')
            self.write(shaders, 'detail/near.h', '#include "sibling.h"\n')
            self.write(shaders, 'detail/sibling.h', '#include "slots.inc"\n')
            self.write(shaders, 'detail/slots.inc', '// a C++-shared fragment, as deferred_binding_slots.inc\n')
            self.write(shared, 'shared.slang', '// from the second root\n')
            self.write(shared, 'guarded.h', '// inactive branches are still captured\n')
            for index in range(MAX_SOURCE_FILES):
                self.write(shared, f'unrelated_{index}.slang', '// never included\n')
            files, origins = capture_include_closure('root.slang', [shaders, shared])
            self.assertEqual(set(files), {'root.slang', 'local.slang', 'shared.slang', 'guarded.h',
                                          'detail/near.h', 'detail/sibling.h', 'detail/slots.inc'})
            self.assertEqual(origins['shared.slang'], shared / 'shared.slang')

    def test_lowered_includes_are_relocated_only_inside_explicit_roots(self):
        import tempfile
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            generated = root / 'build' / 'shader'
            shared = root / 'sdk' / 'shaders'
            outside = root / 'other'
            binding = shared / 'detail' / 'binding.slang'
            relocated = os.path.relpath(binding, generated).replace(os.sep, '/')
            excluded = os.path.relpath(outside / 'outside.slang', generated).replace(os.sep, '/')
            self.write(shared, 'detail/binding.slang', '#include "slots.h"\n')
            self.write(shared, 'detail/slots.h', '// from the same directory\n')
            self.write(outside, 'outside.slang', '// not a supplied input\n')
            for include in (relocated, binding.as_posix()):
                with self.subTest(include=include):
                    self.write(generated, 'root.slang', f'#include "{include}"\n#include "{excluded}"\n')
                    files, origins = capture_include_closure('root.slang', [generated, shared])
                    self.assertEqual(set(files), {'root.slang', 'detail/binding.slang', 'detail/slots.h'})
                    self.assertEqual(files['root.slang'], f'#include "detail/binding.slang"\n#include "{excluded}"\n')
                    self.assertEqual(origins['detail/binding.slang'], binding)

    def test_ambiguity_and_bounds_apply_to_the_closure(self):
        import tempfile
        with tempfile.TemporaryDirectory() as temporary:
            first, second = Path(temporary, 'first'), Path(temporary, 'second')
            self.write(first, 'root.slang', '#include "common.h"\n')
            self.write(first, 'common.h', '// first\n')
            self.write(second, 'common.h', '// second\n')
            self.write(first, 'other.h', '// first\n')
            self.write(second, 'other.h', '// differs but is never included\n')
            with self.assertRaisesRegex(RuntimeError, 'Ambiguous native shader include: common.h'):
                capture_include_closure('root.slang', [first, second])
            self.write(second, 'common.h', '// first\n')
            files, _ = capture_include_closure('root.slang', [first, second])
            self.assertEqual(set(files), {'root.slang', 'common.h'})
            chain = Path(temporary, 'chain')
            for index in range(MAX_SOURCE_FILES):
                self.write(chain, f'part_{index}.slang', f'#include "part_{index + 1}.slang"\n')
            with self.assertRaisesRegex(RuntimeError, 'exceeds the worker request bounds'):
                capture_include_closure('part_0.slang', [chain])
            with self.assertRaisesRegex(RuntimeError, 'missing or uses a reserved filename'):
                capture_include_closure('absent.slang', [chain])


class ReplyStream:
    """One framed worker reply over the socket calls exchange uses."""

    def __init__(self, reply):
        payload = json.dumps(reply).encode('utf-8')
        self.data = struct.pack('<I', len(payload)) + payload

    def sendall(self, data):
        pass

    def recv(self, count):
        data, self.data = self.data[:count], self.data[count:]
        return data

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        return False


class NativeWorkerRequestTests(unittest.TestCase):
    """A stage snapshot over the worker limits fails with its counts, never as a protocol mismatch."""

    def test_snapshot_bounds_are_checked_before_sending(self):
        native_worker.require_request_bounds({f'part_{index}.slang': '' for index in range(MAX_SOURCE_FILES)})
        with self.assertRaisesRegex(RuntimeError, f'has {MAX_SOURCE_FILES + 1} files .* at most {MAX_SOURCE_FILES} files'):
            native_worker.require_request_bounds({f'part_{index}.slang': '' for index in range(MAX_SOURCE_FILES + 1)})
        with self.assertRaisesRegex(RuntimeError, f'{MAX_SOURCE_BYTES + 1} source bytes'):
            native_worker.require_request_bounds({'a.slang': 'x' * MAX_SOURCE_BYTES, 'b.slang': 'x'})

    def test_unidentified_rejection_reports_the_worker_diagnostics(self):
        request = {'version': 1, 'identity': 7}
        rejected = {'version': 1, 'identity': 0, 'status': native_worker.STATUS_INVALID_REQUEST,
                    'diagnostics': 'Shader worker rejected the request: limits'}
        with patch.object(native_worker, 'connect', return_value=ReplyStream(rejected)):
            with self.assertRaisesRegex(RuntimeError, '^Shader worker rejected the request: limits$'):
                native_worker.exchange('endpoint', request)
        for reply in (dict(rejected, identity=8), dict(rejected, diagnostics=''), dict(rejected, version=2)):
            with self.subTest(reply=reply), patch.object(native_worker, 'connect', return_value=ReplyStream(reply)):
                with self.assertRaisesRegex(RuntimeError, 'protocol mismatch'):
                    native_worker.exchange('endpoint', request)


class RasterReflectionTests(unittest.TestCase):
    def test_installed_shader_wgsl_offsets_survive_python_optimization(self):
        verifier = ROOT / 'tests/sdk_consumer/verify_shader_build.py'
        code = ("import runpy, sys; "
                "runpy.run_path(sys.argv[1])['verify_wgsl_layout'](sys.stdin.read())")
        valid = """struct DiagnosticUniforms_0 {
            @align(8) resolution_0: vec2<f32>,
            @align(4) elapsedTime_0: f32,
            @align(16) direction_0: vec3<f32>,
            @align(16) tint_0: vec4<f32>,
        }"""
        # Move the scalar while leaving the total block size unchanged.
        lines = valid.splitlines()
        lines[1], lines[2] = lines[2], lines[1]
        invalid = '\n'.join(lines)
        for flags in ([], ['-O']):
            with self.subTest(flags=flags):
                command = [sys.executable, '-E', *flags, '-c', code, verifier]
                accepted = subprocess.run(command, input=valid, text=True, capture_output=True)
                self.assertEqual(accepted.returncode, 0, accepted.stderr)
                rejected = subprocess.run(command, input=invalid, text=True, capture_output=True)
                self.assertNotEqual(rejected.returncode, 0)
                self.assertIn('WGSL fields (name, offset, size)', rejected.stderr)
                self.assertIn("('elapsedTime', 0, 4)", rejected.stderr)

    def test_metal_fragment_readonly_storage_ignores_unoccupied_resource_category(self):
        document = {'parameters': [{'name': 'TriangleWords',
                    'bindings': [{'kind': 'constantBuffer', 'index': 3},
                                 {'kind': 'shaderResource', 'index': 0, 'count': 0}],
                    'type': {'kind': 'resource', 'baseShape': 'structuredBuffer',
                             'resultType': {'kind': 'vector', 'elementCount': 4,
                                            'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}}}],
                    'entryPoints': [{'stage': 'fragment', 'bindings': [
                        {'name': 'TriangleWords', 'binding': {'used': 1}}]}]}
        interface = raster_interface(document, 'fragment', metal=True)
        self.assertEqual([(e['binding'], e['kind'], e['size']) for e in interface['entries']],
                         [(3, 'StorageRead', 16)])
        document['parameters'][0]['bindings'][1]['count'] = 1
        with self.assertRaises(RuntimeError):
            raster_interface(document, 'fragment', metal=True)

    def test_native_ray_scene_is_scalar_compute_only(self):
        document = {'parameters': [{'name': 'Scene', 'binding': {'kind': 'descriptorTableSlot', 'index': 5},
                                    'type': {'kind': 'resource', 'baseShape': 'accelerationStructure'}}],
                    'entryPoints': [{'stage': 'compute', 'threadGroupSize': [64, 1, 1],
                                     'bindings': [{'name': 'Scene', 'binding': {'used': 1}}]}]}
        interface = raster_interface(document, 'compute')
        self.assertEqual(interface['entries'], [{'binding': 5, 'kind': 'RayScene', 'size': 0, 'name': 'Scene'}])
        with self.assertRaises(RuntimeError):
            raster_interface(document, 'fragment')
        document['parameters'][0]['type'] = {'kind': 'array', 'elementCount': 2,
                                           'elementType': {'kind': 'resource', 'baseShape': 'accelerationStructure'}}
        with self.assertRaises(RuntimeError):
            raster_interface(document, 'compute', native_arrays=True)

    def test_binding_slot_limit_matches_the_public_rhi_contract(self):
        import re
        from compile_raster import (RASTER_BINDING_COUNT, RASTER_COMPUTE_BINDING_COUNT,
                                    RUNTIME_BINDING_LENGTH_SLOT, RUNTIME_BINDING_ARRAY_SLOT)
        source = (ROOT/'modules/graphics/rhi/include/ludus/graphics/rhi/profile.h').read_text()
        match = re.search(r'RASTER_BINDING_COUNT\s*=\s*(\d+)', source)
        self.assertIsNotNone(match)
        self.assertEqual(RASTER_BINDING_COUNT, int(match.group(1)))
        self.assertIn(f'RASTER_COMPUTE_BINDING_COUNT = {RASTER_COMPUTE_BINDING_COUNT}', source)
        self.assertEqual(RUNTIME_BINDING_LENGTH_SLOT, RASTER_BINDING_COUNT - 2)
        self.assertEqual(RUNTIME_BINDING_ARRAY_SLOT, RASTER_BINDING_COUNT - 1)
        self.assertIn('RUNTIME_BINDING_LENGTH_SLOT = RASTER_BINDING_COUNT - 2', source)
        self.assertIn('RUNTIME_BINDING_ARRAY_SLOT = RASTER_BINDING_COUNT - 1', source)
        document = self.fixture()
        document['parameters'][0]['binding']['index'] = RASTER_BINDING_COUNT - 1
        result = raster_interface(document, 'fragment')
        self.assertEqual(result['entries'][0]['binding'], RASTER_BINDING_COUNT - 1)
        document['parameters'][0]['binding']['index'] = RASTER_COMPUTE_BINDING_COUNT - 1
        with self.assertRaisesRegex(RuntimeError, 'outside the bounded profile'):
            raster_interface(document, 'fragment')

    def test_external_large_shader_preserves_exact_utf8_and_terminator(self):
        import re
        text = "// café\n" + "void Compute() {}\n" * 5000
        declaration, definition = external_text_source("large_shader", "METAL_COMPUTE", text)
        body = definition.split("= {\n", 1)[1].split("\n};", 1)[0]
        values = [int(value) for value in re.findall(r"\d+", body)]
        self.assertEqual(bytes(values), text.encode("utf-8") + b"\0")
        self.assertIn(f"[{len(values)}]", declaration)
        self.assertNotIn('R"', definition)

    def test_long_raster_text_moves_to_the_companion_source(self):
        # FXAA's GLSL ES fragment reached 76,764 bytes; C++ only guarantees 65,536-character literals.
        self.assertLess(MAX_INLINE_TEXT_BYTES, 65536)
        short = "void main() {}\n"
        header, companion = emit_text_artifact("renderer_output", "GLSL_FRAGMENT", short)
        self.assertEqual(header, 'inline constexpr char GLSL_FRAGMENT[] = R"R_GLSL_FRAGMENT(' + short + ')R_GLSL_FRAGMENT";\n')
        self.assertEqual(companion, "")
        long = "float x = 0.0;\n" * (MAX_INLINE_TEXT_BYTES // 15 + 1)
        header, companion = emit_text_artifact("renderer_output", "GLSL_FRAGMENT", long)
        self.assertNotIn('R"', header + companion)
        self.assertEqual(header, f"extern constinit const char GLSL_FRAGMENT[{len(long) + 1}];\n")
        self.assertIn("namespace ludus::shaders::renderer_output {", companion)
        with self.assertRaisesRegex(RuntimeError, 'raw string delimiter'):
            emit_text_artifact("renderer_output", "GLSL_FRAGMENT", short + ')R_GLSL_FRAGMENT"')

    def test_native_arrays_require_bounded_counts_and_preserve_target_identity(self):
        texture = {'kind': 'resource', 'baseShape': 'texture2D', 'resultType': {'kind': 'vector', 'elementType': {'scalarType': 'float32'}}}
        document = {'parameters': [{'name': 'Images', 'binding': {'kind': 'descriptorTableSlot', 'index': 1}, 'type': {'kind': 'array', 'elementCount': 72, 'elementType': texture}}],
                    'entryPoints': [{'stage': 'fragment', 'bindings': [{'name': 'Images', 'binding': {'used': 1}}]}]}
        value = raster_interface(document, 'fragment', native_arrays=True)
        self.assertEqual(value['entries'][0]['count'], 72)
        with self.assertRaisesRegex(RuntimeError, 'native binding array profile'):
            raster_interface(document, 'fragment')
        for count in (0, None, -1, 0xffffffff):
            invalid = copy.deepcopy(document)
            invalid['parameters'][0]['type']['elementCount'] = count
            with self.assertRaises(RuntimeError):
                raster_interface(invalid, 'fragment', native_arrays=True)
        for shape in ('structuredBuffer',):
            invalid = copy.deepcopy(document)
            invalid['parameters'][0]['type']['elementType']['baseShape'] = shape
            with self.assertRaises(RuntimeError):
                raster_interface(invalid, 'fragment', native_arrays=True)
        code = 'fragment float4 Main(array<texture2d<float>, 72> Images [[texture(1)]]) {}'
        verify_native_metal_arrays(code, value)
        for invalid in (code.replace('72', '71'), code.replace('texture(1)', 'texture(2)')):
            with self.assertRaises(RuntimeError):
                verify_native_metal_arrays(invalid, value)

    def test_runtime_texture_arrays_require_the_owned_length_profile(self):
        from compile_raster import RUNTIME_BINDING_ARRAY_SLOT
        texture = {'kind': 'resource', 'baseShape': 'textureCube', 'resultType': {'kind': 'vector', 'elementType': {'scalarType': 'float32'}}}
        document = {'parameters': [{'name': 'Images', 'binding': {'kind': 'descriptorTableSlot', 'index': RUNTIME_BINDING_ARRAY_SLOT}, 'type': {'kind': 'array', 'elementCount': 0, 'elementType': texture}}],
                    'entryPoints': [{'stage': 'fragment', 'bindings': [{'name': 'Images', 'binding': {'used': 1}}]}]}
        result = raster_interface(document, 'fragment', native_arrays=True, runtime_arrays=True)
        self.assertEqual(result['entries'][0]['kind'], 'TextureCube')
        self.assertEqual(result['entries'][0]['count'], 1)
        self.assertTrue(result['entries'][0]['runtime_sized'])
        with self.assertRaises(RuntimeError):
            raster_interface(document, 'fragment', native_arrays=True)
        with self.assertRaises(RuntimeError):
            raster_interface(document, 'fragment', metal=True, native_arrays=True, runtime_arrays=True)
        document['parameters'][0]['binding']['index'] = 3
        with self.assertRaises(RuntimeError):
            raster_interface(document, 'fragment', native_arrays=True, runtime_arrays=True)

    def test_runtime_bounds_use_the_owned_uint4_abi_and_first_component(self):
        from compile_raster import RUNTIME_BINDING_ARRAY_SLOT, RUNTIME_BINDING_LENGTH_SLOT
        def instruction(operation, *values):
            return [(len(values) + 1) << 16 | operation, *values]
        def target(offset=0, width=4, component=0, subtract=1, bound=True):
            words = [0x07230203, 0x00010300, 0, 1000, 0]
            words += instruction(21, 2, 32, 0)
            words += instruction(23, 3, 2, width)
            words += instruction(30, 4, 3)
            words += instruction(72, 4, 0, 35, offset)
            words += instruction(32, 5, 2, 4)
            words += instruction(32, 6, 2, 2)
            words += instruction(32, 20, 0, 21)
            words += instruction(59, 5, 10, 2)
            words += instruction(59, 20, 1, 0)
            words += instruction(71, 10, 33, RUNTIME_BINDING_LENGTH_SLOT)
            words += instruction(71, 1, 33, RUNTIME_BINDING_ARRAY_SLOT)
            words += instruction(43, 2, 11, 0)
            words += instruction(43, 2, 12, subtract)
            words += instruction(43, 2, 19, component)
            words += instruction(65, 6, 13, 10, 11, 19)
            words += instruction(61, 2, 14, 13)
            words += instruction(130, 2, 15, 14, 12)
            name = b'GLSL.std.450\0'
            name += b'\0' * (-len(name) % 4)
            words += instruction(11, 30, *struct.unpack('<' + 'I' * (len(name) // 4), name))
            words += instruction(12, 2, 16, 30, 38, 999, 15)
            words += instruction(65, 40, 18, 1, 16 if bound else 999)
            return struct.pack('<' + 'I' * len(words), *words)
        def reflection():
            return {'entries': [{'binding': RUNTIME_BINDING_LENGTH_SLOT, 'kind': 'UniformBuffer', 'size': 16},
                                {'binding': RUNTIME_BINDING_ARRAY_SLOT, 'kind': 'Texture2D', 'count': 1, 'runtime_sized': True}]}
        result = reflection()
        spirv_array_indexing(target(), result)
        self.assertTrue(result['entries'][1]['verified_bounds'])
        for changes in ({'offset': 4}, {'width': 3}, {'component': 1}, {'subtract': 0}, {'bound': False}):
            with self.assertRaises(RuntimeError):
                spirv_array_indexing(target(**changes), reflection())

    def test_native_sampler_and_volume_arrays_verify_emitted_metal_registers(self):
        for kind, declaration, register in (('Sampler', 'sampler', 'sampler'), ('Texture3D', 'texture3d<float>', 'texture'), ('Texture2DArray', 'texture2d_array<float>', 'texture'), ('TextureCube', 'texturecube<float>', 'texture')):
            interface = {'entries': [{'binding': 2, 'count': 4, 'kind': kind}]}
            code = f'fragment float4 Main(array<{declaration}, 4> Values [[{register}(2)]]) {{}}'
            verify_native_metal_arrays(code, interface)
            with self.assertRaises(RuntimeError):
                verify_native_metal_arrays(code.replace(f'{register}(2)', f'{register}(3)'), interface)

    def test_native_indexing_is_derived_and_unbounded_access_rejects(self):
        def instruction(operation, *values):
            return [(len(values) + 1) << 16 | operation, *values]
        def target(index=5, upper=3, non_uniform=False, bounded=True):
            words = [0x07230203, 0x00010300, 0, 1000, 0]
            words += instruction(71, 1, 33, 1)  # Images binding 1
            words += instruction(21, 2, 32, 0)  # uint
            words += instruction(43, 2, 4, upper)
            name = b'GLSL.std.450\0'
            name += b'\0' * (-len(name) % 4)
            words += instruction(11, 3, *struct.unpack('<' + 'I' * (len(name) // 4), name))
            if bounded:
                words += instruction(12, 2, 5, 3, 38, 999, 4)  # uint min(index, upper)
            words += instruction(65, 10, 9, 1, index)
            if non_uniform:
                words += instruction(71, 9, 5300)
            return struct.pack('<' + 'I' * len(words), *words)
        for index, bounded, non_uniform, expected in ((4, False, False, 'Constant'), (5, True, False, 'Uniform'), (5, True, True, 'NonUniform')):
            reflected = {'entries': [{'binding': 1, 'count': 4}]}
            spirv_array_indexing(target(index=index, bounded=bounded, non_uniform=non_uniform), reflected)
            self.assertEqual(reflected['entries'][0]['indexing'], expected)
            self.assertTrue(reflected['entries'][0]['verified_bounds'])
        for data in (target(upper=4), target(bounded=False), b'broken'):
            with self.assertRaises(RuntimeError):
                spirv_array_indexing(data, {'entries': [{'binding': 1, 'count': 4}]})

    def test_whole_array_load_cannot_hide_an_unproved_local_access(self):
        def instruction(operation, *values):
            return [(len(values) + 1) << 16 | operation, *values]
        # A valid direct constant access cannot excuse an additional whole-array
        # load/copy whose local descriptor lookup escaped the global access scan.
        words = [0x07230203, 0x00010300, 0, 100, 0]
        words += instruction(71, 1, 33, 1)
        words += instruction(21, 2, 32, 0)
        words += instruction(43, 2, 4, 0)
        words += instruction(32, 10, 0, 11)
        words += instruction(59, 10, 1, 0)
        words += instruction(65, 20, 9, 1, 4)
        words += instruction(61, 11, 12, 1)
        data = struct.pack('<' + 'I' * len(words), *words)
        with self.assertRaisesRegex(RuntimeError, 'pointer forwarding'):
            spirv_array_indexing(data, {'entries': [{'binding': 1, 'count': 4}]})

    def test_cluster_light_arrays_obey_uniform_byte_budget(self):
        vector = {'kind':'vector','elementCount':4,'elementType':{'kind':'scalar','scalarType':'float32'}}
        for count in (32,512,1024):
            self.assertEqual(uniform_shape({'kind':'array','elementCount':count,'elementType':vector}),'Float4Array')
        self.assertEqual(uniform_shape({'kind':'array','elementCount':1025,'elementType':vector}),'Opaque')
        matrix = {'kind':'matrix','rowCount':4,'columnCount':4,'elementType':{'kind':'scalar','scalarType':'float32'}}
        self.assertEqual(uniform_shape({'kind':'array','elementCount':256,'elementType':matrix}),'Float4x4Array')
        self.assertEqual(uniform_shape({'kind':'array','elementCount':257,'elementType':matrix}),'Opaque')
        self.assertEqual(wgsl_uniform_type('', 'array<vec4<f32>,512>'), (8192,16))
        with self.assertRaises(RuntimeError):
            wgsl_uniform_type('', 'array<mat4x4<f32>,257>')

    def test_fragment_varyings_may_be_a_typed_subset(self):
        verify_varyings([(0,'vec2'),(1,'vec3')],[(0,'vec2')])
        verify_varyings([(0,'vec2')],[])
        for fragment in [[(0,'vec3')],[(2,'vec2')],[(0,'vec2'),(0,'vec2')]]:
            with self.assertRaises(RuntimeError):
                verify_varyings([(0,'vec2'),(1,'vec3')],fragment)

    def fixture(self):
        scalar={'kind':'scalar','scalarType':'float32'}
        return {'parameters':[{'name':'settings','binding':{'kind':'descriptorTableSlot','index':0},
                  'type':{'kind':'constantBuffer','elementType':{'fields':[{'name':'color','binding':{'offset':0}}]},
                          'elementVarLayout':{'binding':{'size':16}}}}],
                'entryPoints':[{'stage':'fragment','bindings':[{'name':'settings','binding':{'used':1}}]}]}
    def test_r9_texture_dimensions_are_verified_per_emitted_target(self):
        for base, array, kind, wgsl, glsl in [('texture2D',False,'Texture2D','2d','sampler2D'),('texture2D',True,'Texture2DArray','2d_array','sampler2DArray'),('textureCube',False,'TextureCube','cube','samplerCube'),('texture3D',False,'Texture3D','3d','sampler3D')]:
            data={'parameters':[{'name':'image','binding':{'kind':'descriptorTableSlot','index':1},'type':{'kind':'resource','baseShape':base,'array':array,'resultType':{'kind':'vector','elementType':{'scalarType':'float32'}}}}], 'entryPoints':[{'stage':'fragment','bindings':[{'name':'image','binding':{'used':1}}]}]}
            value=raster_interface(data,'fragment')
            self.assertEqual(value['entries'][0]['kind'],kind)
            code=f'@binding(1) @group(0) var image_0 : texture_{wgsl}<f32>;'
            self.assertEqual(wgsl_contract(code,value,'fragment'),code)
            with self.assertRaisesRegex(RuntimeError,'dimension differs'):
                wgsl_contract(code.replace(f'texture_{wgsl}', 'texture_1d'),value,'fragment')
            cross={'separate_images':[{'name':'image','binding':1}],'separate_samplers':[{'name':'sampler','binding':2}]}
            emitted=f'#version 300 es\nuniform highp {glsl} SPIRV_Cross_Combinedimagesampler; void main() {{}}'
            self.assertEqual(glsl_interface(emitted,value,cross)[1][1]['sampler'],2)
            with self.assertRaisesRegex(RuntimeError,'dimension differs'):
                glsl_interface(emitted.replace(glsl,'samplerCube' if glsl!='samplerCube' else 'sampler2D'),value,cross)
            data['parameters'][0]['type']['multisample']=True
            with self.assertRaises(RuntimeError): raster_interface(data,'fragment')

    def test_r10_scalar_aspects_verify_type_and_reject_filtered_sampling(self):
        for scalar, kind, wgsl, sampler in [('float32','TextureDepth2D','f32','sampler2D'),('uint32','TextureStencil2D','u32','usampler2D')]:
            data={'parameters':[{'name':'image','binding':{'kind':'descriptorTableSlot','index':2},'type':{'kind':'resource','baseShape':'texture2D','resultType':{'kind':'scalar','scalarType':scalar}}}], 'entryPoints':[{'stage':'fragment','bindings':[{'name':'image','binding':{'used':1}}]}]}
            value=raster_interface(data,'fragment')
            self.assertEqual(value['entries'][0]['kind'],kind)
            code=f'@binding(2) @group(0) var image_0 : texture_2d<{wgsl}>;'
            self.assertEqual(wgsl_contract(code,value,'fragment'),code)
            with self.assertRaisesRegex(RuntimeError,'dimension differs'):
                wgsl_contract(code.replace(wgsl,'i32'),value,'fragment')
            with self.assertRaisesRegex(RuntimeError,'unfiltered loads'):
                wgsl_contract(code+' textureSampleLevel(image_0, sampler_0, uv, 0);',value,'fragment')
            cross={'separate_images':[{'name':'image','binding':2}]}
            emitted=f'#version 300 es\nuniform highp {sampler} SPIRV_Cross_CombinedimageSPIRV_Cross_DummySampler; void main() {{}}'
            self.assertEqual(glsl_interface(emitted,value,cross)[1][2]['sampler'],0xffffffff)
            data['parameters'][0]['type']['array']=True
            with self.assertRaisesRegex(RuntimeError,'2D aspect view'):raster_interface(data,'fragment')

    def test_texel_fetches_share_the_only_sampler_of_a_sampled_texture(self):
        data={'parameters':[{'name':'image','binding':{'kind':'descriptorTableSlot','index':1},'type':{'kind':'resource','baseShape':'texture2D','resultType':{'kind':'vector','elementType':{'scalarType':'float32'}}}}], 'entryPoints':[{'stage':'fragment','bindings':[{'name':'image','binding':{'used':1}}]}]}
        value=raster_interface(data,'fragment')
        cross={'separate_images':[{'name':'image','binding':1}],'separate_samplers':[{'name':'imageSampler','binding':2}]}
        emitted=('#version 300 es\nuniform highp sampler2D SPIRV_Cross_CombinedimageSPIRV_Cross_DummySampler;\n'
                 'uniform highp sampler2D SPIRV_Cross_CombinedimageimageSampler;\n'
                 'void main() { ivec2 size = textureSize(SPIRV_Cross_CombinedimageSPIRV_Cross_DummySampler, 0);'
                 ' vec4 a = texelFetch(SPIRV_Cross_CombinedimageSPIRV_Cross_DummySampler, size, 0);'
                 ' vec4 b = textureLod(SPIRV_Cross_CombinedimageimageSampler, vec2(0), 0.0); }')
        with self.assertRaisesRegex(RuntimeError,'multiple samplers'):
            glsl_interface(emitted,value,cross)
        shared=share_glsl_fetch_samplers(emitted,cross)
        self.assertNotIn('DummySampler',shared)
        self.assertIn('texelFetch(SPIRV_Cross_CombinedimageimageSampler',shared)
        self.assertIn('textureSize(SPIRV_Cross_CombinedimageimageSampler',shared)
        self.assertEqual(glsl_interface(shared,value,cross)[1],{1:{'name':'SPIRV_Cross_CombinedimageimageSampler','sampler':2}})
        # Fetch-only textures keep the dummy pairing, and two real samplers remain outside the profile.
        fetch_only='#version 300 es\nuniform highp sampler2D SPIRV_Cross_CombinedimageSPIRV_Cross_DummySampler;\nvoid main() {}'
        self.assertEqual(share_glsl_fetch_samplers(fetch_only,cross),fetch_only)
        two={'separate_images':cross['separate_images'],'separate_samplers':[{'name':'imageSampler','binding':2},{'name':'other','binding':3}]}
        doubled=emitted.replace('void main','uniform highp sampler2D SPIRV_Cross_Combinedimageother;\nvoid main')
        self.assertEqual(share_glsl_fetch_samplers(doubled,two),doubled)
        with self.assertRaisesRegex(RuntimeError,'multiple samplers'):
            glsl_interface(share_glsl_fetch_samplers(doubled,two),value,two)

    def test_missing_stage_usage_is_rejected(self):
        data=self.fixture();data['entryPoints'][0]['bindings'][0]['binding']={}
        with self.assertRaisesRegex(RuntimeError,'compile stages separately'):raster_interface(data,'fragment')
    def test_stage_usage_and_descriptor_identity(self):
        data=self.fixture();self.assertEqual(raster_interface(data,'fragment')['entries'][0]['offsets'],{'color':0})
        for change in ({'space':1},{'index':16}):
            invalid=copy.deepcopy(data);invalid['parameters'][0]['binding'].update(change)
            with self.assertRaises(RuntimeError):raster_interface(invalid,'fragment')
        data['entryPoints'][0]['bindings'][0]['binding']['used']=0
        self.assertEqual(raster_interface(data,'fragment')['entries'],[])
    def test_equal_total_size_does_not_hide_wrong_member_offsets(self):
        value=raster_interface(self.fixture(),'fragment')
        code='@binding(0) @group(0) var<uniform> settings_0 : Tint;\nstruct Tint { @align(16) color_0 : vec4<f32>, };'
        self.assertEqual(wgsl_contract(code,value,'fragment'),code)
        wrong=copy.deepcopy(value);wrong['entries'][0]['offsets']['color']=4
        with self.assertRaisesRegex(RuntimeError,'packing differs'):wgsl_contract(code,wrong,'fragment')
        essl='#version 300 es\nlayout(std140) uniform Tint { highp vec4 color; } settings;\nvoid main() {}'
        reflection={'ubos':[{'binding':0,'name':'Tint'}]}
        self.assertEqual(glsl_interface(essl,value,reflection)[0],{0:'Tint'})
        with self.assertRaisesRegex(RuntimeError,'offsets differ'):glsl_interface(essl,wrong,reflection)
    def test_location_normalization_matches_named_input_and_leaves_outputs(self):
        value={'entries':[],'inputs':[{'name':'position','location':0,'format':'Float3'}, {'name':'uv','location':1,'format':'Float2'}]}
        code='struct Input { @location(1) position_0 : vec3<f32>, @location(0) uv_0 : vec2<f32>, };\nstruct Output { @location(3) uv_1 : vec2<f32>, };\n@vertex fn vertexMain(input : Input) -> Output {}'
        normalized=wgsl_contract(code,value,'vertex')
        self.assertIn('@location(0) position_0',normalized);self.assertIn('@location(1) uv_0',normalized)
        self.assertIn('@location(3) uv_1',normalized)
        with self.assertRaisesRegex(RuntimeError,'differs from reflection'):wgsl_contract(code.replace('uv_0','unknown_0'),value,'vertex')
        # Palette skinning also takes the vertex index; a second located parameter remains an error.
        indexed=code.replace('(input : Input)','( input : Input, @builtin(vertex_index) vertexIndex_1 : u32)')
        self.assertIn('@location(0) position_0',wgsl_contract(indexed,value,'vertex'))
        with self.assertRaisesRegex(RuntimeError,'one reflected flat struct'):
            wgsl_contract(code.replace('(input : Input)','(input : Input, @location(4) weight : f32)'),value,'vertex')

    def test_essl_stage_names_are_linked_by_verified_location(self):
        vertex='out vec2 vertex_uv; void main() { vertex_uv=vec2(0); }'
        fragment='in vec2 input_uv; void main() { vec2 value=input_uv; }'
        a,iface_a=glsl_varyings(vertex,{'outputs':[{'name':'vertex.uv','type':'vec2','location':0}]},'vertex')
        b,iface_b=glsl_varyings(fragment,{'inputs':[{'name':'input.uv','type':'vec2','location':0}]},'fragment')
        self.assertEqual(iface_a,iface_b);self.assertIn('out vec2 ludusVarying0;',a);self.assertIn('in vec2 ludusVarying0;',b)
        with self.assertRaisesRegex(RuntimeError,'differs from location reflection'):
            glsl_varyings(vertex,{'outputs':[{'name':'absent','type':'vec2','location':0}]},'vertex')

    def test_essl_integer_varyings_link_only_when_flat(self):
        # spirv-cross spelling for the renderer grid's bit-pattern fields (batch 45839408533).
        vertex='flat out uvec4 vertex_bits; out vec2 vertex_uv; void main() { vertex_bits=uvec4(0u); }'
        fragment='precision highp int;\nflat in highp uvec4 input_bits; in vec2 input_uv; void main() {}'
        outputs={'outputs':[{'name':'vertex.bits','type':'uvec4','location':1},{'name':'vertex.uv','type':'vec2','location':0}]}
        inputs={'inputs':[{'name':'input.bits','type':'uvec4','location':1},{'name':'input.uv','type':'vec2','location':0}]}
        a,iface_a=glsl_varyings(vertex,outputs,'vertex')
        b,iface_b=glsl_varyings(fragment,inputs,'fragment')
        self.assertEqual(iface_a,[(0,'vec2'),(1,'uvec4')]);verify_varyings(iface_a,iface_b)
        self.assertIn('flat out uvec4 ludusVarying1;',a);self.assertIn('flat in highp uvec4 ludusVarying1;',b)
        with self.assertRaisesRegex(RuntimeError,'differs from location reflection'):
            glsl_varyings(vertex.replace('flat out uvec4','out uvec4'),outputs,'vertex')
        with self.assertRaisesRegex(RuntimeError,'bounded scalar/vector'):
            glsl_varyings(vertex,{'outputs':[{'name':'vertex.bits','type':'uvec4','location':1,'array':[2]}]},'vertex')

    def compute_fixture(self):
        return {'parameters':[{'name':'records','binding':{'kind':'descriptorTableSlot','index':0},
                  'type':{'kind':'resource','baseShape':'structuredBuffer','access':'readWrite',
                          'resultType':{'kind':'vector','elementCount':2,
                                        'elementType':{'kind':'scalar','scalarType':'float32'}}}}],
                'entryPoints':[{'stage':'compute','threadGroupSize':[64,1,1],
                                'bindings':[{'name':'records','binding':{'used':1}}]}]}

    def test_compute_storage_access_stride_and_workgroup(self):
        data=self.compute_fixture()
        value=raster_interface(data,'compute')
        self.assertEqual(value['workgroup'],[64,1,1])
        self.assertEqual(value['entries'][0]['kind'],'StorageReadWrite')
        self.assertEqual(value['entries'][0]['size'],8)
        data['parameters'][0]['type']['access']='read'
        self.assertEqual(raster_interface(data,'compute')['entries'][0]['kind'],'StorageRead')
        for group in ([0,1,1],[257,1,1],[16,17,1],[1,1,65],[1,1],None):
            invalid=copy.deepcopy(data);invalid['entryPoints'][0]['threadGroupSize']=group
            with self.assertRaisesRegex(RuntimeError,'workgroup'):raster_interface(invalid,'compute')

    def test_wgsl_compute_storage_accepts_atomic_integer_elements(self):
        def interface(kind, scalar, width=1):
            return {'entries': [{'binding': 3, 'kind': kind, 'scalar': scalar, 'width': width}]}
        def declaration(access, element):
            return f'@binding(3) @group(0) var<storage, {access}> counters_0 : array<{element}>;'
        # Atomic<uint> and Atomic<int> storage (LUSL atomic storage) keeps its scalar's stride.
        for scalar, wgsl in (('uint32', 'u32'), ('int32', 'i32')):
            verify_wgsl_compute_storage(declaration('read_write', wgsl), interface('StorageReadWrite', scalar))
            verify_wgsl_compute_storage(declaration('read_write', f'atomic<{wgsl}>'),
                                        interface('StorageReadWrite', scalar))
        rejected = [
            (declaration('read', 'atomic<u32>'), interface('StorageRead', 'uint32')),
            (declaration('read_write', 'atomic<i32>'), interface('StorageReadWrite', 'uint32')),
            (declaration('read_write', 'atomic<f32>'), interface('StorageReadWrite', 'float32')),
            (declaration('read_write', 'atomic<vec2<u32>>'), interface('StorageReadWrite', 'uint32', 2)),
            (declaration('read_write', 'f32'), interface('StorageReadWrite', 'uint32')),
        ]
        for code, reflected in rejected:
            with self.subTest(code=code), self.assertRaisesRegex(RuntimeError, 'packing/access'):
                verify_wgsl_compute_storage(code, reflected)

    def test_metal_compute_buffers_ignore_zero_count_texture_metadata(self):
        data = self.compute_fixture()
        records = data['parameters'][0]
        records.pop('binding')
        records['bindings'] = [{'kind': 'constantBuffer', 'index': 0},
                               {'kind': 'shaderResource', 'index': 0, 'count': 0}]
        for name, index, result_type in (
                ('color', 1, {'kind': 'vector', 'elementCount': 4,
                              'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}),
                ('depth', 2, {'kind': 'scalar', 'scalarType': 'float32'})):
            data['parameters'].append({
                'name': name, 'bindings': [{'kind': 'shaderResource', 'index': index}],
                'type': {'kind': 'resource', 'baseShape': 'texture2D', 'resultType': result_type}})
            data['entryPoints'][0]['bindings'].append({'name': name, 'binding': {'used': 1}})
        for access, kind, metadata in (('read', 'StorageRead', 'shaderResource'),
                                       ('readWrite', 'StorageReadWrite', 'unorderedAccess')):
            records['type']['access'] = access
            records['bindings'][1]['kind'] = metadata
            entries = raster_interface(data, 'compute', metal=True)['entries']
            self.assertEqual([(entry['binding'], entry['kind']) for entry in entries],
                             [(0, kind), (1, 'Texture2D'), (2, 'TextureDepth2D')])
        records['bindings'][1] = {'kind': 'shaderResource', 'index': 0, 'count': 1}
        with self.assertRaisesRegex(RuntimeError, 'one descriptor'):
            raster_interface(data, 'compute', metal=True)

    def test_compute_only_slots_read_storage_but_never_write_it(self):
        from compile_raster import RASTER_BINDING_COUNT, RASTER_COMPUTE_BINDING_COUNT
        for index in range(RASTER_BINDING_COUNT, RASTER_COMPUTE_BINDING_COUNT):
            with self.subTest(slot=index):
                data = self.compute_fixture()
                data['parameters'][0]['binding']['index'] = index
                with self.assertRaisesRegex(RuntimeError, 'outside the bounded profile'):
                    raster_interface(data, 'compute')
                data['parameters'][0]['type']['access'] = 'read'
                entry = raster_interface(data, 'compute')['entries'][0]
                self.assertEqual((index, 'StorageRead', 8), (entry['binding'], entry['kind'], entry['size']))

    def test_fragment_storage_is_read_only_and_keeps_element_stride(self):
        data = self.compute_fixture()
        data['parameters'][0]['type']['access'] = 'read'
        data['entryPoints'][0]['stage'] = 'fragment'
        value = raster_interface(data, 'fragment')
        self.assertEqual(value['entries'][0]['kind'], 'StorageRead')
        self.assertEqual(value['entries'][0]['size'], 8)
        with self.assertRaises(RuntimeError):
            raster_interface(data, 'vertex')
        data['parameters'][0]['type']['access'] = 'readWrite'
        with self.assertRaises(RuntimeError):
            raster_interface(data, 'fragment')

    def test_compute_integer_uniforms_verify_wgsl_packing_without_widening_raster(self):
        from compile_raster import wgsl_contract, wgsl_uniform_type
        code = """struct Parameters_0 {
            @align(16) dimensions_0: vec4<u32>,
            @align(16) signed_0: vec4<i32>,
            sequence_0: u32,
            @align(16) exposure_0: vec4<f32>,
        }
        @binding(0) @group(0) var<uniform> parameters_0: Parameters_0;
        """
        reflected = {'inputs': [], 'entries': [{'binding': 0, 'kind': 'UniformBuffer',
            'size': 64, 'offsets': {'dimensions': 0, 'signed': 16, 'sequence': 32, 'exposure': 48}}]}
        self.assertEqual(wgsl_contract(code, reflected, 'compute'), code)
        with self.assertRaisesRegex(RuntimeError, 'require float'):
            wgsl_contract(code, reflected, 'fragment')
        for kind, layout in (('u32', (4,4)), ('vec2<i32>', (8,8)),
                             ('vec3<u32>', (12,16)), ('vec4<i32>', (16,16)),
                             ('array<vec4<u32>,4>', (64,16))):
            self.assertEqual(wgsl_uniform_type('', kind, compute=True), layout)
            with self.assertRaises(RuntimeError):
                wgsl_uniform_type('', kind)
        for kind in ('bool', 'f64', 'vec4<bool>', 'array<vec4<u32>,0>', 'array<vec4<u32>,1025>'):
            with self.assertRaises(RuntimeError):
                wgsl_uniform_type('', kind, compute=True)
        invalid = copy.deepcopy(reflected)
        invalid['entries'][0]['offsets']['sequence'] = 36
        with self.assertRaisesRegex(RuntimeError, 'packing differs'):
            wgsl_contract(code, invalid, 'compute')

    def test_compute_rejects_unportable_elements_and_extra_storage(self):
        from compile_raster import RASTER_BINDING_COUNT
        data=self.compute_fixture()
        for change in ({'elementCount':3},{'elementType':{'kind':'scalar','scalarType':'float64'}},
                       {'kind':'struct','fields':[]}):
            invalid=copy.deepcopy(data);invalid['parameters'][0]['type']['resultType'].update(change)
            with self.assertRaisesRegex(RuntimeError,'scalar32'):raster_interface(invalid,'compute')
        for i in range(1,5):
            resource=copy.deepcopy(data['parameters'][0]);resource['name']=f'records{i}';resource['binding']['index']=i
            data['parameters'].append(resource)
            data['entryPoints'][0]['bindings'].append({'name':resource['name'],'binding':{'used':1}})
        self.assertEqual(len(raster_interface(data,'compute')['entries']), 5)
        for i in range(5, RASTER_BINDING_COUNT):
            resource=copy.deepcopy(data['parameters'][0]);resource['name']=f'records{i}';resource['binding']['index']=i
            data['parameters'].append(resource)
            data['entryPoints'][0]['bindings'].append({'name':resource['name'],'binding':{'used':1}})
        self.assertEqual(len(raster_interface(data,'compute')['entries']), RASTER_BINDING_COUNT)
        data['parameters'][-1]['binding']['index'] = RASTER_BINDING_COUNT
        with self.assertRaisesRegex(RuntimeError,'bounded profile'):raster_interface(data,'compute')


class MaterialUniformLayoutTests(unittest.TestCase):
    def test_matrix_and_fixed_vector_array_layouts_are_independent(self):
        from compile_shader import glsl_es_layout
        wgsl='@binding(0) @group(0) var<uniform> params : Data; struct Data { transform : mat4x4<f32>, colors : array<vec4<f32>, 2>, tint : vec4<f32>, };'
        layout={'entries':[{'binding':0,'kind':'UniformBuffer','size':112,'offsets':{'transform':0,'colors':64,'tint':96}}]}
        self.assertEqual(wgsl_contract(wgsl,layout,'fragment'),wgsl)
        glsl='layout(std140) uniform Data { mat4 transform; vec4 colors[2]; vec4 tint; } params;'
        derived=glsl_es_layout(glsl)
        self.assertEqual(derived['offsets'],layout['entries'][0]['offsets']); self.assertEqual(derived['size'],112)
        wrong=copy.deepcopy(layout); wrong['entries'][0]['offsets']['tint']=80
        with self.assertRaisesRegex(RuntimeError,'packing differs'):wgsl_contract(wgsl,wrong,'fragment')
        with self.assertRaisesRegex(RuntimeError,'bounded'):wgsl_contract(wgsl.replace('array<vec4<f32>, 2>','array<f32, 2>'),layout,'fragment')

    def test_emitted_row_major_mat4_wrapper_offsets_are_independent(self):
        from compile_shader import glsl_es_layout
        layout=glsl_es_layout('struct Matrices { highp mat4 data[2]; }; layout(std140) uniform Values { layout(row_major) mat4 Transform; vec4 Colors[2]; layout(row_major) Matrices Bones; vec4 Tint; };')
        self.assertEqual(layout['offsets'],{'Transform':0,'Colors':64,'Bones':96,'Tint':224})
        self.assertEqual(layout['size'],240)
        with self.assertRaises(RuntimeError):
            glsl_es_layout('layout(std140) uniform Values { layout(row_major) vec4 Tint; };')

    def test_pinned_slang_matrix_storage_wrappers_are_verified(self):
        code='struct _MatrixStorage_float4x4_ColMajorstd140_0 { @align(16) data_0 : array<vec4<f32>, i32(4)>, }; struct _Array_std140_matrixx3Cfloatx2C4x2C4x3E2_0 { @align(16) data_1 : array<_MatrixStorage_float4x4_ColMajorstd140_0, i32(2)>, }; @binding(0) @group(0) var<uniform> params : Data; struct Data { transform : _MatrixStorage_float4x4_ColMajorstd140_0, colors : array<vec4<f32>, i32(2)>, bones : _Array_std140_matrixx3Cfloatx2C4x2C4x3E2_0, tint : vec4<f32>, };'
        layout={'entries':[{'binding':0,'kind':'UniformBuffer','size':240,'offsets':{'transform':0,'colors':64,'bones':96,'tint':224}}]}
        self.assertEqual(wgsl_contract(code,layout,'fragment'),code)
        with self.assertRaisesRegex(RuntimeError,'exactly four'):
            wgsl_contract(code.replace('i32(4)','i32(3)'),layout,'fragment')

    def test_numeric_shapes_distinguish_float4_from_equal_sized_unsigned_vectors(self):
        from compile_raster import uniform_shape
        value={'kind':'vector','elementCount':4,'elementType':{'kind':'scalar','scalarType':'float32'}}
        self.assertEqual(uniform_shape(value),'Float4')
        value['elementType']['scalarType']='uint32'
        self.assertEqual(uniform_shape(value),'Opaque')

class NativeStorageRecordTests(unittest.TestCase):
    def test_nested_edge_table_reflection_checks_array_strides(self):
        from compile_raster import storage_record_layout

        def field(name, shape, offset, size):
            return {'name': name, 'type': shape,
                    'binding': {'kind': 'uniform', 'offset': offset, 'size': size}}

        def array(element, stride):
            return {'kind': 'array', 'elementCount': 256, 'elementType': element, 'uniformStride': stride}

        scalar = {'kind': 'scalar', 'scalarType': 'float32'}
        endpoint = {'kind': 'vector', 'elementCount': 4, 'elementType': scalar}
        edge = {'kind': 'struct', 'fields': [field('Begin', endpoint, 0, 16), field('End', endpoint, 16, 16)]}
        table = {'kind': 'struct', 'fields': [field('Header', endpoint, 0, 16),
                 field('Edges', array(edge, 32), 16, 8192), field('Weights', array(scalar, 4), 8208, 1024)]}
        stride, fields = storage_record_layout(table)
        self.assertEqual(9232, stride)
        self.assertEqual((32, 4), (fields[1]['stride'], fields[2]['stride']))
        for index in (1, 2):
            with self.subTest(index=index):
                invalid = copy.deepcopy(table)
                invalid['fields'][index]['type']['uniformStride'] *= 2
                with self.assertRaisesRegex(RuntimeError, 'std430 element stride'):
                    storage_record_layout(invalid)

    def test_records_require_native_profile_and_match_reflected_offsets(self):
        data = RasterReflectionTests.compute_fixture(self)
        fields = [{'name': 'Weight', 'type': {'kind': 'scalar', 'scalarType': 'float32'},
                   'binding': {'kind': 'uniform', 'offset': 0, 'size': 4}},
                  {'name': 'Sample', 'type': {'kind': 'vector', 'elementCount': 4,
                                            'elementType': {'kind': 'scalar', 'scalarType': 'uint32'}},
                   'binding': {'kind': 'uniform', 'offset': 16, 'size': 16}}]
        data['parameters'][0]['type']['resultType'] = {'kind': 'struct', 'name': 'Reservoir', 'fields': fields}
        with self.assertRaises(RuntimeError):
            raster_interface(data, 'compute')
        interface = raster_interface(data, 'compute', structured_records=True)
        self.assertEqual(32, interface['entries'][0]['size'])
        self.assertEqual('uint32', interface['entries'][0]['fields'][1]['scalar'])
        fields[1]['binding']['offset'] = 4
        with self.assertRaisesRegex(RuntimeError, 'differs from std430'):
            raster_interface(data, 'compute', structured_records=True)

    def test_binary_array_stride_must_match_the_reflected_element(self):
        from compile_raster import verify_storage_record_strides
        def instruction(opcode, *operands):
            return [((len(operands) + 1) << 16) | opcode, *operands]
        def binary(stride, integer=None):
            words = [0x07230203, 0x00010300, 0, 10, 0]
            if integer is not None:
                words += instruction(21, 1, *integer)  # OpTypeInt
            words += instruction(71, 5, 33, 6)  # variable binding
            words += instruction(71, 5, 34, 0)  # group zero
            words += instruction(71, 2, 6, stride)  # runtime array stride
            words += instruction(29, 2, 1)  # runtime array of a record
            words += instruction(30, 3, 2)  # block containing the array
            words += instruction(32, 4, 12, 3)  # StorageBuffer pointer to block
            words += instruction(59, 4, 5, 12)  # resource variable
            return struct.pack('<' + 'I' * len(words), *words)
        interface = {'entries': [{'binding': 6, 'kind': 'StorageReadWrite', 'size': 32, 'fields': []}]}
        verify_storage_record_strides(binary(32), interface)
        for invalid in (binary(16), binary(32)[:-1], b''):
            with self.assertRaises(RuntimeError):
                verify_storage_record_strides(invalid, interface)

        interface['entries'][0].update(byte_address=True, fields=[{'name': 'Field', 'offset': 0}])
        verify_storage_record_strides(binary(4, (32, 0)), interface)
        for invalid in (binary(32, (32, 0)), binary(4, (32, 1)), binary(4, (16, 0)), binary(4)):
            with self.assertRaisesRegex(RuntimeError, 'packed uint32'):
                verify_storage_record_strides(invalid, interface)


class SoftwareRayComputeProfileTests(unittest.TestCase):
    def test_software_queries_require_compute_and_exclude_native_queries(self):
        import tempfile
        from types import SimpleNamespace
        from compile_raster import compile_raster
        with tempfile.TemporaryDirectory() as directory:
            args = SimpleNamespace(output=directory, include=[], define=[], source='kernel.slang',
                                   compute='Main', vertex=None, fragment=None,
                                   native_ray_queries=True, graph_software_rays=True)
            with self.assertRaisesRegex(RuntimeError, 'exclude native ray queries'):
                compile_raster(args, {})
            args.native_ray_queries = False
            args.compute = None
            args.vertex, args.fragment = 'Vertex', 'Fragment'
            with self.assertRaisesRegex(RuntimeError, 'require native compute'):
                compile_raster(args, {})

    def test_translated_software_compute_cannot_acquire_a_hardware_ray_requirement(self):
        from compile_graph_stage import verify_ray_compute_metal
        interface = {'entries': [{'binding': 6, 'kind': 'StorageReadWrite'}]}
        code = 'kernel void Main(device uint4* words [[buffer(6)]]) {}'
        self.assertEqual(verify_ray_compute_metal(code, interface, False), 'Main')
        with self.assertRaisesRegex(RuntimeError, 'must not require native ray traversal'):
            verify_ray_compute_metal(code + '// metal_raytracing', interface, False)
        with self.assertRaisesRegex(RuntimeError, 'must not require native ray traversal'):
            verify_ray_compute_metal(code, {'entries': [{'binding': 5, 'kind': 'RayScene'}]}, False)


class RasterStorageProfileTests(unittest.TestCase):
    """R12b: vertex storage reads, fragment storage writes and write-only storage textures."""

    def storage_fixture(self, stage, access='readWrite'):
        return {'parameters': [{'name': 'records', 'binding': {'kind': 'descriptorTableSlot', 'index': 1},
                                'type': {'kind': 'resource', 'baseShape': 'structuredBuffer', 'access': access,
                                         'resultType': {'kind': 'scalar', 'scalarType': 'uint32'}}}],
                'entryPoints': [{'stage': stage, 'bindings': [{'name': 'records', 'binding': {'used': 1}}]}]}

    def texture_fixture(self, stage, access='write', texel_format='rgba8', metal=False):
        resource = {'name': 'image', 'format': texel_format,
                    'type': {'kind': 'resource', 'baseShape': 'texture2D', 'access': access,
                             'resultType': {'kind': 'vector', 'elementCount': 4,
                                            'elementType': {'kind': 'scalar', 'scalarType': 'float32'}}}}
        if metal:
            # Slang numbers Metal write textures itself; the authored slot is supplied separately.
            resource['bindings'] = [{'kind': 'shaderResource', 'index': 0},
                                    {'kind': 'unorderedAccess', 'index': 0, 'count': 0}]
        else:
            resource['binding'] = {'kind': 'descriptorTableSlot', 'index': 2}
        document = {'parameters': [resource],
                    'entryPoints': [{'stage': stage, 'bindings': [{'name': 'image', 'binding': {'used': 1}}]}]}
        if stage == 'compute':
            document['entryPoints'][0]['threadGroupSize'] = [8, 8, 1]
        return document

    def test_raster_storage_buffers_require_the_explicit_profile(self):
        with self.assertRaises(RuntimeError):
            raster_interface(self.storage_fixture('fragment'), 'fragment')
        with self.assertRaises(RuntimeError):
            raster_interface(self.storage_fixture('vertex', 'read'), 'vertex')
        entry = raster_interface(self.storage_fixture('fragment'), 'fragment', raster_storage=True)['entries'][0]
        self.assertEqual((entry['binding'], entry['kind'], entry['size']), (1, 'StorageReadWrite', 4))
        entry = raster_interface(self.storage_fixture('vertex', 'read'), 'vertex', raster_storage=True)['entries'][0]
        self.assertEqual(entry['kind'], 'StorageRead')

    def test_vertex_storage_stays_read_only(self):
        with self.assertRaises(RuntimeError):
            raster_interface(self.storage_fixture('vertex'), 'vertex', raster_storage=True)

    def test_storage_textures_reflect_format_and_stage(self):
        for texel_format, expected in (('rgba8', 'Rgba8Unorm'), ('rgba16f', 'Rgba16Float')):
            entry = raster_interface(self.texture_fixture('fragment', texel_format=texel_format), 'fragment',
                                     raster_storage=True)['entries'][0]
            self.assertEqual((entry['binding'], entry['kind'], entry['storage_format']),
                             (2, 'StorageTexture2D', expected))
        entry = raster_interface(self.texture_fixture('compute'), 'compute')['entries'][0]
        self.assertEqual(entry['kind'], 'StorageTexture2D')
        with self.assertRaisesRegex(RuntimeError, 'raster-storage fragment profile'):
            raster_interface(self.texture_fixture('fragment'), 'fragment')
        with self.assertRaisesRegex(RuntimeError, 'raster-storage fragment profile'):
            raster_interface(self.texture_fixture('vertex'), 'vertex', raster_storage=True)

    def test_storage_textures_reject_read_write_access_and_unknown_formats(self):
        with self.assertRaisesRegex(RuntimeError, 'write-only'):
            raster_interface(self.texture_fixture('compute', access='readWrite'), 'compute')
        for texel_format in (None, 'r32f', 'rgba8_snorm'):
            with self.assertRaisesRegex(RuntimeError, 'format'):
                raster_interface(self.texture_fixture('compute', texel_format=texel_format), 'compute')
        document = self.texture_fixture('compute')
        document['parameters'][0]['type']['resultType'] = {'kind': 'scalar', 'scalarType': 'float32'}
        with self.assertRaisesRegex(RuntimeError, 'float4'):
            raster_interface(document, 'compute')

    def test_metal_storage_textures_use_the_authored_slot(self):
        from compile_raster import metal_storage_texture_slots, normalize_metal_storage_textures
        document = self.texture_fixture('compute', metal=True)
        with self.assertRaisesRegex(RuntimeError, 'authored descriptor slot'):
            raster_interface(document, 'compute', metal=True)
        slots = metal_storage_texture_slots(self.texture_fixture('compute'))
        self.assertEqual(slots, {'image': 2})
        interface = raster_interface(document, 'compute', metal=True, storage_slots=slots)
        self.assertEqual(interface['entries'][0]['binding'], 2)
        code = '[[kernel]] void Main(texture2d<float, access::write> image_0 [[texture(0)]])'
        self.assertIn('[[texture(2)]]', normalize_metal_storage_textures(code, interface, document))
        with self.assertRaisesRegex(RuntimeError, 'missing or ambiguous'):
            normalize_metal_storage_textures(code.replace('access::write', 'access::read'), interface, document)

    def test_metal_usage_ignores_zero_count_categories(self):
        from compile_raster import raster_interface_usage
        document = {'entryPoints': [{'stage': 'fragment', 'bindings': [
            {'name': 'buffer', 'bindings': [{'kind': 'constantBuffer', 'index': 0, 'used': 0},
                                            {'kind': 'shaderResource', 'index': 0, 'count': 0, 'used': 1}]},
            {'name': 'image', 'bindings': [{'kind': 'shaderResource', 'index': 0, 'used': 1}]}]}]}
        self.assertEqual(raster_interface_usage(document, 'fragment'), {'image'})


class WgslFiniteConstantTests(unittest.TestCase):
    """Dawn rejects a constant bitcast to a non-finite f32; the build rejects it before a browser does."""

    # The FoundationMath DecodeSrgb line that made the browser editor's SDR composite fail.
    CONSTANT_NAN = '        return (bitcast<f32>((u32(2143289344))));\n'

    def test_constant_non_finite_bitcasts_are_rejected(self):
        from compile_shader import verify_wgsl_finite_constants
        for code in (self.CONSTANT_NAN, 'let x = bitcast<f32>(0x7f800000u);', 'let x = bitcast<f32>(4286578688u);',
                     'let x = bitcast<f32>(i32(-4194304));'):
            with self.assertRaisesRegex(RuntimeError, 'constant non-finite float bitcast'):
                verify_wgsl_finite_constants(code)
        with self.assertRaisesRegex(RuntimeError, 'constant non-finite float bitcast'):
            wgsl_contract(self.CONSTANT_NAN, {'inputs': [], 'entries': []}, 'fragment')

    def test_finite_and_runtime_bitcasts_are_kept(self):
        from compile_shader import verify_wgsl_finite_constants
        for code in ('let x = bitcast<f32>((u32(254)));', 'let x = bitcast<f32>(0x7f7fffffu);',
                     'return (bitcast<f32>((((bitcast<u32>((value_1))) | (u32(2143289344))))));',
                     'let x = bitcast<f32>(bits_0);',
                     'Results_0[i_0] = vec4<f32>((bitcast<f32>(((u32(2143289344) | (((i_0 & (u32(0))))))))), 0.0f);'):
            self.assertEqual(verify_wgsl_finite_constants(code), code)

    def test_pinned_slang_emits_foundation_srgb_decode_for_webgpu(self):
        compiler = ROOT / 'out/shader-tools/slang/bin/slangc'
        if compiler.is_file() is False:
            self.skipTest('the pinned slangc is not installed in this checkout')
        from compile_shader import run, verify_wgsl_finite_constants
        import tempfile
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            source = root / 'decode.slang'
            source.write_text('#include "math.slang"\ncbuffer Parameters { float4 encoded; };\n'
                              '[shader("fragment")]\nfloat4 Main() : SV_Target\n'
                              '{\n    return float4(DecodeSrgb(encoded.x), 0, 0, 1);\n}\n')
            artifact = root / 'decode.wgsl'
            run([str(compiler), str(source), '-I', str(ROOT / 'modules/foundation/math/shaders'), '-target', 'wgsl',
                 '-profile', 'sm_6_0', '-entry', 'Main', '-stage', 'fragment', '-o', str(artifact)])
            code = artifact.read_text()
        self.assertIn('bitcast<f32>', code)
        verify_wgsl_finite_constants(code)


class GlslEsDerivativeTests(unittest.TestCase):
    """WebGL renders bottom-up, so every GLSL ES path must reverse `ddy` and no other target may."""

    SOURCE = '''#include "renderer_shadow_depth.slang"
struct Varying { float4 Position : SV_Position; float Depth : TEXCOORD0; };
[shader("vertex")] Varying VertexMain(uint index : SV_VulkanVertexID)
{
    float2 uv = float2(index & 1, index >> 1) * 2;
    Varying output = { float4(uv * 2 - 1, 0, 1), uv.y };
    return output;
}
[shader("fragment")] float4 FragmentMain(Varying input) : SV_Target { return EncodeShadowDepth(input.Depth); }
'''

    def test_only_the_vertical_derivative_operand_is_negated(self):
        from compile_shader import reverse_vertical_derivatives
        header = (0x07230203, 0x00010300, 0, 20, 0)
        horizontal, vertical, width = (4 << 16 | 207, 2, 10, 5), (4 << 16 | 208, 2, 11, 5), (4 << 16 | 209, 2, 12, 5)

        def pack(*instructions):
            return struct.pack('<%dI' % (5 + 4 * len(instructions)), *header, *sum(instructions, ()))

        unchanged = pack(horizontal, width)
        self.assertEqual(reverse_vertical_derivatives(unchanged), unchanged)
        reversed_module = reverse_vertical_derivatives(pack(horizontal, vertical, width))
        words = struct.unpack('<%dI' % (len(reversed_module) // 4), reversed_module)
        self.assertEqual(words, (0x07230203, 0x00010300, 0, 21, 0, *horizontal,
                                 4 << 16 | 127, 2, 20, 5, 4 << 16 | 208, 2, 11, 20, *width))
        with self.assertRaisesRegex(RuntimeError, 'truncated'):
            reverse_vertical_derivatives(unchanged[:-2])

    def test_every_translation_path_reverses_the_shadow_slope(self):
        import re
        import tempfile
        tools = ROOT / 'out/shader-tools'
        compiler, validator = tools / 'slang/bin/slangc', tools / 'spirv-tools/usr/bin/spirv-val'
        translator = tools / 'spirv-cross/bin/spirv-cross'
        if not all(tool.is_file() for tool in (compiler, validator, translator)):
            self.skipTest('requires the pinned Linux shader tools')
        from compile_graph_stage import translate_glsl
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            source = output / 'slope.slang'
            source.write_text(self.SOURCE)
            command = [sys.executable, str(ROOT / 'cmake/shaders/compile_shader.py'), '--raster',
                       '--name', 'slope', '--source', str(source), '--output', str(output),
                       '--vertex', 'VertexMain', '--fragment', 'FragmentMain', '--compiler', str(compiler),
                       '--validator', str(validator), '--lock', str(ROOT / 'config/shader_toolchain.json'),
                       '--spirv-cross', str(translator), '--spirv-cross-lock', str(ROOT / 'config/spirv_cross_toolchain.json'),
                       '--include', str(ROOT / 'modules/graphics/renderer/shaders'),
                       '--include', str(ROOT / 'modules/graphics/renderer/include/ludus/graphics/renderer/detail')]
            subprocess.run(command, check=True)
            raster = (output / 'slope.fragment.essl').read_text()
            (output / 'fullscreen').mkdir()
            source.write_text(self.SOURCE.replace('EncodeShadowDepth(input.Depth)', 'EncodeShadowDepth(input.Depth * scale.x)')
                              + 'cbuffer Settings : register(b0) { float4 scale; };\n')
            command.remove('--raster')
            command[command.index('--output') + 1] = str(output / 'fullscreen')
            subprocess.run(command, check=True)
            fullscreen = (output / 'fullscreen/slope.fragment.essl').read_text()
            module = output / 'slope.fragment.spv'
            original = module.read_bytes()
            subprocess.run([str(validator), '--target-env', 'vulkan1.1', str(output / 'slope.fragment.glsl-es.spv')], check=True)
            graph, _, _ = translate_glsl(str(translator), module, output / 'artifact.essl', 'fragment')
            for code in (raster, fullscreen, graph):
                self.assertEqual(len(re.findall(r'\bdFdx\(\w', code)), 1)
                self.assertEqual(re.findall(r'\bdFdy\(.', code), ['dFdy(-'])
            # The Vulkan module and the WGSL keep the authored derivative.
            self.assertEqual(module.read_bytes(), original)
            self.assertNotEqual(original, (output / 'slope.fragment.glsl-es.spv').read_bytes())
            direct = subprocess.run([str(translator), str(module), '--version', '300', '--es'], check=True, capture_output=True, text=True)
            self.assertNotIn('dFdy(-', direct.stdout)
            wgsl = (output / 'slope.fragment.wgsl').read_text()
            self.assertIn('dpdy(', wgsl)
            self.assertNotRegex(wgsl, r'dpdy\(+-')


class NativeFloat64ShaderTests(unittest.TestCase):
    def test_native_profile_builds_only_spirv_and_preserves_arithmetic_width(self):
        import tempfile
        compiler = ROOT / 'out/shader-tools/slang/bin/slangc'
        validator = ROOT / 'out/shader-tools/spirv-tools/usr/bin/spirv-val'
        if not compiler.is_file() or not validator.is_file():
            self.skipTest('requires the pinned Linux shader tools')
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            source = output / 'test.slang'
            source.write_text('''#include "complex.slang"
RWStructuredBuffer<uint4> Data;
[numthreads(1,1,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint4 words = Data[id.x];
    Complex64 z = MakeComplex64(asdouble(words.x, words.y), asdouble(words.z, words.w));
    Complex64 result = AddComplex64(ComputeComplexExponential64(z), ComputeComplexSquareRoot64(z));
    asuint(result.Real, words.x, words.y);
    asuint(result.Imaginary, words.z, words.w);
    Data[id.x] = words;
}
''')
            command = [sys.executable, str(ROOT / 'cmake/shaders/compile_shader.py'),
                       '--name', 'probe', '--source', str(source), '--output', str(output),
                       '--compute', 'Main', '--native-float64', '--compiler', str(compiler),
                       '--validator', str(validator), '--lock', str(ROOT / 'config/shader_toolchain.json'),
                       '--include', str(ROOT / 'modules/foundation/math/shaders')]
            subprocess.run(command, check=True)
            manifest = json.loads((output / 'manifest.json').read_text())
            self.assertEqual(list(manifest['interfaces']), ['spirv_compute'])
            self.assertNotIn('WgslCompute', (output / 'probe.h').read_text())
            binary = (output / 'probe.compute.spv').read_bytes()
            words = struct.unpack(f'<{len(binary) // 4}I', binary)
            # The driver ran spirv-val. Walk instruction boundaries after the five-word header.
            widths = set()
            offset = 5
            while offset < len(words):
                size, opcode = divmod(words[offset], 1 << 16)
                self.assertGreater(size, 0)
                if opcode == 22:  # OpTypeFloat
                    widths.add(words[offset + 2])
                offset += size
            self.assertEqual(widths, {64})
            metal = subprocess.run([*command, '--metal'], capture_output=True, text=True)
            self.assertNotEqual(metal.returncode, 0)
            self.assertIn('float32/Complex32', metal.stderr)


if __name__ == "__main__":
    unittest.main()
