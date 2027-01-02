"""Built-in ReSTIR creation, authored settings and automatic buffer sizing."""

import copy
import json
import re
from pathlib import Path
import tempfile
import shutil
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph, render_graph_build as build
from ludus_tools import render_graph_settings as settings
from ludus_tools import render_graph_ray as ray
from ludus_tools.errors import ToolingError

# scene_shader.lusl's SCENE_SPECULAR_CHAIN_EVENTS: templates that follow smooth glass budget one surface query each.
SPECULAR_CHAIN_EVENTS = 8
# Engine-owned primary hit records that the compute ray-tracing templates share (scene interface).
PRIMARY_HIT_RECORD = (Path(__file__).resolve().parents[2] /
                      'modules/graphics/renderer/shaders/primary_hit_record.lusl')


def staged_helper_names(root):
    """Collect shipped helper names, excluding generator-only implementation inputs."""
    import re
    cmake = (root / 'cmake/LudusRenderGraph.cmake').read_text(encoding='utf-8')
    staged = set(re.search(r'set\(helper_files (.*?)\)', cmake, re.S).group(1).split())
    recipes = json.loads((root / 'modules/graphics/renderer/shaders/recipes.json').read_text(encoding='utf-8'))
    staged |= {recipe['source'] for recipe in recipes.values() if isinstance(recipe, dict) and 'source' in recipe}
    return staged


def read_call_arguments(source, callee):
    """Argument values by parameter name, for each call of `callee` that names its arguments."""
    calls = re.findall(rf'\b{callee}\(([^()]*(?:<=>|=>)[^()]*)\)', source)
    return [dict(re.findall(r'(\w+)\s*(?:<=>|=>|=)\s*([^,]+?)\s*(?:,|$)', arguments)) for arguments in calls]


def read_dimension_definitions(header):
    """Random-dimension constants of a template header, with the engine's primary hit constants they name."""
    import re
    pattern = r'static const uint(?:32)? ([A-Z0-9_]+) =\s*([^;]+);'
    definitions = dict(re.findall(pattern, PRIMARY_HIT_RECORD.read_text()))
    definitions.update(re.findall(pattern, header))
    return definitions


class TemplateLightSamplingTests(unittest.TestCase):
    def test_shipped_templates_use_conditional_light_samples_and_evaluation(self):
        from ludus_tools import render_graph_templates as templates

        for identity in templates.TEMPLATES:
            for filename, source in templates.template_files(identity, ('metal', 'spirv'), graph).items():
                if Path(filename).suffix == '.slang':
                    with self.subTest(template=identity, shader=filename):
                        self.assertNotRegex(source, r'\b(LightSample|EvaluateLightPdfSolidAngle|EvaluateEnvironmentPdfSolidAngle)\b')


class RestirTemplateTests(unittest.TestCase):
    def test_shipped_catalog_fits_aggregate_source_and_target_artifact_policy(self):
        from ludus_tools import render_graph_templates as templates
        # Count disjoint copies conservatively: real imports reuse schemas, manifests,
        # callbacks and techniques. Guard new built-ins against the package ceilings.
        files = []
        programs = 0
        for identity in templates.TEMPLATES:
            contents = templates.template_files(identity, ('metal', 'spirv'), graph)
            programs += len(json.loads(contents['main.lushader.json'])['programs'])
            files.extend(text.encode() for text in contents.values())
        self.assertLessEqual(programs * len(build.TARGETS), build.LIMITS['artifacts'])
        # Capture every shipped helper too, rather than keeping a guessed helper allowance.
        from test_render_graph_ray import HELPER_ROOTS, ROOT
        staged = staged_helper_names(ROOT)
        helpers = {}
        for owner in HELPER_ROOTS:
            for path in (ROOT / owner).iterdir():
                if path.is_file() and path.name in staged:
                    helpers.setdefault(path.name, path.read_bytes())
        files.extend(helpers.values())
        self.assertLessEqual(len(files), build.MAX_FILES)
        self.assertLessEqual(sum(map(len, files)), build.MAX_BYTES)

    def test_shipped_sources_fit_their_per_file_limits(self):
        # The aggregate check above counts files and bytes only. scene_shader.slang outgrew the
        # 128 KiB per-file bound in PR 3388, which found it while building unrelated work; see the
        # churn review pilot (docs/development/churn-review-pilot.md#recurring-repair).
        # Measure each shipped template file against MAX_FILE and each SDK helper the CMake
        # helper staging list names against MAX_HELPER_FILE.
        import re
        from ludus_tools import render_graph_templates as templates
        from test_render_graph_ray import HELPER_ROOTS, ROOT
        for identity in templates.TEMPLATES:
            for name, text in templates.template_files(identity, ('metal', 'spirv'), graph).items():
                with self.subTest(template=identity, file=name):
                    self.assertLessEqual(len(text.encode()), build.MAX_FILE,
                                         f'{identity}/{name} exceeds the authored source limit')
        staged = staged_helper_names(ROOT)
        measured = set()
        for owner in HELPER_ROOTS:
            for path in sorted((ROOT / owner).iterdir()):
                if path.is_file() and path.name in staged and path.name not in measured:
                    measured.add(path.name)
                    with self.subTest(helper=path.name):
                        self.assertLessEqual(path.stat().st_size, build.MAX_HELPER_FILE,
                                             f'SDK helper {path.relative_to(ROOT)} exceeds MAX_HELPER_FILE')
        # The helper that once crossed the per-file bound must stay measured.
        self.assertIn('scene_shader.slang', measured)

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.destination = Path(self.directory.name) / 'Lighting'

    def create(self, profiles=('metal',)):
        return graph.new_workspace(self.destination, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='restir-di')

    def test_complete_editable_package_has_ordered_shared_pixel_buffers(self):
        root = self.create()
        plan = graph.compile_graph(root)
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual(len(rays), 3)
        buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
        self.assertEqual(len(buffers), 2)
        for resource in buffers:
            self.assertEqual(resource['extent'], [640 * 480 * 64, 1])
            self.assertEqual(resource['view_scale'], [1, 1])
            self.assertEqual(resource['bytes_per_pixel'], 64)
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        self.assertEqual(len(manifest['settings']), 10)
        declarations = settings.shader_source(manifest['settings'])
        self.assertIn('static const uint RESTIR_INITIAL_CANDIDATE_COUNT = 8u;', declarations)
        self.assertIn('static const bool IS_RESTIR_TEMPORAL_ENABLED = true;', declarations)
        before = declarations
        manifest['settings'][0]['value'] = 16
        build.validate_manifest(manifest)
        self.assertNotEqual(before, settings.shader_source(manifest['settings']))
        # Program identities include these generated declarations, including ray wrappers.
        self.assertTrue(build.shader_source({'ray_wrapper': 'ray source', 'settings_source': before}, {}).startswith(before))

    def test_initial_candidates_come_through_the_project_proposal_binding(self):
        root = self.create()
        shaders = root.with_name('main_shaders')
        binding = shaders.joinpath('initial_candidate_proposal.luslh').read_text()
        default = shaders.joinpath('standard_emitter_proposal.luslh').read_text()
        reservoir = shaders.joinpath('initial_reservoir.luslh').read_text()
        self.assertIn('#define INITIAL_CANDIDATE_PROPOSAL StandardEmitterProposal', binding)
        self.assertIn('(INITIAL_CANDIDATE_PROPOSAL : EmitterCandidateProposal)', binding)
        self.assertIn('interface EmitterCandidateProposal', default)
        # The default provider keeps the prepared emitter selection and reports the joint area density.
        self.assertIn('TrySelectInitialEmitters(', default)
        self.assertIn('SelectionPmf * conditionalPdfArea', default)
        self.assertIn('#include "initial_candidate_proposal.luslh"', reservoir)
        for call in ('TryPrepare', 'TrySample', 'EvaluateSampleTarget', 'StreamReservoir'):
            self.assertRegex(reservoir, rf'\b{call}\(')
        # The integrator owns the weight: the target over the provider's joint density.
        self.assertIn('/ candidate.PdfArea', reservoir)
        self.assertNotIn('TrySelectInitialEmitters(', reservoir)
        # Both initial passes draw candidates through the same binding.
        for source in ('initial.lusl', 'pairwise_initial.lusl'):
            self.assertIn('GenerateInitialReservoir(', shaders.joinpath(source).read_text())
        for name in ('Bitterli', 'SIGGRAPH 2020', '10.1145/3386569.3392481'):
            self.assertIn(name, default)

    def test_creation_never_replaces_existing_files_or_publishes_browser_only_template(self):
        self.destination.mkdir()
        marker = self.destination / 'mine'
        marker.write_text('keep')
        with self.assertRaises(ToolingError):
            self.create()
        self.assertEqual(marker.read_text(), 'keep')
        self.destination = self.destination.with_name('Browser')
        with self.assertRaises(ToolingError):
            self.create(('wgsl',))
        self.assertFalse(self.destination.exists())

    def test_size_wires_scale_images_and_both_reservoirs_together(self):
        root = self.create()
        asset = json.loads(root.read_text())
        size = next(node for node in asset['configurations'][0]['nodes'] if node['kind'] == 'RenderSize')
        size['extent']['scale'] = [1, 2]
        root.write_bytes(graph.canonical_asset(asset))
        plan = graph.compile_graph(root)
        for resource in plan['resources'].values():
            self.assertEqual(resource['view_scale'], [1, 2])
            self.assertEqual(resource['extent'], [320 * 240 * 64, 1] if resource['type'] == 'Buffer' else [320, 240])
        size['extent'] = [4096, 4096]
        root.write_bytes(graph.canonical_asset(asset))
        with self.assertRaises(ToolingError) as failure:
            graph.compile_graph(root)
        self.assertIn('reduce the connected RenderSize', str(failure.exception))

    def test_installed_template_is_resolved_without_a_source_checkout(self):
        from ludus_tools import render_graph_templates
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/restir_di'
        shutil.copytree(source, installed / 'templates/restir_di')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('restir-di', ('spirv',), graph)
        manifest = json.loads(files['main.lushader.json'])
        self.assertEqual(manifest['profiles'], ['spirv'])
        build.validate_manifest(manifest)

    def test_pixel_stride_policy_matches_the_runtime_format_owner(self):
        import re
        source = Path(__file__).resolve().parents[2] / 'modules/content/render_graph_format/include/ludus/content/render_graph_format/plan.h'
        maximum = int(re.search(r'MAX_RAY_BUFFER_PIXEL_BYTES = (\d+);', source.read_text()).group(1))
        self.assertEqual(ray.MAX_BUFFER_PIXEL_BYTES, maximum)

    def test_invalid_settings_are_rejected_before_shader_compilation(self):
        root = self.create()
        original = json.loads(root.with_name('main.lushader.json').read_text())
        for value in (-1, 0, 33, 1.5, True, float('nan')):
            with self.subTest(value=value):
                manifest = copy.deepcopy(original)
                manifest['settings'][0]['value'] = value
                with self.assertRaises(ToolingError):
                    build.validate_manifest(manifest)
        manifest = copy.deepcopy(original)
        manifest['settings'][0]['id'] = 'Injected;'
        with self.assertRaises(ToolingError):
            build.validate_manifest(manifest)


