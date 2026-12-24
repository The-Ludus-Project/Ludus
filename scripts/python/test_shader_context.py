"""Compiler-context export and optional real slangd semantic acceptance."""
import json
import base64
import io
import hashlib
from unittest.mock import patch
import os
from pathlib import Path
import queue
import shutil
import subprocess
import tempfile
import threading
import time
import unittest
from urllib.parse import unquote, urlparse

from ludus_tools import render_graph as graph, render_graph_build as build
from ludus_tools.shader_context import export_context, capture_draft, MAX_DRAFT_INPUT_BYTES, CONTEXT_OWNER_FILE
from ludus_tools.errors import ToolingError


# A stand-in luslc for prepare_sources: writes an empty module and report.
FAKE_LUSLC = """#!{python}
import pathlib, sys
arguments = sys.argv[1:]
pathlib.Path(arguments[arguments.index('--output') + 1]).write_text('// lowered\\n')
pathlib.Path(arguments[arguments.index('--report') + 1]).write_text('')
"""


class ShaderContextTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.graph = graph.new_workspace(self.root / 'source')
        self.manifest = build.new_build_sources(self.graph, profiles=('metal',))
        self.helper = self.root / 'helper'
        self.helper.mkdir()
        self.source = 'main_shaders/color.slang'
        self.output = self.root / 'language'

    def export(self, **options):
        return export_context(self.manifest, self.output, self.source, helper=self.helper, **options)

    def test_exact_compiler_wrapper_and_verbatim_unicode_crlf_editable_span(self):
        path = self.manifest.parent / self.source
        authored = b'// \xf0\x9f\x98\x80\r\nfloat4 Main(Varying value) { return float4(1); }\r\n'
        path.write_bytes(authored)
        result = self.export()
        unit = Path(unquote(urlparse(result['uri']).path)).read_bytes()
        self.assertEqual(unit, result['prefix'].encode() + authored + result['suffix'].encode())
        snapshot, _, schemas, programs, *_ = build.prepare_sources(self.manifest, self.helper)
        program = programs[result['context']]
        wrapper = build.shader_source(program, schemas)
        include = '#include "' + self.source + '"\n'
        self.assertEqual(wrapper.replace(include, authored.decode() + '\n'), unit.decode())
        self.assertEqual([{'id': 'Color', 'stage': 'fragment', 'programs': ['Color']}], result['contexts'])
        self.assertEqual(authored, snapshot.files[self.source])

    def test_text_only_changes_reuse_uri_but_dependency_and_schema_changes_invalidate(self):
        path = self.manifest.parent / self.source
        dependency = path.with_name('draft_api.slang')
        dependency.write_text('float ProjectValue() { return 1; }\n')
        path.write_text('#include "draft_api.slang"\n' + path.read_text())
        first = self.export()
        path.write_text(path.read_text() + '// new unsaved body\n')
        second = self.export()
        self.assertEqual(first['uri'], second['uri'])
        dependency.write_text('float ProjectValue() { return 2; }\n')
        third = self.export()
        self.assertNotEqual(first['uri'], third['uri'])
        manifest = json.loads(self.manifest.read_text())
        manifest['schemas'][0]['fields'][0]['id'] = 'RenamedField'
        self.manifest.write_text(json.dumps(manifest))
        # Use the geometry context, which actually consumes the changed schema.
        self.source = 'main_shaders/geometry.slang'
        changed = self.export()
        self.assertIn('RenamedField', changed['prefix'])

    def test_repeated_export_leaves_staged_files_a_language_server_reads_untouched(self):
        path = self.manifest.parent / self.source
        path.with_name('draft_api.slang').write_text('float ProjectValue() { return 1; }\n')
        path.write_text('#include "draft_api.slang"\n' + path.read_text())
        unit = Path(unquote(urlparse(self.export()['uri']).path))
        dependency = unit.with_name('draft_api.slang')
        written = dependency.read_bytes()
        for staged in (unit, dependency):
            os.utime(staged, (1, 1))
        self.export()
        self.assertEqual([unit.stat().st_mtime, dependency.stat().st_mtime], [1, 1])
        # A cancelled export can leave a partial file, which the next one repairs.
        dependency.write_bytes(b'')
        self.export()
        self.assertEqual(dependency.read_bytes(), written)

    def test_missing_context_escaping_source_and_output_inside_snapshot_are_rejected(self):
        with self.assertRaisesRegex(ToolingError, 'context no longer includes'):
            self.export(context='MissingProgram')
        with self.assertRaises(ToolingError):
            export_context(self.manifest, self.output, '../escape.slang', helper=self.helper)
        with self.assertRaisesRegex(ToolingError, 'separate from source snapshot'):
            export_context(self.manifest, self.manifest.parent / 'language', self.source, helper=self.helper)

    def test_navigation_inventory_maps_exact_captured_sources_and_not_project_paths(self):
        dependency = self.manifest.parent / 'main_shaders/helper.slang'
        dependency.write_bytes(b'// unicode \xf0\x9f\x98\x80\r\nfloat Helper() { return 1; }\r\n')
        source = self.manifest.parent / self.source
        source.write_text('#include "helper.slang"\n' + source.read_text())
        before = source.read_bytes()
        result = self.export()
        entries = {entry['file']: entry for entry in result['navigation_sources']}
        entry = entries['main_shaders/helper.slang']
        captured = Path(unquote(urlparse(entry['uri']).path))
        self.assertTrue(captured.resolve().is_relative_to(self.output.resolve()))
        self.assertFalse(captured.resolve().is_relative_to(self.manifest.parent.resolve()))
        self.assertEqual(dependency.read_bytes(), captured.read_bytes())
        self.assertEqual(hashlib.sha256(captured.read_bytes()).hexdigest(), entry['sha256'])
        self.assertEqual(before, source.read_bytes())

    def test_included_source_retains_its_relative_includes_and_comment_directives(self):
        parent = self.manifest.parent / self.source
        original = parent.read_text()
        parent.write_text('#include "editable.slang"\n' + original)
        self.source = 'main_shaders/editable.slang'
        editable = self.manifest.parent / self.source
        editable.write_text('/*\n#include "missing.slang"\n*/\n#include "other.slang"\nfloat Helper() { return Other(); }\n')
        editable.with_name('other.slang').write_text('float Other() { return 1; }\n')
        result = self.export()
        unit = Path(unquote(urlparse(result['uri']).path)).read_bytes()
        self.assertIn(editable.read_bytes(), unit)
        self.assertTrue(Path(unquote(urlparse(result['uri']).path)).with_name('other.slang').is_file())

    def test_shared_source_has_explicit_distinct_program_contexts(self):
        manifest = json.loads(self.manifest.read_text())
        depth = next(program for program in manifest['programs'] if program['id'] == 'Depth')
        depth['source'] = self.source
        self.manifest.write_text(json.dumps(manifest))
        first = self.export(context='Color')
        second = self.export(context='Depth')
        self.assertEqual({'Color', 'Depth'}, {item['id'] for item in first['contexts']})
        self.assertNotEqual(first['uri'], second['uri'])
        self.assertEqual('Depth', second['context'])
        self.assertEqual(['Color', 'Depth'], second['contexts'][0]['programs'])

    def test_slang_trace_fixture_captures_the_selected_source_and_include(self):
        manifest, source = make_slang_trace_fixture(self.root / 'fixture')
        snapshot, _, _, programs, *_ = build.capture_graph_shader_inputs(manifest, helper=self.helper)
        closure = snapshot.shader_closure(programs['Trace']['source'])
        self.assertIn(source, closure)
        self.assertIn('main_shaders/draft_api.slang', closure)

    def test_completion_fixture_exposes_each_operand_only_in_its_own_context(self):
        manifest = make_shared_source_contexts(self.root / 'fixture')
        (manifest.parent / self.source).write_text(SHARED_FIXTURE_BEFORE + 'material' + SHARED_FIXTURE_AFTER)
        output = self.root / 'fixture-language'
        color = export_context(manifest, output, self.source, helper=self.helper, context='Color')
        highlight = export_context(manifest, output, self.source, helper=self.helper, context='Highlight')
        self.assertEqual(['Color', 'Highlight'], [item['id'] for item in color['contexts']])
        self.assertIn('ConstantBuffer<Material> material;', color['prefix'])
        self.assertIn('ConstantBuffer<MaterialSettings> materialSettings;', color['prefix'])
        self.assertNotIn(' surface', color['prefix'])
        self.assertIn('ConstantBuffer<Material> surface;', highlight['prefix'])
        self.assertNotIn(' material;', highlight['prefix'])
        # The operands every context declares, for ranking and marking (#3039), come from the
        # same bindings as the generated surroundings the server reads.
        def operand(name, schema):
            return {'name': name, 'type': 'ConstantBuffer<' + schema + '>', 'value_type': schema, 'writable': False}
        expected = {'Color': [operand('material', 'Material'), operand('materialSettings', 'MaterialSettings')],
                    'Highlight': [operand('surface', 'Material'), operand('surfaceSettings', 'MaterialSettings')]}
        self.assertEqual(expected, color['operands'])
        self.assertEqual(expected, highlight['operands'])
        for unit, context in ((color, 'Color'), (highlight, 'Highlight')):
            for item in unit['operands'][context]:
                self.assertIn(item['type'] + ' ' + item['name'] + ';', unit['prefix'])

    def test_repeated_editable_include_fails_without_guessing_a_span(self):
        parent = self.manifest.parent / self.source
        parent.write_text('#include "repeated.slang"\n#include "repeated.slang"\n' + parent.read_text())
        self.source = 'main_shaders/repeated.slang'
        (self.manifest.parent / self.source).write_text('#pragma once\nfloat Value() { return 1; }\n')
        with self.assertRaisesRegex(ToolingError, 'more than once'):
            self.export()


    def test_captured_draft_is_private_and_removed_on_success_and_failure(self):
        stage = self.root / 'captured'
        authored = b'// unsaved \xf0\x9f\x98\x80\r\n'
        wire = json.dumps({'version': 1, 'files': {'shader/main.slang': base64.b64encode(authored).decode()}}).encode()
        with capture_draft(io.BytesIO(wire), stage) as captured:
            self.assertEqual(authored, (captured / 'shader/main.slang').read_bytes())
        self.assertFalse(stage.exists())
        with self.assertRaisesRegex(RuntimeError, 'backend failure'):
            with capture_draft(io.BytesIO(wire), stage):
                raise RuntimeError('backend failure')
        self.assertFalse(stage.exists())
        stage.mkdir()
        (stage / 'keep').write_text('user file')
        with self.assertRaisesRegex(ToolingError, 'must be new'):
            with capture_draft(io.BytesIO(wire), stage):
                self.fail('existing stage accepted')
        self.assertEqual('user file', (stage / 'keep').read_text())

    def test_capture_rejects_paths_base64_and_capacity_before_writing(self):
        stage = self.root / 'captured'
        for files in ({'../escape': 'eA=='}, {'file': 'invalid!'}, {'file': 1}, {}):
            with self.subTest(files=files), self.assertRaises(ToolingError):
                with capture_draft(io.BytesIO(json.dumps({'version': 1, 'files': files}).encode()), stage):
                    self.fail('invalid capture accepted')
            self.assertFalse(stage.exists())
        oversized = base64.b64encode(b'x' * (build.MAX_FILE + 1)).decode()
        with self.assertRaises(ToolingError):
            with capture_draft(io.BytesIO(json.dumps({'version': 1, 'files': {'file': oversized}}).encode()), stage):
                self.fail('oversized decoded file accepted')
        with patch('ludus_tools.shader_context.MAX_DRAFT_INPUT_BYTES', 8):
            with self.assertRaises(ToolingError):
                with capture_draft(io.BytesIO(b'x' * 9), stage):
                    self.fail('oversized wire accepted')
        self.assertFalse(stage.exists())

    @unittest.skipIf(os.name == 'nt', 'the stand-in luslc is a POSIX script')
    def test_lusl_source_exports_a_language_server_context(self):
        luslc = self.root / 'luslc'
        luslc.write_text(FAKE_LUSLC.format(python=__import__('sys').executable))
        luslc.chmod(0o755)
        source = 'main_shaders/color.lusl'
        (self.manifest.parent / source).write_text('#include "graph_schemas.luslh"\n', encoding='utf-8')
        manifest = json.loads(self.manifest.read_text(encoding='utf-8'))
        for program in manifest['programs']:
            if program['source'] == self.source:
                program['source'] = source
        self.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        with patch.dict(os.environ, {'LUDUS_LUSLC': str(luslc)}):
            payload = export_context(self.manifest, self.output, source, helper=self.helper)
        self.assertEqual(payload['language'], 'lusl')
        self.assertEqual((payload['prefix'], payload['suffix']), ('', ''))
        staged = Path(unquote(urlparse(payload['uri']).path))
        self.assertEqual(staged.read_text(encoding='utf-8'), '#include "graph_schemas.luslh"\n')
        directory = Path(payload['server_arguments'][2])
        self.assertEqual(payload['server_arguments'][:2], ['lsp', '--root'])
        self.assertEqual(staged, directory / source)
        self.assertIn('_ludus_graph', payload['server_arguments'])
        header = (directory / '_ludus_graph' / 'graph_schemas.luslh').read_text(encoding='utf-8')
        self.assertIn('struct RasterVarying', header)
        files = {entry['file'] for entry in payload['navigation_sources']}
        self.assertIn(source, files)
        self.assertEqual(payload['contexts'][0]['programs'], ['Color'])

    def test_header_uses_executable_owners_and_stages_only_the_selected_draft(self):
        package = self.manifest.parent
        value = json.loads(self.manifest.read_text())
        for program in value['programs']:
            program['source'] = program['source'].replace('.slang', '.lusl')
        self.manifest.write_text(json.dumps(value))
        header = 'main_shaders/shared.luslh'
        color = 'main_shaders/color.lusl'
        depth = 'main_shaders/depth.lusl'
        (package / color).write_text('#include "bridge.luslh"\n')
        (package / 'main_shaders/bridge.luslh').write_text('#include "shared.luslh"\n')
        (package / depth).write_text('#include "main_shaders/shared.luslh"\n')
        (package / 'main_shaders/geometry.lusl').write_text('// #include "shared.luslh"\n')
        (package / header).write_bytes(b'#pragma once\r\n// draft\r\n')
        first = export_context(self.manifest, self.output, header, helper=self.helper)
        self.assertEqual(first['context'], 'Color')
        self.assertEqual([(item['id'], item['programs']) for item in first['contexts']],
                         [('Color', ['Color']), ('Depth', ['Depth'])])
        self.assertEqual(first['language'], 'lusl')
        self.assertEqual((first['prefix'], first['suffix']), ('', ''))
        directory = Path(first['server_arguments'][2])
        self.assertEqual(first['uri'], (directory / header).as_uri())
        self.assertEqual((directory / header).read_bytes(), (package / header).read_bytes())
        self.assertIn(color, first['server_arguments'])
        self.assertIn('struct RasterVarying', (directory / '_ludus_graph/graph_schemas.luslh').read_text())
        self.assertEqual({entry['file'] for entry in first['navigation_sources']} - {''},
                         {color, 'main_shaders/bridge.luslh', header})
        second = export_context(self.manifest, self.output, header, helper=self.helper, context='Depth')
        self.assertEqual(second['context'], 'Depth')
        self.assertIn(depth, second['server_arguments'])
        self.assertEqual({entry['file'] for entry in second['navigation_sources']} - {''}, {depth, header})
        (package / depth).write_text('')
        with self.assertRaisesRegex(ToolingError, 'context no longer includes'):
            export_context(self.manifest, self.output, header, helper=self.helper, context='Depth')
        (package / color).write_text('')
        (package / 'shared.luslh').write_text('')
        (package / depth).write_text('#include "shared.luslh"\n')
        # The file beside depth.lusl shadows the same name at the package root.
        with self.assertRaisesRegex(ToolingError, 'no executable program includes this header'):
            export_context(self.manifest, self.output, 'shared.luslh', helper=self.helper)
        (package / depth).write_text('')
        with self.assertRaisesRegex(ToolingError, 'no executable program includes this header'):
            export_context(self.manifest, self.output, header, helper=self.helper)

    @unittest.skipIf(os.name == 'nt', 'the stand-in luslc is a POSIX script')
    def test_linked_ray_callback_keeps_its_authored_context_and_typed_storage(self):
        from test_render_graph_ray import ROOT, stage_helper
        fixtures = ROOT / 'tests/sdk_consumer/rg2'
        fixture = fixtures / 'ray_storage_bindings'
        root = self.root / 'storage'
        shaders = root / 'main_shaders'
        shaders.mkdir(parents=True)
        for stage in ('geometry', 'color', 'depth'):
            shutil.copy(fixtures / 'scene_ray/main_shaders' / (stage + '.slang'), shaders)
        for name in ('surface.slang', 'storage.lusl'):
            shutil.copy(fixture / name, shaders)
        shutil.copy(fixture / 'main.lurender.json', root)
        manifest = root / 'main.lushader.json'
        manifest.write_text((fixture / 'main.lushader.json.in').read_text().replace(
            '@storage_language@', 'lusl').replace('@storage_function@', 'GenerateRay').replace(
            '@RG2_TEST_PROFILES@', '["metal"]'))
        helper = stage_helper(self.root / 'ray-helpers')
        luslc = self.root / 'luslc'
        luslc.write_text(FAKE_LUSLC.format(python=__import__('sys').executable))
        luslc.chmod(0o755)
        with patch.dict(os.environ, {'LUDUS_LUSLC': str(luslc)}):
            payload = export_context(manifest, self.output, 'main_shaders/storage.lusl', helper=helper)
            self.assertEqual(payload['contexts'], [{'id': 'Generate', 'stage': 'ray_generation', 'programs': ['Generate']}])
            directory = Path(payload['server_arguments'][2])
            header = (directory / '_ludus_graph/graph_schemas.luslh').read_text()
            self.assertIn('StructuredBuffer<ProbeRecord> Reference;', header)
            self.assertIn('RWStructuredBuffer<ProbeRecord> Written;', header)
            self.assertIn('float32x2 First;\n        float32x2 Second;', header)
            shared = shaders / 'shared.luslh'
            shared.write_text('#pragma once\n')
            module = shaders / 'storage.lusl'
            module.write_text('#include "shared.luslh"\n' + module.read_text())
            included = export_context(manifest, self.output, 'main_shaders/shared.luslh', helper=helper)
            self.assertEqual(included['contexts'], payload['contexts'])
            directory = Path(included['server_arguments'][2])
            self.assertEqual((directory / '_ludus_graph/graph_schemas.luslh').read_text(), header)
            value = json.loads(manifest.read_text())
            bindings = next(p['bindings'] for p in value['programs'] if p['id'] == 'Generate')
            bindings[1]['slot'] = bindings[0]['slot']
            manifest.write_text(json.dumps(value))
            with self.assertRaisesRegex(ToolingError, 'duplicate or colliding storage binding'):
                export_context(manifest, self.output, 'main_shaders/storage.lusl', helper=helper)

    def test_context_cleanup_only_removes_previous_owned_contexts(self):
        first = self.export()
        previous = Path(unquote(urlparse(first['uri']).path)).parents[1]
        unowned = self.output / 'context-user'
        unowned.mkdir()
        (unowned / 'keep').write_text('user file')
        other = self.output / 'other'
        other.mkdir()
        (self.manifest.parent / self.source).with_name('dependency.slang').write_text('float Other() { return 1; }')
        source = self.manifest.parent / self.source
        source.write_text('#include "dependency.slang"\n' + source.read_text())
        second = self.export()
        self.assertNotEqual(first['uri'], second['uri'])
        self.assertFalse(previous.exists())
        self.assertEqual('user file', (unowned / 'keep').read_text())
        self.assertTrue(other.is_dir())
        self.assertTrue(Path(unquote(urlparse(second['uri']).path)).parents[1].joinpath(CONTEXT_OWNER_FILE).is_file())


