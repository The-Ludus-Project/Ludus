"""Tests of LUSL program sources in render-graph builds (ludus_tools.render_graph_language)."""

import os
import stat
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))

from ludus_tools import render_graph_build as build  # noqa: E402
from ludus_tools import render_graph_language as language  # noqa: E402
from ludus_tools.errors import ToolingError  # noqa: E402

# A stand-in luslc that records its arguments and the files of its snapshot, then writes a module
# and a report with one specialization per `template` line of the source.
FAKE_LUSLC = textwrap.dedent('''\
    #!{python}
    import json, pathlib, sys
    arguments = sys.argv[1:]
    root = pathlib.Path(arguments[arguments.index('--root') + 1])
    output = pathlib.Path(arguments[arguments.index('--output') + 1])
    report = pathlib.Path(arguments[arguments.index('--report') + 1])
    if 'fail' in arguments[-1]:
        sys.stderr.write(arguments[-1] + '(3,5): error LUSL0504 type-mismatch: expected uint32\\n')
        sys.exit(1)
    files = sorted(p.relative_to(root).as_posix() for p in root.rglob('*') if p.is_file())
    output.write_text('// lowered ' + json.dumps({{'arguments': arguments, 'files': files}}) + '\\n')
    source = (root / arguments[-1]).read_text()
    lines = [f'specialization\\t{{arguments[-1]}}:1\\tShade<T{{i}}>\\t_luslSpecialization{{i}}_Shade'
             for i in range(source.count('template'))]
    if 'groupshared' in source:
        lines.append(f'groupshared-clear\\t{{arguments[-1]}}:2\\t{{arguments[-1]}}:3\\t1024')
    report.write_text(''.join(line + '\\n' for line in lines))
''')


