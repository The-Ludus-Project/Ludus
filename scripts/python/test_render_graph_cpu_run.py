"""CPU6 plan invariants and clean SDK consumer. Run the latter with the installed CLI on PATH."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

from ludus_tools.errors import ToolingError
from ludus_tools.render_graph_cpu_run import _configure_command, run_graph, select_frame


class SelectedFrameTests(unittest.TestCase):
    def test_no_implicit_executor_or_native_trust(self):
        for executor, trusted in [('auto', True), ('cpu', False)]:
            with self.assertRaises(ToolingError):
                run_graph('missing', 'unused', executor=executor, trust_source=trusted, sdk='', compiler='')

    def test_serial_position_does_not_replace_semantic_edges(self):
        target = {'format': 'RGBA16Float', 'extent': [4, 4], 'samples': 1}
        producer = {'node': 'trace', 'dependencies': [], 'kind': 'RayTracing',
                    'ray': {'kernel': 'main', 'buffers': [], 'scene_data': 1},
                    'attachments': {'color': {'resource': 'image', 'load': 'Clear',
                                              'input_version': 0, 'output_version': 1}}}
        export = {'node': 'save', 'kind': 'Export', 'resource': 'image', 'version': 1, 'dependencies': ['trace']}
        plan = {'target': 'cpu', 'programs': [{'id': 'main'}], 'passes': [producer, export],
                'resources': {'image': target}, 'roots': [dict(export, id='save')]}
        resources, operations, outputs = select_frame(plan, 8, 8)
        self.assertEqual(outputs[0]['bytes'], 4 * 4 * 8)
        self.assertTrue(resources[0]['exported'])
        self.assertEqual(operations[0]['color'], 0)
        self.assertEqual(operations[0]['ray']['scene_data'], 1)
        for mask in (0, 2, 9):
            invalid = dict(producer, ray=dict(producer['ray'], scene_data=mask))
            with self.subTest(mask=mask), self.assertRaises(ToolingError):
                select_frame(dict(plan, passes=[invalid, export]), 8, 8)
        for invalid in (dict(export, dependencies=[]), dict(export, version=0), dict(export, kind='Present')):
            with self.subTest(invalid=invalid), self.assertRaises(ToolingError):
                select_frame(dict(plan, passes=[producer, invalid]), 8, 8)
        for invalid in (dict(target, imported=True), dict(target, samples=4)):
            with self.assertRaises(ToolingError):
                select_frame(dict(plan, resources={'image': invalid}), 8, 8)


class CaptureHostTests(unittest.TestCase):
    def test_windows_selects_the_sdk_compiler(self):
        windows = _configure_command('host', 'sdk', os_name='nt', find=lambda name: name)
        self.assertIn('-DCMAKE_CXX_COMPILER=cl.exe', windows)
        with self.assertRaisesRegex(ToolingError, 'x64 Native Tools Command Prompt'):
            _configure_command('host', 'sdk', os_name='nt', find=lambda name: None)
        other = _configure_command('host', 'sdk', os_name='posix', find=lambda name: None)
        self.assertFalse([option for option in other if 'CMAKE_CXX_COMPILER' in option])


@unittest.skipUnless(os.environ.get('LUDUS_CPU_SDK'), 'set LUDUS_CPU_SDK and put the installed ludus on PATH')
class InstalledCaptureTests(unittest.TestCase):
    def test_secondary_ray_starter_and_display_nodes(self):
        sdk = Path(os.environ['LUDUS_CPU_SDK']).resolve()
        compiler = os.environ.get('LUDUS_SLANG_COMPILER') or shutil.which('slangc')
        cli = shutil.which('ludus')
        self.assertTrue(cli and compiler)
        environment = dict(os.environ, VK_DRIVER_FILES='missing-driver.json', VK_ICD_FILENAMES='missing-driver.json')
        for key in ('PYTHONPATH', 'CMAKE_PREFIX_PATH', 'CONAN_HOME', 'DISPLAY', 'WAYLAND_DISPLAY'):
            environment.pop(key, None)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)

            def command(*arguments, success=True):
                result = subprocess.run([cli, 'render-graph', *arguments], cwd=root, env=environment,
                                        text=True, capture_output=True, timeout=300)
                self.assertEqual(result.returncode == 0, success, result.stderr + result.stdout)

            command('new', 'starter', '--template', 'secondary-ray-starter', '--renderer-static',
                    '--output', 'offscreen', '--profiles', 'spirv')
            manifest = 'starter/main.lushader.json'
            options = ['--executor', 'cpu', '--sdk', sdk, '--compiler', compiler,
                       '--frames', '3', '--reset-at', '3', '--width', '32', '--height', '24']
            command('run', manifest, 'untrusted', *options, success=False)
            self.assertFalse((root / 'untrusted').exists())

            def capture(name, center):
                command('run', manifest, name, *options, '--trust-source')
                info = json.loads((root / name / 'capture.json').read_text(encoding='utf-8'))
                self.assertEqual(info['executor'], 'cpu')
                self.assertEqual(info['traversals'], ['ComputeBvh'])
                self.assertEqual(info['passes'][1]['dependencies'], [info['passes'][0]['node']])
                expected = {'Main/output': (center, bytes([0, 0, 0, 255])),
                            'Main/visibilityOutput': (bytes([0, 0, 0, 1]), bytes(4)),
                            'Main/depthOutput': (struct.pack('<f', 0.5), struct.pack('<f', 1.0))}
                self.assertCountEqual([item['id'] for item in info['outputs']], expected)
                for item in info['outputs']:
                    frames = [(root / name / str(frame) / item['file']).read_bytes() for frame in (1, 2, 3)]
                    self.assertEqual(frames, [frames[0]] * 3)
                    self.assertEqual(len(frames[0]), 32 * 24 * 4)
                    start = (12 * 32 + 16) * 4
                    self.assertEqual((frames[0][start:start + 4], frames[0][:4]), expected[item['id']])

            # The unmodified starter visualizes the geometric normal of a triangle facing +Z.
            capture('raw', bytes([128, 128, 255, 255]))
            asset = root / 'starter/main.lurender.json'
            document = json.loads(asset.read_text(encoding='utf-8'))
            configuration = document['configurations'][0]
            configuration['nodes'].extend([{'id': 'mean', 'kind': 'Accumulate', 'samples': 2},
                                           {'id': 'display', 'kind': 'ToneMap', 'exposure': 1}])
            edge = next(edge for edge in configuration['edges'] if edge['to'] == 'output.texture')
            configuration['edges'].extend([{'from': edge['from'], 'to': 'mean.color'},
                                           {'from': 'mean.color', 'to': 'display.color'}])
            edge['from'] = 'display.color'
            asset.write_text(json.dumps(document), encoding='utf-8')
            # Reinhard maps (0.5, 0.5, 1) to (1/3, 1/3, 1/2) before sRGB encoding.
            capture('display', bytes([156, 156, 188, 255]))
            command('new', 'hardware', '--template', 'visibility-secondary-rays', '--renderer-static',
                    '--output', 'offscreen', '--profiles', 'spirv')
            command('run', 'hardware/main.lushader.json', 'unsupported', *options, '--trust-source', success=False)
            self.assertFalse((root / 'unsupported').exists())


if __name__ == '__main__':
    unittest.main()
