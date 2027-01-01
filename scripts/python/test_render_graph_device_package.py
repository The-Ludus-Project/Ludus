"""Play on Device preparation (#3610): frozen inputs, target admission, staleness and publication.

The Editor's World capture, the shader build and the platform Metal compiler are replaced by small
fakes that derive their outputs from the frozen inputs, so each change can be traced to the package
without shader tools. The `LUDUS_DEVICE_*` case runs the real Editor, build and compiler when set.
"""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import device_frame_compare  # noqa: E402
from ludus_tools import cli, device_package, render_graph, render_graph_build as build  # noqa: E402
from ludus_tools import render_graph_bindings as bindings  # noqa: E402
from ludus_tools.errors import ToolingError  # noqa: E402

CAMERA = {'eye': [3, 2, 4], 'target': [0, 0.5, 0], 'up': [0, 1, 0], 'fov': 0.9, 'width': 1640, 'height': 1180}
COMPILER = {'compiler': 'Apple metal version test', 'sdk': 'iphoneos 0.0'}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fake_world_capture(*, editor, root, world, camera_path, applied_world, destination, cancel):
    """The Editor capture: the scene is derived from the applied (or saved) World and the camera."""
    saved = (Path(root) / world).read_bytes()
    document = Path(applied_world).read_bytes() if applied_world else saved
    scene = b'LUSCN' + digest(document + Path(camera_path).read_bytes()).encode()
    (Path(destination) / 'scene.luscn').write_bytes(scene)
    manifest = {'version': 1, 'world': world, 'worldSha256': digest(document), 'savedWorldSha256': digest(saved),
                'savedFileSha256': digest(saved), 'sceneSha256': digest(scene), 'camera': {},
                'artifacts': [{'id': 'scene.import', 'key': 'a' * 64}], 'materialSlots': [], 'objects': 1,
                'meshes': 1, 'textures': 0, 'lights': 1, 'foliage': []}
    (Path(destination) / 'world.json').write_text(json.dumps(manifest))
    return manifest


