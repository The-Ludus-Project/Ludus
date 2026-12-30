"""Exercise the saved World through package_project with two independent SDK selections."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile

import test_render_graph_execution as fixtures
from test_ludus_tools import _manifest_json, _write_sdk_prefix
from test_macos_release import synthetic
from ludus_tools import create, lockfile, native, package_macos, release, render_graph_bindings, world_release
from ludus_tools.errors import ToolingError
from ludus_tools.package_verify import file_digest
from ludus_tools.sdkstore import SdkStore


class WorldReleaseSdkTests(unittest.TestCase):
    def setUp(self):
        self.builder = fixtures.ExecutionTests('runTest')
        self.builder.setUp()
        self.addCleanup(self.builder.doCleanups)
        self.base = self.builder.root.resolve()
        self.store = SdkStore(self.base / 'private store')
        self.project = self.base / 'Game'
        self.target = native.target_for_profile('macos-clang-release')
        self.development = self.make_sdk('Development')
        self.installed = self.store.publish_prefix(self.make_sdk('Release'))
        self.sdk = self.installed.prefix
        create.create_project(self.project, name='Game', template_id='minimal', engine_version='',
                              local_sdk_prefix=self.development, preset='macos-clang-development')
        lock_path = self.project / 'ludus.lock.json'
        lock = lockfile.parse_lock_file(lock_path)
        lock.resolved = True
        lock.packages = [lockfile.PackageEntry(self.target, 'Release', self.installed.identity.sdk_variant,
                                              self.installed.digest, 1)]
        lock_path.write_bytes(lock.serialize())
        self.compiler = self.base / 'tools/bin/slangc'
        self.compiler.parent.mkdir(parents=True)
        self.compiler.write_bytes(b'Release host')
        self.compiler.chmod(0o755)
        self.builder.compiler.chmod(0o755)
        self.graph = self.project / 'graphs/Main'
        shutil.copytree(self.builder.manifest.parent, self.graph)
        self.manifest = self.graph / self.builder.manifest.name
        self.manifest.write_text(json.dumps({**self.builder.value(), 'profiles': ['metal']}))
        self.world = 'room.world.json'
        shutil.copyfile(fixtures.ROOT / 'tests/fixtures/first_play/first-play.world.json', self.project / self.world)
        (self.project / world_release.START_FILE).write_text(json.dumps(dict(
            version=1, world=self.world, spawn='entrance', controller='firstPerson', renderer='raster')))
        policy = dict(version=1, graphs={'room': 'graphs/Main/main.lurender.json'}, targets=[],
                      shared=dict(allowed=['room'], default=dict(graph='room', configuration='Default')))
        render_graph_bindings.save(self.project, json.dumps(policy).encode())
        self.write_presets()
        self.on_sign = None
        self.enter_patch(patch.dict(os.environ, {'LUDUS_SDK_STORE': str(self.base / 'empty store')}))
        # Keep the real archive, Mach-O validation, tool resolution, graph build, cook and publication.
        for module in (release, world_release):
            self.enter_patch(patch.object(module, 'sys', SimpleNamespace(platform='darwin', executable=sys.executable)))
        self.enter_patch(patch.object(package_macos, '_codesign'))
        publish = release._publish_directory

        def publish_on_host(source, target):
            with patch.object(release, 'sys', sys):
                publish(source, target)
        self.enter_patch(patch.object(release, '_publish_directory', publish_on_host))

    def enter_patch(self, replacement):
        replacement.start()
        self.addCleanup(replacement.stop)

    def make_sdk(self, flavor):
        sdk = _write_sdk_prefix(self.base / flavor, _manifest_json(
            build_flavor=flavor, target_triple=self.target, cxx_runtime_abi='libc++', distro_baseline='macos-14.0',
            features=[world_release.SDK_FEATURE, world_release.BOUND_GRAPH_FEATURE]))
        helper = sdk / 'lib/cmake/Ludus/shaders'
        shutil.copytree(self.builder.helper, helper)
        with (helper / 'compile_graph_stage.py').open('a') as stream:
            stream.write(f'\n# {flavor} helper\n')
        (helper / 'recipes.json').write_text(json.dumps({'version': flavor}))
        player = sdk / 'share/Ludus/players' / world_release.EXECUTABLE
        player.parent.mkdir()
        player.write_bytes(synthetic(cpu=package_macos.CPUS['macos-arm64' if self.target.startswith('arm64') else 'macos-x64']))
        player.chmod(0o755)
        (sdk / 'share/Ludus/licenses').mkdir()
        (sdk / 'share/Ludus/licenses/notice.txt').write_text('fixture')
        return sdk

    def write_presets(self):
        presets = [dict(name='macos-clang-' + name, cacheVariables={'LUDUS_SLANG_COMPILER': str(tool)})
                   for name, tool in [('development', self.builder.compiler), ('release', self.compiler)]]
        (self.project / 'CMakeUserPresets.json').write_text(json.dumps(dict(version=6, configurePresets=presets)))

    def run_command(self, argv, **kwargs):
        if argv[1] == '--prepare-world':
            header = dict(source=self.world, renderer='raster', entities=[dict(id='entrance', spawn={})])
            Path(argv[5]).write_bytes(json.dumps(header).encode() + b'\nsnapshot')
        elif self.on_sign:
            self.on_sign()
            self.on_sign = None
        return 0

    def package(self, *, explicit=False):
        return release.package_project(self.project, profile=world_release.PROFILE, version='1.0',
                                       sdk=self.sdk if explicit else None, store=self.store,
                                       editor=Path(sys.executable), run_command=self.run_command)

    def check_release(self):
        with zipfile.ZipFile(self.package() / 'game.zip') as archive:
            raw = archive.read('build-info.json')
            self.assertNotIn(str(self.base).encode(), raw)
            self.assertNotIn(str(self.compiler).encode(), raw)
            graph = json.loads(raw)['world']['graph']
            tools = graph['tools']
            self.assertEqual(tools['slangcSha256'], file_digest(self.compiler))
            self.assertEqual(tools['recipesSha256'], file_digest(self.sdk / 'lib/cmake/Ludus/shaders/recipes.json'))
            self.assertEqual(tools['stageHelperSha256'], file_digest(self.sdk / 'lib/cmake/Ludus/shaders/compile_graph_stage.py'))
            self.assertEqual(graph['table'], hashlib.sha256(archive.read(
                world_release.BOUND_GRAPHS + '/bindings.json')).hexdigest())
        self.development.rename(self.base / 'removed')
        for explicit in (True, False):
            with zipfile.ZipFile(self.package(explicit=explicit) / 'game.zip') as archive:
                self.assertEqual(json.loads(archive.read('build-info.json'))['world']['graph'], graph)

    def test_release_with_and_without_default_sdk(self):
        self.check_release()

    def test_release_validates_both_profiles_but_ships_only_metal(self):
        from test_render_graph_authoring import parse_runtime

        def read_graph():
            with zipfile.ZipFile(self.package() / 'game.zip') as archive:
                directory = world_release.BOUND_GRAPHS + '/'
                table = json.loads(archive.read(directory + 'bindings.json'))
                artifact, = table['artifacts'].values()
                self.assertEqual(artifact['profiles'], ['metal'])
                data = archive.read(directory + artifact['runtime'])
                names = json.loads(archive.read(directory + artifact['names']))
                self.assertEqual(names['runtime_sha256'], hashlib.sha256(data).hexdigest())
                graph = parse_runtime(data)
                self.assertEqual(graph['interface'], artifact['interface_identity'])
                self.assertEqual(graph.pop('generation'), names['generation'])
                return graph

        control = read_graph()
        self.assertEqual(len(control['stages']), 2)
        self.assertEqual(len(control['recipe_keys']), 1)
        self.builder.calls.clear()
        source = json.dumps({**self.builder.value(), 'profiles': ['metal', 'wgsl']})
        self.manifest.write_text(source)
        self.assertEqual(read_graph(), control)
        self.assertEqual({target for target, _, _ in self.builder.calls}, {'metal', 'wgsl'})
        self.assertEqual(self.manifest.read_text(), source)

        self.manifest.write_text(json.dumps({**self.builder.value(), 'profiles': ['wgsl']}))
        with self.assertRaisesRegex(ToolingError, 'Add "metal"'):
            self.package()

    @unittest.skipUnless(os.environ.get('LUDUS_RG1_SLANG'), 'set LUDUS_RG1_SLANG to the pinned slangc')
    def test_real_slang_compiler(self):
        self.builder.runner.stop()
        self.compiler = Path(os.environ['LUDUS_RG1_SLANG']).resolve()
        self.write_presets()
        with patch.object(fixtures.build, 'run_stage', wraps=fixtures.build.run_stage) as stages:
            self.check_release()
        self.assertTrue(stages.called)
        for call in stages.call_args_list:
            command = call.args[0]
            self.assertEqual(Path(command[1]), self.sdk / 'lib/cmake/Ludus/shaders/compile_shader.py')
            self.assertEqual(Path(command[command.index('--compiler') + 1]), self.compiler)

    @unittest.skipUnless(all(os.environ.get('LUDUS_RG1_' + name) for name in ('SLANG', 'VALIDATOR', 'CROSS')),
                         'set LUDUS_RG1_SLANG, LUDUS_RG1_VALIDATOR and LUDUS_RG1_CROSS for pinned translation')
    def test_real_translator_and_validator(self):
        self.builder.runner.stop()
        self.compiler = Path(os.environ['LUDUS_RG1_SLANG']).resolve()
        translator = Path(os.environ['LUDUS_RG1_CROSS']).resolve()
        validator = Path(os.environ['LUDUS_RG1_VALIDATOR']).resolve()
        self.write_presets()
        self.configure_translation(translator, validator)
        with patch.object(fixtures.build, 'run_stage', wraps=fixtures.build.run_stage) as stages:
            with zipfile.ZipFile(self.package(explicit=True) / 'game.zip') as archive:
                raw = archive.read('build-info.json')
                tools = json.loads(raw)['world']['graph']['tools']
        for name, tool in [('spirvCrossSha256', translator), ('validatorSha256', validator),
                           ('slangcSha256', self.compiler)]:
            self.assertNotIn(str(tool).encode(), raw)
            self.assertEqual(tools[name], file_digest(tool))
        translated = [call.args[0] for call in stages.call_args_list if '--spirv-cross' in call.args[0]]
        self.assertTrue(translated)
        for command in translated:
            self.assertEqual(Path(command[command.index('--spirv-cross') + 1]), translator)
            self.assertEqual(Path(command[command.index('--validator') + 1]), validator)

    def test_explicit_sdk_overrides_the_locked_release(self):
        override = self.base / 'alternate'
        shutil.copytree(self.sdk, override)
        recipe = override / 'lib/cmake/Ludus/shaders/recipes.json'
        recipe.write_text('{"version": "alternate"}')
        self.sdk = override
        with zipfile.ZipFile(self.package(explicit=True) / 'game.zip') as archive:
            tools = json.loads(archive.read('build-info.json'))['world']['graph']['tools']
            self.assertEqual(tools['recipesSha256'], file_digest(recipe))

    def test_release_only_does_not_reselect_or_use_development_tools(self):
        from ludus_tools import operations, render_graph_project
        preview, _ = render_graph_project.resolve_build_tools(self.project, None, self.manifest)
        self.assertEqual(preview['helper'], self.development / 'lib/cmake/Ludus/shaders')
        self.assertEqual(preview['compiler'], self.builder.compiler)
        with patch.object(render_graph_project, 'resolve_project', wraps=operations.resolve_project) as resolve:
            self.package()
            resolve.assert_not_called()
        # The Development installation still works. A broken Release must fail without falling back.
        (self.sdk / 'lib/cmake/Ludus/shaders/compile_graph_stage.py').unlink()
        with self.assertRaisesRegex(ToolingError, 'compile_graph_stage.py'):
            self.package()

    def test_engine_raster_needs_no_shader_tools(self):
        (self.project / 'CMakeUserPresets.json').unlink()
        (self.project / render_graph_bindings.FILE_NAME).unlink()
        shutil.rmtree(self.sdk / 'lib/cmake/Ludus/shaders')
        with zipfile.ZipFile(self.package() / 'game.zip') as archive:
            self.assertNotIn('graph', json.loads(archive.read('build-info.json'))['world'])
            self.assertFalse(any(name.startswith(world_release.BOUND_GRAPHS) for name in archive.namelist()))

    def configure_translation(self, translator, validator):
        (self.development / 'lib/cmake/Ludus/shaders/spirv_cross_toolchain.json').write_text('{}')
        self.manifest.write_text(json.dumps({**self.builder.value(), 'profiles': ['metal', 'glsl']}))
        path = self.project / 'CMakeUserPresets.json'
        presets = json.loads(path.read_text())
        presets['configurePresets'][1]['cacheVariables'].update(
            LUDUS_SPIRV_CROSS=str(translator), LUDUS_SPIRV_VALIDATOR=str(validator))
        path.write_text(json.dumps(presets))

    def test_translator_has_a_separate_identity_and_matches_the_release_pin(self):
        from test_project_setup import write_translator
        translator = write_translator(self.base, self.sdk)
        self.configure_translation(translator, self.compiler)
        with zipfile.ZipFile(self.package() / 'game.zip') as archive:
            tools = json.loads(archive.read('build-info.json'))['world']['graph']['tools']
            self.assertEqual(tools['spirvCrossSha256'], file_digest(translator))
            self.assertNotEqual(tools['spirvCrossSha256'], tools['slangcSha256'])
        translator.write_bytes(b'changed')
        with self.assertRaisesRegex(ToolingError, 'Repair Project Setup'):
            self.package()

    def test_changes_during_signing_retain_the_prior_archive(self):
        prior = self.package()
        archive = prior / 'game.zip'
        before = file_digest(archive)
        helper = self.sdk / 'lib/cmake/Ludus/shaders'
        for path in (helper / 'recipes.json', helper / 'compile_graph_stage.py', helper / 'visibility_buffer.slang',
                     self.sdk / 'share/Ludus/players' / world_release.EXECUTABLE,
                     self.compiler, self.manifest, self.project / 'CMakeUserPresets.json',
                     self.project / render_graph_bindings.FILE_NAME, self.sdk / 'share/Ludus/LudusSdkManifest.json'):
            with self.subTest(path=path):
                original = path.read_bytes()
                self.on_sign = lambda: path.write_bytes(original + b' ')
                try:
                    with self.assertRaises(ToolingError):
                        self.package()
                finally:
                    path.write_bytes(original)
                self.assertEqual(before, file_digest(archive))
                self.assertEqual([archive], list(prior.parent.glob('*/game.zip')))

    def test_recipe_change_during_compilation_is_rejected(self):
        recipe = self.sdk / 'lib/cmake/Ludus/shaders/recipes.json'
        self.builder.after_compile = lambda: recipe.write_bytes(b'{}')
        with self.assertRaisesRegex(ToolingError, 'changed during packaging'):
            self.package()
        self.assertFalse(list(self.project.glob('out/packages/*/*/game.zip')))


if __name__ == '__main__':
    unittest.main()
