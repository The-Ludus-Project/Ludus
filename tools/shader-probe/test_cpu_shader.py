"""Run only the repository's trusted CPU shader fixtures. See docs/development/tools/shader-probe.md."""
import argparse
import ctypes as native
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from cpu_shader import ROOT, bind, invoke, prepare_raster, stage_adapter

PROBE = ROOT / 'tools/shader-probe'
SDK = ROOT / 'tests/sdk_consumer'
MATH = ROOT / 'modules/foundation/math/shaders'
SHARED = ROOT / 'modules/graphics/renderer/tests/lusl_shared_memory'
Float2 = native.c_float * 2
Float3 = native.c_float * 3
Float4 = native.c_float * 4
Double2 = native.c_double * 2


class RendererStatic(native.Structure):
    _fields_ = [('PositionMesh', Float3), ('MeshToClipRow0', Float4), ('MeshToClipRow1', Float4),
                ('MeshToClipRow2', Float4), ('MeshToClipRow3', Float4), ('Color', Float4)]


class RasterVarying(native.Structure):
    _fields_ = [('PositionClip', Float4), ('Color', Float4)]


class Material(native.Structure):
    _fields_ = [('Tint', Float3), ('Gain', native.c_float)]


class CpuShaderTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.output = Path(directory.name)

    def lower(self, source):
        output = self.output / (source.stem + '.slang')
        subprocess.run([sys.executable, ROOT / 'cmake/shaders/lower_lusl.py', '--luslc', LUSLC,
                        '--root', source.parent, '--source', source.name, '--name', source.stem,
                        '--include-directory', MATH, '--output', output, '--slots', output.with_suffix('.h'),
                        '--depfile', output.with_suffix('.d')], check=True, timeout=120)
        return output

    def test_existing_sdk_compaction(self):
        source = self.lower(SDK / 'shaders/cull.lusl')
        candidates = (Float2 * 4)((0, 1), (2, 3), (-0.75, 5), (-1, 7))
        visible = (Float2 * 4)()
        arguments = (native.c_uint32 * 5)(9, 9, 9, 9, 9)
        invoke(SLANGC, source, 'ComputeMain', {'candidates': (candidates, 'read'),
                                               'visible': (visible, 'readWrite'),
                                               'arguments': (arguments, 'readWrite')})
        self.assertEqual(list(arguments), [6, 2, 0, 0, 0])
        self.assertEqual([list(value) for value in visible], [[0, 1], [-0.75, 5], [0, 0], [0, 0]])

    def test_binary64_and_disjoint_dispatch_ranges(self):
        source = self.lower(PROBE / 'precision.lusl')
        # (x + iy)(1 + i) = (x - y) + i(x + y). Binary32 loses the first residual.
        residual = 2.0 ** -40
        samples = (Double2 * 6)((1 + residual, 1), (2, 1), (-1, 3), (0, -2), (5, 6), (4, 3))
        products = (Double2 * 6)()
        resources = {'samples': (samples, 'read'), 'products': (products, 'readWrite')}
        with self.assertRaisesRegex(ValueError, 'ComputeMain'):
            invoke(SLANGC, source, 'ComputeMain', resources, width=2, ranges=((0, 1), (3, 4)))
        self.assertEqual([list(value) for value in products], [[0, 0]] * 6)
        for target in ('host-callable', 'shader-sharedlib'):
            native.memset(native.addressof(products), 0, native.sizeof(products))
            reflection = invoke(SLANGC, source, 'ComputeMain', resources, width=2, target=target,
                                ranges=((2, 3), (0, 1)))
            self.assertEqual([list(value) for value in products],
                             [[residual, 2 + residual], [1, 3], [0, 0], [0, 0], [-1, 11], [1, 7]], target)
        for key, value in (('offset', 0), ('size', 8)):
            with self.subTest(key=key):
                invalid = json.loads(reflection.read_text())
                for items in (invalid['parameters'], invalid['entryPoints'][0]['bindings']):
                    items[1]['binding'][key] = value
                with self.assertRaisesRegex(ValueError, 'products'):
                    bind(invalid, 'ComputeMain', 2, resources)
        for replacement in (((Float2 * 6)(), 'readWrite'), (products, 'read')):
            with self.assertRaisesRegex(ValueError, 'products'):
                bind(json.loads(reflection.read_text()), 'ComputeMain', 2, dict(resources, products=replacement))

    def test_graph_stage_bodies(self):
        for package in ('bound', 'bound_lusl'):
            with self.subTest(package=package):
                root = self.output / package
                shutil.copytree(SDK / 'rg2' / package, root)
                manifest = root / 'main.lushader.json'
                # Expand the SDK template exactly as for a Vulkan consumer. No GPU compiler runs.
                manifest.write_text((root / 'main.lushader.json.in').read_text().replace(
                    '@RG2_TEST_PROFILES@', '["spirv"]'))
                stages = prepare_raster(manifest, self.output, LUSLC, self.output / (package + '-stages'))
                vertices = (RendererStatic * 2)()
                for index, vertex in enumerate(vertices):
                    vertex.PositionMesh = Float3(index, 2, 3)
                    vertex.MeshToClipRow0 = Float4(2, 0, 0, -1)
                    vertex.MeshToClipRow1 = Float4(0, 0.25, 0, 0)
                    vertex.MeshToClipRow2 = Float4(0, 0, 0.25, 0)
                    vertex.MeshToClipRow3 = Float4(0, 0, 0, 1)
                    vertex.Color = Float4(1, index, 0, 1)
                varying = (RasterVarying * 2)()
                invoke(SLANGC, stages['vertex'], 'EvaluateStage',
                       {'inputValues': (vertices, 'read'), 'outputValues': (varying, 'readWrite')},
                       ranges=((0, 2),))
                for index, item in enumerate(varying):
                    self.assertEqual(list(item.PositionClip), [2 * index - 1, 0.5, 0.75, 1])
                    self.assertEqual(list(item.Color), [1, index, 0, 1])
                # Feed values directly. Coverage and interpolation belong to the rasterizer.
                colors = (Float4 * 2)()
                material = Material(Float3(1, 0.5, 0.25), 0.5)
                invoke(SLANGC, stages['fragment'], 'EvaluateStage',
                       {'material': (material, 'constant'), 'inputValues': (varying, 'read'),
                        'outputValues': (colors, 'readWrite')}, ranges=((0, 2),))
                self.assertEqual([list(value) for value in colors], [[0.5, 0.25, 0.125, 1]] * 2)

    def test_unsupported_stages_do_not_get_color_wrappers(self):
        for stage, output in (('fragment', 'Depth'), ('compute', 'Radiance')):
            with self.assertRaisesRegex(ValueError, 'Other'):
                stage_adapter({'id': 'Other', 'stage': stage, 'output': output}, {})

    def test_group_operations_fail_compilation(self):
        for name in ('barriers', 'atomics'):
            with self.subTest(name=name):
                source = self.lower(SHARED / (name + '.lusl'))
                result = subprocess.run([SLANGC, source, '-entry', 'Main', '-stage', 'compute',
                                         '-target', 'host-callable', '-o', source.with_suffix('.so')],
                                        text=True, capture_output=True, timeout=120)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('error 36107', result.stderr)
                self.assertIn(name + '.lusl', result.stderr)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--slangc', type=Path, required=True)
    parser.add_argument('--luslc', type=Path, required=True)
    args = parser.parse_args()
    SLANGC = args.slangc.resolve(strict=True)
    LUSLC = args.luslc.resolve(strict=True)
    version = subprocess.check_output([SLANGC, '-version'], stderr=subprocess.STDOUT, text=True).strip()
    pin = json.loads((ROOT / 'config/shader_toolchain.json').read_text())['slang']['version']
    if version != pin:
        parser.error(f'Expected Slang {pin}, found {version}. Run scripts/shader-probe bootstrap.')
    unittest.main(argv=[sys.argv[0]], verbosity=2)
