"""CPU6 plan invariants and clean SDK consumer. Run the latter with the installed CLI on PATH."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from ludus_tools.errors import ToolingError
from ludus_tools import render_graph_controls as controls
from ludus_tools import render_graph_executors as executors
from ludus_tools.render_graph_cpu_run import (_configure_command, _resource, prepare_editor_frame, run_graph,
                                              select_frame)


class SelectedFrameTests(unittest.TestCase):
    def test_executor_and_cpu_agree_on_fixed_and_view_scaled_buffer_capacity(self):
        fixed = {'type': 'Buffer', 'format': 'Bytes', 'extent': [196608, 1], 'bytes_per_pixel': 32, 'samples': 1}
        operation = {'persistent_buffers': [{'resource': 'hits', 'input_version': 0, 'output_version': 1}]}
        view = (191, 127)
        for resource, expected in ((fixed, 196608), (dict(fixed, view_scale=[1, 2]), 96 * 64 * 32),
                                   (dict(fixed, view_scale=[1, 1]), 191 * 127 * 32)):
            with self.subTest(resource=resource):
                plan = {'resources': {'hits': resource}}
                self.assertEqual(executors._limits(plan, operation, view), (0, expected))
                self.assertEqual(_resource('hits', resource, view)['buffer_bytes'], expected)

    def test_schedule_separates_persistent_slots_from_host_imports(self):
        operation = {'id': 'trace', 'kind': 'RayTracing', 'dependencies': [],
                     'persistent_buffers': [{'resource': 'history', 'input_version': 0, 'output_version': 1}],
                     'external_inputs': [{'resource': 'scene'}]}
        resource = {'type': 'Buffer', 'format': 'Bytes', 'extent': [512, 1], 'initialized': True}
        plan = {'configuration': 'Default', 'roots': [], 'passes': [operation],
                'resources': {'history': resource, 'scene': dict(resource, imported=True)}}
        description = {'view': (4, 4), 'passes': [{'node': 'trace'}], 'plan': plan}
        lines = list(executors._topology(description, {}))
        self.assertIn('true, false, true, GRAPH_ABSENT', next(line for line in lines if '"history"' in line))
        self.assertIn('true, true, false, GRAPH_ABSENT', next(line for line in lines if '"scene"' in line))

    def test_capture_controls_reject_implicit_fallback_and_freeze_replay(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'execution.json'
            policy = {'allowed': ['cpu', 'gpu:0'], 'placement': 'automatic', 'schedule': 'concurrent',
                      'pins': [{'pass': 'Main/output', 'executor': 'gpu:0'}]}

            def read(**changes):
                path.write_text(json.dumps({**policy, **changes}), encoding='utf-8')
                return controls.read_controls(path)

            self.assertEqual(read()['adapters'], [0])
            self.assertEqual(read()['pins'], [{'name': 'Main/output', 'group': False, 'owner': 1}])
            for changes in ({'allowed': ['cpu']}, {'allowed': ['gpu:0']}, {'allowed': ['cpu', 'gpu:1', 'gpu:1']},
                            {'schedule': 'any'}, {'placement': 'single'}, {'placement': 'fastest'},
                            {'digest': [0] * 32}, {'pins': [{'executor': 'cpu'}]}, {'allow': []}):
                with self.subTest(**changes), self.assertRaises(ToolingError):
                    read(**changes)
            replay = read(digest=[1] * 32, passes=[{'pass': 'Main/output', 'owner': 1}])
            self.assertEqual(replay['placement'], 'explicit')
            self.assertEqual(replay['expected'], [1] * 32)
            self.assertEqual(replay['pins'], read()['pins'])
            path.write_text('{"allowed":["cpu"],"allowed":["cpu"]}', encoding='utf-8')
            with self.assertRaisesRegex(ToolingError, 'duplicate'):
                controls.read_controls(path)

    def test_no_implicit_executor_or_native_trust(self):
        for executor, trusted in [('auto', True), ('cpu', False)]:
            with self.assertRaises(ToolingError):
                run_graph('missing', 'unused', executor=executor, trust_source=trusted, sdk='', compiler='')

    def test_editor_only_compiles_trusted_source_in_a_new_tree(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'host'
            with self.assertRaisesRegex(ToolingError, 'trust'):
                prepare_editor_frame('missing', output, width=1, height=1, trust_source=False)
            self.assertFalse(output.exists())
            output.mkdir()
            with self.assertRaisesRegex(ToolingError, 'fresh private'):
                prepare_editor_frame('missing', output, width=1, height=1, trust_source=True)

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
    def test_sdk_executor_header_admits_an_authenticated_starter_without_a_gpu(self):
        sdk = Path(os.environ['LUDUS_CPU_SDK']).resolve()
        compiler = os.environ.get('LUDUS_SLANG_COMPILER') or shutil.which('slangc')
        cli = shutil.which('ludus')
        self.assertTrue(cli and compiler)
        environment = dict(os.environ, VK_DRIVER_FILES='missing-driver.json', VK_ICD_FILENAMES='missing-driver.json')
        for key in ('PYTHONPATH', 'CMAKE_PREFIX_PATH', 'CONAN_HOME', 'DISPLAY', 'WAYLAND_DISPLAY'):
            environment.pop(key, None)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)

            def run(*arguments):
                result = subprocess.run(arguments, cwd=root, env=environment, text=True, capture_output=True, timeout=300)
                self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

            run(cli, 'render-graph', 'new', 'starter', '--template', 'secondary-ray-starter', '--renderer-static',
                '--output', 'offscreen', '--profiles', 'spirv')
            # Load the SDK's own tools in an isolated interpreter. No imports from the source checkout.
            # Optimized Python drops assert statements, so the script raises explicit errors.
            run(sys.executable, '-O', '-I', '-c', """