class StochasticPairwiseTemplateTests(unittest.TestCase):
    def test_configuration_preserves_ordered_cdf_tail_and_shader_closure(self):
        from ludus_tools import render_graph_templates
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile), tempfile.TemporaryDirectory() as temporary:
                root = graph.new_workspace(Path(temporary) / 'reuse', output='offscreen', renderer_static=True,
                                           profiles=(profile,), template='restir-di')
                asset = json.loads(root.read_text())
                configuration = next(c for c in asset['configurations'] if c['id'] == 'StochasticPairwise')
                size = next(n for n in configuration['nodes'] if n['id'] == 'renderSize')
                size['extent'] = [13, 9]  # Partial edge tiles must have bounded buffer extents.
                root.write_bytes(graph.canonical_asset(asset))
                plan = graph.compile_graph(root, configuration='StochasticPairwise')
                passes = [p for p in plan['passes'] if p['kind'] == 'RayTracing']
                self.assertEqual([p['id'].rsplit('/', 1)[-1] for p in passes], ['initial', 'cells', 'shade'])
                self.assertEqual([p['pipeline']['kind'] for p in passes],
                                 ['ComputePipeline', 'ComputePipeline', 'ComputePipeline'])
                buffers = [r for r in plan['resources'].values() if r['type'] == 'Buffer']
                self.assertEqual(sorted(r['extent'][0] for r in buffers), [13 * 9 * 64, 13 * 9 * 80])
                files = render_graph_templates.template_files('restir-di', (profile,), graph)
                for source in ('pairwise_weights.luslh', 'pairwise_distribution.luslh', 'pairwise_cells.lusl',
                               'pairwise_spatial.lusl', 'pairwise_initial.lusl', 'pairwise_common.luslh',
                               'initial_reservoir.luslh'):
                    self.assertIn('main_shaders/' + source, files)
                manifest = json.loads(files['main.lushader.json'])
                values = {s['id']: s for s in manifest['settings']}
                self.assertEqual(values['RESTIR_PAIRWISE_SAMPLES']['value'], 3)
                self.assertEqual(values['RESTIR_PAIRWISE_CANONICAL_SAMPLES']['value'], 1)
                for identity in ('RESTIR_PAIRWISE_SAMPLES', 'RESTIR_PAIRWISE_CANONICAL_SAMPLES'):
                    for invalid in (0, 9):
                        changed = copy.deepcopy(manifest)
                        next(s for s in changed['settings'] if s['id'] == identity)['value'] = invalid
                        with self.assertRaises(ToolingError):
                            build.validate_manifest(changed)

    def test_gi_configuration_reuses_core_with_its_own_record_and_query_contracts(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = graph.new_workspace(Path(temporary) / 'gi', output='offscreen', renderer_static=True,
                                       profiles=('metal',), template='restir-gi')
            plan = graph.compile_graph(root, configuration='StochasticPairwise')
            passes = [p for p in plan['passes'] if p['kind'] == 'RayTracing']
            self.assertEqual([p['id'].rsplit('/', 1)[-1] for p in passes], ['initial', 'cells', 'spatial', 'shade'])
            buffers = [r for r in plan['resources'].values() if r['type'] == 'Buffer']
            self.assertEqual(sorted(r['bytes_per_pixel'] for r in buffers), [64, 80])
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            values = {s['id']: s for s in manifest['settings']}
            self.assertEqual(values['RESTIR_PAIRWISE_SAMPLES']['value'], 3)
            self.assertEqual(values['RESTIR_PAIRWISE_CANONICAL_SAMPLES']['value'], 1)
            maximum = values['RESTIR_PAIRWISE_SAMPLES']['maximum'] + values['RESTIR_PAIRWISE_CANONICAL_SAMPLES']['maximum']
            interface = next(t['scene_interface'] for t in manifest['techniques'] if 'scene_interface' in t)
            self.assertLessEqual(maximum, interface['visibility_queries'])
            build.validate_manifest(manifest)
            plans = [graph.compile_graph(root, configuration=identity)
                     for identity in ('Default', 'Production', 'StochasticPairwise')]
            variants = sorted({ray.program_tuple(operation['pipeline']) for current in plans
                               for operation in current['passes'] if operation['kind'] == 'RayTracing'})
            # GetGraphPassIndex also scopes the existing GI random streams. New program IDs
            # must sort after all shipped IDs so adding the configuration does not reseed them.
            self.assertEqual(variants[:5], [('Initial',), ('ProductionShade',), ('Shade',),
                                           ('Spatial',), ('Temporal',)])


class RestirProductionTemplateTests(unittest.TestCase):
    def test_production_configurations_build_closed_plans_and_package_their_shader_closure(self):
        import re
        from ludus_tools import render_graph_templates
        for kind, first_program in (("di", "ProductionPresample"), ("gi", "Initial")):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as temporary:
                root = graph.new_workspace(Path(temporary) / kind, output="offscreen", renderer_static=True,
                                           profiles=("metal",), template="restir-" + kind)
                manifest = json.loads(root.with_name("main.lushader.json").read_text())
                build.validate_manifest(manifest)
                asset = json.loads(root.read_text())
                self.assertEqual([record["id"] for record in asset["configurations"]],
                                 ["Default", "Production", "StochasticPairwise"])
                plans = [graph.compile_graph(root, configuration=identity) for identity in ("Default", "Production")]
                operations = [operation for operation in plans[1]["passes"] if operation["kind"] == "RayTracing"]
                self.assertEqual(len(operations), 2 if kind == "di" else 1)
                self.assertEqual([operation["pipeline"]["shaders"][0]["program"] for operation in operations],
                                 [first_program, "ProductionShade"] if kind == "di" else ["ProductionShade"])
                self.assertTrue(all(operation["pipeline"]["kind"] == "ComputePipeline" for operation in operations))
                buffers = [resource for resource in plans[1]["resources"].values() if resource["type"] == "Buffer"]
                self.assertEqual(len(buffers), 2 if kind == "di" else 1)
                history = next(resource for resource in buffers if resource.get("bytes_per_pixel") == 128)
                self.assertEqual(history["extent"], [640 * 480 * 128, 1])
                self.assertEqual(history["view_scale"], [1, 1])
                variants = {ray.program_tuple(operation["pipeline"]) for plan in plans for operation in plan["passes"]
                            if operation["kind"] == "RayTracing"}
                # Each built-in package has five distinct callbacks but no configuration runs more than four.
                maximum_active = max(sum(operation["kind"] == "RayTracing" for operation in plan["passes"])
                                     for plan in plans)
                self.assertGreater(len(variants), maximum_active)
                self.assertLessEqual(len(variants), ray.MAX_RAY_PROGRAMS)
                files = render_graph_templates.template_files("restir-" + kind, ("metal",), graph)
                # Graph allocation and shader addressing must agree on both banks and the explicit word layout.
                history_source = files["main_shaders/production_reservoir.luslh" if kind == "di" else "main_shaders/production.lusl"]
                banks = int(re.search(r"PRODUCTION_HISTORY_BANK_COUNT = (\d+);", history_source).group(1))
                word_name = "RESERVOIR_WORD_COUNT" if kind == "di" else "RESERVOIR_RECORD_WORDS"
                words = int(re.search(word_name + r" = (\d+);", files["main_shaders/reservoir.luslh"]).group(1))
                self.assertEqual(history["bytes_per_pixel"], banks * words * ray.BUFFER_WORD_BYTES)
                if kind == "di":
                    pools = int(re.search(r"PRODUCTION_POOL_COUNT = (\d+);", history_source).group(1))
                    samples = int(re.search(r"PRODUCTION_POOL_SAMPLES = (\d+);", history_source).group(1))
                    pool = next(resource for resource in buffers if resource.get("bytes_per_pixel", 0) == 0)
                    self.assertEqual(pool["extent"], [pools * samples * ray.BUFFER_WORD_BYTES, 1])
                self.assertIn("main_shaders/production.lusl", files)
                self.assertIn("10.2312/hpg.20211281", files["main_shaders/production.lusl"]
                              + files.get("main_shaders/production_reservoir.luslh", ""))

    def test_callback_overflow_names_the_count_and_a_repair(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = graph.new_workspace(Path(temporary) / "GI", output="offscreen", renderer_static=True,
                                       profiles=("metal",), template="restir-gi")
            library_path = root.with_name("library.lurender.json")
            manifest_path = root.with_name("main.lushader.json")
            asset = json.loads(root.read_text())
            library = json.loads(library_path.read_text())
            manifest = json.loads(manifest_path.read_text())
            production = library["configurations"][1]
            base_node = next(node for node in production["nodes"] if node["id"] == "shade")
            previous = "shade"
            variants = {ray.program_tuple(operation['pipeline'])
                        for configuration in asset['configurations']
                        for operation in graph.compile_graph(root, configuration=configuration['id'])['passes']
                        if operation['kind'] == 'RayTracing'}
            for index in range(ray.MAX_RAY_PROGRAMS + 1 - len(variants)):
                identity = "Extra" + str(index)
                node = copy.deepcopy(base_node)
                node["id"] = identity
                node["shaders"][0]["program"] = identity
                production["nodes"].append(node)
                production["edges"].extend([
                    {"from": "input.scene", "to": identity + ".scene"},
                    {"from": "input.view", "to": identity + ".view"},
                    {"from": previous + ".color", "to": identity + ".color"},
                    {"from": previous + ".history", "to": identity + ".history"},
                ])
                previous = identity
                program = copy.deepcopy(next(program for program in manifest["programs"] if program["id"] == "ProductionShade"))
                program["id"] = identity
                manifest["programs"].append(program)
            production["outputs"][0]["source"] = previous + ".color"
            manifest["budgets"]["programs"] = len(manifest["programs"])
            root.write_text(json.dumps(asset))
            library_path.write_text(json.dumps(library))
            manifest_path.write_text(json.dumps(manifest))
            with patch.object(build.language, 'lower_sources', return_value=(None, {})), \
                    self.assertRaises(ToolingError) as failure:
                build.prepare_sources(manifest_path, Path(temporary))
            self.assertIn(f"{ray.MAX_RAY_PROGRAMS + 1} distinct ray callback sets", str(failure.exception))
            self.assertIn("move configurations into another graph package", str(failure.exception))

    def test_callback_capacity_and_shader_selector_agree_with_the_format_owner(self):
        import re
        root = Path(__file__).resolve().parents[2]
        owner = root / "modules/content/render_graph_format/include/ludus/content/render_graph_format/plan.h"
        for constant in ("MAX_RAY_PROGRAMS", "MAX_RAY_PASSES"):
            self.assertEqual(int(re.search(constant + r" = (\d+);", owner.read_text()).group(1)), getattr(ray, constant))
        shader = root / "modules/graphics/renderer/shaders/renderer_gpu_preview_layout.h"
        self.assertEqual(int(re.search(r"#define LUDUS_GRAPH_PROGRAM_COUNT (\d+)", shader.read_text()).group(1)),
                         ray.MAX_RAY_PROGRAMS)


class BuiltInTemplateSettingsTests(unittest.TestCase):
    def test_every_built_in_template_imports_into_one_manifest(self):
        # The editor merges each imported template's settings into one shared manifest. The engine
        # must never ship templates that its own setting limit or definitions cannot combine.
        from ludus_tools import render_graph_templates as templates
        root = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs'
        merged = {}
        merged_values = {}
        for identity, (directory, _, _) in templates.TEMPLATES.items():
            text = (root / directory / 'main.lushader.json.in').read_text()
            text = text.replace('@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', json.dumps(['metal']))
            for setting in json.loads(text).get('settings', []):
                definition = {key: value for key, value in setting.items() if key != 'value'}
                with self.subTest(template=identity, setting=setting['id']):
                    self.assertEqual(merged.setdefault(setting['id'], definition), definition)
                    merged_values.setdefault(setting['id'], setting)
        self.assertLessEqual(len(merged), settings.MAX_SETTINGS)
        settings.validate(list(merged_values.values()), build)

    def test_template_shaders_never_redeclare_a_merged_setting(self):
        # The builder declares every manifest setting as a constant before each kernel, so a template
        # constant named like another template's setting fails to compile once both are imported.
        import re
        from ludus_tools import render_graph_templates as templates
        root = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs'
        setting_ids = set()
        for directory, _, _ in templates.TEMPLATES.values():
            text = (root / directory / 'main.lushader.json.in').read_text()
            text = text.replace('@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', json.dumps(['metal']))
            setting_ids.update(setting['id'] for setting in json.loads(text).get('settings', []))
        declaration = re.compile(r'^\s*(?:static\s+const\s+\w+|#define)\s+([A-Za-z_]\w*)', re.MULTILINE)
        for shader in sorted(root.glob('*/**/*.slang')):
            for name in declaration.findall(shader.read_text()):
                with self.subTest(shader=str(shader.relative_to(root)), name=name):
                    self.assertFalse(name in setting_ids, f'{name} is also a template Graph setting')

    def test_manifest_setting_capacity_accepts_the_limit_and_rejects_one_more(self):
        values = [{'id': f'SETTING_{index}', 'label': f'Setting {index}', 'type': 'Bool', 'value': False}
                  for index in range(settings.MAX_SETTINGS)]
        settings.validate(values, build)
        values.append({'id': 'OVERFLOW', 'label': 'One more setting', 'type': 'Bool', 'value': False})
        with self.assertRaises(ToolingError):
            settings.validate(values, build)


class VisibilityTemplateTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, identity, profiles=('metal', 'wgsl')):
        return graph.new_workspace(Path(self.directory.name) / identity, output='offscreen',
                                   renderer_static=True, profiles=profiles, template=identity)

    def test_templates_export_exact_visibility_and_depth_with_shared_view_size(self):
        for identity in ('visibility-buffer', 'visibility-secondary-rays'):
            with self.subTest(identity=identity):
                root = self.create(identity)
                asset = json.loads(root.read_text())
                self.assertEqual(asset['version'], 2)
                nodes = json.loads(root.with_name('library.lurender.json').read_text())['configurations'][0]['nodes']
                self.assertTrue(any(node['kind'] == 'GraphicsPipeline' for node in nodes))
                self.assertFalse(any(node['kind'] == 'Raster' for node in nodes))
                plan = graph.compile_graph(root)
                self.assertTrue(all(resource['view_scale'] == [1, 1] for resource in plan['resources'].values()))
                self.assertTrue(all(resource['samples'] == 1 for resource in plan['resources'].values()))
                raster = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
                self.assertEqual(raster['material'], 'DefaultOpaque')
                for aspect, format_name in (('color', 'RGBA8Unorm'), ('depth', 'Depth32Float')):
                    attachment = raster['attachments'][aspect]
                    self.assertEqual((attachment['load'], attachment['store']), ('Clear', 'Store'))
                    self.assertEqual(plan['resources'][attachment['resource']]['format'], format_name)
                    self.assertTrue(any(operation['kind'] == 'Export' and operation['resource'] == attachment['resource']
                                        for operation in plan['passes']))
                manifest = json.loads(root.with_name('main.lushader.json').read_text())
                build.validate_manifest(manifest)
                vertex = next(schema for schema in manifest['schemas'] if schema['id'] == 'RendererStatic')
                self.assertEqual([(field['location'], field['type']) for field in vertex['fields'][-2:]],
                                 [(6, 'Float2'), (7, 'Float2')])
                varying = next(schema for schema in manifest['schemas'] if schema['role'] == 'Varying')
                self.assertTrue(all(field['interpolation'] == 'Flat' for field in varying['fields'][-2:]))
                rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                self.assertEqual(len(rays), int(identity == 'visibility-secondary-rays'))
                if rays:
                    ray_pass = rays[0]
                    self.assertEqual(ray_pass['visibility']['resource'], raster['attachments']['color']['resource'])
                    self.assertEqual(ray_pass['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
                    self.assertNotEqual(ray_pass['attachments']['color']['resource'], ray_pass['visibility']['resource'])
                    interface = next(technique['scene_interface'] for technique in manifest['techniques']
                                     if 'scene_interface' in technique)
                    self.assertTrue(interface['visibility_buffer'])
                    self.assertEqual(interface['surface_queries'], 1)
                    self.assertEqual(interface['visibility_queries'], 0)
                    self.assertFalse(any(program['bindings'] for program in manifest['programs']))

    def test_opaque_resolve_composes_the_visibility_producer_without_ray_features(self):
        producer = self.create('visibility-buffer')
        root = self.create('opaque-material-resolve')
        self.assertEqual(root.with_name('library.lurender.json').read_bytes(),
                         producer.with_name('library.lurender.json').read_bytes())
        plan = graph.compile_graph(root)
        passes = [operation for operation in plan['passes'] if operation['kind'] != 'Export']
        raster, resolve = passes
        self.assertEqual(raster['kind'], 'Raster')
        self.assertFalse(ray.requires_native_queries(plan))
        self.assertEqual(resolve['pipeline']['shaders'],
                         [{'id': 'compute', 'stage': 'compute', 'program': 'ResolveOpaqueMaterial'}])
        self.assertEqual(resolve['visibility']['resource'], raster['attachments']['color']['resource'])
        self.assertEqual(resolve['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
        exports = {operation['resource'] for operation in plan['passes'] if operation['kind'] == 'Export'}
        self.assertEqual(exports, {resolve['attachments']['color']['resource'], resolve['visibility']['resource'],
                                   resolve['visibility_depth']['resource']})

    def test_secondary_ray_starter_reconstructs_normals_without_lighting_or_hardware(self):
        root = self.create('secondary-ray-starter')
        plan = graph.compile_graph(root)
        raster, trace = [operation for operation in plan['passes'] if operation['kind'] != 'Export']
        self.assertEqual((raster['kind'], trace['kind']), ('Raster', 'RayTracing'))
        self.assertEqual(trace['visibility']['resource'], raster['attachments']['color']['resource'])
        self.assertEqual(trace['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
        self.assertFalse(ray.requires_native_queries(plan))
        self.assertEqual(trace['pipeline']['invocation']['traversal'], 'ComputeBvh')
        self.assertEqual({shader['stage'] for shader in trace['pipeline']['shaders']},
                         {'ray_generation', 'closest_hit', 'miss'})
        self.assertEqual({operation['resource'] for operation in plan['passes'] if operation['kind'] == 'Export'},
                         {trace['attachments']['color']['resource'], trace['visibility']['resource'],
                          trace['visibility_depth']['resource']})
        source = (root.parent / 'main_shaders/generate.lusl').read_text()
        self.assertIn('LoadVisibilitySurface', source)
        self.assertIn('hit.GeometricNormalWorld', source)
        for operation in ('EvaluateMaterial', 'EvaluateEnvironment', 'TraceAndShade', 'TraceClosest'):
            self.assertNotIn(operation, source)
        self.assertFalse((root.parent / 'main_shaders/resolve.lusl').exists())

    def test_shared_render_size_resizes_all_attachments(self):
        root = self.create('visibility-secondary-rays')
        asset = json.loads(root.read_text())
        size = next(node for node in asset['configurations'][0]['nodes'] if node['kind'] == 'RenderSize')
        size['extent'] = [96, 64]
        root.write_bytes(graph.canonical_asset(asset))
        plan = graph.compile_graph(root)
        self.assertTrue(all(resource['extent'] == [96, 64] for resource in plan['resources'].values()))
        ray_pass = next(operation for operation in plan['passes'] if operation['kind'] == 'RayTracing')
        self.assertEqual(ray_pass['pipeline']['invocation']['dimensions'], 'ColorTarget')

    def test_raster_is_portable_but_secondary_rays_require_a_native_target(self):
        self.create('visibility-buffer', ('wgsl',))
        with self.assertRaises(ToolingError):
            self.create('visibility-secondary-rays', ('wgsl',))
        self.assertFalse((Path(self.directory.name) / 'visibility-secondary-rays').exists())
        with self.assertRaises(ToolingError):
            self.create('opaque-material-resolve', ('wgsl',))

        with self.assertRaises(ToolingError):
            self.create('secondary-ray-starter', ('wgsl',))

    def test_existing_destinations_are_preserved(self):
        for identity in ('visibility-buffer', 'visibility-secondary-rays', 'secondary-ray-starter'):
            destination = Path(self.directory.name) / identity
            destination.mkdir()
            marker = destination / 'mine'
            marker.write_text('keep')
            with self.assertRaises(ToolingError):
                self.create(identity)
            self.assertEqual(list(destination.iterdir()), [marker])
            self.assertEqual(marker.read_text(), 'keep')

    def test_visibility_templates_resolve_from_a_relocated_sdk(self):
        from ludus_tools import render_graph_templates
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        for directory in ('visibility_buffer', 'visibility_secondary_rays'):
            source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs' / directory
            shutil.copytree(source, installed / 'templates' / directory)
        for identity in ('visibility-buffer', 'opaque-material-resolve', 'visibility-secondary-rays', 'secondary-ray-starter'):
            with patch.object(render_graph_templates, '__file__', str(module)):
                files = render_graph_templates.template_files(identity, ('spirv', 'wgsl'), graph)
            manifest = json.loads(files['main.lushader.json'])
            self.assertEqual(manifest['profiles'], ['spirv', 'wgsl'])
            build.validate_manifest(manifest)
            self.assertIn('EncodeVisibility', files['main_shaders/color.lusl'])

    def test_cli_exposes_visibility_template_choices(self):
        from ludus_tools.cli import build_parser
        for identity in ('visibility-buffer', 'visibility-secondary-rays', 'secondary-ray-starter'):
            arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Main', '--template', identity,
                                                   '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
            self.assertEqual(arguments.template, identity)


class HybridShadowsTemplateTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'spirv')):
        return graph.new_workspace(Path(self.directory.name) / 'HybridShadows', output='offscreen',
                                   renderer_static=True, profiles=profiles, template='hybrid-shadows')

    def test_raster_visibility_feeds_one_shadow_ray_pass_without_history(self):
        root = self.create()
        plan = graph.compile_graph(root)
        raster = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual(len(rays), 1)
        ray_pass = rays[0]
        self.assertEqual(ray_pass['visibility']['resource'], raster['attachments']['color']['resource'])
        self.assertEqual(ray_pass['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
        # The deterministic shadowed signal is tone mapped directly; no Accumulate history is kept.
        self.assertFalse(any(operation['kind'] == 'Accumulate' for operation in plan['passes']))
        exported = [operation['resource'] for operation in plan['passes'] if operation['kind'] == 'Export']
        self.assertIn(raster['attachments']['depth']['resource'], exported)
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        interface = next(technique['scene_interface'] for technique in manifest['techniques']
                         if 'scene_interface' in technique)
        self.assertTrue(interface['visibility_buffer'])
        self.assertEqual(interface['surface_queries'], 1)
        # The shader's MAXIMUM_SHADOW_RAYS equals the technique budget, the interactive ceiling.
        self.assertEqual(interface['visibility_queries'], ray.SCENE_QUERY_LIMITS['MAX_VISIBILITY_QUERIES'])
        shade = root.with_name('main_shaders') / 'shade.lusl'
        self.assertIn(f"MAXIMUM_SHADOW_RAYS = {interface['visibility_queries']};", shade.read_text())

    def test_dxil_hybrids_select_compute_bvh_and_preserve_visibility(self):
        for identity in ('hybrid-shadows', 'hybrid-reflections'):
            with self.subTest(template=identity):
                root = graph.new_workspace(Path(self.directory.name) / identity, output='offscreen',
                                           renderer_static=True, profiles=('dxil',), template=identity)
                plan = graph.compile_graph(root)
                self.assertFalse(ray.requires_native_queries(plan))
                passes = [op for op in plan['passes'] if op['kind'] == 'RayTracing']
                self.assertEqual(1, len(passes))
                self.assertIn('visibility_depth', passes[0])
                self.assertEqual('ComputeBvh', ray.get_traversal(ray.program_tuple(passes[0]['pipeline'])))
                manifest = json.loads(root.with_name('main.lushader.json').read_text())
                technique = next(t for t in manifest['techniques'] if t['id'] == ray.TECHNIQUE)
                profile, = ray.group_profiles([plan], technique, build)
                self.assertTrue(ray.supports_records('dxil', profile))
                self.assertFalse(ray.supports_records('wgsl', profile))
                self.assertFalse(ray.supports_records('dxil', dict(profile, native_ray_queries=True)))
                self.assertFalse(ray.supports_records('dxil', dict(profile, storage_texture=True)))
                self.assertFalse(ray.supports_records('dxil', dict(profile, named_texture_count=1)))

    def test_shadow_rays_require_a_native_target_and_create_nothing_otherwise(self):
        with self.assertRaises(ToolingError):
            self.create(('wgsl',))
        self.assertFalse((Path(self.directory.name) / 'HybridShadows').exists())

    def test_cli_exposes_the_template(self):
        from ludus_tools.cli import build_parser
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Main', '--template', 'hybrid-shadows',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'hybrid-shadows')



class HybridReflectionsTemplateTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'spirv')):
        return graph.new_workspace(Path(self.directory.name) / 'HybridReflections', output='offscreen',
                                   renderer_static=True, profiles=profiles, template='hybrid-reflections')

    def test_raster_visibility_feeds_one_reflection_pass_and_a_running_mean(self):
        root = self.create()
        plan = graph.compile_graph(root)
        raster = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual(len(rays), 1)
        ray_pass = rays[0]
        self.assertEqual(ray_pass['visibility']['resource'], raster['attachments']['color']['resource'])
        self.assertEqual(ray_pass['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
        # One stochastic reflection sample per pixel per frame; Accumulate's running mean reconstructs it.
        self.assertTrue(any(operation['kind'] == 'Accumulate' for operation in plan['passes']))
        exported = [operation['resource'] for operation in plan['passes'] if operation['kind'] == 'Export']
        self.assertIn(raster['attachments']['depth']['resource'], exported)
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        interface = next(technique['scene_interface'] for technique in manifest['techniques']
                         if 'scene_interface' in technique)
        self.assertTrue(interface['visibility_buffer'])
        # The reflection ray is the one closest-hit query.
        self.assertEqual(interface['surface_queries'], 1)
        # The first surface and the reflection hit share the interactive visibility ceiling equally.
        self.assertEqual(interface['visibility_queries'], ray.SCENE_QUERY_LIMITS['MAX_VISIBILITY_QUERIES'])
        shade = root.with_name('main_shaders') / 'shade.lusl'
        self.assertIn(f"MAXIMUM_SHADOW_RAYS_PER_SURFACE = {interface['visibility_queries'] // 2};", shade.read_text())

    def test_reflection_rays_require_a_native_target_and_create_nothing_otherwise(self):
        with self.assertRaises(ToolingError):
            self.create(('wgsl',))
        self.assertFalse((Path(self.directory.name) / 'HybridReflections').exists())

    def test_cli_exposes_the_template(self):
        from ludus_tools.cli import build_parser
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Main', '--template', 'hybrid-reflections',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'hybrid-reflections')

class HybridIndirectDiffuseTemplateTests(unittest.TestCase):
    def test_visibility_feeds_bounded_native_transport_and_a_running_mean(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory) / 'IndirectDiffuse'
            with self.assertRaises(ToolingError):
                graph.new_workspace(destination, output='offscreen', renderer_static=True, profiles=('wgsl',),
                                    template='hybrid-indirect-diffuse')
            self.assertFalse(destination.exists())
            root = graph.new_workspace(destination, output='offscreen', renderer_static=True,
                                       profiles=('metal', 'spirv'), template='hybrid-indirect-diffuse')
            plan = graph.compile_graph(root)
            raster = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
            ray_pass, = (operation for operation in plan['passes'] if operation['kind'] == 'RayTracing')
            self.assertEqual(ray_pass['visibility']['resource'], raster['attachments']['color']['resource'])
            self.assertEqual(ray_pass['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
            self.assertTrue(any(operation['kind'] == 'Accumulate' for operation in plan['passes']))
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            build.validate_manifest(manifest)
            interface = next(technique['scene_interface'] for technique in manifest['techniques']
                             if 'scene_interface' in technique)
            self.assertEqual((interface['surface_queries'], interface['visibility_queries']), (1, 2))

    def test_cli_exposes_the_template(self):
        from ludus_tools.cli import build_parser
        arguments = build_parser().parse_args(
            ['render-graph', 'new', 'graphs/Main', '--template', 'hybrid-indirect-diffuse',
             '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'hybrid-indirect-diffuse')


class TiledVbufferNeeTemplateTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Tiled'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='tiled-vbuffer-nee')

    def test_three_visibility_driven_passes_share_one_pixel_sized_table(self):
        root = self.create()
        plan = graph.compile_graph(root)
        raster = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays], ['tiles', 'prefix', 'shade'])
        for operation in rays:
            self.assertEqual(operation['visibility']['resource'], raster['attachments']['color']['resource'])
            self.assertEqual(operation['visibility_depth']['resource'], raster['attachments']['depth']['resource'])
            self.assertEqual(operation['pipeline']['invocation']['dimensions'], 'ColorTarget')
        buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
        self.assertEqual(len(buffers), 1)
        self.assertEqual(buffers[0]['bytes_per_pixel'], 32)
        self.assertEqual(buffers[0]['extent'], [640 * 480 * 32, 1])
        self.assertEqual(buffers[0]['view_scale'], [1, 1])
        report = graph.dump_plan(plan).splitlines()
        self.assertIn("    Main/lighting/visibility [ColorTexture] 000..003 | Export Main/visibilityOutput reads @1", report)
        self.assertIn("    Main/lighting/depth [DepthTexture] 000..003 | Export Main/depthOutput reads @1", report)
        self.assertIn("    Main/lighting/table [Buffer] 001..003", report)
        uses = {row['resource']: row['uses'] for row in graph.describe_resource_uses(plan)}
        self.assertEqual([{'operation': 1, 'read': 0, 'write': 1, 'defined': True},
                          {'operation': 2, 'read': 1, 'write': 2, 'defined': True},
                          {'operation': 3, 'read': 2, 'write': 3, 'defined': True}], uses['Main/lighting/table'])
        final = rays[-1]
        self.assertTrue(any(operation['kind'] == 'Accumulate' for operation in plan['passes']))
        self.assertEqual(1, final['tone_mapping']['exposure'])
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        interface = next(technique['scene_interface'] for technique in manifest['techniques']
                         if 'scene_interface' in technique)
        # One BSDF ray and one light occlusion query per shaded pixel.
        self.assertEqual((interface['visibility_buffer'], interface['surface_queries'], interface['visibility_queries']),
                         (True, 1 + SPECULAR_CHAIN_EVENTS, 1))
        self.assertFalse(any(program['bindings'] for program in manifest['programs']))

    def test_every_tile_record_fits_the_table_at_common_render_sizes(self):
        import re
        root = self.create()
        header = root.with_name('main_shaders').joinpath('tile_table.luslh').read_text()
        constant = lambda name: int(re.search(rf'static const uint32 {name} = (\d+);', header).group(1))
        tile, words = constant('TILED_NEE_TILE_SIZE_PIXELS'), constant('TILED_NEE_TILE_WORDS')
        library = json.loads(root.with_name('library.lurender.json').read_text())
        table = next(node for node in library['configurations'][0]['nodes'] if node['kind'] == 'Buffer')
        for width, height in ((96, 64), (640, 480), (1280, 720), (1920, 1080), (2560, 1440), (3840, 2160)):
            with self.subTest(width=width, height=height):
                tiles = -(-width // tile) * -(-height // tile)
                self.assertLessEqual(tiles * words * ray.BUFFER_WORD_BYTES, width * height * table['bytes_per_pixel'])
                self.assertLessEqual(width * height * table['bytes_per_pixel'], 256 * 1024 * 1024)

    def test_native_ray_tracing_is_required_and_destinations_are_preserved(self):
        with self.assertRaises(ToolingError):
            self.create(('wgsl',), name='Browser')
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())
        destination = Path(self.directory.name) / 'Tiled'
        destination.mkdir()
        marker = destination / 'mine'
        marker.write_text('keep')
        with self.assertRaises(ToolingError):
            self.create()
        self.assertEqual(list(destination.iterdir()), [marker])

    def test_template_resolves_from_a_relocated_sdk_with_its_include_closure(self):
        from ludus_tools import render_graph_templates
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/tiled_vbuffer_nee'
        shutil.copytree(source, installed / 'templates/tiled_vbuffer_nee')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('tiled-vbuffer-nee', ('spirv',), graph)
        manifest = json.loads(files['main.lushader.json'])
        self.assertEqual(manifest['profiles'], ['spirv'])
        build.validate_manifest(manifest)
        for callback in ('tiles', 'prefix', 'shade'):
            self.assertIn('#include "tile_table.luslh"', files[f'main_shaders/{callback}.lusl'])
        self.assertIn('EvaluateTileEmitterPmf', files['main_shaders/tile_table.luslh'])

    def test_raster_producer_matches_the_visibility_buffer_template(self):
        from ludus_tools import render_graph_templates as templates
        tiled = templates.template_files('tiled-vbuffer-nee', ('metal',), graph)
        visibility = templates.template_files('visibility-buffer', ('metal',), graph)
        # The editor imports these raster sources from the shared visibility_buffer directory.
        for source in ('main_shaders/geometry.lusl', 'main_shaders/color.lusl', 'main_shaders/depth.lusl'):
            self.assertEqual(tiled[source], visibility[source])
        self.assertEqual(json.loads(tiled['main.lushader.json'])['schemas'],
                         json.loads(visibility['main.lushader.json'])['schemas'])

    def test_cli_exposes_the_template_choice(self):
        from ludus_tools.cli import build_parser
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Main', '--template', 'tiled-vbuffer-nee',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'tiled-vbuffer-nee')


class ComputeRayTracingTemplateTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Compute'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='compute-ray-tracing')

    def test_two_scene_compute_passes_share_one_pixel_sized_hit_buffer(self):
        root = self.create()
        plan = graph.compile_graph(root)
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays], ['primary', 'shade'])
        for operation in rays:
            self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
            self.assertEqual(operation['pipeline']['invocation']['dimensions'], 'ColorTarget')
            self.assertNotIn('visibility', operation)
        buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
        self.assertEqual(len(buffers), 1)
        self.assertEqual(buffers[0]['bytes_per_pixel'], 32)
        self.assertEqual(buffers[0]['extent'], [640 * 480 * 32, 1])
        self.assertEqual(buffers[0]['view_scale'], [1, 1])
        # Explicit Accumulate -> ToneMap -> Export, fused into the shade pass.
        self.assertNotIn('accumulation', rays[0])
        self.assertEqual(4096, rays[1]['accumulation']['samples'])
        self.assertEqual(1, rays[1]['tone_mapping']['exposure'])
        self.assertEqual([operation['kind'] for operation in plan['passes'][len(rays):]],
                         ['Accumulate', 'ToneMap', 'Export'])
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        # Node-owned compute passes only: no default callbacks; one primary and one shadow query.
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 1})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['input'], program['output'], program['bindings'])
                          for program in compute],
                         [('Primary', 'RayLaunch', 'Radiance', []), ('Shade', 'RayLaunch', 'Radiance', [])])

    def test_hit_record_fits_the_buffer_and_keeps_disjoint_random_ranges(self):
        import re
        root = self.create()
        header = root.with_name('main_shaders').joinpath('hit_record.luslh').read_text()
        repository = Path(__file__).resolve().parents[2]
        scene_shader = (repository / 'modules/graphics/renderer/shaders/scene_shader.lusl').read_text()

        def constant(name, shader_source):
            match = re.search(rf'static const uint(?:32)? {name} = (\d+);', shader_source)
            self.assertIsNotNone(match, f'Missing numeric shader constant {name}')
            return int(match.group(1))

        library = json.loads(root.with_name('library.lurender.json').read_text())
        hits = next(node for node in library['configurations'][0]['nodes'] if node['kind'] == 'Buffer')
        records = PRIMARY_HIT_RECORD.read_text()
        self.assertEqual(constant('PRIMARY_HIT_RECORD_WORDS', records) * ray.BUFFER_WORD_BYTES, hits['bytes_per_pixel'])
        self.assertEqual(constant('PRIMARY_HIT_RECORD_WORD_BYTES', records), ray.BUFFER_WORD_BYTES)
        self.assertEqual(constant('PRIMARY_RANDOM_DIMENSION_FIRST', header), 0)
        self.assertEqual(constant('PRIMARY_HIT_RANDOM_DIMENSION_COUNT', records), 2)
        self.assertIn('PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;', header)
        self.assertIn('SHADE_RANDOM_DIMENSION_FIRST = PRIMARY_RANDOM_DIMENSION_FIRST + PRIMARY_RANDOM_DIMENSION_COUNT',
                      header)
        self.assertIn('SHADE_INCIDENT_DIMENSION_FIRST = SHADE_RANDOM_DIMENSION_FIRST + 1;', header)
        self.assertEqual(constant('SCENE_INCIDENT_LIGHT_DIMENSION_COUNT', scene_shader), 3)
        self.assertRegex(
            header, r'SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST =\s+'
                    r'SHADE_INCIDENT_DIMENSION_FIRST \+ SCENE_INCIDENT_LIGHT_DIMENSION_COUNT;')
        # Zeroed memory must never decode as triangle 0.
        self.assertIn('record.TriangleIndex + 1', records)
        for name in ('Laine', 'Karras', 'Aila', 'HPG 2013', 'Burns', 'Hunt', 'JCGT 2(2), 2013'):
            self.assertIn(name, header)
            self.assertIn(name, records)
        # The record layout and its codec are the engine's, never a package copy.
        for function in ('StoreHitRecord', 'TryLoadHitRecord', 'HasHitRecordCapacity', 'struct HitRecord'):
            self.assertNotIn(function, header)
        for kernel in ('primary', 'shade'):
            source = root.with_name('main_shaders').joinpath(f'{kernel}.lusl').read_text()
            self.assertIn('#include "hit_record.luslh"', source)
            # Neither pass consumes the automatic stream, which every pass of a sequence shares.
            self.assertNotIn('SampleUniformFloat01(queries <=>', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, inout', source)
            self.assertNotIn('TraceAndShade', source)

    def test_native_ray_tracing_is_required_and_destinations_are_preserved(self):
        with self.assertRaises(ToolingError):
            self.create(('wgsl',), name='Browser')
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())
        destination = Path(self.directory.name) / 'Compute'
        destination.mkdir()
        marker = destination / 'mine'
        marker.write_text('keep')
        with self.assertRaises(ToolingError):
            self.create()
        self.assertEqual(list(destination.iterdir()), [marker])

    def test_template_resolves_from_a_relocated_sdk_with_its_include_closure(self):
        from ludus_tools import render_graph_templates
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/compute_ray_tracing'
        shutil.copytree(source, installed / 'templates/compute_ray_tracing')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('compute-ray-tracing', ('spirv',), graph)
        manifest = json.loads(files['main.lushader.json'])
        self.assertEqual(manifest['profiles'], ['spirv'])
        build.validate_manifest(manifest)
        self.assertIn('PRIMARY_RANDOM_DIMENSION_FIRST', files['main_shaders/hit_record.luslh'])
        self.assertIn('TraceAndStorePrimaryHit', files['main_shaders/primary.lusl'])
        self.assertNotIn('main_shaders/scene_shader.luslh', files)
        self.assertNotIn('main_shaders/graph_schemas.luslh', files)

    def test_raster_fallback_programs_match_the_restir_template(self):
        from ludus_tools import render_graph_templates as templates
        compute = templates.template_files('compute-ray-tracing', ('metal',), graph)
        restir = templates.template_files('restir-di', ('metal',), graph)
        for relative, entry in (('main_shaders/geometry.lusl', 'TransformGeometry'),
                                ('main_shaders/color.lusl', 'ShadeColor'),
                                ('main_shaders/depth.lusl', 'WriteDepth')):
            self.assertIn('#include "graph_schemas.luslh"', compute[relative])
            self.assertIn(entry, compute[relative])
        self.assertEqual(json.loads(compute['main.lushader.json'])['schemas'],
                         json.loads(restir['main.lushader.json'])['schemas'])

    def test_cli_exposes_the_template_choice(self):
        from ludus_tools.cli import build_parser
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Main', '--template', 'compute-ray-tracing',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'compute-ray-tracing')


class VeachGuibasMisTemplateTests(unittest.TestCase):
    """Veach and Guibas multiple importance sampling: MIS and each strategy alone, side by side."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Mis'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='veach-guibas-mis')

    def test_three_shade_passes_share_the_hit_buffer_and_accumulate_separately(self):
        root = self.create()
        plan = graph.compile_graph(root)
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                         ['primary', 'shade', 'shadeLight', 'shadeBsdf'])
        for operation in rays:
            self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
        buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
        self.assertEqual(len(buffers), 1)
        self.assertEqual(buffers[0]['bytes_per_pixel'], 32)
        # Each shade pass owns its target, so Accumulate and ToneMap fuse into it independently.
        self.assertNotIn('accumulation', rays[0])
        for target in ('lightSampling', 'bsdfSampling'):
            self.assertEqual(plan['resources'][f'VeachGuibasMis/transport/{target}']['type'], 'ColorTexture')
        for operation in rays[1:]:
            self.assertEqual(4096, operation['accumulation']['samples'])
            self.assertEqual(1, operation['tone_mapping']['exposure'])
        exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes'] if operation['kind'] == 'Export']
        # MIS is the first export, which the editor viewport shows by default.
        self.assertEqual(exports, ['output', 'lightSamplingOutput', 'bsdfSamplingOutput'])
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        # One BSDF ray and one shadow ray per pass fit the shared one-query budgets.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 1})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Primary', 'TracePrimaryHit'), ('ShadeMultipleImportance', 'ShadeMultipleImportance'),
                          ('ShadeLightSampling', 'ShadeLightSampling'), ('ShadeBsdfSampling', 'ShadeBsdfSampling')])

    def test_shade_passes_weight_the_two_strategies_with_mis_settings(self):
        import re
        root = self.create()
        shaders = root.with_name('main_shaders')
        shade = shaders.joinpath('shade.lusl').read_text()
        weights = shaders.joinpath('multiple_importance.luslh').read_text()
        self.assertIn('#include "multiple_importance.luslh"', shade)
        binding = shaders.joinpath('continuation_proposal.slang').read_text()
        default = shaders.joinpath('standard_bsdf_proposal.slang').read_text()
        self.assertIn('typealias ContinuationProposal = StandardBsdfContinuationProposal;', binding)
        self.assertIn('SampleStandardBsdf(', default)
        for call in ('TrySampleContinuationDirection', 'TraceClosest', 'TestVisibility', 'ComputeMisWeight'):
            self.assertRegex(shade, rf'\b{call}\(')
        self.assertIn('EvaluateContinuationPdfSolidAngle(shadingPoint, light.DirectionWorld)', shade)
        self.assertIn('EvaluateContinuationPdfSolidAngle(shadingPoint, directionWorld)', shade)
        # Light sampling and the competing BSDF density must use the same selection policy.
        for call in ('SampleLight', 'EvaluateLightAlongRay'):
            self.assertRegex(shade, rf'\b{call}\([^;]*\bVEACH_LIGHT_SELECTION_POLICY\b')
        # Only the MIS pass weights its strategies; each single-strategy pass keeps weight one.
        for strategy in ('SampleLightStrategy', 'SampleBsdfStrategy'):
            self.assertEqual([call['isMisWeighted'] for call in read_call_arguments(shade, strategy)], ['true', 'false'])
        for name in ('Veach', 'Guibas', 'SIGGRAPH 1995', '10.1145/218380.218498'):
            self.assertIn(name, weights)
        # The heuristics are FoundationMath's, not a package copy.
        self.assertIn('ComputeMultipleImportanceWeight', weights)
        self.assertNotIn('enum MisHeuristic', weights)
        # The setting's values are the engine enumerators'.
        engine_weights = (Path(__file__).resolve().parents[2] /
                          'modules/foundation/math/shaders/multiple_importance.slang').read_text()
        for heuristic in ('Balance = 0', 'Power = 1', 'Cutoff = 2', 'Maximum = 3'):
            self.assertIn(heuristic, engine_weights)
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        settings = {setting['id']: setting for setting in manifest['settings']}
        self.assertEqual(settings['MIS_HEURISTIC']['value'], 1)
        self.assertEqual((settings['MIS_HEURISTIC']['minimum'], settings['MIS_HEURISTIC']['maximum']), (0, 3))
        self.assertEqual(settings['MIS_POWER_EXPONENT']['value'], 2)
        self.assertEqual(settings['MIS_CUTOFF_THRESHOLD']['value'], 0.1)
        self.assertIs(settings['IS_MESH_POWER_SELECTION_ENABLED']['value'], False)
        # All three shade passes read one disjoint random range: light selection, shape, BSDF direction.
        header = shaders.joinpath('hit_record.luslh').read_text()
        constant = lambda name: int(re.search(rf'static const uint32 {name} = (\d+);', header).group(1))
        self.assertIn('PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;', header)
        self.assertEqual(constant('SHADE_RANDOM_DIMENSION_COUNT'), 7)
        self.assertIn('SHADE_LIGHT_SELECTION_DIMENSION = SHADE_RANDOM_DIMENSION_FIRST;', header)
        self.assertIn('SHADE_LIGHT_SHAPE_DIMENSION_FIRST = SHADE_LIGHT_SELECTION_DIMENSION + 1;', header)
        self.assertIn('SHADE_BSDF_DIMENSION_FIRST = SHADE_LIGHT_SHAPE_DIMENSION_FIRST + 3;', header)
        for kernel in ('primary', 'shade'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_native_ray_tracing_is_required(self):
        with self.assertRaises(ToolingError):
            self.create(('wgsl',), name='Browser')
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/veach_guibas_mis'
        shutil.copytree(source, installed / 'templates/veach_guibas_mis')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('veach-guibas-mis', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('ComputeMisWeight', files['main_shaders/multiple_importance.luslh'])
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Mis', '--template', 'veach-guibas-mis',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'veach-guibas-mis')


class SteinbergPltTemplateTests(unittest.TestCase):
    """The steinberg-plt template's partially coherent diffraction beside geometric optics and the coherence radius."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Plt'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='steinberg-plt')

    def test_three_passes_share_the_hit_buffer_and_the_coherence_image_is_not_tone_mapped(self):
        root = self.create()
        plan = graph.compile_graph(root)
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                         ['primary', 'shadeWave', 'shadeGeometric', 'measureCoherence'])
        for operation in rays:
            self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
        buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
        self.assertEqual(len(buffers), 1)
        self.assertEqual(buffers[0]['bytes_per_pixel'], 32)
        self.assertNotIn('accumulation', rays[0])
        for operation in rays[1:]:
            self.assertEqual(4096, operation['accumulation']['samples'])
        for operation in rays[1:3]:
            self.assertEqual(1, operation['tone_mapping']['exposure'])
        # The coherence radius is a linear measurement: averaged, then written without display conversion.
        self.assertNotIn('tone_mapping', rays[3])
        exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes'] if operation['kind'] == 'Export']
        self.assertEqual(exports, ['output', 'geometricOutput', 'coherenceOutput'])
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        # One traced ray and one shadow ray per invocation.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 1})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Primary', 'TracePrimaryHit'), ('ShadeWave', 'ShadeWave'),
                          ('ShadeGeometricOptics', 'ShadeGeometricOptics'), ('MeasureCoherence', 'MeasureCoherence')])

    def test_settings_and_shaders_cite_the_framework(self):
        import re
        root = self.create()
        shaders = root.with_name('main_shaders')
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        settings = {setting['id']: setting for setting in manifest['settings']}
        self.assertEqual(settings['PLT_GRATING_PERIOD_NANOMETERS']['value'], 740)
        self.assertEqual(settings['PLT_GRATING_AMPLITUDE_NANOMETERS']['minimum'], 0)
        self.assertEqual(settings['PLT_POINT_SOURCE_RADIUS_MILLIMETERS']['value'], 5)
        # The sun's angular radius, which reproduces the paper's coherence radius of sunlight.
        self.assertEqual(settings['PLT_DIRECTIONAL_SOURCE_ANGULAR_RADIUS']['value'], 0.004653)
        self.assertGreater(settings['PLT_POINT_SOURCE_RADIUS_MILLIMETERS']['minimum'], 0)
        for source in ('shade.lusl', 'grating.luslh', 'natural_light.luslh'):
            text = shaders.joinpath(source).read_text()
            for name in ('Shlomi Steinberg', 'Ling-Qi Yan', '10.1145/3450626.3459791'):
                self.assertIn(name, text)
        # The spectral camera is the renderer's shared owner, not a template copy.
        self.assertFalse(shaders.joinpath('spectrum.slang').exists())
        self.assertIn('spectral_sensor.slang', shaders.joinpath('grating.luslh').read_text())
        sensor = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/shaders/spectral_sensor.slang'
        self.assertIn('Wyman', sensor.read_text())
        header = shaders.joinpath('hit_record.luslh').read_text()
        constant = lambda name: int(re.search(rf'static const uint32 {name} = (\d+);', header).group(1))
        self.assertIn('PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;', header)
        self.assertEqual(constant('SHADE_RANDOM_DIMENSION_COUNT'), 7)
        self.assertIn('SHADE_FACET_QUADRATURE_DIMENSION = SHADE_TRACED_DIRECTION_DIMENSION + 1;', header)
        for kernel in ('primary', 'shade'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_native_ray_tracing_is_required(self):
        with self.assertRaises(ToolingError):
            self.create(('wgsl',), name='Browser')
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/steinberg_plt'
        shutil.copytree(source, installed / 'templates/steinberg_plt')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('steinberg-plt', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('EvaluateBesselJ', files['main_shaders/grating.luslh'])
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Plt', '--template', 'steinberg-plt',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'steinberg-plt')


class SteinbergPhysicalOpticsTemplateTests(unittest.TestCase):
    """The steinberg-physical-optics template's wave-optics paths beside radiometric ones and the coherence length."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Optics'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='steinberg-physical-optics')

    def test_three_passes_share_the_hit_buffer_and_the_coherence_image_is_not_tone_mapped(self):
        root = self.create()
        plan = graph.compile_graph(root)
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                         ['primary', 'shadeWave', 'shadeRadiometric', 'measureCoherence'])
        # Every pass issues native ray queries, several surface and visibility queries per invocation in the shade passes.
        for operation in rays:
            self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
            self.assertFalse(ray.program_tuple(operation['pipeline'])[-1].startswith('@'))
        self.assertTrue(ray.requires_native_queries(plan))
        buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
        self.assertEqual(len(buffers), 1)
        self.assertEqual(buffers[0]['bytes_per_pixel'], 32)
        self.assertNotIn('accumulation', rays[0])
        for operation in rays[1:]:
            self.assertEqual(4096, operation['accumulation']['samples'])
        for operation in rays[1:3]:
            self.assertEqual(1, operation['tone_mapping']['exposure'])
        self.assertNotIn('tone_mapping', rays[3])
        exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes'] if operation['kind'] == 'Export']
        self.assertEqual(exports, ['output', 'radiometricOutput', 'coherenceOutput'])
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        # One continuation and one connection per path vertex, three vertices at most.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 3, 'visibility_queries': 3})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Primary', 'TracePrimaryHit'), ('ShadeWave', 'ShadeWave'),
                          ('ShadeRadiometric', 'ShadeRadiometric'), ('MeasureCoherence', 'MeasureCoherence')])

    def test_settings_use_the_paper_defaults_and_shaders_cite_it(self):
        root = self.create()
        shaders = root.with_name('main_shaders')
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        settings = {setting['id']: setting for setting in manifest['settings']}
        # Section 4: A = 1 mm^2, Omega = 1e-6 sr, sigma_zz = 1 mm, sigma_min after 10 cm, sunlight about 50 um, and
        # gratings with orders |n| <= 3.
        self.assertEqual(settings['PO_RADIATOR_AREA_SQUARE_MILLIMETERS']['value'], 1)
        self.assertEqual(settings['PO_BEAM_SOLID_ANGLE_MICROSTERADIANS']['value'], 1)
        self.assertEqual(settings['PO_LONGITUDINAL_COHERENCE_MILLIMETERS']['value'], 1)
        self.assertEqual(settings['PO_ENVELOPE_DISTANCE_CENTIMETERS']['value'], 10)
        self.assertEqual(settings['PO_SUN_COHERENCE_MICROMETERS']['value'], 50)
        self.assertEqual(settings['PO_GRATING_ORDER_MAXIMUM']['value'], 3)
        self.assertEqual(settings['PO_PATH_VERTICES']['maximum'], 3)
        self.assertIs(settings['PO_CAMERA_POLARIZER']['value'], False)
        for source in ('shade.lusl', 'wave_optics.luslh'):
            text = shaders.joinpath(source).read_text()
            for name in ('Shlomi Steinberg', 'Pradeep Sen', 'Ling-Qi Yan', '10.1145/3528223.3530119'):
                self.assertIn(name, text)
        header = shaders.joinpath('hit_record.luslh').read_text()
        self.assertIn('PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;', header)
        self.assertIn('SHADE_VERTEX_DIMENSION_COUNT = SHADE_VERTEX_WINDOW_DIMENSION + 1;', header)
        for kernel in ('primary', 'shade'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_metal_or_vulkan_ray_tracing_is_required(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                graph.compile_graph(self.create((profile,), name=profile))
        with self.assertRaises(ToolingError):
            self.create(('wgsl',), name='Browser')
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/steinberg_physical_optics'
        shutil.copytree(source, installed / 'templates/steinberg_physical_optics')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('steinberg-physical-optics', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('ScatterBeam', files['main_shaders/wave_optics.luslh'])
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Optics', '--template',
                                               'steinberg-physical-optics', '--output', 'offscreen',
                                               '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'steinberg-physical-optics')


class RestirGiTemplateTests(unittest.TestCase):
    """Ouyang et al.'s ReSTIR GI: initial samples, temporal and spatial reuse, then shading, over three buffers."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Indirect'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='restir-gi')

    def test_four_passes_hand_samples_and_reservoirs_through_three_buffers(self):
        root = self.create()
        plan = graph.compile_graph(root)
        rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
        self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                         ['initial', 'temporal', 'spatial', 'shade'])
        for operation in rays:
            self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
        self.assertTrue(ray.requires_native_queries(plan))
        # The paper's initial-sample, temporal-reservoir and spatial-reservoir buffers, sized by the render size.
        buffers = {identity.rsplit('/', 1)[-1]: resource for identity, resource in plan['resources'].items()
                   if resource['type'] == 'Buffer'}
        self.assertEqual({identity: resource['bytes_per_pixel'] for identity, resource in buffers.items()},
                         {'samples': 32, 'temporalReservoirs': 64, 'spatialReservoirs': 64})
        # Only the shade pass's color is presented: accumulated and tone mapped.
        for operation in rays[:3]:
            self.assertNotIn('accumulation', operation)
        self.assertEqual(4096, rays[3]['accumulation']['samples'])
        self.assertEqual(1, rays[3]['tone_mapping']['exposure'])
        library = json.loads(root.with_name('library.lurender.json').read_text())
        edges = {(edge['from'], edge['to']) for edge in library['configurations'][0]['edges']}
        # Each pass binds the buffer it reads first (GraphBuffer0) and the one it updates second (GraphBuffer1).
        for edge in (('samples.buffer', 'initial.samples'), ('initial.samples', 'temporal.samples'),
                     ('temporalReservoirs.buffer', 'temporal.temporalReservoirs'),
                     ('temporal.temporalReservoirs', 'spatial.temporalReservoirs'),
                     ('spatialReservoirs.buffer', 'spatial.spatialReservoirs'),
                     ('spatial.spatialReservoirs', 'shade.spatialReservoirs')):
            self.assertIn(edge, edges)
        nodes = {node['id']: node for node in library['configurations'][0]['nodes']}
        self.assertEqual([port['id'] for port in nodes['spatial']['inputs'] if port['type'] == 'Buffer'],
                         ['temporalReservoirs', 'spatialReservoirs'])
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        # Spatial reuse with seven neighbours traces 2 * 7 + 2 visibility rays at most; the initial pass traces the
        # camera ray, the sample ray and two path bounces.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 5 + SPECULAR_CHAIN_EVENTS,
                                                        'visibility_queries': 16, 'kernel_linking': 'PerProgram'})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Initial', 'GenerateInitialSample'), ('Temporal', 'ResampleTemporal'),
                          ('Spatial', 'ResampleSpatial'), ('Shade', 'ShadeRestirGi'),
                          ('ProductionShade', 'ShadeProductionGi'),
                          ('UnbiasedPairwiseInitial', 'InitializePairwiseGi'), ('UnbiasedPairwiseCells', 'BuildPairwiseGiCells'),
                          ('UnbiasedPairwiseSpatial', 'ResamplePairwiseGi')])

    def test_settings_use_the_paper_defaults_and_shaders_cite_it(self):
        import re
        root = self.create()
        shaders = root.with_name('main_shaders')
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        values = {setting['id']: setting for setting in manifest['settings']}
        # Section 5: M is limited to 30 in temporal and 500 in spatial reservoirs; uniform hemisphere sampling and the
        # outgoing-radiance target of Equation 10 are the variants section 6 recommends.
        self.assertEqual(values['RESTIR_GI_TEMPORAL_MAX_M']['value'], 30)
        self.assertEqual(values['RESTIR_GI_SPATIAL_MAX_M']['value'], 500)
        self.assertEqual(values['RESTIR_GI_SOURCE_DISTRIBUTION']['value'], 0)
        self.assertIs(values['IS_RESTIR_GI_TARGET_SCATTERED']['value'], False)
        self.assertIs(values['IS_RESTIR_GI_UNBIASED']['value'], True)
        self.assertEqual(values['RESTIR_GI_SPATIAL_NEIGHBORS']['value'], 3)
        reservoir = shaders.joinpath('reservoir.luslh').read_text()
        capacity = int(re.search(r'static const uint32 SPATIAL_NEIGHBOR_CAPACITY = (\d+);', reservoir).group(1))
        for identity in ('RESTIR_GI_SPATIAL_NEIGHBORS', 'RESTIR_GI_SPATIAL_SPARSE_NEIGHBORS'):
            self.assertEqual(values[identity]['maximum'], capacity)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertEqual(technique['scene_interface']['visibility_queries'], 2 * capacity + 2)
        self.assertLessEqual(technique['scene_interface']['visibility_queries'],
                             ray.SCENE_QUERY_LIMITS['MAX_VISIBILITY_QUERIES'])
        self.assertEqual(technique['scene_interface']['surface_queries'],
                         3 + values['RESTIR_GI_PATH_BOUNCES']['maximum'] + SPECULAR_CHAIN_EVENTS)
        self.assertIn('0.906307787', reservoir)
        self.assertIn('SIMILARITY_DEPTH_FRACTION = 0.05', reservoir)
        for source in ('reservoir.luslh', 'transport.luslh'):
            text = shaders.joinpath(source).read_text()
            for name in ('Yaobin Ouyang', 'Shiqiu Liu', 'Markus Kettunen', 'Matt Pharr', 'Jacopo Pantaleoni',
                         '10.1111/cgf.14378'):
                self.assertIn(name, text)
        # Every pass draws from its own addressed scope, never from the automatic stream that all passes share.
        for kernel in ('initial.lusl', 'temporal.lusl', 'spatial.lusl', 'shade.lusl', 'transport.luslh',
                       'reservoir.luslh'):
            source = shaders.joinpath(kernel).read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_native_ray_tracing_is_required_and_destinations_are_preserved(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                graph.compile_graph(self.create((profile,), name=profile))
        with self.assertRaises(ToolingError):
            self.create(('wgsl',), name='Browser')
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())
        root = self.create(name='Existing')
        before = root.read_bytes()
        with self.assertRaises(ToolingError):
            self.create(name='Existing')
        self.assertEqual(root.read_bytes(), before)

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/restir_gi'
        shutil.copytree(source, installed / 'templates/restir_gi')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('restir-gi', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('ComputeReconnectionJacobian', files['main_shaders/reservoir.luslh'])
        # The hemisphere sampling frame is FoundationMath's, not a package copy.
        self.assertIn('MakeOrthonormalBasis', files['main_shaders/reservoir.luslh'])
        self.assertNotIn('main_shaders/sampling_frame.slang', files)
        self.assertNotIn('main_shaders/sampling_frame.luslh', files)
        self.assertIn('EstimateRadianceOut', files['main_shaders/transport.luslh'])
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Indirect', '--template', 'restir-gi',
                                               '--output', 'offscreen', '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'restir-gi')


class LineSamplingTemplateTests(unittest.TestCase):
    """Billen and Dutre's surface-area line estimator in one direction, beside its visible fraction."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Lines'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='line-sampling')

    def test_two_triangle_loop_shade_passes_share_the_hit_buffer_and_accumulate_separately(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                root = self.create((profile,), name=profile)
                plan = graph.compile_graph(root)
                rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                                 ['primary', 'shade', 'shadeVisibleFraction'])
                # Every pass uses the software triangle loop, so no native ray profile is needed.
                for operation in rays:
                    self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
                    self.assertEqual(ray.program_tuple(operation['pipeline'])[-1], ray.TRIANGLE_LOOP_TAG)
                self.assertFalse(ray.requires_native_queries(plan))
                buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
                self.assertEqual([resource['bytes_per_pixel'] for resource in buffers], [32])
                self.assertEqual(plan['resources']['LineSampling/transport/visibleFraction']['type'], 'ColorTexture')
                self.assertNotIn('accumulation', rays[0])
                for operation in rays[1:]:
                    self.assertEqual(4096, operation['accumulation']['samples'])
                    self.assertEqual(1, operation['tone_mapping']['exposure'])
                exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes']
                           if operation['kind'] == 'Export']
                self.assertEqual(exports, ['output', 'visibleFractionOutput'])

    def test_manifest_declares_the_line_budgets_and_kernels(self):
        import re
        root = self.create()
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        # The primary hit's surface query, one masked confirmation or non-mesh shadow ray, one chord.
        self.assertEqual(technique['scene_interface'],
                         {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 1, 'line_queries': 1})
        self.assertNotIn('settings', manifest)
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Primary', 'TracePrimaryHit'), ('ShadeLineSampling', 'ShadeLineSampling'),
                          ('ShadeVisibleFraction', 'ShadeVisibleFraction')])
        shaders = root.with_name('main_shaders')
        strategy = shaders.joinpath('line_sampling.luslh').read_text()
        for call in ('SampleIncidentLight', 'FindVisibleLineIntervals', 'TestVisibility', 'HasMaskedOccluders',
                     'EvaluateEmission'):
            self.assertIn(call, strategy)
        for name in ('Billen', 'Dutre', '10/f84z2h', 'Salesin', 'Jarosz', '10.1111/cgf.13779'):
            self.assertIn(name, strategy)
        # Both shade passes read the line U layout: selection, three shape coordinates, position.
        header = shaders.joinpath('hit_record.luslh').read_text()
        constant = lambda name: int(re.search(rf'static const uint32 {name} = (\d+);', header).group(1))
        self.assertIn('PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;', header)
        self.assertEqual(constant('SHADE_RANDOM_DIMENSION_COUNT'), 5)
        self.assertIn('SHADE_LINE_U_POSITION_DIMENSION = SHADE_LINE_U_DIMENSION_FIRST + 4;', header)
        for kernel in ('primary', 'shade', 'line_sampling'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_browser_only_profiles_name_metal_or_vulkan_compute(self):
        with self.assertRaises(ToolingError) as caught:
            self.create(('wgsl',), name='Browser')
        self.assertEqual(caught.exception.code, 'RenderGraphCapability')
        self.assertIn('Metal or Vulkan compute', caught.exception.message)
        self.assertNotIn('native ray tracing', caught.exception.message)
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/line_sampling'
        shutil.copytree(source, installed / 'templates/line_sampling')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('line-sampling', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('FindVisibleLineIntervals', files['main_shaders/line_sampling.luslh'])
        for profile in ('metal', 'spirv'):
            arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Lines', '--template', 'line-sampling',
                                                   '--output', 'offscreen', '--renderer-static', '--profiles', profile])
            self.assertEqual(arguments.template, 'line-sampling')


class RisProjectedSolidAngleTemplateTests(unittest.TestCase):
    """Shah, KT and Narayanan's resampled projected-solid-angle estimator beside its light and BSDF strategies."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Ris'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='ris-projected-solid-angle')

    def test_four_compute_bvh_passes_share_the_hit_buffer_and_accumulate_separately(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                root = self.create((profile,), name=profile)
                plan = graph.compile_graph(root)
                rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                                 ['primary', 'shade', 'shadeLight', 'shadeBsdf'])
                # Every pass walks the renderer's compute BVH, so no native ray profile is needed.
                for operation in rays:
                    self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
                    self.assertEqual(ray.program_tuple(operation['pipeline'])[-1], ray.COMPUTE_BVH_TAG)
                self.assertFalse(ray.requires_native_queries(plan))
                buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
                self.assertEqual([resource['bytes_per_pixel'] for resource in buffers], [32])
                self.assertNotIn('accumulation', rays[0])
                for target in ('lightSampling', 'bsdfSampling'):
                    self.assertEqual(plan['resources'][f'RisProjectedSolidAngle/transport/{target}']['type'],
                                     'ColorTexture')
                for operation in rays[1:]:
                    self.assertEqual(4096, operation['accumulation']['samples'])
                    self.assertEqual(1, operation['tone_mapping']['exposure'])
                exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes']
                           if operation['kind'] == 'Export']
                # The combined estimator is the first export, which the editor viewport shows by default.
                self.assertEqual(exports, ['output', 'lightSamplingOutput', 'bsdfSamplingOutput'])

    def test_manifest_declares_budgets_settings_and_the_polygonal_light_helpers(self):
        root = self.create()
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        # One BSDF ray; two shadow rays for the selected triangle's diffuse and LTC samples.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 2,
                                                        'polygonal_light_sampling': True})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Primary', 'TracePrimaryHit'), ('ShadeMultipleImportance', 'ShadeMultipleImportance'),
                          ('ShadeLightSampling', 'ShadeLightSampling'), ('ShadeBsdfSampling', 'ShadeBsdfSampling')])
        values = {setting['id']: (setting['type'], setting['value'], setting['minimum'], setting['maximum'])
                  for setting in manifest['settings']}
        self.assertEqual(values, {'RIS_CANDIDATE_COUNT': ('UInt32', 8, 1, 32),
                                  'RIS_NORMALIZATION_CANDIDATE_COUNT': ('UInt32', 4, 1, 16),
                                  'RIS_TARGET': ('UInt32', 1, 0, 1),
                                  'PROJECTED_SOLID_ANGLE_MIS_VISIBILITY': ('Float32', 0.5, 0, 1)})

    def test_shaders_use_the_shared_primitives_and_credit_their_sources(self):
        root = self.create()
        shaders = root.with_name('main_shaders')
        shade = shaders.joinpath('shade.lusl').read_text()
        resampled = shaders.joinpath('resampled_light.luslh').read_text()
        light = shaders.joinpath('projected_solid_angle_light.luslh').read_text()
        for call in ('SelectLight', 'SampleIncidentLight', 'SampleStandardBsdf', 'TraceClosest', 'TestVisibility',
                     'EvaluateEmission', 'GetSurfaceHit', 'EvaluateIncidentEnvironmentPdfSolidAngle',
                     'EvaluateEmissiveTriangleSelectionPmf', 'TrySampleProjectedSolidAnglePolygon',
                     'TrySampleLinearlyTransformedCosinePolygon', 'ComputeClampedOptimalMisWeights',
                     'ComputeMultipleImportancePowerWeight', 'EvaluateSurrogateTriangleProbability'):
            self.assertIn(call, shade)
        for call in ('SelectEmissiveTriangle', 'GetTriangle', 'TryAddReservoirCandidate',
                     'TryComputeReservoirContributionWeight'):
            self.assertIn(call, resampled)
        for call in ('LookupSpecularLtc', 'ComputeSpecularLtcAlbedo', 'TryMakeLinearlyTransformedCosine',
                     'TryPrepareProjectedSolidAnglePolygon', 'TryPrepareLinearlyTransformedCosinePolygon',
                     'TryApproximateClampedCosinePolygonIntegral',
                     'TryApproximateLinearlyTransformedCosinePolygonIntegral'):
            self.assertIn(call, light)
        for name in ('Hill', 'Heitz', 'advances.realtimerendering.com/s2016'):
            self.assertIn(name, light)
        # The helpers come from the wrapper, never from copies inside the package.
        self.assertEqual(sorted(path.name for path in shaders.iterdir()),
                         ['color.lusl', 'depth.lusl', 'geometry.lusl', 'hit_record.luslh', 'primary.lusl',
                          'projected_solid_angle_light.luslh', 'resampled_light.luslh', 'shade.lusl'])
        for name in ('Shah', 'Narayanan', '10.1145/3610543.3626165'):
            self.assertIn(name, light)
            self.assertIn(name, resampled)
        for name in ('Peters', '10.1145/3450626.3459672'):
            self.assertIn(name, light)
        for name in ('Wyman', 'Ray Tracing Gems II', 'chapter 22'):
            self.assertIn(name, resampled)
        # Only the combined pass weights its strategies; each single-strategy pass keeps weight one.
        for strategy in ('SampleLightStrategy', 'SampleBsdfStrategy'):
            self.assertEqual([call['isMisWeighted'] for call in read_call_arguments(shade, strategy)], ['true', 'false'])

    def test_random_dimensions_follow_the_review_table(self):
        import re
        root = self.create()
        shaders = root.with_name('main_shaders')
        header = shaders.joinpath('hit_record.luslh').read_text()
        definitions = read_dimension_definitions(header)

        def evaluate(name):
            expression = definitions[name]
            for other in sorted(definitions, key=len, reverse=True):
                if other in expression:
                    expression = expression.replace(other, str(evaluate(other)))
            return eval(expression, {'__builtins__': {}})

        # Dimensions 2 to 8 keep their veach-guibas-mis meanings.
        self.assertEqual([evaluate(name) for name in ('PRIMARY_RANDOM_DIMENSION_FIRST',
                                                      'PRIMARY_RANDOM_DIMENSION_COUNT',
                                                      'SHADE_LIGHT_SELECTION_DIMENSION',
                                                      'SHADE_LIGHT_SHAPE_DIMENSION_FIRST',
                                                      'SHADE_BSDF_DIMENSION_FIRST')], [0, 2, 2, 3, 6])
        self.assertEqual(evaluate('SHADE_DIFFUSE_TECHNIQUE_DIMENSION_FIRST'), 9)
        self.assertEqual(evaluate('SHADE_SPECULAR_TECHNIQUE_DIMENSION_FIRST'), 12)
        self.assertEqual(evaluate('RIS_CANDIDATE_DIMENSION_FIRST'), 16)
        self.assertEqual(evaluate('RIS_DIMENSIONS_PER_CANDIDATE'), 2)
        self.assertEqual(evaluate('RIS_MAX_CANDIDATE_COUNT'), 32)
        self.assertEqual(evaluate('RIS_NORMALIZATION_DIMENSION_FIRST'), 80)
        self.assertEqual(evaluate('RIS_MAX_NORMALIZATION_CANDIDATE_COUNT'), 16)
        self.assertEqual(evaluate('SHADE_RANDOM_DIMENSION_COUNT'), 94)
        # The table's capacities are the settings' maximums, so a setting never renumbers a dimension.
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        maximums = {setting['id']: setting['maximum'] for setting in manifest['settings']}
        self.assertEqual(maximums['RIS_CANDIDATE_COUNT'], evaluate('RIS_MAX_CANDIDATE_COUNT'))
        self.assertEqual(maximums['RIS_NORMALIZATION_CANDIDATE_COUNT'],
                         evaluate('RIS_MAX_NORMALIZATION_CANDIDATE_COUNT'))
        # Every pass reads explicit addresses, never the automatic stream.
        for kernel in ('primary', 'shade', 'resampled_light'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_the_wrapper_includes_the_polygonal_light_helpers_only_when_declared(self):
        snapshot = build.Snapshot(self.directory.name)
        snapshot.files[ray.DEFAULT_PAYLOAD] = (
            Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/shaders/scene_payload.slang').read_bytes()
        selected = {stage: {'source': 'main_shaders/shade.slang', 'function': function, 'output': 'ScenePayload'}
                    for stage, function in zip(ray.STAGES, ('Generate', 'Miss', 'Closest'))}
        interface = {'version': 1, 'surface_queries': 1, 'visibility_queries': 2}
        recipe = {'source': 'renderer_gpu_preview.slang'}
        plain = ray.scene_wrapper(selected, interface, snapshot, build, recipe)
        requested = ray.scene_wrapper(selected, dict(interface, polygonal_light_sampling=True), snapshot, build, recipe)
        includes = ['#include "_ludus_ray/' + source + '"' for source in ray.POLYGONAL_LIGHT_INCLUDES]
        for include in includes:
            self.assertNotIn(include, plain)
            self.assertIn(include, requested)
        # The helpers precede the payload and authored sources, in dependency order.
        positions = [requested.index(include) for include in includes]
        self.assertEqual(positions, sorted(positions))
        self.assertLess(positions[-1], requested.index('#include "main_shaders/shade.slang"'))
        # ltc_table.slang reads the renderer-bound table at the graph's slot, defined before the include.
        binding = '#define LUDUS_LTC_TABLE_BINDING LUDUS_GRAPH_LTC_TABLE_BINDING\n'
        self.assertNotIn(binding, plain)
        self.assertEqual(1, requested.count(binding))
        self.assertLess(requested.index(binding), requested.index('#include "_ludus_ray/ltc_table.slang"'))
        # Every staged helper has one installed owner; the table layout enters only through ltc_table.slang.
        self.assertEqual(set(ray.POLYGONAL_LIGHT_HELPERS) - set(ray.POLYGONAL_LIGHT_INCLUDES), {'ltc_table_layout.h'})
        self.assertFalse(set(ray.POLYGONAL_LIGHT_HELPERS) & set(ray.HELPERS))

    def test_ray_helpers_capture_their_whole_include_closure(self):
        # Graph builds stage the include closure of ray.HELPERS into _ludus_ray/ (ray.stage_helpers), but only
        # from files CMake stages beside the helper. A quoted include missing from that list
        # (material_scattering.slang and material.h once) fails every ray graph cook.
        import re
        repository = Path(__file__).resolve().parents[2]
        cmake = (repository / 'cmake/LudusRenderGraph.cmake').read_text(encoding='utf-8')
        staged = set(re.search(r'set\(helper_files (.*?)\)', cmake, re.S).group(1).split())
        recipes = json.loads((repository / 'modules/graphics/renderer/shaders/recipes.json').read_text())
        staged |= {recipe['source'] for recipe in recipes.values() if isinstance(recipe, dict) and 'source' in recipe}
        # Source staging alone cannot qualify the relocated SDK: a newly required helper
        # such as photon_layout.h must also enter the installed flat shader directory.
        import shlex
        installed = set()
        install_sources = [repository / 'CMakeLists.txt', *repository.glob('cmake/**/*.cmake'),
                           *repository.glob('modules/**/CMakeLists.txt')]
        for source in install_sources:
            for declaration in re.finditer(
                    r'install\(FILES\s+([^)]*?)\s+DESTINATION\s+"?'
                    r'\$\{CMAKE_INSTALL_LIBDIR\}/cmake/Ludus/shaders"?',
                    source.read_text(encoding='utf-8'), re.S):
                installed.update(Path(name).name for name in shlex.split(declaration[1]))
        self.assertFalse(staged - installed,
                         f'Render-graph helpers missing from the installed SDK: {sorted(staged - installed)}')
        owners = {}
        for pattern in ('modules/**/shaders/*', 'modules/**/include/**/*.h', 'modules/**/include/**/*.inc'):
            for path in repository.glob(pattern):
                owners.setdefault(path.name, []).append(path)
        pending = [name for name in ray.HELPERS if name.endswith(('.slang', '.h', '.inc'))]
        visited = set()
        while pending:
            name = pending.pop()
            if name in visited:
                continue
            visited.add(name)
            self.assertIn(name, owners, f'{name} has no source owner')
            self.assertEqual(len(owners[name]), 1, f'{name} has several source owners')
            text = owners[name][0].read_text(encoding='utf-8')
            for include in re.findall(r'^\s*#\s*include\s+"([^"]+)"', text, re.M):
                included = Path(include).name
                self.assertIn(included, staged, f'{name} includes {included}, which CMake does not stage beside the helper')
                pending.append(included)

    def test_the_polygonal_light_requirement_is_a_boolean(self):
        root = self.create()
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        technique['scene_interface']['polygonal_light_sampling'] = 1
        with self.assertRaises(ToolingError) as caught:
            build.validate_manifest(manifest)
        self.assertIn('polygonal_light_sampling', caught.exception.message)
        # An unknown requirement is rejected rather than ignored, as older SDKs reject this one.
        del technique['scene_interface']['polygonal_light_sampling']
        technique['scene_interface']['polygonal_lights'] = True
        with self.assertRaises(ToolingError):
            build.validate_manifest(manifest)

    def test_browser_only_profiles_name_metal_or_vulkan_compute(self):
        with self.assertRaises(ToolingError) as caught:
            self.create(('wgsl',), name='Browser')
        self.assertEqual(caught.exception.code, 'RenderGraphCapability')
        self.assertIn('Metal or Vulkan compute', caught.exception.message)
        self.assertNotIn('native ray tracing', caught.exception.message)
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/ris_projected_solid_angle'
        shutil.copytree(source, installed / 'templates/ris_projected_solid_angle')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('ris-projected-solid-angle', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('ComputeClampedOptimalMisWeights', files['main_shaders/projected_solid_angle_light.luslh'])
        for profile in ('metal', 'spirv'):
            arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Ris', '--template',
                                                   'ris-projected-solid-angle', '--output', 'offscreen',
                                                   '--renderer-static', '--profiles', profile])
            self.assertEqual(arguments.template, 'ris-projected-solid-angle')


class SalesinJaroszLinesTemplateTests(unittest.TestCase):
    """Salesin and Jarosz's MIS of BSDF samples and line samples in two directions, beside each strategy set."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='PointLine'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='salesin-jarosz-lines')

    def test_four_triangle_loop_passes_share_the_hit_buffer_and_accumulate_separately(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                root = self.create((profile,), name=profile)
                plan = graph.compile_graph(root)
                rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                                 ['primary', 'shade', 'shadeLines', 'shadePoints'])
                # Every pass uses the software triangle loop, so no native ray profile is needed.
                for operation in rays:
                    self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
                    self.assertEqual(ray.program_tuple(operation['pipeline'])[-1], ray.TRIANGLE_LOOP_TAG)
                self.assertFalse(ray.requires_native_queries(plan))
                buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
                self.assertEqual([resource['bytes_per_pixel'] for resource in buffers], [32])
                for target in ('lineSampling', 'pointSampling'):
                    self.assertEqual(plan['resources'][f'SalesinJaroszLines/transport/{target}']['type'],
                                     'ColorTexture')
                self.assertNotIn('accumulation', rays[0])
                for operation in rays[1:]:
                    self.assertEqual(4096, operation['accumulation']['samples'])
                    self.assertEqual(1, operation['tone_mapping']['exposure'])
                exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes']
                           if operation['kind'] == 'Export']
                # The combined image is the first export, which the editor viewport shows by default.
                self.assertEqual(exports, ['output', 'lineSamplingOutput', 'pointSamplingOutput'])

    def test_manifest_declares_the_budgets_settings_and_random_layout(self):
        import re
        root = self.create()
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        # The maximum over the passes (design D8b): shade needs one BSDF ray, two visibility queries
        # (one per line strategy) and six line queries.
        self.assertEqual(technique['scene_interface'],
                         {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 2, 'line_queries': 6})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('Primary', 'TracePrimaryHit'), ('ShadeMultipleImportance', 'ShadeMultipleImportance'),
                          ('ShadeLineSampling', 'ShadeLineSampling'), ('ShadePointSampling', 'ShadePointSampling')])
        values = {setting['id']: setting for setting in manifest['settings']}
        self.assertEqual(sorted(values), ['POINT_LINE_MIS_HEURISTIC', 'POINT_LINE_MIS_POWER_EXPONENT'])
        # Balance is the default, as in Salesin and Jarosz; only balance and power are offered.
        self.assertEqual(values['POINT_LINE_MIS_HEURISTIC']['value'], 0)
        self.assertEqual((values['POINT_LINE_MIS_HEURISTIC']['minimum'], values['POINT_LINE_MIS_HEURISTIC']['maximum']), (0, 1))
        self.assertEqual(values['POINT_LINE_MIS_POWER_EXPONENT']['value'], 2)
        shaders = root.with_name('main_shaders')
        header = shaders.joinpath('hit_record.luslh').read_text()
        constant = lambda name: int(re.search(rf'static const uint32 {name} = (\d+);', header).group(1))
        self.assertIn('PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;', header)
        self.assertEqual(constant('SHADE_RANDOM_DIMENSION_COUNT'), 13)
        # Dimensions 2-6 line U, 7-11 line V, 12-14 BSDF; the area point reuses line U's 2-5.
        for line in ('SHADE_LINE_U_DIMENSION_FIRST = SHADE_RANDOM_DIMENSION_FIRST;',
                     'SHADE_LINE_U_POSITION_DIMENSION = SHADE_LINE_U_DIMENSION_FIRST + 4;',
                     'SHADE_LINE_V_DIMENSION_FIRST = SHADE_LINE_U_POSITION_DIMENSION + 1;',
                     'SHADE_LINE_V_POSITION_DIMENSION = SHADE_LINE_V_DIMENSION_FIRST + 4;',
                     'SHADE_BSDF_DIMENSION_FIRST = SHADE_LINE_V_POSITION_DIMENSION + 1;',
                     'SHADE_POINT_DIMENSION_FIRST = SHADE_LINE_U_DIMENSION_FIRST;'):
            self.assertIn(line, header)
        for kernel in ('primary', 'shade', 'line_sampling', 'multiple_importance'):
            suffix = '.luslh' if kernel in ('line_sampling', 'multiple_importance') else '.lusl'
            source = shaders.joinpath(f'{kernel}{suffix}').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)
            self.assertNotIn('SelectLight(scene, queries', source)

    def test_shade_passes_combine_three_strategies_with_attribution(self):
        root = self.create()
        shaders = root.with_name('main_shaders')
        shade = shaders.joinpath('shade.lusl').read_text()
        strategy = shaders.joinpath('line_sampling.luslh').read_text()
        weights = shaders.joinpath('multiple_importance.luslh').read_text()
        for call in ('SampleStandardBsdf', 'TraceClosest', 'TestVisibility', 'EvaluateIncidentLightPdfSolidAngle',
                     'EvaluateIncidentEnvironmentPdfSolidAngle', 'EvaluateLineDensity', 'ComputeMisWeight'):
            self.assertIn(call, shade)
        for call in ('SampleIncidentLight', 'FindVisibleLineIntervals', 'HasMaskedOccluders', 'LineDirection::U',
                     'LineDirection::V', 'EvaluateLineDensity'):
            self.assertIn(call, strategy)
        # MIS weights all three strategies in shade; shadeLines drops BSDF sampling.
        self.assertEqual([(call['direction'], call['isBsdfWeighted'])
                          for call in read_call_arguments(shade, 'SampleLineStrategy')],
                         [('LineDirection::U', 'true'), ('LineDirection::V', 'true'),
                          ('LineDirection::U', 'false'), ('LineDirection::V', 'false')])
        self.assertEqual([call['isLineWeighted'] for call in read_call_arguments(shade, 'SampleBsdfStrategy')],
                         ['true', 'false'])
        self.assertIn('float32 ComputeMisWeight(in float32 sampledDensity, in float32 otherDensity0, in float32 otherDensity1)', weights)
        # The heuristics are FoundationMath's, not a package copy.
        self.assertIn('ComputeMultipleImportanceWeight', weights)
        self.assertNotIn('enum MisHeuristic', weights)
        # The setting's values are the engine enumerators'.
        engine_weights = (Path(__file__).resolve().parents[2] /
                          'modules/foundation/math/shaders/multiple_importance.slang').read_text()
        for heuristic in ('Balance = 0', 'Power = 1'):
            self.assertIn(heuristic, engine_weights)
        self.assertNotIn('MIS_CUTOFF_THRESHOLD', weights)
        for name in ('Veach', 'Guibas', 'SIGGRAPH 1995', '10.1145/218380.218498', 'Salesin', 'Jarosz',
                     '10.1111/cgf.13779'):
            self.assertIn(name, weights)
        for name in ('Billen', 'Dutre', '10/f84z2h', 'Salesin', 'Jarosz', '10.1111/cgf.13779'):
            self.assertIn(name, strategy)

    def test_heuristic_outside_balance_and_power_is_rejected(self):
        root = self.create()
        original = json.loads(root.with_name('main.lushader.json').read_text())
        index = next(index for index, setting in enumerate(original['settings']) if setting['id'] == 'POINT_LINE_MIS_HEURISTIC')
        for value in (-1, 2, 3, 0.5, True, None):
            with self.subTest(value=value):
                manifest = copy.deepcopy(original)
                manifest['settings'][index]['value'] = value
                with self.assertRaises(ToolingError):
                    build.validate_manifest(manifest)
        for value in (0, 1):
            manifest = copy.deepcopy(original)
            manifest['settings'][index]['value'] = value
            build.validate_manifest(manifest)

    def test_browser_only_profiles_name_metal_or_vulkan_compute(self):
        with self.assertRaises(ToolingError) as caught:
            self.create(('wgsl',), name='Browser')
        self.assertEqual(caught.exception.code, 'RenderGraphCapability')
        self.assertIn('Metal or Vulkan compute', caught.exception.message)
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/salesin_jarosz_lines'
        shutil.copytree(source, installed / 'templates/salesin_jarosz_lines')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('salesin-jarosz-lines', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('EvaluateLineDensity', files['main_shaders/line_sampling.luslh'])
        self.assertIn('ComputeMisWeight', files['main_shaders/multiple_importance.luslh'])
        self.assertEqual(render_graph_templates.TEMPLATES['salesin-jarosz-lines'][2], 'compute-ray-tracing')
        for profile in ('metal', 'spirv'):
            arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/PointLine', '--template',
                                                   'salesin-jarosz-lines', '--output', 'offscreen',
                                                   '--renderer-static', '--profiles', profile])
            self.assertEqual(arguments.template, 'salesin-jarosz-lines')

    def test_cli_creates_the_template_for_metal_and_vulkan(self):
        from ludus_tools.cli import main
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                destination = Path(self.directory.name) / f'cli-{profile}'
                with patch('sys.stdout'):
                    status = main(['render-graph', 'new', str(destination), '--template', 'salesin-jarosz-lines',
                                   '--output', 'offscreen', '--renderer-static', '--profiles', profile])
                self.assertEqual(status, 0)
                self.assertTrue((destination / 'main_shaders/multiple_importance.luslh').is_file())
                plan = graph.compile_graph(destination / 'main.lurender.json')
                self.assertEqual(len([operation for operation in plan['passes']
                                      if operation['kind'] == 'RayTracing']), 4)


class PolygonalLightSamplingTemplateTests(unittest.TestCase):
    """Peters' BRDF importance sampling for polygonal lights: clamped optimal MIS beside its comparison estimators."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Polygonal'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='polygonal-light-sampling')

    def test_four_compute_bvh_shade_passes_share_the_hit_buffer_and_accumulate_separately(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                root = self.create((profile,), name=profile)
                plan = graph.compile_graph(root)
                rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                # The first pass records the primary hits and shades clamped optimal MIS.
                self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                                 ['shade', 'shadeBalanceHeuristic', 'shadeProjectedSolidAngle', 'shadeLtc'])
                for operation in rays:
                    self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
                    self.assertEqual(ray.program_tuple(operation['pipeline'])[-1], ray.COMPUTE_BVH_TAG)
                    self.assertEqual(4096, operation['accumulation']['samples'])
                    self.assertEqual(1, operation['tone_mapping']['exposure'])
                self.assertFalse(ray.requires_native_queries(plan))
                buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
                self.assertEqual([resource['bytes_per_pixel'] for resource in buffers], [32])
                for target in ('balanceHeuristic', 'projectedSolidAngle', 'ltc'):
                    self.assertEqual(plan['resources'][f'PolygonalLightSampling/transport/{target}']['type'],
                                     'ColorTexture')
                exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes']
                           if operation['kind'] == 'Export']
                # Clamped optimal MIS is the first export, which the editor viewport shows by default.
                self.assertEqual(exports, ['output', 'balanceHeuristicOutput', 'projectedSolidAngleOutput',
                                           'ltcOutput'])

    def test_manifest_declares_budgets_the_visibility_setting_and_the_polygonal_light_helpers(self):
        root = self.create()
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        # One camera ray; two shadow rays for each of up to eight emissive triangles interactively, and up to 128
        # in a frame capture's capture profile.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 16,
                                                        'capture_visibility_queries': 256,
                                                        'polygonal_light_sampling': True})
        self.assertEqual(technique['scene_interface']['capture_visibility_queries'],
                         ray.SCENE_QUERY_LIMITS['MAX_CAPTURE_VISIBILITY_QUERIES'])
        self.assertEqual(technique['scene_interface']['visibility_queries'],
                         ray.SCENE_QUERY_LIMITS['MAX_VISIBILITY_QUERIES'])
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('ShadeClampedOptimalMis', 'ShadeClampedOptimalMis'),
                          ('ShadeBalanceHeuristic', 'ShadeBalanceHeuristic'),
                          ('ShadeProjectedSolidAngle', 'ShadeProjectedSolidAngle'), ('ShadeLtc', 'ShadeLtc')])
        values = {setting['id']: (setting['type'], setting['value'], setting['minimum'], setting['maximum'])
                  for setting in manifest['settings']}
        self.assertEqual(values, {'PROJECTED_SOLID_ANGLE_MIS_VISIBILITY': ('Float32', 0.5, 0, 1)})

    def test_shaders_use_the_shared_primitives_and_credit_the_paper_by_section(self):
        root = self.create()
        shaders = root.with_name('main_shaders')
        shade = shaders.joinpath('shade.lusl').read_text()
        light = shaders.joinpath('polygonal_light.luslh').read_text()
        for call in ('GetLightCount', 'GetLightInfo', 'SampleIncidentLight', 'GetEmitterTriangle', 'GetMaterial',
                     'GetSurfaceHit', 'EvaluateEmission', 'TestVisibility', 'TraceAndStorePrimaryHit',
                     'LoadPrimaryHitSurface'):
            self.assertIn(call, shade)
        for call in ('LookupSpecularLtc', 'ComputeSpecularLtcAlbedo', 'TryMakeLinearlyTransformedCosine',
                     'TryPrepareProjectedSolidAnglePolygon', 'TryPrepareLinearlyTransformedCosinePolygon',
                     'TrySampleProjectedSolidAnglePolygon', 'TrySampleLinearlyTransformedCosinePolygon',
                     'EvaluateProjectedSolidAnglePolygonDensity', 'EvaluateLinearlyTransformedCosinePolygonDensity',
                     'EvaluateStandardBsdf'):
            self.assertIn(call, light)
        # The helpers come from the wrapper, never from copies inside the package.
        self.assertEqual(sorted(path.name for path in shaders.iterdir()),
                         ['color.lusl', 'depth.lusl', 'geometry.lusl', 'hit_record.luslh', 'polygonal_light.luslh',
                          'shade.lusl'])
        for citation in ('Peters', '10.1145/3450626.3459672', '4.1', '4.2', '4.3', 'Departures'):
            self.assertIn(citation, light)
        # One pass per estimator, in output order.
        for estimator in ('CLAMPED_OPTIMAL_MIS_ESTIMATOR', 'BALANCE_HEURISTIC_ESTIMATOR',
                          'PROJECTED_SOLID_ANGLE_ESTIMATOR', 'LTC_ESTIMATOR'):
            self.assertIn(estimator, [call['estimator'] for call in read_call_arguments(shade, 'ShadeEstimator')])

    def test_random_dimensions_follow_the_documented_table(self):
        import re
        root = self.create()
        shaders = root.with_name('main_shaders')
        header = shaders.joinpath('hit_record.luslh').read_text()
        definitions = read_dimension_definitions(header)

        def evaluate(name):
            expression = definitions[name]
            for other in sorted(definitions, key=len, reverse=True):
                if other in expression:
                    expression = expression.replace(other, str(evaluate(other)))
            return eval(expression, {'__builtins__': {}})

        self.assertEqual([evaluate(name) for name in ('PRIMARY_RANDOM_DIMENSION_FIRST', 'PRIMARY_RANDOM_DIMENSION_COUNT',
                                                      'POLYGONAL_LIGHT_DIMENSION_FIRST',
                                                      'POLYGONAL_LIGHT_DIMENSIONS_PER_LIGHT',
                                                      'PROJECTED_SOLID_ANGLE_SAMPLE_DIMENSION_OFFSET',
                                                      'LTC_SAMPLE_DIMENSION_OFFSET', 'MAX_LIGHT_SAMPLE_SLOTS')],
                         [0, 2, 2, 4, 0, 2, 128])
        # Both MIS passes trace two shadow rays per triangle: the random layout covers the capture budget, and the
        # shader checks the count against whichever budget was linked.
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertEqual(evaluate('SHADOW_QUERIES_PER_MIS_LIGHT') * evaluate('MAX_LIGHT_SAMPLE_SLOTS'),
                         technique['scene_interface']['capture_visibility_queries'])
        shade = shaders.joinpath('shade.lusl').read_text()
        self.assertIn('triangleCount + otherCount > MAX_LIGHT_SAMPLE_SLOTS', shade)
        self.assertIn('triangleCount * SHADOW_QUERIES_PER_MIS_LIGHT + otherCount > queries.MaximumVisibilityQueries',
                      shade)
        # Every pass reads explicit addresses, never the automatic stream.
        for kernel in ('shade', 'hit_record', 'polygonal_light'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)

    def test_browser_only_profiles_name_metal_or_vulkan_compute(self):
        with self.assertRaises(ToolingError) as caught:
            self.create(('wgsl',), name='Browser')
        self.assertEqual(caught.exception.code, 'RenderGraphCapability')
        self.assertIn('Metal or Vulkan compute', caught.exception.message)
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/polygonal_light_sampling'
        shutil.copytree(source, installed / 'templates/polygonal_light_sampling')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('polygonal-light-sampling', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('ComputePolygonalLightWeight', files['main_shaders/polygonal_light.luslh'])
        self.assertEqual(render_graph_templates.TEMPLATES['polygonal-light-sampling'][2], 'compute-ray-tracing')
        for profile in ('metal', 'spirv'):
            arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Polygonal', '--template',
                                                   'polygonal-light-sampling', '--output', 'offscreen',
                                                   '--renderer-static', '--profiles', profile])
            self.assertEqual(arguments.template, 'polygonal-light-sampling')


