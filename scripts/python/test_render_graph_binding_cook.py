"""Bound graph cooking (WB4): frozen choices, shared artifacts, invalidation, rejection and relocation.

The RG1 build and RG3 cook are replaced by a fake that derives each runtime from its package sources
and configuration, so every choice can be traced to the table without shader tools. The
`LUDUS_RG1_SLANG` case runs the real build and cook from a staged SDK shader helper.
"""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

sys.path.insert(0, str(Path(__file__).resolve().parent))

from ludus_tools import cli, render_graph, render_graph_build as build  # noqa: E402
from ludus_tools import render_graph_binding_cook as bound, render_graph_bindings as bindings  # noqa: E402
from ludus_tools.errors import ToolingError  # noqa: E402
from test_render_graph_bindings import FIXTURE, ROOT, SCENE, WORLD, stage_project  # noqa: E402

TITLE = 'title.world.json'
THIRD = 'third.world.json'
COMMON = 'graphs/Common 共用'


def digest(data):
    return hashlib.sha256(data).hexdigest()


class FakeRootCompiler:
    """RG1 build and RG3 cook: a runtime is a digest of its package's file contents and configuration.

    helpers adds closure entries that are not package files, as RG1 records staged SDK helpers.
    """

    def __init__(self, on_compile=None, helpers=None):
        self.on_compile = on_compile
        self.helpers = helpers or {}
        self.calls = []
        self.trees = set()

    def __call__(self, *, manifest, package_root, output, configurations, work, tools, cancel):
        self.calls.append(Path(package_root).name)
        files = sorted(path for path in Path(package_root).rglob('*') if path.is_file())
        sources = {path.relative_to(package_root).as_posix(): digest(path.read_bytes()) for path in files}
        sources.update(self.helpers)
        content = digest(b''.join(path.read_bytes() for path in files))
        if self.on_compile is not None:
            self.on_compile()
        hits = 1 if output in self.trees else 0
        self.trees.add(output)
        artifacts = {}
        for index, configuration in enumerate(configurations):
            runtime = Path(work) / f'{index}.lurgrt'
            runtime.write_bytes(b'LURGRT' + (content + configuration).encode())
            names = Path(str(runtime) + bound.NAMES_SUFFIX)
            names.write_bytes(b'{"resources":[]}\n')
            artifacts[configuration] = {'runtime': runtime, 'names': names,
                                        'interface_identity': digest(configuration.encode()),
                                        'profiles': ['metal']}
        return {'generation': build.identity(sources), 'sources': sources, 'tools': {}, 'cache_hits': hits,
                'cache_misses': 1 - hits, 'artifacts': artifacts}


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


class BindingCookTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name)
        self.root = self.base / 'project'
        self.fixture = json.loads(FIXTURE.read_text())
        stage_project(self.root, self.fixture)
        render_graph.new_workspace(self.base / 'template', renderer_static=True, profiles=['metal'])
        manifest = (self.base / 'template/main.lushader.json').read_bytes()
        for relative in self.fixture['bindings']['graphs'].values():
            (self.root / relative).with_name('main.lushader.json').write_bytes(manifest)
        # Common differs from Main and Alpha, which cook identical bytes for different targets.
        (self.root / COMMON / 'palette.slang').write_text('float3 Palette() { return float3(1, 0, 1); }\n')
        self.save(self.fixture['bindings'])
        self.output = self.base / 'cooked'
        self.compiler = FakeRootCompiler()

    def save(self, policy):
        bindings.save(self.root, json.dumps(policy).encode())

    def cook(self, **overrides):
        options = dict(project=self.root, output=self.output, root_compiler=self.compiler)
        options.update(overrides)
        return bound.cook(**options)

    def pointer(self):
        return (self.output / bound.POINTER).read_bytes()

    def reject(self, code, call):
        with self.assertRaises(ToolingError) as raised:
            call()
        self.assertEqual(raised.exception.code, code, raised.exception.message)
        return raised.exception.message

    def rows(self, manifest):
        return {(row['kind'], row['path']): row for row in manifest['targets']}

    def test_project_table_keeps_permissions_separate_from_shared_artifacts(self):
        result = self.cook()
        manifest = bound.current_package(self.output)
        self.assertEqual(result['identity'], manifest['identity'])
        self.assertEqual(manifest['scope'], 'project')
        self.assertEqual(manifest['binding'], {'source': 'file',
                                               'sha256': digest((self.root / bindings.FILE_NAME).read_bytes())})
        rows = self.rows(manifest)
        self.assertEqual(sorted(rows), [('scene', SCENE), ('world', WORLD), ('world', THIRD), ('world', TITLE)])

        def choices(target):
            return [(choice['graph'], choice['configuration']) for choice in rows[target]['choices']]
        self.assertEqual(choices(('world', TITLE)),
                         [('menu', 'Default'), ('menu', 'Night'), ('common', 'Default'), ('common', 'Night')])
        self.assertEqual(rows['world', TITLE]['default'], {'graph': 'menu', 'configuration': 'Night'})
        self.assertEqual(choices(('world', WORLD))[-1], (bindings.RASTER, 'Default'))
        self.assertEqual(rows['world', THIRD]['source'], 'shared')
        self.assertEqual(choices(('scene', SCENE)), [('study', 'Default'), ('study', 'Night')])
        # Main and Alpha are identical packages: Menu and Study share bytes, never permissions.
        menu = {choice['configuration']: choice['artifact'] for choice in rows['world', TITLE]['choices']
                if choice['graph'] == 'menu'}
        study = {choice['configuration']: choice['artifact'] for choice in rows['scene', SCENE]['choices']}
        self.assertEqual(menu, study)
        self.assertEqual(len(manifest['artifacts']), 4)
        self.assertEqual(len(manifest['payloads']), 8)
        self.reject('RenderGraphBindingCookDenied',
                    lambda: bound.select_choice(manifest, 'scene', SCENE, graph='menu', configuration='Default'))
        self.reject('RenderGraphBindingCookDenied', lambda: bound.select_choice(manifest, 'world', THIRD, graph='menu'))
        self.reject('RenderGraphBindingCookOutOfScope', lambda: bound.select_choice(manifest, 'world', 'other.world.json'))
        selected = bound.select_choice(manifest, 'world', TITLE)
        self.assertEqual((selected['graph'], selected['configuration']), ('menu', 'Night'))
        switched = bound.select_choice(manifest, 'world', TITLE, graph='common')
        self.assertEqual(switched['configuration'], 'Default')
        self.assertTrue((Path(result['package']) / switched['runtime']).is_file())
        raster = bound.select_choice(manifest, 'world', WORLD, graph=bindings.RASTER)
        self.assertIsNone(raster['artifact'])
        # The palette is a dependency of Common's build; it never becomes a graph choice.
        self.assertIn('palette.slang', manifest['graphs']['common']['sources'])
        self.assertEqual(sorted(manifest['graphs']), sorted(['menu', 'study', 'common', bindings.RASTER]))

    def test_single_target_and_single_choice_packages_exclude_unused_roots(self):
        targets = self.cook(worlds=[THIRD])
        manifest = bound.current_package(self.output)
        self.assertEqual(targets['scope'], 'targets')
        self.assertEqual(sorted(manifest['graphs']), ['common'])
        self.assertEqual(self.compiler.calls, ['Common 共用'])
        self.assertEqual(len(manifest['artifacts']), 2)

        choice = self.cook(worlds=[TITLE], graph='common', configuration='Night')
        manifest = bound.current_package(self.output)
        self.assertEqual(choice['scope'], 'choice')
        self.assertEqual(choice['previous'], targets['identity'])
        [row] = manifest['targets']
        self.assertEqual(row['default'], {'graph': 'common', 'configuration': 'Night'})
        self.assertEqual(len(row['choices']), 1)
        self.assertEqual(sorted(manifest['graphs']), ['common'])
        self.assertEqual(len(manifest['artifacts']), 1)
        self.reject('RenderGraphBindingCookDenied', lambda: bound.select_choice(manifest, 'world', TITLE, graph='menu'))
        self.reject('RenderGraphBindingCookDenied',
                    lambda: bound.select_choice(manifest, 'world', TITLE, configuration='Default'))
        # The default choice without explicit names is the authored default for that target.
        default = self.cook(worlds=[TITLE], configuration='Night')
        self.assertEqual(bound.current_package(self.output)['targets'][0]['default'],
                         {'graph': 'menu', 'configuration': 'Night'})
        self.assertEqual(default['graphs'], ['menu'])

    def test_clean_and_incremental_cooks_agree_and_survive_relocation(self):
        first = self.cook()
        again = self.cook()
        self.assertEqual(again['identity'], first['identity'])
        self.assertEqual(again['invalidated'], [])
        self.assertEqual(again['graph_cache_misses'], 0)
        clean = self.cook(output=self.base / 'clean', root_compiler=FakeRootCompiler())
        self.assertEqual(clean['identity'], first['identity'])
        self.assertEqual((Path(first['package']) / bound.MANIFEST).read_bytes(),
                         (Path(clean['package']) / bound.MANIFEST).read_bytes())
        moved = self.base / 'elsewhere' / 'package'
        shutil.copytree(first['package'], moved)
        shutil.rmtree(self.output)
        self.assertEqual(bound.verify_package(moved, expected_identity=first['identity'])['identity'], first['identity'])
        output = io.StringIO()
        with redirect_stdout(output):
            self.assertEqual(cli.main(['--json', 'render-graph', 'verify-bindings', str(moved), '--world', TITLE]), 0)
        report = json.loads(output.getvalue())['bound_graphs']
        self.assertEqual(report['identity'], first['identity'])
        self.assertEqual(report['selection']['graph'], 'menu')

    def test_binding_changes_invalidate_only_affected_targets(self):
        first = self.cook()
        policy = json.loads(json.dumps(self.fixture['bindings']))
        policy['targets'][0]['allowed'] = ['menu']
        self.save(policy)
        narrowed = self.cook()
        self.assertEqual(narrowed['previous'], first['identity'])
        self.assertEqual(narrowed['invalidated'], [{'kind': 'world', 'path': TITLE, 'change': 'changed'}])
        self.assertEqual(narrowed['graph_cache_misses'], 0)
        title = self.rows(bound.current_package(self.output))['world', TITLE]
        self.assertEqual({choice['graph'] for choice in title['choices']}, {'menu'})
        # A shared default reaches every inheriting target, and no target with its own row.
        policy['shared']['default']['configuration'] = 'Night'
        self.save(policy)
        shared = self.cook()
        self.assertEqual(shared['invalidated'], [{'kind': 'world', 'path': THIRD, 'change': 'changed'}])
        # A source edit changes the artifacts of every target that can select that root.
        (self.root / COMMON / 'palette.slang').write_text('float3 Palette() { return float3(0, 1, 0); }\n')
        edited = self.cook()
        self.assertEqual([change['path'] for change in edited['invalidated']], [WORLD, THIRD])
        self.assertEqual(bound.current_package(self.output)['binding']['sha256'],
                         digest((self.root / bindings.FILE_NAME).read_bytes()))

    def test_rejected_requests_keep_the_last_good_package(self):
        self.cook()
        prior = self.pointer()
        bindings_path = self.root / bindings.FILE_NAME
        saved = bindings_path.read_bytes()

        def edit_bindings():
            policy = json.loads(saved)
            policy['shared']['default']['configuration'] = 'Night'
            bindings_path.write_text(json.dumps(policy))

        def edit_source():
            (self.root / COMMON / 'palette.slang').write_text('// edited\n')
        presented = write_generation(self.base / 'presented', {'main.lurender.json': 'a' * 64})
        cases = [
            ('RenderGraphBinding', dict(worlds=['missing.world.json'])),
            ('RenderGraphBinding', dict(worlds=['../outside.world.json'])),
            ('RenderGraphBinding', dict(worlds=[THIRD], graph='study')),
            ('RenderGraphBinding', dict(worlds=[TITLE], configuration='Missing')),
            ('RenderGraphBindingCookMixed', dict(worlds=[TITLE, THIRD], graph='common')),
            ('RenderGraphBindingCookMixed', dict(worlds=[TITLE, TITLE])),
            ('RenderGraphBindingCookMixed', dict(graph='common')),
            ('RenderGraphBindingCookMixed', dict(worlds=[WORLD], graph=bindings.RASTER, presented_generation=presented)),
            ('RenderGraphBindingCookStale', dict(worlds=[THIRD], presented_generation=presented)),
            ('RenderGraphBindingCookStale', dict(root_compiler=FakeRootCompiler(on_compile=edit_source))),
            ('RenderGraphBindingCookStale', dict(root_compiler=FakeRootCompiler(on_compile=edit_bindings))),
            ('RenderGraphBindingCookUnsupported', dict(profile='spirv')),
            ('RenderGraphBindingCookCancelled', dict(cancel=lambda: True)),
        ]
        for code, options in cases:
            with self.subTest(code=code, options=sorted(options)):
                bindings_path.write_bytes(saved)
                (self.root / COMMON / 'palette.slang').write_text('float3 Palette() { return float3(1, 0, 1); }\n')
                self.reject(code, lambda: self.cook(**options))
                self.assertEqual(self.pointer(), prior)
        bindings_path.write_bytes(b'{"version": 2}')
        self.reject('RenderGraphBinding', self.cook)
        bindings_path.write_bytes(saved)
        self.reject('RenderGraphBindingCookSource', lambda: self.cook(output=self.root / COMMON / 'out'))
        bindings_path.write_bytes(saved)
        (self.root / 'graphs/Alpha/main.lushader.json').unlink()
        self.reject('RenderGraphBindingCookUnsupported', self.cook)
        self.assertEqual(self.pointer(), prior)
        self.assertEqual(sorted(path.name for path in self.output.iterdir() if path.name.startswith('.bound-')), [])

    def test_sdk_helpers_and_generated_sources_in_a_closure_are_not_package_files(self):
        # RG1 records staged SDK helpers (ForwardLit's _ludus_forward) and generated LUSL output in the
        # closure. They never exist in the package, so they are not stale package sources.
        helpers = {'_ludus_forward/complex.slang': 'a' * 64, 'shaders/palette.lusl.slang': 'b' * 64}
        result = self.cook(root_compiler=FakeRootCompiler(helpers=helpers))
        self.assertEqual(bound.current_package(self.output)['identity'], result['identity'])
        prior = self.pointer()
        # A package file at a closure path is still compared with what the build read.
        forward = self.root / COMMON / '_ludus_forward'
        forward.mkdir()
        (forward / 'complex.slang').write_text('// authored\n')
        self.reject('RenderGraphBindingCookStale', lambda: self.cook(root_compiler=FakeRootCompiler(helpers=helpers)))
        self.assertEqual(self.pointer(), prior)

    def test_matching_presented_generation_admits_its_single_choice(self):
        package = self.root / COMMON
        sources = {path.relative_to(package).as_posix(): digest(path.read_bytes())
                   for path in sorted(package.rglob('*')) if path.is_file()}
        presented = write_generation(self.base / 'presented', sources)
        result = self.cook(worlds=[THIRD], presented_generation=presented)
        self.assertEqual(result['scope'], 'choice')
        self.assertEqual(bound.current_package(self.output)['targets'][0]['default'],
                         {'graph': 'common', 'configuration': 'Default'})

    def test_legacy_projects_keep_discovery_and_engine_raster(self):
        (self.root / bindings.FILE_NAME).unlink()
        shutil.rmtree(self.root / 'graphs')
        result = self.cook()
        manifest = bound.current_package(self.output)
        self.assertEqual(manifest['binding'], {'source': 'legacy', 'sha256': None})
        self.assertEqual(manifest['payloads'], [])
        self.assertEqual(result['graphs'], [bindings.RASTER])
        for row in manifest['targets']:
            self.assertEqual(row['source'], 'legacy')
            self.assertEqual(row['choices'], [{'graph': bindings.RASTER, 'configuration': 'Default', 'artifact': None}])
        self.assertEqual([row['kind'] for row in manifest['targets']], ['world'] * 3)
        # Legacy discovery keys are root paths; Main starts with its declared default configuration.
        stage_project(self.base / 'discovered', self.fixture)
        for relative in self.fixture['bindings']['graphs'].values():
            shutil.copyfile(self.root.parent / 'template/main.lushader.json',
                            (self.base / 'discovered' / relative).with_name('main.lushader.json'))
        self.cook(project=self.base / 'discovered', output=self.base / 'discovered-out')
        manifest = bound.current_package(self.base / 'discovered-out')
        row = self.rows(manifest)['world', TITLE]
        self.assertEqual(row['default'], {'graph': 'graphs/Main/main.lurender.json', 'configuration': 'Default'})

    def test_verification_rejects_damaged_or_widened_tables(self):
        result = self.cook()
        package = Path(result['package'])
        manifest = json.loads((package / bound.MANIFEST).read_text())
        cases = []
        widened = json.loads(json.dumps(manifest))
        widened['targets'][0]['default'] = {'graph': 'menu', 'configuration': 'Default'}
        cases.append(widened)
        unused = json.loads(json.dumps(manifest))
        unused['graphs']['extra'] = dict(unused['graphs']['common'])
        cases.append(unused)
        wrong = json.loads(json.dumps(manifest))
        first = next(choice for choice in wrong['targets'][0]['choices'])
        first['artifact'] = 'f' * 64
        cases.append(wrong)
        for index, value in enumerate(cases):
            with self.subTest(case=index):
                copy = self.base / f'damaged-{index}'
                shutil.copytree(package, copy)
                (copy / bound.MANIFEST).write_bytes(build.encoded(value))
                self.reject('RenderGraphBindingCookPackage', lambda: bound.verify_package(copy))
        artifact = next(iter(manifest['artifacts'].values()))['runtime']
        copy = self.base / 'damaged-bytes'
        shutil.copytree(package, copy)
        (copy / artifact).write_bytes(b'damaged')
        self.reject('RenderGraphBindingCookPackage', lambda: bound.verify_package(copy))
        (self.output / bound.POINTER).write_text('{}')
        self.reject('RenderGraphBindingCookPackage', self.cook)

    def test_cli_cooks_raster_projects_without_shader_tools(self):
        (self.root / bindings.FILE_NAME).unlink()
        shutil.rmtree(self.root / 'graphs')
        output = io.StringIO()
        with redirect_stdout(output):
            self.assertEqual(cli.main(['--json', 'render-graph', 'cook-bindings', str(self.output),
                                       '--project', str(self.root), '--world', TITLE]), 0)
        result = json.loads(output.getvalue())['bound_graphs']
        self.assertEqual((result['scope'], result['targets'], result['artifacts']), ('targets', 1, 0))
        output = io.StringIO()
        with redirect_stdout(output):
            self.assertEqual(cli.main(['--json', 'render-graph', 'verify-bindings', str(self.output),
                                       '--world', THIRD]), 1)
        self.assertEqual(json.loads(output.getvalue())['error']['code'], 'RenderGraphBindingCookOutOfScope')