import os
from pathlib import Path
import sys
sdk = Path(sys.argv[1])
tools = sdk / 'lib/cmake/Ludus'
sys.path.insert(0, str(tools / 'render_graph'))
from ludus_tools import render_graph_cpu as cpu, render_graph_executors as executors
from ludus_tools.render_graph_cpu_run import select_frame
from ludus_tools.errors import ToolingError
def require(condition, message):
    if not condition:
        raise SystemExit(message)
manifest = Path('starter/main.lushader.json')
options = dict(helper=tools / 'shaders', compiler=Path(sys.argv[2]),
               luslc=sdk / 'bin' / ('luslc.exe' if os.name == 'nt' else 'luslc'))
generation = cpu.build_cpu_package(manifest, Path('host'), **options)['package']
key = os.urandom(32)
cpu.sign_cpu_package(generation, key_id='test', signing_key=key)
description = executors.describe_executor_plan(manifest, view=(32, 24), cpu_package=generation,
    trust_policy={'mode': 'authenticated', 'trusted_keys': {'test': key}}, **options)
Path('selected_graph.hpp').write_text(executors.executor_header(description), encoding='utf-8')
node = next(row['node'] for row in description['passes'] if row['programs'])
stage = cpu.build_cpu_package(manifest, Path('host'), stage_nodes=[node], **options)['package']
cpu.sign_cpu_package(stage, key_id='test', signing_key=key)
subset = executors.describe_executor_plan(manifest, view=(32, 24), cpu_package=stage,
    trust_policy={'mode': 'authenticated', 'trusted_keys': {'test': key}}, **options)
admitted = [row['node'] for row in subset['passes'] if row['cpu_artifact'] and 'fused_with' not in row]
require(admitted == [node], f'stage package admitted {admitted} instead of {node}')
require(cpu.resolve_cpu_generation('host') == Path(generation).resolve(), 'stage package replaced the CPU frame')
try:
    select_frame(cpu.verify_cpu_package(stage), 32, 24)
except ToolingError as error:
    require('rebuild the selected CPU package' in str(error), f'unexpected rejection: {error}')
else:
    raise SystemExit('A partial stage set was accepted as a CPU frame')
""", str(sdk), compiler)
            (root / 'CMakeLists.txt').write_text("""cmake_minimum_required(VERSION 3.29)