class RoughPairSliceTemplateTests(unittest.TestCase):
    def test_cached_and_fresh_configurations_use_the_same_fixture_with_explicit_ordering(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = graph.new_workspace(Path(temporary) / 'RoughPair', output='offscreen', renderer_static=True,
                                       profiles=('metal', 'wgsl'), template='rough-pair-slice')
            for configuration, expected in [('Default', ['generate', 'reuse']), ('FreshSlice', ['fresh'])]:
                with self.subTest(configuration=configuration):
                    plan = graph.compile_graph(root, configuration=configuration)
                    passes = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                    self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in passes], expected)
                    self.assertFalse(ray.requires_native_queries(plan))
                    self.assertEqual(passes[-1]['accumulation']['samples'], 4096)
                    buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
                    self.assertEqual([resource['bytes_per_pixel'] for resource in buffers],
                                     [32] if configuration == 'Default' else [])
            self.assertTrue((root.parent / 'main_shaders/rough_pair_transport.luslh').is_file())
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            build.validate_manifest(manifest)


class SliceSamplingLuminaireTemplateTests(unittest.TestCase):
    """Steinberg's slice sampling of a directional luminaire beside slice sampling alone and uniform panel area."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def create(self, profiles=('metal', 'wgsl'), name='Luminaire'):
        return graph.new_workspace(Path(self.directory.name) / name, output='offscreen', renderer_static=True,
                                   profiles=profiles, template='slice-sampling-luminaire')

    def test_three_compute_bvh_shade_passes_share_the_hit_buffer_and_accumulate_separately(self):
        for profile in ('metal', 'spirv'):
            with self.subTest(profile=profile):
                root = self.create((profile,), name=profile)
                plan = graph.compile_graph(root)
                rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
                # The first pass records the primary hits and shades the defensive mixture.
                self.assertEqual([operation['id'].rsplit('/', 1)[-1] for operation in rays],
                                 ['shade', 'shadeSliceSampling', 'shadeUniformArea'])
                for operation in rays:
                    self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
                    self.assertEqual(ray.program_tuple(operation['pipeline'])[-1], ray.COMPUTE_BVH_TAG)
                    self.assertEqual(4096, operation['accumulation']['samples'])
                    self.assertEqual(1, operation['tone_mapping']['exposure'])
                self.assertFalse(ray.requires_native_queries(plan))
                buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
                self.assertEqual([resource['bytes_per_pixel'] for resource in buffers], [32])
                for target in ('sliceSampling', 'uniformArea'):
                    self.assertEqual(plan['resources'][f'SliceSamplingLuminaire/transport/{target}']['type'],
                                     'ColorTexture')
                exports = [operation['id'].rsplit('/', 1)[-1] for operation in plan['passes']
                           if operation['kind'] == 'Export']
                # The defensive mixture is the first export, which the editor viewport shows by default.
                self.assertEqual(exports, ['output', 'sliceSamplingOutput', 'uniformAreaOutput'])

    def test_manifest_declares_one_shadow_ray_and_only_the_mixture_setting(self):
        root = self.create()
        manifest = json.loads(root.with_name('main.lushader.json').read_text())
        build.validate_manifest(manifest)
        technique = next(technique for technique in manifest['techniques'] if technique['id'] == ray.TECHNIQUE)
        self.assertFalse(any(stage in technique for stage in ray.STAGES))
        # One camera ray and one shadow ray per pass; no polygonal-light helpers.
        self.assertEqual(technique['scene_interface'], {'version': 1, 'surface_queries': 1 + SPECULAR_CHAIN_EVENTS, 'visibility_queries': 1})
        compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
        self.assertEqual([(program['id'], program['function']) for program in compute],
                         [('ShadeDefensiveSliceSampling', 'ShadeDefensiveSliceSampling'),
                          ('ShadeSliceSampling', 'ShadeSliceSampling'), ('ShadeUniformArea', 'ShadeUniformArea')])
        values = {setting['id']: (setting['type'], setting['value'], setting['minimum'], setting['maximum'])
                  for setting in manifest['settings']}
        # The luminaire's placement and beam profile are World data read from the scene, not settings.
        self.assertEqual(values, {'SLICE_DEFENSIVE_FRACTION': ('Float32', 0.1, 0, 1)})

    def test_shaders_use_the_shared_primitives_and_credit_the_paper_by_section(self):
        root = self.create()
        shaders = root.with_name('main_shaders')
        shade = shaders.joinpath('shade.lusl').read_text()
        sampling = shaders.joinpath('slice_sampling.luslh').read_text()
        luminaire = shaders.joinpath('luminaire.luslh').read_text()
        # TryLoadPrimaryShadingPoint (primary_hit_record.luslh) evaluates the recorded surface's material and emission.
        for call in ('EvaluateStandardBsdf', 'TestVisibility', 'TraceAndStorePrimaryHit', 'TryLoadPrimaryShadingPoint',
                     'GetLuminaireCount', 'GetLuminaireInfo'):
            self.assertIn(call, shade)
        self.assertNotIn('struct ShadingPoint', shade)
        for constant in ('LUMINAIRE_CENTER_WORLD', 'LUMINAIRE_NORMAL_WORLD', 'LUMINAIRE_RADIANCE_SCALE'):
            self.assertNotIn(constant, luminaire + sampling + shade)
        # The slice transport's quantile is FoundationMath's, staged with the wrapper, not a package copy.
        self.assertIn('ComputeStandardNormalQuantile', sampling)
        self.assertNotIn('float ComputeStandardNormalQuantile', sampling)
        self.assertEqual(sorted(path.name for path in shaders.iterdir()),
                         ['color.lusl', 'depth.lusl', 'geometry.lusl', 'hit_record.luslh', 'luminaire.luslh',
                          'shade.lusl', 'slice_sampling.luslh'])
        for citation in ('Steinberg', 'Eq. (9)', 'Eq. 13', 'Eq. (15)', 'Eq. (20)', 'section 6.2', 'Departures'):
            self.assertIn(citation, sampling)
        for citation in ('Steinberg', '6.2', '6.4'):
            self.assertIn(citation, luminaire)
        # One pass per estimator, in output order.
        for estimator in ('DefensiveSlice', 'Slice', 'UniformArea'):
            self.assertIn(f'SliceSamplingEstimator::{estimator}',
                          [call['estimator'] for call in read_call_arguments(shade, 'ShadeEstimator')])

    def test_random_dimensions_follow_the_documented_table(self):
        import re
        root = self.create()
        shaders = root.with_name('main_shaders')
        header = shaders.joinpath('hit_record.luslh').read_text()
        definitions = read_dimension_definitions(header)

        def evaluate(name):
            expression = definitions[name]
            for other in sorted(definitions, key=len, reverse=True):
                if other in expression:
                    expression = expression.replace(other, str(evaluate(other)))
            return eval(expression, {'__builtins__': {}})

        self.assertEqual([evaluate(name) for name in ('PRIMARY_RANDOM_DIMENSION_FIRST', 'PRIMARY_RANDOM_DIMENSION_COUNT',
                                                      'MIXTURE_COMPONENT_DIMENSION', 'SLICE_SEED_DIMENSION_FIRST',
                                                      'SLICE_BRANCH_DIMENSION', 'PANEL_AREA_DIMENSION_FIRST',
                                                      'LUMINAIRE_SELECTION_DIMENSION')],
                         [0, 2, 2, 3, 5, 6, 8])
        # Every pass reads explicit addresses, never the automatic stream.
        for kernel in ('shade', 'hit_record', 'slice_sampling', 'luminaire'):
            source = (shaders / f'{kernel}.luslh' if (shaders / f'{kernel}.luslh').is_file() else shaders / f'{kernel}.lusl').read_text()
            self.assertNotIn('SampleUniformFloat01(queries', source)
            self.assertNotIn('SampleUniformUInt(', source)

    def test_browser_only_profiles_name_metal_or_vulkan_compute(self):
        with self.assertRaises(ToolingError) as caught:
            self.create(('wgsl',), name='Browser')
        self.assertEqual(caught.exception.code, 'RenderGraphCapability')
        self.assertIn('Metal or Vulkan compute', caught.exception.message)
        self.assertFalse((Path(self.directory.name) / 'Browser').exists())

    def test_relocated_sdk_and_cli_expose_the_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        installed = Path(self.directory.name) / 'sdk/lib/cmake/Ludus/render_graph'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/slice_sampling_luminaire'
        shutil.copytree(source, installed / 'templates/slice_sampling_luminaire')
        with patch.object(render_graph_templates, '__file__', str(module)):
            files = render_graph_templates.template_files('slice-sampling-luminaire', ('spirv',), graph)
        build.validate_manifest(json.loads(files['main.lushader.json']))
        self.assertIn('TrySolveSeedEquation', files['main_shaders/slice_sampling.luslh'])
        self.assertEqual(render_graph_templates.TEMPLATES['slice-sampling-luminaire'][2], 'compute-ray-tracing')
        for profile in ('metal', 'spirv'):
            arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Luminaire', '--template',
                                                   'slice-sampling-luminaire', '--output', 'offscreen',
                                                   '--renderer-static', '--profiles', profile])
            self.assertEqual(arguments.template, 'slice-sampling-luminaire')


class SimpleComputeRayTracingTemplateTests(unittest.TestCase):
    def test_single_compute_pass_has_no_hit_buffer_or_accumulation(self):
        with tempfile.TemporaryDirectory() as directory:
            for profile in ('metal', 'spirv'):
                root = graph.new_workspace(Path(directory) / profile, output='offscreen', renderer_static=True,
                                           profiles=(profile, 'wgsl'), template='simple-compute-ray-tracing')
                plan = graph.compile_graph(root)
                self.assertEqual([operation['kind'] for operation in plan['passes']],
                                 ['RayTracing', 'ToneMap', 'Export'])
                operation = plan['passes'][0]
                self.assertEqual(operation['pipeline']['kind'], 'ComputePipeline')
                self.assertNotIn('accumulation', operation)
                self.assertEqual(operation['tone_mapping']['exposure'], 1)
                self.assertFalse(any(resource['type'] == 'Buffer' for resource in plan['resources'].values()))
                manifest = json.loads(root.with_name('main.lushader.json').read_text())
                build.validate_manifest(manifest)
                compute = [program for program in manifest['programs'] if program['stage'] == 'compute']
                self.assertEqual([program['function'] for program in compute], ['TracePixel'])
                source = root.with_name('main_shaders').joinpath('trace.lusl').read_text()
                self.assertIn('triangleIndex < triangleCount', source)
                for native_query in ('TraceClosest(', 'TestVisibility(', 'TraceAndShade('):
                    self.assertNotIn(native_query, source)
                build.Snapshot(root.parent).shader_closure('main_shaders/trace.lusl')

    def test_relocated_sdk_and_cli_expose_the_same_template(self):
        from ludus_tools import render_graph_templates
        from ludus_tools.cli import build_parser
        with tempfile.TemporaryDirectory() as directory:
            installed = Path(directory) / 'sdk/lib/cmake/Ludus/render_graph'
            module = installed / 'ludus_tools/render_graph_templates.py'
            module.parent.mkdir(parents=True)
            source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/simple_compute_ray_tracing'
            shutil.copytree(source, installed / 'templates/simple_compute_ray_tracing')
            with patch.object(render_graph_templates, '__file__', str(module)):
                files = render_graph_templates.template_files('simple-compute-ray-tracing', ('spirv',), graph)
            self.assertIn('main_shaders/trace.lusl', files)
            with self.assertRaises(ToolingError):
                graph.new_workspace(Path(directory) / 'Browser', output='offscreen', renderer_static=True,
                                    profiles=('wgsl',), template='simple-compute-ray-tracing')
            self.assertFalse((Path(directory) / 'Browser').exists())
        arguments = build_parser().parse_args(['render-graph', 'new', 'graphs/Simple', '--template',
                                               'simple-compute-ray-tracing', '--output', 'offscreen',
                                               '--renderer-static', '--profiles', 'metal'])
        self.assertEqual(arguments.template, 'simple-compute-ray-tracing')


class RasterTemplateTests(unittest.TestCase):
    def test_editor_raster_copies_engine_default_and_resizes_both_attachments(self):
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/default'
        for profiles in (('metal', 'wgsl'), ('spirv', 'wgsl'), ('wgsl',)):
            with self.subTest(profiles=profiles), tempfile.TemporaryDirectory() as directory:
                root = graph.new_workspace(Path(directory) / 'Raster', output='offscreen',
                                           renderer_static=True, profiles=profiles)
                expected = {path.relative_to(source).as_posix(): path.read_text()
                            for path in source.rglob('*') if path.is_file()}
                manifest = json.loads(expected.pop('main.lushader.json.in').replace(
                    '@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', json.dumps(list(profiles))))
                actual = {path.relative_to(root.parent).as_posix(): path.read_text()
                          for path in root.parent.rglob('*') if path.is_file()}
                self.assertEqual(json.loads(actual.pop('main.lushader.json')), manifest)
                self.assertEqual(actual, expected)
                build.validate_manifest(manifest)
                plan = graph.compile_graph(root)
                self.assertEqual(plan['techniques'], ['DefaultStaticOpaque.ColorAndDepth'])
                # The ToneMap and Antialias are fused into the raster pass's deferred lighting resolve.
                self.assertEqual([operation['kind'] for operation in plan['passes']], ['Raster', 'ToneMap', 'Antialias', 'Export'])
                self.assertEqual(plan['passes'][0]['tone_mapping']['curve'], 'PbrNeutral')
                self.assertEqual(plan['passes'][0]['antialiasing']['mode'], 'Fast')
                for identity in ('color', 'depth'):
                    self.assertEqual(plan['resources']['Main/' + identity]['view_scale'], [1, 1])

                asset = json.loads(root.read_text())
                configuration = asset['configurations'][0]
                output_size = next(node for node in configuration['nodes'] if node['kind'] == 'OutputSize')
                output_size['extent'] = [1921, 1081]
                render_size = next(node for node in configuration['nodes'] if node['kind'] == 'RenderSize')
                render_size['scale'] = [1, 2]
                root.write_bytes(graph.canonical_asset(asset))
                resized = graph.compile_graph(root)
                for identity in ('color', 'depth'):
                    self.assertEqual(resized['resources']['Main/' + identity]['extent'], [961, 541])

    def test_default_clustered_profile_has_an_explicit_optional_prepass(self):
        with tempfile.TemporaryDirectory() as directory:
            root = graph.new_workspace(Path(directory) / 'Raster', output='offscreen',
                                       renderer_static=True, profiles=('wgsl',))
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            build.validate_manifest(manifest)
            technique = next(item for item in manifest['techniques']
                             if item['id'] == 'DefaultStaticOpaque.ColorAndDepth')
            self.assertEqual(technique['scene_interface'], {'version': 1, 'profile': 'ClusteredDeferred'})
            self.assertEqual(technique['recipes'][0]['depth_compare'], 'LessEqual')
            self.assertEqual(json.loads(root.read_text())['default'], 'Default')
            ordinary = graph.compile_graph(root)
            prepass = graph.compile_graph(root, configuration='ZPrepass')
            self.assertEqual([item['configuration'] for item in ordinary['passes'] if item['kind'] == 'Raster'],
                             ['ColorAndDepth'])
            raster_passes = [item for item in prepass['passes'] if item['kind'] == 'Raster']
            self.assertEqual([item['configuration'] for item in raster_passes], ['DepthOnly', 'ColorAndDepth'])
            self.assertNotIn('color', raster_passes[0]['attachments'])
            written_depth = raster_passes[0]['attachments']['depth']
            loaded_depth = raster_passes[1]['attachments']['depth']
            self.assertEqual(written_depth['resource'], loaded_depth['resource'])
            self.assertEqual(written_depth['store'], 'Store')
            self.assertEqual(loaded_depth['load'], 'Load')
            self.assertEqual(ordinary['resources'], prepass['resources'])
            from ludus_tools import render_graph_execution as execution
            recipes = [{'technique': item['id'], 'state': item['recipes'][0], 'clustered_forward': True,
                        'clustered_deferred': item.get('scene_interface', {}).get('profile') == 'ClusteredDeferred'}
                       for item in manifest['techniques']]
            lowered = execution.lower_plan({'plans': [prepass], 'recipes': recipes}, 'ZPrepass')[2]
            self.assertEqual([item['AllowsRepeatedCoverage'] for item in lowered], [1, 1])
            # Only the color pass carries the default ToneMap; the depth prepass writes no color.
            self.assertEqual([(item['ToneMappingExposure'], item['ToneMappingCurve']) for item in lowered],
                             [(0.0, 'Reinhard'), (1.0, 'PbrNeutral')])


    def test_default_color_passes_connect_baked_lighting_and_disconnect_to_realtime(self):
        from ludus_tools import render_graph_forward as forward
        with tempfile.TemporaryDirectory() as directory:
            root = graph.new_workspace(Path(directory) / 'Raster', output='offscreen',
                                       renderer_static=True, profiles=('wgsl',))
            for configuration in ('Default', 'ZPrepass'):
                plan = graph.compile_graph(root, configuration=configuration)
                modes = {(item['configuration'], item.get('baked_lighting', False))
                         for item in plan['passes'] if item['kind'] == 'Raster'}
                expected = {('ColorAndDepth', True)} | ({('DepthOnly', False)} if configuration == 'ZPrepass' else set())
                self.assertEqual(modes, expected)
            # The deferred probe and surface-chart G-buffers consume the bake in this profile; the forward chart
            # stage is skipped.
            for group in ('DeferredProbeGBuffer', 'DeferredSurfaceChartGBuffer'):
                self.assertIn(group, forward.BAKED_LIGHTING_GROUPS)
                self.assertIn((group, 'fragment'), forward.ROLE_KEYS)
            document = json.loads(root.read_text())
            for configuration in document['configurations']:
                configuration['edges'] = [edge for edge in configuration['edges']
                                          if edge['from'] != 'scene.bakedLighting']
            root.write_bytes(graph.canonical_asset(document))
            realtime = graph.compile_graph(root)
            self.assertFalse(any(item.get('baked_lighting', False) for item in realtime['passes']))

    def test_relocated_sdk_copies_the_default_without_a_source_checkout(self):
        from ludus_tools import render_graph_templates
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/default'
        with tempfile.TemporaryDirectory() as directory:
            installed = Path(directory) / 'sdk/lib/cmake/Ludus/render_graph'
            module = installed / 'ludus_tools/render_graph_templates.py'
            module.parent.mkdir(parents=True)
            shutil.copytree(source, installed / 'templates/default')
            with patch.object(render_graph_templates, '__file__', str(module)):
                root = graph.new_workspace(Path(directory) / 'Raster', output='offscreen',
                                           renderer_static=True, profiles=('spirv', 'wgsl'))
            self.assertEqual(root.read_bytes(), (source / root.name).read_bytes())
            self.assertEqual(json.loads(root.with_name('main.lushader.json').read_text())['profiles'],
                             ['spirv', 'wgsl'])
            self.assertEqual(graph.compile_graph(root)['roots'][0]['kind'], 'Export')

    def test_missing_default_shader_never_publishes_a_partial_package(self):
        from ludus_tools import render_graph_templates
        source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/default'
        with tempfile.TemporaryDirectory() as directory:
            installed = Path(directory) / 'sdk/lib/cmake/Ludus/render_graph'
            module = installed / 'ludus_tools/render_graph_templates.py'
            module.parent.mkdir(parents=True)
            shutil.copytree(source, installed / 'templates/default')
            (installed / 'templates/default/main_shaders/color.lusl').unlink()
            destination = Path(directory) / 'Raster'
            with patch.object(render_graph_templates, '__file__', str(module)):
                with self.assertRaises(ToolingError):
                    graph.new_workspace(destination, output='offscreen', renderer_static=True, profiles=('wgsl',))
            self.assertFalse(destination.exists())
            self.assertFalse(list(destination.parent.glob('.Raster.*.staging')))


class ForwardLitTemplateTests(unittest.TestCase):
    def test_forward_template_is_portable_and_declares_one_scene_material_profile(self):
        with tempfile.TemporaryDirectory() as directory:
            root = graph.new_workspace(Path(directory) / 'Lighting', output='offscreen',
                                       renderer_static=True, profiles=('wgsl',), template='forward-lit')
            plan = graph.compile_graph(root)
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            build.validate_manifest(manifest)
            self.assertEqual(manifest['profiles'], ['wgsl'])
            self.assertEqual(manifest['techniques'][0]['scene_interface'], {'version': 1, 'profile': 'ForwardLit'})
            self.assertEqual(plan['techniques'], ['DefaultStaticOpaque.ColorAndDepth'])
            library = json.loads(root.with_name('rasterize.lurender.json').read_text())
            self.assertEqual(library['configurations'][0]['nodes'][0]['kind'], 'GraphicsPipeline')
            raster = next(operation for operation in plan['passes'] if operation['kind'] == 'Raster')
            self.assertTrue(raster['baked_lighting'])
            document = json.loads(root.read_text())
            configuration = document['configurations'][0]
            configuration['edges'] = [edge for edge in configuration['edges'] if edge['from'] != 'scene.bakedLighting']
            root.write_text(json.dumps(document))
            realtime_plan = graph.compile_graph(root)
            realtime_raster = next(operation for operation in realtime_plan['passes'] if operation['kind'] == 'Raster')
            self.assertNotIn('baked_lighting', realtime_raster)
            configuration['nodes'].append({'id': 'otherScene', 'kind': 'Scene'})
            configuration['edges'].append({'from': 'otherScene.bakedLighting', 'to': 'raster.bakedLighting'})
            root.write_text(json.dumps(document))
            with self.assertRaisesRegex(ToolingError, 'same Scene'):
                graph.compile_graph(root)
            extra_recipe = dict(manifest['techniques'][0]['recipes'][0], id='Extra')
            manifest['techniques'][0]['recipes'].append(extra_recipe)
            with self.assertRaises(ToolingError):
                build.validate_manifest(manifest)
            manifest['techniques'][0]['recipes'].pop()
            manifest['techniques'][0]['scene_interface']['version'] = 2
            with self.assertRaises(ToolingError):
                build.validate_manifest(manifest)


class EditorTemplateCatalogTests(unittest.TestCase):
    """The editor's template catalog offers exactly the templates this tooling can create."""

    def setUp(self):
        catalog = Path(__file__).resolve().parents[2] / 'apps/editor/resources/render_graph_templates.json'
        self.templates = json.loads(catalog.read_text(encoding='utf-8'))['templates']

    def identities(self, kind):
        return [entry['identity'] for entry in self.templates if entry['kind'] == kind]

    def test_graph_entries_match_the_creatable_templates(self):
        from ludus_tools.cli import build_parser
        from ludus_tools.render_graph_templates import TEMPLATES
        graphs = self.identities('graph')
        self.assertEqual(sorted(graphs), sorted(TEMPLATES))
        for identity in graphs:
            arguments = build_parser().parse_args(['render-graph', 'new', 'Main', '--template', identity])
            self.assertEqual(arguments.template, identity)

    def test_shared_graph_settings_have_one_definition(self):
        # Graph settings are package-wide, and Apply Configuration Template rejects a setting whose
        # definition other than its value differs from the package's (MergeTemplateSettings). Any two
        # built-in templates must therefore be importable into one package.
        from ludus_tools import render_graph_templates as templates
        definitions = {}
        for identity in templates.TEMPLATES:
            files = templates.template_files(identity, ('metal',), graph)
            for setting in json.loads(files['main.lushader.json']).get('settings', ()):
                definition = {key: value for key, value in setting.items() if key != 'value'}
                owner, existing = definitions.setdefault(setting['id'], (identity, definition))
                with self.subTest(setting=setting['id'], first=owner, second=identity):
                    self.assertEqual(definition, existing)

    def test_ray_requirements_match_the_tooling_capability_check(self):
        from ludus_tools.render_graph_templates import REQUIREMENT_REPAIRS, TEMPLATES
        for entry in self.templates:
            if entry['kind'] == 'node' or entry['identity'] == 'raster':
                continue
            with self.subTest(kind=entry['kind'], identity=entry['identity']):
                self.assertIn(entry['identity'], TEMPLATES)
                requirement = TEMPLATES[entry['identity']][2]
                ray_requirements = [value for value in entry.get('requirements', ()) if value in REQUIREMENT_REPAIRS]
                self.assertEqual(ray_requirements, [requirement] if requirement else [])