def spirv_module(body, *, version=0x00010300, capabilities=(1,), extensions=()):
    """A SPIR-V module of a header, its declarations and a memory model; body only changes its digest."""
    words = [device_package.SPIRV_MAGIC, version, 0, 1, 0]
    for capability in capabilities:
        words += [2 << 16 | device_package.SPIRV_OP_CAPABILITY, capability]
    for extension in extensions:
        text = extension.encode() + b'\0'
        text += b'\0' * (-len(text) % 4)
        words += [(1 + len(text) // 4) << 16 | device_package.SPIRV_OP_EXTENSION,
                  *struct.unpack(f'<{len(text) // 4}I', text)]
    words += [3 << 16 | device_package.SPIRV_OP_MEMORY_MODEL, 0, 1]
    return struct.pack(f'<{len(words)}I', *words) + hashlib.sha256(body).digest()


class FakeGraphBuilder:
    """The RG1 build and RG3 cook: stages carry the shader sources and the settings they read."""

    def __init__(self, operations=(('Rasterize', 'Raster'),), stages=('vertex', 'fragment'), on_build=None,
                 exports_color=True, profile='metal', module=None):
        self.profile = profile
        self.module = module or {}
        self.operations = operations
        self.exports_color = exports_color
        self.stages = stages
        self.on_build = on_build
        self.calls = 0

    def __call__(self, *, manifest, root, output, runtime, configuration, cancel, tools):
        self.calls += 1
        if self.on_build is not None:
            self.on_build()
        sources = {path.relative_to(root).as_posix(): path.read_bytes()
                   for path in sorted(Path(root).rglob('*')) if path.is_file()}
        provenance = {path: digest(data) for path, data in sources.items()}
        settings = json.loads(Path(manifest).read_bytes()).get('settings', [])
        stages = []
        for stage in self.stages:
            source = next(data for path, data in sources.items() if path.endswith(('color.slang' if stage == 'fragment'
                                                                                   else 'geometry.slang')))
            msl = b'// msl\n' + json.dumps(settings, sort_keys=True).encode() + source
            source = msl if self.profile == 'metal' else spirv_module(msl, **self.module)
            stages.append({'program': stage.title(), 'stage': stage, 'profile': self.profile, 'entry': stage + 'Main',
                           'source': source, 'source_file': 'renderer/main_shaders/color.slang'})
        runtime_bytes = b'LURGRT' + digest(json.dumps(provenance, sort_keys=True).encode() + configuration.encode()).encode()
        Path(runtime).write_bytes(runtime_bytes)
        return {'generation': build.identity(provenance), 'provenance': provenance, 'tools': {'tool/slangc': 'b' * 64},
                'root_graph': 'renderer/main.lurender.json',
                'operations': [{'node': node, 'kind': kind} for node, kind in self.operations],
                'exports_color': self.exports_color, 'stages': stages,
                'runtime_sha256': digest(runtime_bytes), 'interface_identity': 'c' * 64, 'uniform_values': 0,
                'cache_hits': 0, 'cache_misses': len(stages)}


def fake_metal_compiler(source, entry, target, work, cancel):
    return b'MTLB' + digest(source + entry.encode() + target.encode()).encode()


def write_generation(directory, provenance):
    """A minimal verified RG1 generation, as the viewport's last presented build."""
    stage = Path(directory) / 'stage'
    stage.mkdir(parents=True)
    (stage / 'package.json').write_bytes(build.encoded({'provenance': provenance}))
    integrity = {'package.json': digest((stage / 'package.json').read_bytes())}
    (stage / 'integrity.json').write_bytes(build.encoded(integrity))
    generation = Path(directory) / build.identity(integrity)
    stage.rename(generation)
    return generation


class DevicePackageTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.base = Path(self.temporary.name)
        self.root = self.base / 'project'
        self.root.mkdir()
        render_graph.new_workspace(self.root / 'renderer', renderer_static=True, profiles=['metal'])
        self.color = self.root / 'renderer/main_shaders/color.slang'
        self.color.write_text('float4 PSMain(RasterVarying value)\n{\n    return float4(1, 0, 1, 1) * value.Color;\n}\n')
        self.manifest = self.root / 'renderer/main.lushader.json'
        self.set_setting(0.5)
        (self.root / 'room.world.json').write_text('{"version": 1, "entities": []}\n')
        self.camera = self.base / 'camera.json'
        self.camera.write_text(json.dumps(CAMERA))
        self.output = self.base / 'demo'
        self.builder = FakeGraphBuilder()

    def tearDown(self):
        self.temporary.cleanup()

    def set_setting(self, value):
        manifest = json.loads(self.manifest.read_text())
        manifest['settings'] = [{'id': 'Exposure', 'label': 'Exposure', 'type': 'Float32', 'value': value,
                                 'minimum': 0, 'maximum': 4}]
        self.manifest.write_text(json.dumps(manifest, indent=2))

    def prepare(self, **overrides):
        options = dict(root=self.root, world='room.world.json', camera=self.camera,
                       graph='renderer/main.lushader.json', output=self.output, world_capture=fake_world_capture,
                       graph_builder=self.builder, metal_compiler=fake_metal_compiler,
                       compiler_identity=lambda target: COMPILER)
        options.update(overrides)
        return device_package.prepare(**options)

    def pointer(self):
        return json.loads((self.output / 'current.json').read_text())

    def test_a_graph_without_a_color_export_is_rejected(self):
        error = self.assert_error('Unsupported', lambda: self.prepare(
            graph_builder=FakeGraphBuilder(exports_color=False)), contains='to an Export node')
        self.assertEqual(error.location['configuration'], 'Default')
        self.assertFalse((self.output / 'current.json').exists())

    def test_more_sources_than_the_player_reads_are_rejected(self):
        for index in range(device_package.MAX_GRAPH_SOURCES):
            (self.root / f'renderer/extra-{index}.slangh').write_text('')
        self.assert_error('Capacity', self.prepare, contains='Remove unused files')
        self.assertFalse((self.output / 'current.json').exists())

    def assert_error(self, code, call, *, contains=None):
        with self.assertRaises(ToolingError) as raised:
            call()
        self.assertEqual(raised.exception.code, 'DeviceDemo' + code, raised.exception.message)
        if contains is not None:
            self.assertIn(contains, raised.exception.message)
        return raised.exception

    def test_moved_package_verifies_without_project_or_caches(self):
        result = self.prepare()
        package = Path(result['package'])
        manifest = device_package.verify_package(package, expected_identity=result['identity'])
        self.assertEqual(manifest['target']['id'], 'ipados-metal')
        self.assertEqual(manifest['camera']['eye'], [3.0, 2.0, 4.0])
        self.assertEqual(manifest['camera']['drawable'], [1640, 1180])
        self.assertEqual(manifest['camera']['aspect_policy'], 'fit')
        self.assertEqual(manifest['graph']['settings'], {'Exposure': 0.5})
        self.assertEqual(manifest['graph']['configuration'], 'Default')
        self.assertEqual(manifest['graph']['passes'], [{'node': 'Rasterize', 'kind': 'Raster'}])
        self.assertFalse(manifest['world']['applied_edits'])
        self.assertEqual({shader['stage'] for shader in manifest['shaders']}, {'vertex', 'fragment'})
        payloads = {payload['path']: payload for payload in manifest['payloads']}
        for shader in manifest['shaders']:
            self.assertEqual(payloads[shader['library']]['sha256'], shader['library_sha256'])
        self.assertEqual(payloads['world/scene.luscn']['sha256'], manifest['world']['scene_sha256'])
        self.assertEqual(payloads['graph/runtime.lurgrt']['sha256'], manifest['graph']['runtime_sha256'])
        self.assertNotIn('world/world.json', payloads)
        # Moving the generation away from the project, the output tree and its graph cache keeps it valid.
        moved = self.base / 'elsewhere' / 'renamed-demo'
        moved.parent.mkdir()
        shutil.move(str(package), str(moved))
        shutil.rmtree(self.root)
        shutil.rmtree(self.output)
        self.assertEqual(device_package.verify_package(moved)['identity'], result['identity'])
        output = io.StringIO()
        with redirect_stdout(output):
            self.assertEqual(cli.main(['--json', 'device', 'verify', str(moved)]), 0)
        self.assertEqual(json.loads(output.getvalue())['device_package']['identity'], result['identity'])

    def test_saved_bindings_admit_or_deny_the_requested_root(self):
        """WB4: a bound project admits only roots the World may select; legacy projects keep any root."""
        self.prepare()
        self.assertEqual(device_package.current_package(self.output)['graph']['binding'],
                         {'source': 'legacy', 'sha256': None, 'graph': None})
        prior = self.pointer()
        render_graph.new_workspace(self.root / 'graphs/Menu', renderer_static=True, profiles=['metal'])
        policy = {'version': 1, 'graphs': {'device': 'renderer/main.lurender.json',
                                           'menu': 'graphs/Menu/main.lurender.json'},
                  'shared': {'allowed': ['menu'], 'default': {'graph': 'menu', 'configuration': 'Default'}},
                  'targets': []}
        bindings.save(self.root, json.dumps(policy).encode())
        error = self.assert_error_code('RenderGraphBinding', self.prepare)
        self.assertIn("'device' is unavailable for 'room.world.json'", error.message)
        undeclared = dict(policy, graphs={'menu': policy['graphs']['menu']})
        bindings.save(self.root, json.dumps(undeclared).encode())
        self.assert_error_code('RenderGraphBindingCookOutOfScope', self.prepare)
        self.assertEqual(self.pointer(), prior)
        policy['targets'] = [{'world': 'room.world.json', 'allowed': ['device'],
                              'default': {'graph': 'device', 'configuration': 'Default'}}]
        bindings.save(self.root, json.dumps(policy).encode())
        saved = (self.root / bindings.FILE_NAME).read_bytes()
        self.assert_error_code('RenderGraphBinding', lambda: self.prepare(configuration='Missing'))
        self.prepare()
        binding = device_package.current_package(self.output)['graph']['binding']
        self.assertEqual(binding, {'source': 'file', 'sha256': hashlib.sha256(saved).hexdigest(), 'graph': 'device'})
        prior = self.pointer()
        widened = dict(policy, shared=dict(policy['shared'], allowed=['menu', 'device']))
        self.builder.on_build = lambda: bindings.save(self.root, json.dumps(widened).encode())
        self.assert_error('Stale', self.prepare, contains='graph bindings changed')
        self.assertEqual(self.pointer(), prior)

    def assert_error_code(self, code, call):
        with self.assertRaises(ToolingError) as raised:
            call()
        self.assertEqual(raised.exception.code, code, raised.exception.message)
        return raised.exception

    def test_project_files_and_launch_settings_are_unchanged(self):
        launch = self.root / 'ludus.start.json'
        launch.write_text('{"version": 1, "world": "other.world.json"}\n')
        before = {path.relative_to(self.root): path.read_bytes() for path in self.root.rglob('*') if path.is_file()}
        self.prepare()
        after = {path.relative_to(self.root): path.read_bytes() for path in self.root.rglob('*') if path.is_file()}
        self.assertEqual(after, before)

    def test_each_independent_change_reaches_only_its_part_of_the_package(self):
        first = device_package.verify_package(Path(self.prepare()['package']))
        applied = self.base / 'applied.world.json'
        applied.write_text('{"version": 1, "entities": [{"id": "moved"}]}\n')
        moved = device_package.verify_package(Path(self.prepare(applied_world=applied)['package']))
        self.assertTrue(moved['world']['applied_edits'])
        self.assertNotEqual(moved['world']['scene_sha256'], first['world']['scene_sha256'])
        self.assertEqual(moved['graph']['runtime_sha256'], first['graph']['runtime_sha256'])
        self.assertEqual(moved['shaders'], first['shaders'])

        self.set_setting(2.0)
        setting = device_package.verify_package(Path(self.prepare()['package']))
        self.assertEqual(setting['graph']['settings'], {'Exposure': 2.0})
        self.assertEqual(setting['world']['scene_sha256'], first['world']['scene_sha256'])
        self.assertNotEqual(setting['graph']['runtime_sha256'], first['graph']['runtime_sha256'])
        self.assertNotEqual(setting['shaders'], first['shaders'])

        self.set_setting(0.5)
        self.color.write_text('float4 PSMain(RasterVarying value)\n{\n    return float4(0, 1, 1, 1);\n}\n')
        shader = device_package.verify_package(Path(self.prepare()['package']))
        self.assertEqual(shader['world']['scene_sha256'], first['world']['scene_sha256'])
        self.assertEqual(shader['graph']['settings'], first['graph']['settings'])
        fragment = [item for item in shader['shaders'] if item['stage'] == 'fragment']
        vertex = [item for item in shader['shaders'] if item['stage'] == 'vertex']
        self.assertNotEqual(fragment, [item for item in first['shaders'] if item['stage'] == 'fragment'])
        self.assertEqual(vertex, [item for item in first['shaders'] if item['stage'] == 'vertex'])

    def test_camera_change_reaches_the_world_and_camera_only(self):
        first = device_package.verify_package(Path(self.prepare()['package']))
        self.camera.write_text(json.dumps({**CAMERA, 'eye': [-5, 1, 2]}))
        second = device_package.verify_package(Path(self.prepare()['package']))
        self.assertEqual(second['camera']['eye'], [-5.0, 1.0, 2.0])
        self.assertNotEqual(second['world']['scene_sha256'], first['world']['scene_sha256'])
        self.assertEqual(second['shaders'], first['shaders'])

    def test_presented_generation_from_other_sources_is_stale(self):
        accepted = self.prepare()
        presented = write_generation(self.base / 'presented', {'renderer/main.lushader.json': 'd' * 64})
        self.assert_error('Stale', lambda: self.prepare(presented_generation=presented), contains='Build & Preview')
        self.assertEqual(self.pointer()['generation'], accepted['identity'])
        # A generation built from the same saved sources matches.
        sources = {path.relative_to(self.root / 'renderer').as_posix(): digest(path.read_bytes())
                   for path in sorted((self.root / 'renderer').rglob('*')) if path.is_file()}
        matching = write_generation(self.base / 'matching', sources)
        # The same frozen inputs prepare the same demo identity.
        self.assertEqual(self.prepare(presented_generation=matching)['identity'], accepted['identity'])

    def test_sources_or_world_changing_during_preparation_are_stale(self):
        accepted = self.prepare()
        self.builder.on_build = lambda: self.color.write_text('float4 PSMain(RasterVarying value) { return 1; }\n')
        error = self.assert_error('Stale', self.prepare)
        self.assertEqual(error.location, {'source': 'renderer/main.lushader.json'})
        self.assertEqual(self.pointer()['generation'], accepted['identity'])
        self.builder.on_build = lambda: (self.root / 'room.world.json').write_text('{"version": 1, "edited": true}\n')
        self.assert_error('Stale', self.prepare, contains='room.world.json changed')
        self.assertEqual(self.pointer()['generation'], accepted['identity'])

    def test_unsupported_passes_and_profiles_are_rejected_with_their_source(self):
        accepted = self.prepare()
        self.builder = FakeGraphBuilder(operations=(('Rasterize', 'Raster'), ('PathTrace/Kernel', 'RayTracing')))
        error = self.assert_error('Unsupported', self.prepare, contains='node PathTrace is a RayTracing pass')
        self.assertEqual(error.location, {'source': 'renderer/main.lurender.json', 'configuration': 'Default',
                                          'node': 'PathTrace'})
        self.builder = FakeGraphBuilder(operations=(('Upscale', 'Upscale'),))
        self.assert_error('Unsupported', self.prepare, contains='Disable the Upscale node')
        self.builder = FakeGraphBuilder(stages=('vertex', 'compute'))
        self.assert_error('Unsupported', self.prepare, contains='compute stage')
        manifest = json.loads(self.manifest.read_text())
        manifest['profiles'] = ['spirv']
        self.manifest.write_text(json.dumps(manifest))
        error = self.assert_error('Unsupported', self.prepare, contains='Add "metal" to its profiles')
        self.assertEqual(error.location, {'source': 'renderer/main.lushader.json'})
        self.assert_error('Unsupported', lambda: self.prepare(target='visionos-metal'), contains='android-vulkan')
        # No fallback renderer replaced the graph: the previous demo is still the published one.
        self.assertEqual(self.pointer()['generation'], accepted['identity'])
        self.assertEqual(device_package.current_package(self.output)['graph']['root_graph'],
                         'renderer/main.lurender.json')

    def prepare_for_android(self, **builder):
        manifest = json.loads(self.manifest.read_text())
        manifest['profiles'] = ['metal', 'spirv']
        self.manifest.write_text(json.dumps(manifest))
        compiler = mock.Mock(side_effect=AssertionError('an Android demo needs no Metal compiler'))
        return self.prepare(target='android-vulkan', graph_builder=FakeGraphBuilder(profile='spirv', **builder),
                            metal_compiler=compiler, compiler_identity=compiler)

    def test_android_package_names_the_modules_its_runtime_holds(self):
        result = self.prepare_for_android()
        manifest = device_package.verify_package(Path(result['package']), expected_identity=result['identity'])
        self.assertEqual(manifest['target'], {
            'id': 'android-vulkan', 'platform': 'Android', 'backend': 'Vulkan', 'language': 'vulkan1.1-spirv1.3',
            'minimum_os': '10.0', 'operations': ['Raster'], 'stages': ['vertex', 'fragment']})
        self.assertEqual({payload['path'] for payload in manifest['payloads']},
                         {'world/scene.luscn', 'graph/runtime.lurgrt'})
        for shader in manifest['shaders']:
            self.assertEqual(set(shader), {'program', 'stage', 'entry', 'spirv_sha256'})
        self.assertEqual(set(manifest['tools']), {'graph'})
        # The World and camera are the ones an iPad demo of the same view carries.
        metal = device_package.verify_package(Path(self.prepare(output=self.base / 'metal')['package']))
        self.assertEqual(manifest['world'], metal['world'])
        self.assertEqual(manifest['camera'], metal['camera'])
        self.assertEqual(manifest['graph']['configuration'], metal['graph']['configuration'])

    def test_android_rejects_what_its_device_cannot_run_and_keeps_the_previous_demo(self):
        self.assert_error('Unsupported', lambda: self.prepare(target='android-vulkan'),
                          contains='Add "spirv" to its profiles')
        accepted = self.prepare_for_android()
        error = self.assert_error('Unsupported', lambda: self.prepare_for_android(
            operations=(('PathTrace/Kernel', 'RayTracing'),)), contains='Android Vulkan cannot run')
        self.assertEqual(error.location['node'], 'PathTrace')
        for module, expected in (({'capabilities': (1, 10)}, 'needs Float64'),
                                 ({'capabilities': (1, 60000)}, 'needs capability 60000'),
                                 ({'extensions': ('SPV_KHR_ray_query',)}, 'needs SPV_KHR_ray_query'),
                                 ({'version': 0x00010500}, 'SPIR-V 1.5')):
            with self.subTest(expected):
                error = self.assert_error('Unsupported', lambda: self.prepare_for_android(module=module),
                                          contains=expected)
                self.assertIn('vertexMain (vertex)', error.message)
                self.assertIn('prepare again', error.message)
                self.assertEqual(error.location, {'source': 'renderer/main_shaders/color.slang',
                                                  'configuration': 'Default'})
        self.prepare_for_android(module={'extensions': ('SPV_KHR_storage_buffer_storage_class',)})
        self.assertEqual(self.pointer()['previous'], accepted['identity'])

    def test_damaged_spirv_is_reported_as_a_shader_failure(self):
        whole = spirv_module(b'')
        self.assertEqual(device_package.read_spirv_module(whole, 'stage', None), (0x00010300, [1], []))
        for source in (b'', whole[:-1], b'\0' * 64, whole[:28], whole[:20] + b'\0' * 16,
                       whole[:20] + struct.pack('<I', 0xffff << 16 | 17)):
            self.assert_error('Shader', lambda: device_package.read_spirv_module(source, 'stage', None),
                              contains='not a complete SPIR-V module')

    def test_missing_dependency_and_corrupt_inputs_preserve_the_previous_package(self):
        accepted = self.prepare()
        def missing_include():
            raise ToolingError('RenderGraphBuildSource', 'main_shaders/color.slang: missing include tint.slang',
                               location={'source': 'main_shaders/color.slang'})
        self.builder.on_build = missing_include
        with self.assertRaises(ToolingError) as raised:
            self.prepare()
        self.assertEqual(raised.exception.code, 'RenderGraphBuildSource')
        self.assertEqual(raised.exception.location, {'source': 'main_shaders/color.slang'})
        self.builder.on_build = None
        self.assert_error('Source', lambda: self.prepare(world='missing.world.json'), contains='missing.world.json')
        self.assert_error('Source', lambda: self.prepare(graph='renderer/missing.lushader.json'))
        self.manifest.write_text('{"version": 1, "id": ')
        self.assert_error('Source', self.prepare, contains='not valid JSON')
        self.manifest.write_text('{"version": 1}')
        self.assert_error('Source', self.prepare, contains='renderer/main.lushader.json')
        self.camera.write_text(json.dumps({**CAMERA, 'target': CAMERA['eye']}))
        self.assert_error('Source', lambda: self.prepare(camera=self.camera), contains='degenerate')
        self.camera.write_text('{"eye": [')
        self.assert_error('Source', lambda: self.prepare(camera=self.camera), contains='captured camera')
        self.assertEqual(self.pointer()['generation'], accepted['identity'])
        self.assertEqual(device_package.current_package(self.output)['identity'], accepted['identity'])
        self.assertEqual([entry.name for entry in self.output.iterdir() if entry.name.startswith('.demo-')], [])

    def test_damaged_world_capture_and_damaged_package_are_rejected(self):
        def damaged(**arguments):
            manifest = fake_world_capture(**arguments)
            (Path(arguments['destination']) / 'scene.luscn').write_bytes(b'damaged')
            return manifest
        self.assert_error('World', lambda: self.prepare(world_capture=damaged), contains='does not match')
        result = self.prepare()
        package = Path(result['package'])
        (package / 'world/scene.luscn').write_bytes(b'tampered')
        self.assert_error('Package', lambda: device_package.verify_package(package), contains='damaged')
        shutil.rmtree(package)
        result = self.prepare()
        package = Path(result['package'])
        (package / 'extra.bin').write_bytes(b'x')
        self.assert_error('Package', lambda: device_package.verify_package(package), contains='unexpected extra.bin')
        (package / 'extra.bin').unlink()
        (package / 'demo.json').write_bytes((package / 'demo.json').read_bytes().replace(b'"version":1', b'"version":2'))
        self.assert_error('Package', lambda: device_package.verify_package(package), contains='version 2')
        self.assert_error('Package', lambda: device_package.verify_package(self.base / 'missing'))

    def test_cancellation_at_each_stage_keeps_the_previous_package(self):
        accepted = self.prepare()
        self.set_setting(1.0)
        for limit in range(1, 12):
            calls = []
            def cancel():
                calls.append(1)
                return len(calls) >= limit
            try:
                result = self.prepare(cancel=cancel)
            except ToolingError as error:
                self.assertEqual(error.code, 'DeviceDemoCancelled')
                self.assertEqual(self.pointer()['generation'], accepted['identity'])
                self.assertEqual(device_package.current_package(self.output)['identity'], accepted['identity'])
                self.assertEqual([entry.name for entry in self.output.iterdir() if entry.name.startswith('.demo-')], [])
                continue
            self.assertNotEqual(result['identity'], accepted['identity'])
            break
        else:
            self.fail('preparation never completed')

    def test_publication_keeps_the_previous_good_package_and_prunes_older_ones(self):
        first = self.prepare()
        self.assertIsNone(first['previous'])
        self.set_setting(1.0)
        second = self.prepare()
        self.assertEqual(second['previous'], first['identity'])
        self.assertEqual(self.pointer(), {'format': 'LudusDeviceDemoTree', 'version': 1,
                                          'generation': second['identity'], 'previous': first['identity']})
        again = self.prepare()
        self.assertEqual(again['identity'], second['identity'])
        self.assertEqual(again['previous'], first['identity'])
        self.set_setting(2.0)
        third = self.prepare()
        self.assertEqual(third['previous'], second['identity'])
        self.assertEqual(sorted(path.name for path in (self.output / 'generations').iterdir()),
                         sorted((second['identity'], third['identity'])))
        # A crash mid-preparation leaves a staging directory; the next run removes it.
        (self.output / '.demo-crashed').mkdir()
        self.prepare()
        self.assertFalse((self.output / '.demo-crashed').exists())
        (self.output / 'current.json').write_text('{"format": "other"}')
        self.assert_error('Package', self.prepare, contains='damaged')

    def test_editor_capture_command_reports_failure_and_obeys_cancel(self):
        editor = self.base / 'editor'
        editor.write_text('#!' + sys.executable + '\nimport sys, time\n'
                          'args = sys.argv[1:]\n'
                          'assert args[0] == "--capture-device-world" and args[2] == "room.world.json"\n'
                          'if args[-1].endswith("slow.json"): time.sleep(30)\n'
                          'print("room.world.json: Map every imported material.", file=sys.stderr)\n'
                          'sys.exit(1)\n')
        editor.chmod(editor.stat().st_mode | stat.S_IXUSR)
        destination = self.base / 'capture'
        destination.mkdir()
        options = dict(editor=editor, root=self.root, world='room.world.json', camera_path=self.camera,
                       applied_world=None, destination=destination)
        error = self.assert_error('World', lambda: device_package.capture_world(cancel=None, **options),
                                  contains='Map every imported material')
        self.assertEqual(error.location, {'source': 'room.world.json'})
        self.assert_error('Tools', lambda: device_package.capture_world(**{**options, 'editor': Path('editor')},
                                                                         cancel=None))
        slow = self.base / 'slow.json'
        slow.write_text('{}')
        calls = []
        self.assert_error('Cancelled', lambda: device_package.capture_world(
            **{**options, 'applied_world': slow}, cancel=lambda: calls.append(1) or len(calls) > 3))

    def test_metal_compiler_reports_missing_tools_and_shader_errors(self):
        missing = mock.Mock(side_effect=OSError('xcrun not found'))
        self.assert_error('Tools', lambda: device_package.metal_compiler_identity('ipados-metal', runner=missing),
                          contains='Metal toolchain')
        def failing(command, **options):
            return subprocess.CompletedProcess(command, 1, b'', b'stage.metal:3:5: error: unknown type name')
        self.assert_error('Shader', lambda: device_package.compile_metal_library(
            b'bad', 'PSMain', 'ipados-metal', self.base / 'work', None, runner=failing), contains='unknown type name')
        commands = []
        def succeeding(command, cwd, **options):
            commands.append(command)
            if command[3] == 'metallib':
                (Path(cwd) / 'stage.metallib').write_bytes(b'MTLB')
            return subprocess.CompletedProcess(command, 0, b'', b'')
        self.assertEqual(device_package.compile_metal_library(b'msl', 'PSMain', 'ipados-metal', self.base / 'ok', None,
                                                              runner=succeeding), b'MTLB')
        self.assertEqual(commands[0][:6], ['xcrun', '-sdk', 'iphoneos', 'metal', '-std=ios-metal2.3',
                                           '-mios-version-min=17.0'])


TOOL_TARGET = 'ipados-metal' if sys.platform == 'darwin' else 'android-vulkan'
SHADER_IDENTITY = {'ipados-metal': 'msl_sha256', 'android-vulkan': 'spirv_sha256'}[TOOL_TARGET]


@unittest.skipUnless(os.environ.get('LUDUS_DEVICE_EDITOR') and os.environ.get('LUDUS_RG1_HELPER') and
                     os.environ.get('LUDUS_RG1_SLANG') and
                     (shutil.which('xcrun') if TOOL_TARGET == 'ipados-metal' else os.environ.get('LUDUS_RG1_SPIRV_VAL')),
                     'set LUDUS_DEVICE_EDITOR, LUDUS_RG1_HELPER and LUDUS_RG1_SLANG on a Mac with Xcode, or also '
                     'LUDUS_RG1_SPIRV_VAL on Linux')
class DevicePackageToolTests(unittest.TestCase):
    """The real Editor capture, RG1 build and RG3 cook on the First-Play fixture World: with the iPadOS Metal compiler
    on a Mac, and for Android Vulkan with spirv-val on Linux."""

    def create_project(self, base):
        """The First-Play World without its player, and a project graph whose shader paints an unmistakable color."""
        root = base / 'project'
        root.mkdir()
        fixture = Path(__file__).resolve().parents[2] / 'tests/fixtures/first_play/first-play.world.json'
        world = json.loads(fixture.read_text())
        world['entities'] = [entity for entity in world['entities']
                             if 'firstPersonPlayer' not in entity['components']]
        (root / 'room.world.json').write_text(json.dumps(world, indent=2))
        # The engine's default raster graph, as the Editor copies it for a project to edit.
        render_graph.new_workspace(root / 'renderer', output='offscreen', renderer_static=True,
                                   profiles=['metal' if TOOL_TARGET == 'ipados-metal' else 'spirv'])
        manifest_path = root / 'renderer/main.lushader.json'
        manifest = json.loads(manifest_path.read_text())
        manifest['settings'] = [{'id': 'Tint', 'label': 'Tint', 'type': 'Float32', 'value': 1.0,
                                 'minimum': 0, 'maximum': 1}]
        manifest_path.write_text(json.dumps(manifest, indent=2))
        color = root / 'renderer/main_shaders/color.lusl'
        sampled = '    return SampleMaterial(value);\n'
        self.assertEqual(color.read_text().count(sampled), 1)
        color.write_text(color.read_text().replace('#include "graph_schemas.luslh"\n', '#include "graph_schemas.luslh"\n'
                                                   '#include "graph_settings.luslh"\n').replace(sampled, """    SurfaceSample surface = SampleMaterial(value);
    surface.Emission = float32x3(Tint, 0.0, 1.0);
    return surface;
"""))
        camera = base / 'camera.json'
        camera.write_text(json.dumps(CAMERA))
        tools = {'helper': os.environ['LUDUS_RG1_HELPER'], 'compiler': os.environ['LUDUS_RG1_SLANG']}
        if TOOL_TARGET == 'android-vulkan':
            tools['validator'] = os.environ['LUDUS_RG1_SPIRV_VAL']
        options = dict(root=root, world='room.world.json', camera=camera, graph='renderer/main.lushader.json',
                       output=base / 'demo', editor=Path(os.environ['LUDUS_DEVICE_EDITOR']), tools=tools,
                       target=TOOL_TARGET)
        return world, color, manifest, manifest_path, options

    def test_first_play_world_and_distinctive_shader_prepare_for_the_device(self):
        with tempfile.TemporaryDirectory() as temporary:
            base = Path(temporary)
            world, color, manifest, manifest_path, options = self.create_project(base)
            root = options['root']

            def prepare(**overrides):
                return device_package.verify_package(Path(device_package.prepare(**{**options, **overrides})['package']))

            first = prepare()
            self.assertEqual(first['graph']['settings'], {'Tint': 1.0})
            self.assertFalse(first['world']['applied_edits'])
            self.assertEqual({shader['stage'] for shader in first['shaders']}, {'vertex', 'fragment'})
            if TOOL_TARGET == 'ipados-metal':
                libraries = [Path(base / 'demo/generations' / first['identity']) / shader['library']
                             for shader in first['shaders']]
                self.assertTrue(all(path.read_bytes()[:4] == b'MTLB' for path in libraries))
            # An applied, unsaved transform edit reaches only the World.
            moved = json.loads(json.dumps(world))
            moved['entities'][1]['components']['transform']['x'] += 2
            applied = base / 'applied.world.json'
            applied.write_text(json.dumps(moved))
            edited = prepare(applied_world=applied)
            self.assertTrue(edited['world']['applied_edits'])
            self.assertNotEqual(edited['world']['scene_sha256'], first['world']['scene_sha256'])
            self.assertEqual(edited['shaders'], first['shaders'])
            self.assertEqual(edited['graph']['runtime_sha256'], first['graph']['runtime_sha256'])
            # A graph setting reaches the fragment stage only.
            manifest['settings'][0]['value'] = 0.25
            manifest_path.write_text(json.dumps(manifest, indent=2))
            setting = prepare()
            self.assertEqual(setting['world']['scene_sha256'], first['world']['scene_sha256'])
            changed = {shader['stage'] for shader in setting['shaders'] if shader not in first['shaders']}
            self.assertEqual(changed, {'fragment'})
            # Shader code reaches the fragment stage only.
            color.write_text(color.read_text().replace('(Tint, 0.0, 1.0)', '(0.0, Tint, 1.0)'))
            shader = prepare()
            self.assertEqual(shader['world']['scene_sha256'], first['world']['scene_sha256'])
            self.assertEqual(shader['graph']['settings'], setting['graph']['settings'])
            self.assertNotEqual([item for item in shader['shaders'] if item['stage'] == 'fragment'],
                                [item for item in setting['shaders'] if item['stage'] == 'fragment'])
            self.assertEqual([item for item in shader['shaders'] if item['stage'] == 'vertex'],
                             [item for item in setting['shaders'] if item['stage'] == 'vertex'])
            # The published generation verifies after it moves away from the project and the build cache.
            moved_package = base / 'moved' / 'demo'
            shutil.copytree(base / 'demo/generations' / shader['identity'], moved_package)
            shutil.rmtree(root)
            shutil.rmtree(base / 'demo')
            output = io.StringIO()
            with redirect_stdout(output):
                self.assertEqual(cli.main(['--json', 'device', 'verify', str(moved_package)]), 0)
            self.assertEqual(json.loads(output.getvalue())['device_package']['identity'], shader['identity'])

    @unittest.skipUnless('LUDUS_DEVICE_FRAME_CAPTURE' in os.environ, 'needs the device player capture tool')
    def test_device_player_draws_the_authored_shader_and_refuses_mixed_packages(self):
        """The player's own reader and renderer (apps/device_player) on real packages."""
        tool = os.environ['LUDUS_DEVICE_FRAME_CAPTURE']

        def run(*arguments):
            return subprocess.run([tool, *map(str, arguments)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, timeout=300)

        with tempfile.TemporaryDirectory() as temporary:
            base = Path(temporary)
            _, color, _, _, options = self.create_project(base)
            kept = {}
            for name in ('first', 'second'):
                if name == 'second':
                    # Only the shader's code changes: World, camera and settings stay fixed.
                    color.write_text(color.read_text().replace('(Tint, 0.0, 1.0)', '(0.0, Tint, 0.0)'))
                result = device_package.prepare(**options)
                kept[name] = (base / name, result['identity'])
                shutil.copytree(result['package'], base / name)
            manifests = {name: device_package.verify_package(path) for name, (path, _) in kept.items()}
            self.assertEqual(*(manifest['camera'] for manifest in manifests.values()))
            self.assertEqual(*(manifest['world']['scene_sha256'] for manifest in manifests.values()))
            self.assertEqual(*(manifest['graph']['settings'] for manifest in manifests.values()))
            for name, (package, identity) in kept.items():
                checked = run('--check', package, identity)
                self.assertEqual(checked.returncode, 0, checked.stdout)
                # Touch, rotation, background, a new device and Reset View, ending at the captured image.
                exercised = run('--exercise', package)
                self.assertEqual(exercised.returncode, 0, exercised.stdout)
                for frame in (base / (name + '-frame'), base / (name + '-again')):
                    frame.mkdir()
                    captured = run(package, frame, 820, 1180)
                    self.assertEqual(captured.returncode, 0, captured.stdout)
                same = device_frame_compare.compare('same', base / (name + '-frame'), base / (name + '-again'))
                self.assertTrue(same['passed'], same)
                self.assertEqual((same['width'], same['height']), (820, 590), 'the captured aspect must fit')
                self.assertEqual(same['demos'][0], identity)
                self.assertEqual(same['graphs'][0], manifests[name]['graph']['generation'])
            different = device_frame_compare.compare('different', base / 'first-frame', base / 'second-frame')
            self.assertTrue(different['passed'], different)

            def assert_refused(status, package, identity):
                refused = run('--check', package, identity)
                self.assertEqual(refused.returncode, 1, refused.stdout)
                self.assertIn(f'rejected ({status})', refused.stdout)

            first, second = kept['first'][0], kept['second'][0]
            assert_refused('mismatched', first, kept['second'][1])

            def mix(name, change):
                """Rewrite a copy of the first package so every file still matches its manifest."""
                package = base / name
                shutil.copytree(first, package)
                manifest = json.loads((package / 'demo.json').read_bytes())
                change(package, manifest)
                for payload in manifest['payloads']:
                    data = (package / payload['path']).read_bytes()
                    payload.update(bytes=len(data), sha256=digest(data))
                data = device_package.encode_manifest(manifest)
                (package / 'demo.json').write_bytes(data)
                device_package.verify_package(package, expected_identity=digest(data))
                return package, digest(data)

            def other_graph(package, manifest):
                shutil.copyfile(second / manifest['graph']['runtime'], package / manifest['graph']['runtime'])
                manifest['graph']['runtime_sha256'] = digest((package / manifest['graph']['runtime']).read_bytes())

            def stale_shader(package, manifest):
                # A changed stage that still names the other build's source: its library no longer belongs to the graph.
                other = {(item['program'], item['stage']): item for item in manifests['second']['shaders']}
                shader = next(item for item in manifest['shaders']
                              if item[SHADER_IDENTITY] != other[item['program'], item['stage']][SHADER_IDENTITY])
                shader[SHADER_IDENTITY] = other[shader['program'], shader['stage']][SHADER_IDENTITY]

            def text_world(package, manifest):
                (package / manifest['world']['scene']).write_bytes(b'not a cooked World')
                manifest['world']['scene_sha256'] = digest(b'not a cooked World')

            assert_refused('mismatched', *mix('other-graph', other_graph))
            assert_refused('mismatched', *mix('stale-shader', stale_shader))
            assert_refused('malformed', *mix('text-world', text_world))


if __name__ == '__main__':
    unittest.main()
