"""Deferred attachment validation, callback selection and stable cooked-role ABI regressions."""
import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import test_render_graph_build as fixtures
import test_render_graph_ray as ray_tests
from ludus_tools import render_graph as graph
from ludus_tools import render_graph_build as build
from ludus_tools import render_graph_execution as execution
from ludus_tools import render_graph_forward as forward
from ludus_tools.errors import ToolingError


class DeferredTests(unittest.TestCase):
    def test_deferred_color_pass_keeps_attachments_for_overlays(self):
        source = fixtures.ROOT / 'modules/graphics/renderer/render_graphs/default/main.lurender.json'
        for configuration, depth_load in (('Default', 'Clear'), ('ZPrepass', 'Load')):
            plan = graph.compile_graph(source, configuration=configuration)
            draw = next(operation for operation in plan['passes'] if operation['id'] == 'Main/raster/draw')
            state = {'color': 'RGBA8Unorm', 'depth': 'Depth32Float', **draw['pipeline']['state']}
            recipes = [{'technique': draw['technique'], 'state': state, 'clustered_forward': True,
                        'clustered_deferred': True}]
            if configuration == 'ZPrepass':
                recipes.append({'technique': 'DefaultStaticOpaque.DepthOnly', 'clustered_forward': True,
                                'clustered_deferred': True, 'state': dict(state, color='None', depth_compare='Less')})
            package = {'plans': [plan], 'recipes': recipes}
            for aspect, action, required in (('depth', 'store', 'Store'), ('color', 'store', 'Store'),
                                             ('color', 'load', 'Clear')):
                with self.subTest(configuration=configuration, aspect=aspect, action=action):
                    attachment = draw['attachments'][aspect]
                    self.assertEqual(required, attachment[action])
                    attachment[action] = 'Discard'
                    message = f'Main/raster/draw.*{aspect} {action}.*Discard.*{required}'
                    with self.assertRaisesRegex(ToolingError, message) as error:
                        execution.lower_plan(package, configuration)
                    self.assertEqual('RenderGraphBuildCapability', error.exception.code)
                    self.assertEqual({'source': 'rasterize.lurender.json', 'configuration': draw['asset_configuration'],
                                      'node': 'draw'}, error.exception.location)
                    attachment[action] = required
                    passes = execution.lower_plan(package, configuration)[2]
                    self.assertEqual(depth_load, passes[-1]['DepthLoad'])

    def test_an_upscale_can_follow_the_deferred_color_pass(self):
        source = fixtures.ROOT / 'modules/graphics/renderer/render_graphs/default/main.lurender.json'
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'default/main.lurender.json'
            shutil.copytree(source.parent, path.parent)
            document = json.loads(path.read_text())
            configuration = next(item for item in document['configurations'] if item['id'] == 'Default')
            color = next(node for node in configuration['nodes'] if node['id'] == 'color')
            configuration['nodes'] += [dict(color, id='probeColor', extent=[4, 2]),
                                       {'id': 'probe', 'kind': 'Upscale', 'algorithm': 'bilinear'},
                                       {'id': 'probeImage', 'kind': 'Export', 'type': 'ColorTexture'}]
            configuration['edges'] += [{'from': 'antialias.color', 'to': 'probe.color'},
                                       {'from': 'probeColor.texture', 'to': 'probe.destination'},
                                       {'from': 'probe.color', 'to': 'probeImage.texture'}]
            path.write_bytes(graph.canonical_asset(document))
            plan = graph.compile_graph(path)
        draw = next(operation for operation in plan['passes'] if operation['id'] == 'Main/raster/draw')
        state = {'color': 'RGBA8Unorm', 'depth': 'Depth32Float', **draw['pipeline']['state']}
        package = {'plans': [plan], 'recipes': [{'technique': draw['technique'], 'state': state,
                                                 'clustered_forward': True, 'clustered_deferred': True}]}
        passes = execution.lower_plan(package, 'Default')[2]
        self.assertEqual(['ColorAndDepth', 'BilinearUpscale'], [item['Program'] for item in passes])
        execution.validate_forward_passes(passes, True, 'Default')
        # Every pass that draws the Scene still needs all of it, and an image pass alone draws nothing.
        partial = [dict(passes[0], SceneData=1), passes[1]]
        for rejected in (partial, passes[1:]):
            with self.assertRaisesRegex(ToolingError, 'complete Scene bundle'):
                execution.validate_forward_passes(rejected, True, 'Default')

    def test_flat_raster_can_discard_unobserved_depth(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = graph.new_workspace(Path(temporary) / 'flat', output='offscreen')
            library = source.with_name('rasterize.lurender.json')
            document = json.loads(library.read_text())
            color = next(item for item in document['configurations'] if item['id'] == 'ColorAndDepth')
            color['nodes'][0]['depth_store'] = 'Discard'
            library.write_bytes(graph.canonical_asset(document))
            plan = graph.compile_graph(source)
            draw = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
            state = dict(color='RGBA8Unorm', depth='Depth32Float', samples=1, topology='TriangleList',
                         cull='None', front='CounterClockwise', depth_compare='Less', depth_write=True, blend='Opaque')
            package = {'plans': [plan], 'recipes': [{'technique': draw['technique'], 'state': state}]}
            passes = execution.lower_plan(package, 'Default')[2]
            self.assertEqual('Discard', passes[0]['DepthStore'])

    def test_deferred_lighting_callback_survives_draft_program_pruning(self):
        fixture = fixtures.BuildTests()
        self.addCleanup(fixture.doCleanups)
        fixture.setUp()
        try:
            fixture.graph = graph.new_workspace(fixture.root / 'deferred', output='offscreen',
                                                renderer_static=True, profiles=('metal', 'wgsl'))
            fixture.manifest = fixture.graph.with_name('main.lushader.json')
            value = json.loads(fixture.manifest.read_text())
            draft = dict(value['programs'][1], id='UnusedDraft', function='DraftMain')
            value['programs'].append(draft)
            fixture.manifest.write_text(json.dumps(value))

            class ReachedExpansion(Exception):
                pass

            def inspect(programs, techniques, *_, **__):
                self.assertIn('DeferredLighting', programs)
                self.assertNotIn('UnusedDraft', programs)
                self.assertTrue(forward.is_deferred(techniques['DefaultStaticOpaque.ColorAndDepth']))
                raise ReachedExpansion

            with patch.object(build.language, 'lower_sources', return_value=(None, {})), \
                    patch.object(forward, 'expand', side_effect=inspect), self.assertRaises(ReachedExpansion):
                fixture.run_build()
        finally:
            fixture.tearDown()

    def test_timing_uses_authored_lighting_for_color_and_excludes_it_from_depth(self):
        root = fixtures.ROOT / 'modules/graphics/renderer/render_graphs/default'
        plan = graph.compile_graph(root / 'main.lurender.json', configuration='ZPrepass')
        manifest = json.loads((root / 'main.lushader.json.in').read_text().replace(
            '@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', '["metal"]'))
        programs = {}
        hashes = {}
        for authored in manifest['programs']:
            path = authored['source']
            hashes[path] = build.digest((root / path).read_bytes())
            lowered = dict(authored, language_source=path, source=path + build.language.GENERATED_SUFFIX)
            programs[authored['id']] = build._program_source_map(dict(lowered, function='rgEntry'), lowered)
        artifacts = {('ForwardLit', 'vertex', 'metal'): {'program_id': 'Geometry'},
                     ('ForwardLit', 'fragment', 'metal'): {'program_id': 'Color'},
                     ('DepthOnly', 'fragment', 'metal'): {'program_id': 'Depth'},
                     ('ForwardDepth', 'fragment', 'metal'): {'program_id': 'Depth'},
                     ('DeferredLighting', 'fragment', 'metal'): {'program_id': 'DeferredLighting'}}
        contents = {'package': {'source_map': {'programs': programs}, 'provenance': hashes},
                    'plan': plan, 'passes': [{'Program': 'DepthOnly'}, {'Program': 'ColorAndDepth'}],
                    'artifacts': artifacts}
        contexts = execution._timing_context(contents)['contexts']
        depth = contexts['Main/raster/prepass']['stages']
        self.assertEqual(sorted(item['program'] for item in depth), ['Depth', 'Geometry'])
        color = {item['program']: item for item in contexts['Main/raster/draw']['stages']}
        self.assertEqual(set(color), {'Geometry', 'Color', 'DeferredLighting'})
        self.assertEqual(color['DeferredLighting']['path'], 'main_shaders/lighting.lusl')
        self.assertEqual(color['DeferredLighting']['function'], 'LightingMain')
        self.assertEqual(color['DeferredLighting']['sha256'], hashes['main_shaders/lighting.lusl'])
        del artifacts['DeferredLighting', 'fragment', 'metal']
        stages = execution._timing_context(contents)['contexts']['Main/raster/draw']['stages']
        self.assertNotIn('DeferredLighting', [item['program'] for item in stages])

    def test_deferred_roles_append_after_clustered_depth_without_renumbering(self):
        first = execution.FORWARD_DEPTH_STAGE_ROLE + 1
        # Version 31 appends the opaque G-buffer role after the original four.
        expected = [('DeferredGBuffer', 'fragment'), ('DeferredLighting', 'vertex'),
                    ('DeferredLighting', 'fragment'), ('DeferredDepthCopy', 'fragment'),
                    ('DeferredOpaqueGBuffer', 'fragment')]
        self.assertEqual([first + index for index in range(len(expected))],
                         [execution.role(*key) for key in expected])
        self.assertEqual(execution.FORWARD_DEPTH_STAGE_ROLE, execution.role('ForwardDepth', 'fragment'))
        self.assertEqual('DeferredLightingFragment', execution.program_member('DeferredLighting', 'fragment'))
        self.assertEqual('DeferredOpaqueGBufferFragment', execution.program_member('DeferredOpaqueGBuffer', 'fragment'))

    def test_atmosphere_fragment_follows_all_per_program_compute_roles(self):
        last = execution.role(execution.RAY_PROGRAM_COMPUTES[-1], 'compute')
        self.assertEqual(last + 1, execution.role('DeferredAtmosphereLighting', 'fragment'))
        self.assertEqual('DeferredAtmosphereLightingFragment',
                         execution.program_member('DeferredAtmosphereLighting', 'fragment'))

    def test_baked_lighting_appends_the_chart_g_buffer_role_after_the_probe_role(self):
        # Version 37 appends the chart G-buffer after version 36's probe G-buffer without renumbering either.
        probe = execution.role('DeferredProbeGBuffer', 'fragment')
        self.assertEqual(execution.role('ForwardSurfaceChart', 'fragment') + 2, probe)
        self.assertEqual(probe + 1, execution.role('DeferredSurfaceChartGBuffer', 'fragment'))
        self.assertEqual('DeferredSurfaceChartGBufferFragment',
                         execution.program_member('DeferredSurfaceChartGBuffer', 'fragment'))
        self.assertIn('DeferredSurfaceChartGBuffer', forward.BAKED_LIGHTING_GROUPS)
        self.assertIn('DeferredSurfaceChartGBuffer', forward.GBUFFER_GROUPS)
        # The role first appears in version 37; later generations keep it.
        self.assertGreaterEqual(execution.PACKAGE_VERSION, 37)

    def test_connected_baked_lighting_wraps_the_material_in_the_chart_g_buffer(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = graph.new_workspace(root / 'sources', output='offscreen', profiles=('metal',),
                                         renderer_static=True)
            helper = ray_tests.stage_helper(root / 'helpers')
            expanded = {}
            original = forward.expand

            def record(programs, techniques, snapshot, helper, build_module, has_surface_charts=False, **options):
                expanded['charts'] = has_surface_charts
                expanded['result'] = original(programs, techniques, snapshot, helper, build_module, has_surface_charts,
                                              **options)
                return expanded['result']

            # The forward profile lowers its LUSL recipes, so the build needs a luslc.
            environment = ray_tests.stand_in_luslc(root)
            if environment is None:
                self.skipTest('set LUDUS_LUSLC to lower the LUSL forward recipes')
            with patch.object(forward, 'expand', side_effect=record), patch.dict(os.environ, environment):
                build.prepare_sources(source.with_suffix('').with_suffix('.lushader.json'), helper)
            # The Raster starter connects Baked Lighting, so both baked G-buffer wrappers are generated; the
            # forward chart fragment is not, because the deferred G-buffer consumes the chart.
            self.assertTrue(expanded['charts'])
            result = expanded['result']
            self.assertNotIn('ForwardSurfaceChartFragment', result)
            chart = result['DeferredSurfaceChartGBufferFragment']
            self.assertEqual('DeferredSurfaceChartGBuffer', chart['forward_group'])
            # The G-buffer recipe is LUSL: each wrapper includes its own configuration's lowering
            # (LUDUS_GRAPH_SURFACE_CHART=1 for the chart fragment) instead of defining the macro.
            def recipe_include(program):
                return program['forward_wrapper'].split('\n')[0]
            lighting = result['DeferredLighting']
            atmosphere = result['DeferredAtmosphereLightingFragment']
            self.assertNotEqual(recipe_include(lighting), recipe_include(atmosphere))
            for variant in (lighting, atmosphere):
                self.assertEqual(lighting['source'], variant['source'])
                self.assertIn('return LightingMain(value);', variant['forward_wrapper'])
                self.assertTrue(variant['fragment_storage'])
            self.assertRegex(recipe_include(chart),
                             r'^#include "_ludus_forward/renderer_deferred_material\.lusl\.[0-9a-f]+\.slang"$')
            self.assertNotEqual(recipe_include(chart), recipe_include(result['DeferredGBufferFragment']))
            self.assertNotEqual(recipe_include(chart), recipe_include(result['DeferredProbeGBufferFragment']))
            self.assertIn('PackDeferredSurfaceChartMaterial(MaterialMain(value), value)', chart['forward_wrapper'])
            self.assertIn('PackDeferredProbeMaterial(', result['DeferredProbeGBufferFragment']['forward_wrapper'])

if __name__ == '__main__':
    unittest.main()