@unittest.skipIf(os.name == 'nt', 'the stand-in luslc is a POSIX script')
class RenderGraphLanguageTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        base = Path(self.directory.name)
        self.root = base / 'graph'
        self.helper = base / 'helper'
        self.root.mkdir()
        self.helper.mkdir()
        self.luslc = base / 'luslc'
        self.luslc.write_text(FAKE_LUSLC.format(python=sys.executable))
        self.luslc.chmod(self.luslc.stat().st_mode | stat.S_IXUSR)
        (self.helper / 'ray_shader.luslh').write_text('#pragma once\nextern slang\n{\n};\n')
        (self.helper / 'foundation_math.luslh').write_text('#pragma once\nextern slang "math.slang"\n{\n};\n')
        (self.helper / 'math.slang').write_text('static const float PI = 3.14;\n')

    def tearDown(self):
        self.directory.cleanup()

    def write(self, path, text):
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text)

    def lower(self, programs, **options):
        snapshot = build.Snapshot(self.root)
        tool, reports = language.lower_sources(snapshot, programs, self.helper, build, luslc=self.luslc, **options)
        self.reports = reports
        return snapshot, tool

    def test_lowers_each_source_once_and_points_programs_at_the_module(self):
        self.write('main_shaders/common.luslh', '#include "ray_shader.luslh"\n#include "foundation_math.luslh"\n')
        self.write('main_shaders/miss.lusl', '#include "common.luslh"\nfloat32x3 ShadeMiss(in Ray ray);\n')
        self.write('main_shaders/unused.luslh', '')
        programs = {'Miss': {'source': 'main_shaders/miss.lusl'}, 'Other': {'source': 'main_shaders/miss.lusl'},
                    'Slang': {'source': 'main_shaders/color.slang'}}
        snapshot, tool = self.lower(programs, style='warn')
        self.assertEqual(tool, self.luslc)
        generated = 'main_shaders/miss.lusl.slang'
        self.assertEqual(programs['Miss']['source'], generated)
        self.assertEqual(programs['Miss']['language_source'], 'main_shaders/miss.lusl')
        self.assertEqual(programs['Other']['source'], generated)
        self.assertEqual(programs['Slang']['source'], 'main_shaders/color.slang')
        self.assertIn(generated, snapshot.generated)
        text = snapshot.files[generated].decode()
        # Headers resolve beside the file, from the root, then from the SDK directory.
        for path in ('main_shaders/miss.lusl', 'main_shaders/common.luslh', '_ludus_ray/ray_shader.luslh',
                     '_ludus_ray/foundation_math.luslh', '_ludus_ray/math.slang'):
            self.assertIn('"' + path + '"', text)
        self.assertNotIn('unused.luslh', text)
        self.assertIn('"--include-directory", "_ludus_ray"', text)
        self.assertIn('"--style", "warn"', text)
        # SDK headers join the snapshot as engine files; the generated module is not re-read.
        self.assertEqual(snapshot.external['_ludus_ray/ray_shader.luslh'], self.helper / 'ray_shader.luslh')
        snapshot.verify()

    def test_graphs_without_lusl_need_no_luslc(self):
        snapshot = build.Snapshot(self.root)
        programs = {'Color': {'source': 'main_shaders/color.slang'}}
        self.assertEqual(language.lower_sources(snapshot, programs, self.helper, build, luslc=None), (None, {}))
        self.assertEqual(snapshot.files, {})

    def test_reports_luslc_failures_missing_tools_and_bad_styles(self):
        self.write('main_shaders/fail.lusl', 'void Broken();\n')
        with self.assertRaises(ToolingError) as failure:
            self.lower({'Broken': {'source': 'main_shaders/fail.lusl'}})
        self.assertIn('error LUSL0504', str(failure.exception))
        self.write('main_shaders/miss.lusl', '')
        with self.assertRaises(ToolingError) as style:
            self.lower({'Miss': {'source': 'main_shaders/miss.lusl'}}, style='loose')
        self.assertIn('strict, warn, off', str(style.exception))
        snapshot = build.Snapshot(self.root)
        previous = os.environ.pop('LUDUS_LUSLC', None)
        try:
            with self.assertRaises(ToolingError) as missing:
                language.lower_sources(snapshot, {'Miss': {'source': 'main_shaders/miss.lusl'}}, self.helper, build)
        finally:
            if previous is not None:
                os.environ['LUDUS_LUSLC'] = previous
        self.assertIn('need luslc', str(missing.exception))

    def test_reports_specializations_and_checks_the_package_budget(self):
        self.write('main_shaders/miss.lusl', 'template\ntemplate\ngroupshared\n')
        self.write('main_shaders/closest.lusl', 'template\n')
        programs = {'Miss': {'source': 'main_shaders/miss.lusl'}, 'Closest': {'source': 'main_shaders/closest.lusl'}}
        snapshot, _ = self.lower(programs)
        self.assertNotIn('--max-specializations', snapshot.files['main_shaders/miss.lusl.slang'].decode())
        self.assertEqual([record['name'] for record in self.reports['main_shaders/miss.lusl']['specializations']],
                         ['Shade<T0>', 'Shade<T1>'])
        self.assertEqual(self.reports['main_shaders/miss.lusl']['groupshared_clears'],
                         [{'entry': 'main_shaders/miss.lusl:2', 'variable': 'main_shaders/miss.lusl:3', 'bytes': 1024}])
        self.assertEqual(len(self.reports['main_shaders/closest.lusl']['specializations']), 1)
        programs = {'Miss': {'source': 'main_shaders/miss.lusl'}, 'Closest': {'source': 'main_shaders/closest.lusl'}}
        snapshot, _ = self.lower(programs, specialization_budget=3)
        self.assertIn('"--max-specializations", "3"', snapshot.files['main_shaders/miss.lusl.slang'].decode())
        # Each source fits on its own; together they need one more than the package declares.
        programs = {'Miss': {'source': 'main_shaders/miss.lusl'}, 'Closest': {'source': 'main_shaders/closest.lusl'}}
        with self.assertRaises(ToolingError) as budget:
            self.lower(programs, specialization_budget=2)
        message = str(budget.exception)
        self.assertIn('need 3 template specializations together', message)
        self.assertIn('increase budgets.specializations to at least 3', message)
        self.assertIn('main_shaders/miss.lusl has the most', message)

    def test_report_parser_keeps_graph_records_only(self):
        report = language._parse_report('binding\tmain.lusl:1\timage\tTexture2D\t0\n'
                                        'vertex-input\tmain.lusl:3\tinput.Uv\t1\n'
                                        'groupshared-clear\tmain.lusl:2\tmain.lusl:3\t64\n', build, 'main.lusl')
        self.assertEqual(report['specializations'], [])
        self.assertEqual(report['groupshared_clears'][0]['bytes'], 64)
        with self.assertRaises(ToolingError):
            language._parse_report('surprise\tx\n', build, 'main.lusl')

    def test_configuration_values_reject_free_form_macros_and_conflicting_selections(self):
        program = {'id': 'Color', 'source': 'main_shaders/color.lusl',
                   'configuration_values': {'UseTint': True, 'TintMode': 2}}
        self.assertEqual(language.configuration_arguments(language.configuration_values(program, build)),
                         ['--define', 'TintMode=2', '--define', 'UseTint=1'])
        with self.assertRaisesRegex(ToolingError, 'sharing a LUSL source'):
            self.lower({'Color': program, 'Other': {'id': 'Other', 'source': program['source']}})
        for values in ({'Wrong Name': 1}, {'TintMode': '1 + 2'}, {'TintMode': 2**31}):
            with self.assertRaises(ToolingError):
                language.configuration_values({**program, 'configuration_values': values}, build)
        with self.assertRaises(ToolingError):
            language.configuration_values({**program, 'source': 'color.slang'}, build)

    def test_configuration_report_requires_one_bit_per_define(self):
        configuration = {'Read': 1, 'Unused': 2}
        for report in ('', 'configuration-read-mask\t1\n', 'configuration-read-mask\t12\n',
                       'configuration-read-mask\t10\nconfiguration-read-mask\t10\n'):
            with self.assertRaisesRegex(ToolingError, 'configuration read'):
                language._parse_report(report, build, 'color.lusl', configuration)

    def test_manifest_budget_of_specializations_is_optional_and_positive(self):
        manifest = {'version': 1, 'id': 'Graph', 'profiles': ['spirv'], 'schemas': [], 'programs': [],
                    'techniques': [], 'budgets': {'configurations': 1, 'programs': 1}}
        for budget in (0, -1, 'many'):
            manifest['budgets']['specializations'] = budget
            with self.assertRaises(ToolingError) as invalid:
                build.validate_manifest(manifest)
            self.assertIn('budget specializations', str(invalid.exception))
        # A positive budget passes the budget checks and fails later, on the empty programs.
        manifest['budgets']['specializations'] = 4
        with self.assertRaises(ToolingError) as later:
            build.validate_manifest(manifest)
        self.assertNotIn('budget specializations', str(later.exception))

    def test_raster_sources_read_a_generated_schema_header(self):
        schemas = {
            'RendererStatic': {'id': 'RendererStatic', 'role': 'Vertex',
                               'fields': [{'id': 'PositionMesh', 'type': 'Float3'}, {'id': 'Index', 'type': 'UInt32'}]},
            'RasterVarying': {'id': 'RasterVarying', 'role': 'Varying',
                              'fields': [{'id': 'PositionClip', 'type': 'Float4'}, {'id': 'Cell', 'type': 'Int2'}]},
            'Material': {'id': 'Material', 'role': 'Uniform',
                         'fields': [{'id': 'Tint', 'type': 'Float3'}, {'id': 'Gain', 'type': 'Float32'}]},
            'Unused': {'id': 'Unused', 'role': 'Uniform', 'fields': [{'id': 'X', 'type': 'Float32'}]},
        }
        programs = {
            'Geometry': {'source': 'main_shaders/raster.lusl', 'stage': 'vertex', 'input': 'RendererStatic',
                         'output': 'RasterVarying', 'bindings': []},
            'Color': {'source': 'main_shaders/raster.lusl', 'stage': 'fragment', 'input': 'RasterVarying',
                      'output': 'Color', 'bindings': [{'id': 'material', 'schema': 'Material', 'slot': 0}]},
            'Miss': {'source': 'main_shaders/miss.lusl', 'stage': 'miss', 'input': 'Ray', 'output': 'Color',
                     'bindings': []},
        }
        header = language.schema_header('main_shaders/raster.lusl', programs, schemas, build).decode()
        self.assertIn('extern slang\n{\n', header)
        self.assertIn('    struct Material\n    {\n        float32x3 Tint;\n        float32 Gain;\n    };', header)
        self.assertIn('        uint32 Index;', header)
        self.assertIn('        int32x2 Cell;', header)
        self.assertIn('    Material material;', header)
        self.assertNotIn('Unused', header)
        # Structs come in name order, then the bindings.
        self.assertLess(header.index('struct Material'), header.index('struct RasterVarying'))
        self.assertLess(header.index('struct RendererStatic'), header.index('Material material;'))
        self.assertIsNone(language.schema_header('main_shaders/miss.lusl', programs, schemas, build))
        # Lowering passes the header and its include directory to luslc only for raster sources.
        self.write('main_shaders/raster.lusl', '#include "graph_schemas.luslh"\n')
        self.write('main_shaders/miss.lusl', '')
        snapshot, _ = self.lower(programs, schemas=schemas)
        raster = snapshot.files['main_shaders/raster.lusl.slang'].decode()
        self.assertIn('"_ludus_graph/graph_schemas.luslh"', raster)
        self.assertIn('"--include-directory", "_ludus_graph"', raster)
        self.assertNotIn('_ludus_graph', snapshot.files['main_shaders/miss.lusl.slang'].decode())
        # One source cannot bind one id to two schemas.
        programs['Other'] = {'source': 'main_shaders/raster.lusl', 'stage': 'fragment', 'input': 'RasterVarying',
                             'output': 'Depth', 'bindings': [{'id': 'material', 'schema': 'Unused', 'slot': 0}]}
        with self.assertRaises(ToolingError) as conflict:
            language.schema_header('main_shaders/raster.lusl', programs, schemas, build)
        self.assertIn("bind 'material' as Material and Unused", str(conflict.exception))

    def test_ray_callbacks_read_their_bindings_as_structured_buffers(self):
        schemas = {'Reservoir': {'id': 'Reservoir', 'role': 'Storage',
                                 'fields': [{'id': 'Sample', 'type': 'Float4'}, {'id': 'Count', 'type': 'UInt32'}]}}
        programs = {
            'Generate': {'source': 'main_shaders/generate.lusl', 'stage': 'ray_generation', 'input': 'RayLaunch',
                         'output': 'Ray', 'bindings': [{'id': 'ReservoirA', 'schema': 'Reservoir', 'slot': 6,
                                                        'access': 'ReadWrite'},
                                                       {'id': 'History', 'schema': 'Reservoir', 'slot': 7,
                                                        'access': 'Read'}]},
            'Miss': {'source': 'main_shaders/miss.lusl', 'stage': 'miss', 'input': 'Ray', 'output': 'Color',
                     'bindings': []},
        }
        header = language.schema_header('main_shaders/generate.lusl', programs, schemas, build).decode()
        self.assertIn('    struct Reservoir\n    {\n        float32x4 Sample;\n        uint32 Count;\n    };', header)
        self.assertIn('    StructuredBuffer<Reservoir> History;', header)
        self.assertIn('    RWStructuredBuffer<Reservoir> ReservoirA;', header)
        # Ray inputs and outputs come from ray_shader.luslh, so a callback without bindings has no header.
        self.assertIsNone(language.schema_header('main_shaders/miss.lusl', programs, schemas, build))

    def test_visibility_raster_schema_header_declares_encoding_helpers(self):
        base_fields = [{'id': 'PositionMesh', 'type': 'Float3'}, {'id': 'MeshToClipRow0', 'type': 'Float4'},
                       {'id': 'MeshToClipRow1', 'type': 'Float4'}, {'id': 'MeshToClipRow2', 'type': 'Float4'},
                       {'id': 'MeshToClipRow3', 'type': 'Float4'}, {'id': 'Color', 'type': 'Float4'}]
        visibility_fields = base_fields + [{'id': 'Primitive', 'type': 'Float2'},
                                           {'id': 'DrawInstance', 'type': 'Float2'}]
        varying = {'id': 'VisibilityRasterVarying', 'role': 'Varying',
                   'fields': [{'id': 'PositionClip', 'type': 'Float4'}, {'id': 'Color', 'type': 'Float4'},
                              {'id': 'Primitive', 'type': 'Float2'}, {'id': 'DrawInstance', 'type': 'Float2'}]}
        programs = {'Color': {'source': 'main_shaders/color.lusl', 'stage': 'fragment',
                              'input': 'VisibilityRasterVarying', 'output': 'Color', 'bindings': []}}
        plain = language.schema_header('main_shaders/color.lusl', programs,
                                       {'RendererStatic': {'id': 'RendererStatic', 'role': 'Vertex',
                                                           'fields': base_fields},
                                        'VisibilityRasterVarying': varying}, build).decode()
        self.assertNotIn('EncodeVisibility', plain)
        self.assertNotIn('GetRasterPrimitiveIndex', plain)
        visibility = language.schema_header('main_shaders/color.lusl', programs,
                                            {'RendererStatic': {'id': 'RendererStatic', 'role': 'Vertex',
                                                                'fields': visibility_fields},
                                             'VisibilityRasterVarying': varying}, build).decode()
        self.assertIn('uint32 GetRasterPrimitiveIndex(in float32x2 primitive);', visibility)
        self.assertIn('float32x4 EncodeVisibility(in uint32 instanceIndex, in uint32 primitiveIndex);', visibility)

    def test_forward_and_deferred_schema_header_declares_profile_callbacks(self):
        schemas = {'RendererStatic': {'id': 'RendererStatic', 'role': 'Vertex',
                                      'fields': [{'id': 'PositionMesh', 'type': 'Float3'}]},
                   'RasterVarying': {'id': 'RasterVarying', 'role': 'Varying',
                                     'fields': [{'id': 'PositionClip', 'type': 'Float4'}]}}
        programs = {'Geometry': {'id': 'Geometry', 'source': 'main_shaders/geometry.lusl', 'stage': 'vertex',
                                 'input': 'RendererStatic', 'output': 'RasterVarying', 'bindings': []},
                    'Color': {'id': 'Color', 'source': 'main_shaders/color.lusl', 'stage': 'fragment',
                              'input': 'RasterVarying', 'output': 'Color', 'bindings': []},
                    'DeferredLighting': {'id': 'DeferredLighting', 'source': 'main_shaders/lighting.lusl',
                                         'stage': 'fragment', 'input': 'RasterVarying', 'output': 'Color',
                                         'bindings': []}}
        techniques = {'DefaultStaticOpaque.ColorAndDepth': {
            'id': 'DefaultStaticOpaque.ColorAndDepth', 'vertex': 'Geometry', 'fragment': 'Color',
            'scene_interface': {'version': 1, 'profile': 'ClusteredDeferred'}}}
        header = language.schema_header('main_shaders/lighting.lusl', programs, schemas, build,
                                        techniques=techniques).decode()
        self.assertIn('DeferredLightingOutput ResolveDeferredLighting(in DeferredVarying value);', header)
        self.assertIn('Varying VertexMain(in Input value);', header)

    def test_payload_strips_only_captured_sdk_includes(self):
        source = 'main_shaders/payload.lusl'
        self.write(source, '#include "foundation_math.luslh"\nstruct ScenePayload { float32x3 Radiance; };\n')
        (self.helper / 'foundation_math.luslh').write_text('extern slang "math.slang" {}\nextern slang "complex.slang" {}\n')
        (self.helper / 'complex.slang').write_text('struct Complex32 { float Real; float Imaginary; };\n')
        fields = b'#line 2 "main_shaders/payload.lusl"\nstruct ScenePayload { float3 Radiance; };\n'
        includes = b'#include "../_ludus_ray/math.slang"\n#include "../_ludus_ray/complex.slang"\n'
        for extra in (b'', b'#include "math.slang"\n', b'#include "../_ludus_ray/unknown.slang"\n'):
            with self.subTest(extra=extra):
                snapshot = build.Snapshot(self.root)
                interface = {'payload': source}
                techniques = {'RendererTriangles.RayTracing': {'scene_interface': interface}}
                with patch.object(language, '_lower', return_value=(includes + extra + fields, [])):
                    language.lower_payload(snapshot, techniques, self.helper, build, luslc=self.luslc)
                self.assertEqual(snapshot.files[interface['payload']], extra + fields)

    def test_settings_and_payload_headers_emit_extern_declarations(self):
        self.assertIsNone(language.settings_header([]))
        settings = language.settings_header([
            {'id': 'SAMPLE_COUNT', 'type': 'UInt32', 'value': 8},
            {'id': 'CUTOFF', 'type': 'Float32', 'value': 0.5},
            {'id': 'IS_ENABLED', 'type': 'Bool', 'value': True},
        ]).decode()
        self.assertIn('    static const uint32 SAMPLE_COUNT;', settings)
        self.assertIn('    static const float32 CUTOFF;', settings)
        self.assertIn('    static const bool IS_ENABLED;', settings)

        snapshot = build.Snapshot(self.root)
        snapshot.capture('main_shaders/payload.lusl.slang',
                         b'// Generated\n#line 3 "main_shaders/payload.lusl"\n'
                         b'struct ScenePayload\n{\n    float3 Radiance;\n    RayLaunch Launch;\n};\n',
                         generated=True)
        techniques = {'RendererTriangles.RayTracing': {
            'scene_interface': {'version': 1, 'payload': 'main_shaders/payload.lusl.slang'}}}
        payload = language.payload_header(snapshot, techniques).decode()
        self.assertIn('        float32x3 Radiance;', payload)
        self.assertIn('        RayLaunch Launch;', payload)
        self.assertIn('SceneQuery TraceAndShade(', payload)
        self.assertIn('SceneQuery LoadVisibilityAndShade(', payload)

    def test_resource_header_lists_members_by_name_whichever_source_supplied_them(self):
        # The browser Editor writes the same header from the graph alone, without a plan's order.
        source = 'main_shaders/trace.lusl'
        self.write(source, 'uint32 Trace(in TraceResources resources) { return 0; }\n')

        def field(name, writable):
            return {'field': name, 'slot': 0, 'record': None, 'writable': writable, 'word_view': True}

        def program(identity):
            return {'id': identity, 'source': source, 'function': 'Trace', 'stage': 'compute', 'output': 'Radiance'}

        fields = [field('Weights', True), field('Items', False)]
        # `Unused` shares the function but no node runs it, so it declares no ports of its own.
        programs = {identity: program(identity) for identity in ('Used', 'Unused')}
        headers = []
        for contracts in ({}, {('Used',): fields[::-1]}):
            snapshot = build.Snapshot(self.root)
            snapshot.declared_resource_ports = {'Used': fields}
            language.prepare_resource_headers(snapshot, programs, contracts, None, None, build)
            headers.append(snapshot.language_resource_headers[source].decode())
        self.assertIn('struct TraceResources { GraphReadOnlyBufferWordsView Items; '
                      'GraphWritableBufferWordsView Weights; };', headers[0])
        self.assertEqual(headers[0], headers[1])

    def test_generated_module_cannot_replace_an_authored_file(self):
        self.write('main_shaders/miss.lusl', '')
        self.write('main_shaders/miss.lusl.slang', '// authored\n')
        snapshot = build.Snapshot(self.root)
        snapshot.load('main_shaders/miss.lusl.slang')
        with self.assertRaises(ToolingError):
            language.lower_sources(snapshot, {'Miss': {'source': 'main_shaders/miss.lusl'}}, self.helper, build,
                                   luslc=self.luslc)

    def test_generated_closure_keeps_line_directives_and_sdk_includes(self):
        snapshot = build.Snapshot(self.root)
        snapshot.capture('main_shaders/miss.lusl.slang',
                         b'#include "../_ludus_ray/ray_shader.slang"\n#line 4 "main_shaders/miss.lusl"\n'
                         b'float3 ShadeMiss(Ray ray) { return float3(0); }\n', generated=True)
        self.assertEqual(snapshot.shader_closure('main_shaders/miss.lusl.slang'),
                         ['_ludus_ray/ray_shader.slang', 'main_shaders/miss.lusl.slang'])
        # Authored Slang still may not remap lines.
        self.write('main_shaders/remap.slang', '#line 4 "elsewhere.slang"\n')
        with self.assertRaises(ToolingError):
            snapshot.shader_closure('main_shaders/remap.slang')


if __name__ == '__main__':
    unittest.main()