@unittest.skipUnless(os.environ.get('LUDUS_RG1_SLANG'), 'set LUDUS_RG1_SLANG for pinned compiler acceptance')
class RealBindingCookTests(unittest.TestCase):
    """The RG1 build and RG3 cook for two root packages, one imported library each."""

    def test_real_clean_incremental_and_single_choice_packages(self):
        with tempfile.TemporaryDirectory() as temporary:
            base = Path(temporary)
            project = base / 'project'
            for name in ('Main', 'Menu'):
                render_graph.new_workspace(project / 'graphs' / name, renderer_static=True, profiles=['metal'])
            color = project / 'graphs/Menu/main_shaders/color.slang'
            color.write_text(color.read_text().replace('return', '// Menu\n    return', 1))
            (project / 'assets').mkdir()
            for name in ('title', 'gallery'):
                (project / f'assets/{name}.world.json').write_text('{"version": 1, "entities": []}\n')
            bindings.save(project, json.dumps({
                'version': 1,
                'graphs': {'main': 'graphs/Main/main.lurender.json', 'menu': 'graphs/Menu/main.lurender.json'},
                'shared': {'allowed': ['main'], 'default': {'graph': 'main', 'configuration': 'Default'}},
                'targets': [{'world': 'assets/title.world.json', 'allowed': ['menu', bindings.RASTER],
                             'default': {'graph': 'menu', 'configuration': 'Default'}}]}).encode())
            helper = Path(os.environ['LUDUS_RG1_HELPER']) if os.environ.get('LUDUS_RG1_HELPER') else base / 'sdk'
            if not os.environ.get('LUDUS_RG1_HELPER'):
                helper.mkdir()
                for name in build.HELPERS:
                    shutil.copy(ROOT / ('config' if name.endswith('.json') else 'cmake/shaders') / name, helper / name)
            tools = {'helper': helper, 'compiler': os.environ['LUDUS_RG1_SLANG']}

            def cook(output, **options):
                return bound.cook(project=project, output=output, tool_resolver=lambda manifest: dict(tools),
                                  profile='metal', **options)
            first = cook(base / 'incremental')
            again = cook(base / 'incremental')
            clean = cook(base / 'clean')
            self.assertEqual(first['identity'], again['identity'])
            self.assertEqual(first['identity'], clean['identity'])
            self.assertGreater(first['graph_cache_misses'], 0)
            self.assertEqual(again['graph_cache_misses'], 0)
            manifest = bound.current_package(base / 'clean')
            self.assertEqual(sorted(manifest['graphs']), ['engine:raster', 'main', 'menu'])
            self.assertEqual(len(manifest['artifacts']), 2)
            self.assertIn('rasterize.lurender.json', manifest['graphs']['menu']['sources'])
            moved = base / 'moved'
            shutil.move(clean['package'], moved)
            self.assertEqual(bound.verify_package(moved)['identity'], clean['identity'])
            self.assertRaises(ToolingError, bound.select_choice, manifest, 'world', 'assets/gallery.world.json',
                              graph='menu')
            single = cook(base / 'single', worlds=['assets/gallery.world.json'], graph='main')
            single_manifest = bound.current_package(base / 'single')
            self.assertEqual(sorted(single_manifest['graphs']), ['main'])
            self.assertEqual(single['artifacts'], 1)


if __name__ == '__main__':
    unittest.main()