project(ExecutorConsumer LANGUAGES CXX)
find_package(Ludus CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_compile_features(consumer PRIVATE cxx_std_23)
set_target_properties(consumer PROPERTIES CXX_EXTENSIONS OFF COMPILE_WARNING_AS_ERROR ON)
target_link_libraries(consumer PRIVATE Ludus::GraphicsRenderer)
""", encoding='utf-8')
            (root / 'main.cpp').write_text("""#include "selected_graph.hpp"
#include <ludus/graphics/renderer/graph_execution.hpp>

int main()
{
    using namespace ludus::graphics::renderer;
    GraphEligibility result;
    const GraphEligibilityStatus status = DescribeGraphExecutors(selected_graph::PLAN, {.IsCpuAllowed = true}, result);
    if (status != GraphEligibilityStatus::Ready || result.ExecutorCount != 1 ||
        result.Executors[0].IsCpu == false || result.PassCount != selected_graph::PASS_COUNT)
    {
        return 1;
    }
    const GraphOwnerLimits owner{.Generation = 1, .Bytes = 1024 * 1024 * 1024};
    const GraphScheduleRequest request{.Frame = {1, 1, 1, true}, .DefaultOwner = 0, .Owners = {&owner, 1}};
    GraphSchedule schedule;
    GraphPlacementReport report;
    GraphExecutionRequest controls;
    controls.Allowed.IsCpuAllowed = true;
    controls.Schedule = request;
    if (PlanGraphExecution(selected_graph::PLAN, selected_graph::TOPOLOGY, controls, schedule, report) == false ||
        schedule.Peak.Staging != 0 || schedule.Order.GetSize() != result.PassCount)
    {
        return 2;
    }
    constexpr ludus::foundation::usize REPORT_CAPACITY = 65536;
    ludus::foundation::StaticArray<ludus::foundation::uint8, REPORT_CAPACITY> bytes{};
    ludus::foundation::usize length = 0;
    if (WriteGraphExecution(selected_graph::TOPOLOGY, controls, schedule, report, bytes, length) == false || length == 0)
    {
        return 4;
    }
    controls.Placement = GraphPlacement::Explicit;
    controls.Expected = schedule.Digest;
    if (PlanGraphExecution(selected_graph::PLAN, selected_graph::TOPOLOGY, controls, schedule, report) == false)
    {
        return 5;
    }
    for (ludus::foundation::usize index = 0; index < result.PassCount; ++index)
    {
        if (schedule.Order[index] != index || schedule.Passes[index].Owner != 0)
        {
            return 3;
        }
    }
    return 0;
}
""", encoding='utf-8')
            run(*_configure_command('.', sdk / 'lib/cmake/Ludus', build='build'))
            run('cmake', '--build', 'build')
            run(str(root / 'build' / ('consumer.exe' if os.name == 'nt' else 'consumer')))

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
            policy = root / 'controls.json'
            policy.write_text(json.dumps({'allowed': ['cpu'], 'placement': 'automatic', 'schedule': 'concurrent',
                                          'pins': [{'pass': 'Main/output', 'executor': 'cpu'}]}), encoding='utf-8')
            selected = [*options[2:], '--trust-source', '--execution']
            command('run', manifest, 'inspection', *selected, policy, '--validate-only')
            report = root / 'inspection/execution.json'
            self.assertEqual(list(report.parent.iterdir()), [report])
            assignment = json.loads(report.read_bytes())
            self.assertEqual(assignment['schedule'], 'concurrent')
            self.assertEqual(assignment['allowed'], ['cpu'])
            self.assertEqual(assignment['staging_bytes'], 0)
            self.assertTrue(assignment['targets'][0]['cpu'])
            self.assertTrue(assignment['automatic']['trials'])
            self.assertTrue(any(item['waits'] for item in assignment['passes']))
            self.assertTrue(all(item['route'] == 'local' for item in assignment['copies']))
            command('run', manifest, 'replay', *selected, report)
            replay = json.loads((root / 'replay/execution.json').read_bytes())
            self.assertEqual(replay['digest'], assignment['digest'])
            for raw in (root / 'raw').glob('*/*.raw'):
                self.assertEqual(raw.read_bytes(), (root / 'replay' / raw.relative_to(root / 'raw')).read_bytes())
            policy.write_text(json.dumps({'allowed': ['cpu', 'gpu:999'], 'placement': 'explicit',
                                          'pins': [{'pass': 'Main/output', 'executor': 'gpu:999'}]}), encoding='utf-8')
            command('run', manifest, 'unavailable', *selected, policy, success=False)
            self.assertFalse((root / 'unavailable').exists())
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