class ShaderLanguagePeer:
    """Independent stdio client for checking compiler-owned editing contexts."""
    def __init__(self, program, workspace, arguments=()):
        self.process = subprocess.Popen([program, *arguments], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.messages = queue.Queue()
        self.thread = threading.Thread(target=self.read, daemon=True)
        self.thread.start()
        self.serial = 0
        self.call('initialize', {'rootUri': Path(workspace).as_uri(), 'capabilities': {
            'general': {'positionEncodings': ['utf-16']}, 'workspace': {'configuration': True},
            'textDocument': {'completion': {'completionItem': {'snippetSupport': False}}}}})
        self.notify('initialized', {})

    def read(self):
        while True:
            header = self.process.stdout.readline()
            if not header:
                return
            length = int(header.split(b':')[1])
            self.process.stdout.readline()
            self.messages.put(json.loads(self.process.stdout.read(length)))

    def send(self, message):
        body = json.dumps(dict(jsonrpc='2.0', **message)).encode()
        self.process.stdin.write(b'Content-Length: ' + str(len(body)).encode() + b'\r\n\r\n' + body)
        self.process.stdin.flush()

    def notify(self, method, parameters):
        self.send({'method': method, 'params': parameters})

    def call(self, method, parameters):
        self.serial += 1
        serial = self.serial
        self.send({'id': serial, 'method': method, 'params': parameters})
        while True:
            message = self.messages.get(timeout=15)
            if 'method' in message and 'id' in message:
                result = None
                if message['method'] == 'workspace/configuration':
                    result = [[] if item['section'] in ('slang.predefinedMacros', 'slang.additionalSearchPaths') else
                              False if item['section'] == 'slang.searchInAllWorkspaceDirectories' else None
                              for item in message['params']['items']]
                self.send({'id': message['id'], 'result': result})
            if message.get('id') == serial and 'method' not in message:
                if 'error' in message:
                    raise AssertionError(message['error'])
                return message['result']

    def close(self):
        self.process.kill()
        self.process.wait(timeout=5)
        self.process.stdin.close()
        self.process.stdout.close()
        self.thread.join(timeout=5)


# docs/architecture/code-editor.md, performance budgets: warm completion p95.
WARM_COMPLETION_BUDGET_SECONDS = 0.150
WARM_COMPLETION_SAMPLES = 20
# The sample the p95 reads after sorting WARM_COMPLETION_SAMPLES timings.
WARM_COMPLETION_P95_INDEX = WARM_COMPLETION_SAMPLES * 95 // 100 - 1
SHARED_FIXTURE_BEFORE = ('float4 Shade(Material parameters)\n{\n    return float4(parameters.tint * parameters.gain, 1);\n}\n'
                         'float4 PSMain(RasterVarying value)\n{\n    return Shade(')
SHARED_FIXTURE_AFTER = ');\n}\n'


def make_slang_trace_fixture(root):
    """Select an authored Slang callback even when the shipped starter uses LUSL."""
    graph_path = graph.new_workspace(root / 'source', output='offscreen', renderer_static=True,
                                     profiles=('metal',), template='simple-compute-ray-tracing')
    manifest = graph_path.with_name('main.lushader.json')
    source = 'main_shaders/trace.slang'
    value = json.loads(manifest.read_text())
    trace = next(program for program in value['programs'] if program['id'] == 'Trace')
    trace['source'] = source
    manifest.write_text(json.dumps(value))
    path = manifest.parent / source
    helper = path.with_name('draft_api.slang')
    helper.write_text('float ProjectTint(float value) { return value; }\n')
    path.write_text('#include "draft_api.slang"\nfloat3 TracePixel(SceneContext scene, RayLaunch launch, inout RayQueryContext queries) { return 0; }\n')
    return manifest, source


def make_shared_source_contexts(root):
    """The PLDI '12 completion fixture (code editor M7): color.slang is the source of two programs
    the graph runs, Color and Highlight. Each binds its own Material operand (material, surface)
    and a similarly named operand of the wrong type (materialSettings, surfaceSettings).
    After Perelman, Gulwani, Ball and Grossman, "Type-Directed Completion of Partial Expressions",
    PLDI 2012, pp. 275-286, §2: an expected-type criterion for completing a partial argument.
    Ludus records the current provider against it before any ranking change."""
    graph_path = graph.new_workspace(root / 'source')
    manifest = build.new_build_sources(graph_path, profiles=('metal',))
    value = json.loads(manifest.read_text())
    value['schemas'].append({'id': 'MaterialSettings', 'role': 'Uniform', 'fields': [{'id': 'exposure', 'type': 'Float32'}]})
    color = next(program for program in value['programs'] if program['id'] == 'Color')
    color['bindings'].append({'id': 'materialSettings', 'schema': 'MaterialSettings', 'slot': 1})
    value['programs'].append(dict(color, id='Highlight', bindings=[
        {'id': 'surface', 'schema': 'Material', 'slot': 0},
        {'id': 'surfaceSettings', 'schema': 'MaterialSettings', 'slot': 1}]))
    technique = next(item for item in value['techniques'] if item['id'] == 'DefaultStaticOpaque.ColorAndDepth')
    value['techniques'].append(dict(technique, id='DefaultStaticMasked.ColorAndDepth', fragment='Highlight'))
    manifest.write_text(json.dumps(value))
    # The graph runs Highlight through a masked Raster, so both contexts are live.
    library_path = graph_path.with_name('rasterize.lurender.json')
    library = json.loads(library_path.read_text())
    masked = json.loads(json.dumps(next(item for item in library['configurations'] if item['id'] == 'ColorAndDepth')))
    masked['id'] = 'MaskedColor'
    for node in masked['nodes']:
        if node.get('kind') == 'Raster':
            node['material'] = 'DefaultMasked'
    library['configurations'].append(masked)
    library_path.write_text(json.dumps(library))
    root_graph = json.loads(graph_path.read_text())
    highlight = json.loads(json.dumps(root_graph['configurations'][0]))
    highlight['id'] = 'Highlight'
    for node in highlight['nodes']:
        if node['id'] == 'raster':
            node['configuration'] = 'MaskedColor'
    root_graph['configurations'].append(highlight)
    graph_path.write_text(json.dumps(root_graph))
    return manifest


def read_expected_type(help):
    """The active parameter's type in a signatureHelp reply, as the editor reads it
    (ReadCodeExpectedParameter): modifiers and the parameter name dropped."""
    signature = help['signatures'][help.get('activeSignature', 0)]
    parameter = signature['parameters'][signature.get('activeParameter', help.get('activeParameter', 0))]['label']
    text = signature['label'][parameter[0]:parameter[1]] if isinstance(parameter, list) else parameter
    words = [word for word in text.split() if word not in ('in', 'out', 'inout', 'ref', 'const', 'uniform', 'constref')]
    return ' '.join(words[:-1])


def rank_by_expected_type(labels, operands, expected):
    """The editor's order at a call argument (CodeAssistance::showCompletions): operands of the
    expected type first, everything else after in its previous order, none removed."""
    fitting = {item['name'] for item in operands if expected in (item['type'], item['value_type'])}
    return sorted(labels, key=lambda label: label not in fitting)


def find_contexts_lacking(name, operands_by_context):
    """The contexts compiling the source that do not declare `name`, as the editor marks it."""
    return [context for context, items in operands_by_context.items() if name not in {item['name'] for item in items}]


def position_after(text):
    """The LSP position (UTF-16 columns) at the end of `text`."""
    return {'line': text.count('\n'), 'character': len(text.rsplit('\n', 1)[-1].encode('utf-16-le')) // 2}


@unittest.skipUnless(os.environ.get('LUDUS_TEST_SLANGD') and os.environ.get('LUDUS_RG1_HELPER'),
                     'set LUDUS_TEST_SLANGD and LUDUS_RG1_HELPER for real Slang semantic acceptance')
class SlangSemanticAcceptance(unittest.TestCase):
    def test_scene_material_shader_and_unsaved_package_symbols_use_compiler_context(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, source = make_slang_trace_fixture(root)
            context = export_context(manifest, root / 'language', source, helper=os.environ['LUDUS_RG1_HELPER'])
            peer = ShaderLanguagePeer(os.environ['LUDUS_TEST_SLANGD'], root / 'language')
            try:
                previous = ''
                for serial, (probe, method, expected) in enumerate((
                    ('scene.', 'completion', 'Version'),
                    ('material.', 'completion', 'BaseColor'),
                    ('Evaluat', 'completion', 'EvaluateMaterial'),
                    ('EvaluateMaterial(scene, ', 'signatureHelp', 'SurfaceHit hit'),
                    ('TraceClosest(scene, queries, ', 'signatureHelp', 'Ray ray'),
                    ('ProjectTint(', 'signatureHelp', 'float value'),
                ), 1):
                    before = '#include "draft_api.slang"\n// \U0001f600\nfloat3 TracePixel(SceneContext scene, RayLaunch launch, inout RayQueryContext queries) {\n MaterialSample material = (MaterialSample)0;\n '
                    source_text = before + probe + '\n return 0;\n}\n'
                    text = context['prefix'] + source_text + context['suffix']
                    prefix = context['prefix'] + before + probe
                    position = {'line': prefix.count('\n'), 'character': len(prefix.rsplit('\n', 1)[-1].encode('utf-16-le')) // 2}
                    if serial == 1:
                        peer.notify('textDocument/didOpen', {'textDocument': {'uri': context['uri'], 'languageId': 'slang', 'version': serial, 'text': text}})
                    else:
                        peer.notify('textDocument/didChange', {'textDocument': {'uri': context['uri'], 'version': serial}, 'contentChanges': [{'range': {'start': {'line': 0, 'character': 0}, 'end': {'line': previous.count('\n'), 'character': len(previous.rsplit('\n', 1)[-1].encode('utf-16-le')) // 2}}, 'text': text}]})
                    previous = text
                    result = peer.call('textDocument/' + method, {'textDocument': {'uri': context['uri']}, 'position': position})
                    if method == 'completion':
                        items = result if isinstance(result, list) else result.get('items', [])
                        self.assertIn(expected, [item['label'] for item in items], probe)
                    else:
                        self.assertTrue(any(expected in item['label'] for item in result['signatures']), (probe, result))
                        if probe.startswith('EvaluateMaterial'):
                            self.assertEqual(1, result['activeParameter'])
            finally:
                peer.close()

    def test_completion_offers_the_selected_contexts_operand_and_the_edit_compiles_there(self):
        """PLDI '12 fixture (code editor M7): an incomplete resource argument in a helper call in
        a source two contexts share. Each context lists its own compatible operand and never the
        other context's. The server's order is not type-directed, so the editor ranks by the
        parameter type signature help reports and the operands the export lists (#3039): the
        compatible operand comes first, the wrong-type one stays, and both are marked as missing
        from the other context. The accepted edit compiles in the selected context only, so the
        normal cook of the shared source rejects it in the other context. Warm completion with
        its signature help stays within the editor budget."""
        slangd = Path(os.environ['LUDUS_TEST_SLANGD'])
        slangc = slangd.with_name('slangc' + slangd.suffix)
        if slangc.is_file() == False:
            self.skipTest('slangc is not beside LUDUS_TEST_SLANGD')
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest = make_shared_source_contexts(root)
            source = 'main_shaders/color.slang'
            path = manifest.parent / source
            path.write_text(SHARED_FIXTURE_BEFORE + SHARED_FIXTURE_AFTER)
            helper = os.environ['LUDUS_RG1_HELPER']
            peer = ShaderLanguagePeer(str(slangd), root / 'language')
            try:
                version = 0
                for context, compatible, wrong_type, foreign in (('Color', 'material', 'materialSettings', 'surface'),
                                                                 ('Highlight', 'surface', 'surfaceSettings', 'material')):
                    unit = export_context(manifest, root / 'language', source, helper=helper, context=context)
                    self.assertEqual(context, unit['context'])
                    text = unit['prefix'] + SHARED_FIXTURE_BEFORE + SHARED_FIXTURE_AFTER + unit['suffix']
                    position = position_after(unit['prefix'] + SHARED_FIXTURE_BEFORE)
                    version += 1
                    peer.notify('textDocument/didOpen', {'textDocument': {'uri': unit['uri'], 'languageId': 'slang', 'version': version, 'text': text}})
                    timings = []
                    completion_timings = []
                    labels = []
                    expected = ''
                    # The first request is cold; the budget is for warm completion. The editor asks
                    # for signature help beside completion, so a sample times both.
                    for sample in range(WARM_COMPLETION_SAMPLES + 1):
                        start = time.perf_counter()
                        parameters = {'textDocument': {'uri': unit['uri']}, 'position': position}
                        result = peer.call('textDocument/completion', parameters)
                        completed = time.perf_counter()
                        expected = read_expected_type(peer.call('textDocument/signatureHelp', parameters))
                        if sample > 0:
                            timings.append(time.perf_counter() - start)
                            completion_timings.append(completed - start)
                        items = result if isinstance(result, list) else result.get('items', [])
                        labels = [item['label'] for item in items]
                    peer.notify('textDocument/didClose', {'textDocument': {'uri': unit['uri']}})
                    self.assertIn(compatible, labels, context)
                    self.assertNotIn(foreign, labels, context)
                    # The server is not type-directed: the wrong-type operand follows the compatible one.
                    self.assertIn(wrong_type, labels, context)
                    self.assertEqual('Material', expected, context)
                    operands = unit['operands']
                    ranked = rank_by_expected_type(labels, operands[context], expected)
                    self.assertEqual(compatible, ranked[0], context)
                    self.assertGreater(ranked.index(wrong_type), 0, context)
                    self.assertEqual(len(labels), len(ranked), 'ranking hides nothing')
                    other = 'Highlight' if context == 'Color' else 'Color'
                    self.assertEqual([other], find_contexts_lacking(compatible, operands), context)
                    self.assertEqual([other], find_contexts_lacking(wrong_type, operands), context)
                    timings.sort()
                    completion_timings.sort()
                    if os.environ.get('LUDUS_REPORT_COMPLETION_TIMING'):
                        print(context, 'items', len(labels), 'server index', labels.index(compatible), labels.index(wrong_type),
                              'ranked index', ranked.index(compatible), ranked.index(wrong_type),
                              'completion p95 ms', round(completion_timings[WARM_COMPLETION_P95_INDEX] * 1000, 2),
                              'with signature help p95 ms', round(timings[WARM_COMPLETION_P95_INDEX] * 1000, 2),
                              'max ms', round(timings[-1] * 1000, 2))
                    self.assertLessEqual(timings[WARM_COMPLETION_P95_INDEX], WARM_COMPLETION_BUDGET_SECONDS, (context, timings))
                    # Accepting the suggestion: the edited unit compiles for this context only.
                    for operand, should_compile in ((compatible, True), (foreign, False), (wrong_type, False)):
                        path.write_text(SHARED_FIXTURE_BEFORE + operand + SHARED_FIXTURE_AFTER)
                        edited = export_context(manifest, root / 'language', source, helper=helper, context=context)
                        compiled = subprocess.run([str(slangc), unquote(urlparse(edited['uri']).path), '-entry', 'rgEntry',
                                                   '-stage', 'fragment', '-target', 'metal', '-o', str(root / 'unit.metal')],
                                                  capture_output=True, text=True, timeout=120)
                        self.assertEqual(should_compile, compiled.returncode == 0, (context, operand, compiled.stderr))
                    path.write_text(SHARED_FIXTURE_BEFORE + SHARED_FIXTURE_AFTER)
            finally:
                peer.close()
            # The normal cook compiles the shared source in every context, so an operand that only
            # the selected context declares is rejected at the edited line, naming the other program.
            line = SHARED_FIXTURE_BEFORE.count('\n') + 1
            column = len(SHARED_FIXTURE_BEFORE.rsplit('\n', 1)[-1]) + 1
            for operand, other in (('material', 'Highlight'), ('surface', 'Color')):
                path.write_text(SHARED_FIXTURE_BEFORE + operand + SHARED_FIXTURE_AFTER)
                with self.assertRaises(ToolingError) as raised:
                    build.build_package(manifest, root / 'build', helper=Path(helper), compiler=slangc)
                self.assertEqual('RenderGraphBuildShader', raised.exception.code)
                self.assertEqual([(other, {'source': source, 'line': line, 'column': column, 'length': len(operand)})],
                                 [(item['program'], item['location']) for item in raised.exception.diagnostics])