class RaoBlackwellMhTemplateTests(unittest.TestCase):
    def test_six_matched_estimators_have_sized_persistent_storage_and_resolved_capture_routes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = graph.new_workspace(Path(directory) / 'Transport', output='offscreen', renderer_static=True,
                                       profiles=('metal',), template='rao-blackwell-mh')
            plan = graph.compile_graph(root)
            rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
            self.assertEqual(len(rays), 4)
            buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
            self.assertEqual(len(buffers), 4)
            self.assertEqual(sorted(resource['bytes_per_pixel'] for resource in buffers), [96, 96, 112, 112])
            self.assertEqual(len([operation for operation in plan['passes'] if operation['kind'] == 'Accumulate']), 4)
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            interface = next(t['scene_interface'] for t in manifest['techniques'] if 'scene_interface' in t)
            self.assertEqual(interface['surface_queries'], 8)
            self.assertEqual(interface['visibility_queries'], 0)
            kernels = [program for program in manifest['programs'] if program['stage'] == 'compute']
            self.assertTrue(kernels)
            self.assertTrue(all(program['capture_warmup_setting'] == 'MH_BURN_IN' for program in kernels))
            self.assertEqual(len(manifest['settings']), 6)
            restore = graph.compile_graph(root, configuration='JumpRestore')
            self.assertEqual(len([operation for operation in restore['passes'] if operation['kind'] == 'RayTracing']), 3)
            self.assertEqual(len([operation for operation in restore['passes'] if operation['kind'] == 'Accumulate']), 3)
            source = root.parent.joinpath('main_shaders/chain.lusl').read_text()
            self.assertIn('TryAdvanceMetropolisTour(acceptance = acceptance, inoutTour <=> tour)', source)
            self.assertIn('ResolveGraphRadiance(result)', source)
            self.assertIn('identity.w == launch.SampleIndex', source)
            self.assertIn('launch.SampleIndex != 0', source)

    def test_browser_only_creation_preserves_destination(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory) / 'Transport'
            with self.assertRaises(ToolingError):
                graph.new_workspace(destination, output='offscreen', renderer_static=True,
                                    profiles=('wgsl',), template='rao-blackwell-mh')
            self.assertFalse(destination.exists())

    def test_installed_sdk_resolves_the_same_shader_closure(self):
        from ludus_tools import render_graph_templates
        with tempfile.TemporaryDirectory() as directory:
            installed = Path(directory) / 'sdk'
            module = installed / 'ludus_tools/render_graph_templates.py'
            module.parent.mkdir(parents=True)
            source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/rao_blackwell_mh'
            shutil.copytree(source, installed / 'templates/rao_blackwell_mh')
            with patch.object(render_graph_templates, '__file__', str(module)):
                files = render_graph_templates.template_files('rao-blackwell-mh', ('spirv',), graph)
            self.assertIn('main_shaders/chain.lusl', files)
            self.assertIn('main_shaders/path.luslh', files)
            self.assertIn('main.lushader.json', files)


class OneMoreVertexNeeTemplateTests(unittest.TestCase):
    def test_graph_orders_preparation_and_three_raw_estimators(self):
        with tempfile.TemporaryDirectory() as directory:
            root = graph.new_workspace(Path(directory) / 'Indirect', output='offscreen', renderer_static=True,
                                       profiles=('metal',), template='one-more-vertex-nee')
            plan = graph.compile_graph(root)
            rays = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
            self.assertEqual(len(rays), 4)
            self.assertTrue(all(operation['pipeline']['invocation']['traversal'] == 'ComputeBvh' for operation in rays))
            buffers = [resource for resource in plan['resources'].values() if resource['type'] == 'Buffer']
            self.assertEqual(len(buffers), 2)
            self.assertEqual(next(b['extent'][0] for b in buffers if 'bytes_per_pixel' not in b), 64 * 1024 * 1024)
            self.assertEqual(next(b['bytes_per_pixel'] for b in buffers if 'bytes_per_pixel' in b), 64)
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            interface = next(t['scene_interface'] for t in manifest['techniques'] if 'scene_interface' in t)
            self.assertEqual(interface['surface_queries'], 2)
            self.assertEqual(interface['visibility_queries'], 4)
            self.assertEqual([s['id'] for s in manifest['settings']],
                             ['OMV_DEFENSIVE_WEIGHT', 'OMV_FAR_SOLID_ANGLE', 'OMV_OUTPUT_COMPONENT'])
            self.assertEqual(len([p for p in plan['passes'] if p['kind'] == 'Accumulate']), 3)

    def test_requires_compute_and_replays_the_installed_source_closure(self):
        from ludus_tools import render_graph_templates
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory) / 'Indirect'
            with self.assertRaises(ToolingError):
                graph.new_workspace(destination, output='offscreen', renderer_static=True,
                                    profiles=('wgsl',), template='one-more-vertex-nee')
            self.assertFalse(destination.exists())
            installed = Path(directory) / 'sdk'
            module = installed / 'ludus_tools/render_graph_templates.py'
            module.parent.mkdir(parents=True)
            source = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs/one_more_vertex_nee'
            shutil.copytree(source, installed / 'templates/one_more_vertex_nee')
            with patch.object(render_graph_templates, '__file__', str(module)):
                files = render_graph_templates.template_files('one-more-vertex-nee', ('spirv',), graph)
            self.assertIn('main_shaders/prepare.lusl', files)
            self.assertIn('main_shaders/geometry_sampling.luslh', files)
            self.assertIn('main_shaders/statistics.luslh', files)
            self.assertIn('main_shaders/shade.lusl', files)

    def test_sdk_install_inventory_contains_every_creatable_template(self):
        from ludus_tools.render_graph_templates import TEMPLATES
        import re
        source = Path(__file__).resolve().parents[2] / 'CMakeLists.txt'
        declaration = re.search(r'foreach\(template_directory IN ITEMS ([^)]*)\)', source.read_text(), re.S)
        self.assertIsNotNone(declaration)
        self.assertEqual(set(declaration.group(1).split()), {definition[0] for definition in TEMPLATES.values()})

class LightTransformerTemplateTests(unittest.TestCase):
    def test_required_sdk_helpers_reject_missing_files_under_optimization(self):
        import subprocess
        import sys
        root = Path(__file__).resolve().parents[2]
        verifier = root / 'tests/sdk_consumer/verify_render_graph_execution.py'
        with tempfile.TemporaryDirectory() as directory:
            code = ('import runpy; from pathlib import Path; '
                    f"runpy.run_path({str(verifier)!r})['require_shader_helpers'](Path({directory!r}))")
            result = subprocess.run([sys.executable, '-O', '-c', code], text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('photon_layout.h', result.stderr)
            self.assertIn('reinstall the SDK', result.stderr)

    def test_native_template_has_complete_model_setup_and_admits_maximum_packet(self):
        from ludus_tools import light_transformer_encoder as encoder
        from ludus_tools import light_transformer as decoder
        with tempfile.TemporaryDirectory() as directory:
            root = graph.new_workspace(Path(directory) / 'Model', output='offscreen', renderer_static=True,
                                       profiles=('metal', 'spirv'), template='light-transformer')
            plan = graph.compile_graph(root)
            manifest = json.loads(root.with_name('main.lushader.json').read_text())
            build.validate_manifest(manifest)
            self.assertEqual(manifest['profiles'], ['metal', 'spirv'])
            self.assertEqual([p['id'] for p in manifest['programs'] if p.get('light_transformer')], ['DecodeIrradiance'])
            self.assertFalse(any(t.get('scene_interface', {}).get('light_transformer') for t in manifest['techniques']))
            setup = json.loads((root.parent / 'light_transformer/model.json').read_text())
            self.assertIsNone(setup['world_units_per_model_unit'])
            self.assertGreater(setup['maximum_surface_preparation_bytes'], 0)
            buffers = [r for r in plan['resources'].values() if r['type'] == 'Buffer']
            self.assertEqual(len(buffers), 1)
            layout = encoder.ENCODER_LAYOUT
            anchors = layout['MAX_POINTS'] // layout['ANCHOR_DIVISOR']
            decoder_layout = decoder.read_layout(encoder.find_layout('light_transformer_layout.h'))
            # Header, 2 uint4 tree words, 33 float4 position/latent words, padded decoder scalars.
            required = (layout['PACKET_HEADER_WORDS'] + anchors * (2 + layout['ANCHOR_WORDS'])) * 16
            dimension = decoder_layout['DIMENSION']
            attention = decoder_layout['ATTENTION_CHANNELS']
            hidden = decoder_layout['FEED_FORWARD_CHANNELS']
            affine = lambda inputs, outputs: (inputs + 1) * outputs
            block = 4 * dimension + 3 * dimension ** 2 + affine(3, attention) + affine(attention, dimension)
            block += affine(dimension, attention) + affine(attention, dimension) + affine(dimension, dimension)
            block += affine(dimension, hidden) + affine(hidden, dimension)
            weights = affine(9, dimension) + affine(dimension, dimension) + decoder_layout['DEPTH'] * block + affine(dimension, 3)
            required += ((weights + 3) // 4) * 16
            self.assertGreaterEqual(buffers[0]['extent'][0], required)
            manifest['programs'][0]['light_transformer'] = True
            with self.assertRaisesRegex(ToolingError, 'scene compute'):
                build.validate_manifest(manifest)

    def test_browser_only_model_template_is_rejected_without_publishing(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory) / 'Model'
            with self.assertRaises(ToolingError):
                graph.new_workspace(destination, output='offscreen', renderer_static=True,
                                    profiles=('wgsl',), template='light-transformer')
            self.assertFalse(destination.exists())


if __name__ == '__main__':
    unittest.main()
