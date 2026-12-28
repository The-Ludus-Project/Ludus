"""RG1 build contract/invalidation/publication regressions with controlled compiler IO."""
import json
import os
from pathlib import Path
import shutil
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph
from ludus_tools import render_graph_build as build
from ludus_tools import render_graph_stage_cache as stage_cache
from ludus_tools.errors import ToolingError
from ludus_tools.cli import main

ROOT = Path(__file__).resolve().parents[2]
PREVIOUS_SNAPSHOT_FILE_LIMIT = 64


class BuildTests(unittest.TestCase):
    def test_guarded_shader_cycles_capture_every_dependency_and_invalidate_consumers(self):
        source = self.manifest.parent / 'main_shaders/color.slang'
        original = source.read_text()
        bridge = source.with_name('bridge.slang')
        bridge.write_text('#pragma once\n#include "color.slang"\n')
        source.write_text('#include "bridge.slang"\n' + original)
        snapshot = build.Snapshot(self.manifest.parent)
        expected = ['main_shaders/bridge.slang', 'main_shaders/color.slang']
        self.assertEqual(expected, snapshot.shader_closure('main_shaders/color.slang'))
        self.assertEqual(expected, snapshot.shader_closure('main_shaders/bridge.slang'))
        self.run_build()
        self.calls.clear()
        bridge.write_text(bridge.read_text() + '// edited helper\n')
        self.run_build()
        self.assertEqual(['fragment', 'fragment'], [stage for _, stage, _ in self.calls])

    def test_unguarded_cycle_reports_the_include_chain_and_preserves_the_package(self):
        self.run_build()
        prior = (self.output / 'current.json').read_bytes()
        source = self.manifest.parent / 'main_shaders/color.slang'
        source.write_text('#include "bridge.slang"\n')
        source.with_name('bridge.slang').write_text('#include "color.slang"\n')
        with self.assertRaisesRegex(ToolingError, 'color.slang -> main_shaders/bridge.slang -> main_shaders/color.slang'):
            self.run_build()
        self.assertEqual(prior, (self.output / 'current.json').read_bytes())

    def test_conditional_pragma_does_not_hide_an_unguarded_cycle(self):
        source = self.manifest.parent / 'main_shaders/color.slang'
        source.write_text('#if 0\n#pragma once\n#endif\n#include "color.slang"\n')
        with self.assertRaisesRegex(ToolingError, 'unguarded shader include cycle'):
            build.Snapshot(self.manifest.parent).shader_closure('main_shaders/color.slang')

    def test_acyclic_shader_depth_stays_bounded(self):
        for index in range(build.MAX_SHADER_INCLUDE_DEPTH + 1):
            source = self.manifest.parent / f'level{index}.slang'
            source.write_text(f'#include "level{index + 1}.slang"\n' if index < build.MAX_SHADER_INCLUDE_DEPTH else '')
        with self.assertRaisesRegex(ToolingError, 'shader include depth exceeds 16: level0.slang ->'):
            build.Snapshot(self.manifest.parent).shader_closure('level0.slang')

    def test_reasonless_failure_writes_are_located_warnings_on_every_build(self):
        clean = self.run_build()
        self.assertNotIn('diagnostics', clean)
        source = self.manifest.parent / 'main_shaders/color.slang'
        original = source.read_text()
        # One reasonless write, plus a comparison, a commented write and a reasoned failure that stay quiet.
        edited = (original + '\n// queries.HasFailed = true;\n/* queries.HasFailed = true; */\n'
                  'void Check(inout RayQueryContext queries)\n{\n    if (queries.HasFailed == true) return;\n'
                  '    queries.HasFailed = true;\n    FailSceneQuery(queries, 4);\n}\n')
        source.write_text(edited)
        written = edited.splitlines().index('    queries.HasFailed = true;') + 1
        for report in (self.run_build(), self.run_build()):  # A cache miss, then a cache hit.
            self.assertEqual([{'severity': 'warning', 'code': 'RenderGraphBuildReasonlessFailure',
                               'message': build.REASONLESS_FAILURE_MESSAGE, 'program': 'Color',
                               'location': {'source': 'main_shaders/color.slang', 'line': written,
                                            'column': 13, 'length': len('HasFailed = true')}}],
                             report['diagnostics'])
        self.assertEqual(report['diagnostics'],
                         json.loads((self.output / 'build-report.json').read_text())['diagnostics'])

    def test_staged_engine_helpers_are_not_reported_as_reasonless_failures(self):
        snapshot = build.Snapshot(self.manifest.parent)
        failing = b'void FailSceneQuery(inout RayQueryContext queries, uint reason)\n{\n    queries.HasFailed = true;\n}\n'
        snapshot.files = {'_ludus_ray/scene_shader.slang': failing, '_ludus_visibility/visibility_buffer.slang': failing,
                          'main_shaders/shade.slang': failing}
        closures = {'Shade': list(snapshot.files)}
        found = build.reasonless_failure_diagnostics(closures, snapshot)
        self.assertEqual(['main_shaders/shade.slang'], [record['location']['source'] for record in found])

    def test_reasonless_failures_past_the_bound_are_counted(self):
        snapshot = build.Snapshot(self.manifest.parent)
        count = build.MAX_SHADER_DIAGNOSTICS + 3
        snapshot.files = {'main_shaders/shade.slang': b'queries.HasFailed = true;\n' * count}
        found = build.reasonless_failure_diagnostics({'Shade': ['main_shaders/shade.slang']}, snapshot)
        self.assertEqual(build.MAX_SHADER_DIAGNOSTICS, len(found))
        self.assertEqual(build.MAX_SHADER_DIAGNOSTICS - 1, found[-2]['location']['line'])
        self.assertNotIn('location', found[-1])
        self.assertTrue(found[-1]['message'].startswith(f'{count - (build.MAX_SHADER_DIAGNOSTICS - 1)} more lines'))

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.graph = graph.new_workspace(self.root / 'sources')
        self.manifest = build.new_build_sources(self.graph, profiles=('metal', 'wgsl'))
        self.helper = self.root / 'sdk'
        self.helper.mkdir()
        for name in build.HELPERS:
            source = ROOT / ('config' if name.endswith('.json') else 'cmake/shaders') / name
            shutil.copy(source, self.helper / name)
        self.compiler = self.root / 'slangc'
        self.compiler.write_text('test tool identity')
        self.output = self.root / 'build'
        self.shared = None
        self.calls = []
        self.debug_options = []
        self.invalid_layout = False
        self.invalid_links = False
        self.invalid_dependency = False
        self.after_compile = None
        self.runner = patch.object(build, 'run_stage', self.stage)
        self.runner.start()
        self.addCleanup(self.runner.stop)
        self.addCleanup(self.temp.cleanup)

    def value(self):
        return json.loads(self.manifest.read_text())

    def edit(self, function):
        value = self.value()
        function(value)
        self.manifest.write_text(json.dumps(value))

    def stage(self, command, cancel):
        def arg(name):
            return command[command.index(name) + 1]
        target, stage = arg('--graph-target'), arg('--graph-stage')
        source = Path(arg('--source'))
        code = source.read_text()
        self.calls.append((target, stage, code))
        self.debug_options.append('--shader-debug' in command)
        output = Path(arg('--output'))
        output.mkdir()
        entries, raw = [], []
        if 'ConstantBuffer<Material>' in code:
            offset, size = (16, 32) if target == 'metal' else (12, 16)
            entries = [{'binding': 0, 'name': 'material', 'kind': 'UniformBuffer', 'size': size,
                        'offsets': {'tint': 0, 'gain': offset}, 'shapes': {'tint': 'Float3', 'gain': 'Float32'}}]
            raw = [{'name': 'material'}]
        if self.invalid_layout and entries:
            entries[0]['shapes']['tint'] = 'Float4'
        links = [{'location': 0, 'type': 'Float4'}] if self.invalid_links and stage == 'fragment' else []
        result = {'version': 1, 'target': target, 'stage': stage, 'source_entry': 'rgEntry', 'entry': 'rgEntry',
                  'artifact': 'artifact.txt', 'interface': {'entries': entries, 'inputs': [
                      {'location': 0, 'format': 'Float3', 'name': 'position'}] if stage == 'vertex' else []}, 'links': links}
        (output / 'artifact.txt').write_text('artifact\n' + code)
        result['sha256'] = build.digest((output / 'artifact.txt').read_bytes())
        (output / 'stage.json').write_bytes(build.encoded(result))
        (output / 'reflection.json').write_bytes(build.encoded({'parameters': raw}))
        dependency = str(source) if not self.invalid_dependency else '/untracked/source.slang'
        (output / 'stage.d').write_text('artifact: ' + dependency.replace(' ', '\\ ') + '\n')
        if self.after_compile:
            self.after_compile()

    def test_debug_toggle_recompiles_only_the_debug_generation(self):
        ordinary = self.run_build()
        ordinary_options = self.debug_options.copy()
        self.debug_options.clear()
        debug = self.run_build(shader_debug=True)
        self.assertTrue(ordinary_options and not any(ordinary_options))
        self.assertEqual(self.debug_options, [True] * len(ordinary_options))
        self.assertNotEqual(debug['generation'], ordinary['generation'])
        self.debug_options.clear()
        reverted = self.run_build()
        self.assertEqual(reverted['generation'], ordinary['generation'])
        self.assertEqual(reverted['cache_misses'], 0)
        self.assertEqual(self.debug_options, [])

    def run_build(self, **kwargs):
        return build.build_package(self.manifest, self.output, helper=self.helper, compiler=self.compiler,
                                   shared_stages=self.shared, **kwargs)

    def pointer(self):
        return (self.output / 'current.json').read_bytes()

    def test_lusl_configuration_invalidation_uses_the_read_mask(self):
        manifest = json.loads(self.manifest.read_text())
        color = next(program for program in manifest['programs'] if program['id'] == 'Color')
        color['source'] = 'main_shaders/color.lusl'
        (self.manifest.parent / color['source']).write_text('// configured shader')
        luslc = self.root / 'luslc'
        luslc.write_text('test tool identity')

        def lower(files, builder, tool, source, style, budget, directories, configuration, bounds_checks):
            self.assertFalse(bounds_checks)
            return b'// same lowering at both values', build.language._parse_report(
                'configuration-read-mask\t10\n', builder, source, configuration)

        color['configuration_values'] = {'Unused': 10, 'Read': 1}
        with patch.object(build.language, '_lower', side_effect=lower):
            self.manifest.write_text(json.dumps(manifest))
            first = self.run_build(luslc=luslc, bounds_checks=True)
            self.assertEqual(first['lusl'][color['source']]['configuration_reads'], {'Read': 1})
            self.calls.clear()

            color['configuration_values']['Unused'] = 20
            self.manifest.write_text(json.dumps(manifest))
            unread = self.run_build(luslc=luslc, bounds_checks=True)
            self.assertEqual(unread['cache_misses'], 0)
            self.assertEqual(self.calls, [])

            color['configuration_values']['Read'] = 2
            self.manifest.write_text(json.dumps(manifest))
            changed = self.run_build(luslc=luslc, bounds_checks=True)
            self.assertEqual(changed['lusl'][color['source']]['configuration_reads'], {'Read': 2})
            self.assertEqual(changed['cache_misses'], 2)
            self.assertCountEqual([(target, stage) for target, stage, _ in self.calls],
                                  [('metal', 'fragment'), ('wgsl', 'fragment')])

    def test_clean_warm_and_independent_clean_builds_are_identical(self):
        first = self.run_build()
        self.assertEqual((first['cache_hits'], first['cache_misses']), (0, 6))
        second = self.run_build()
        self.assertEqual((second['cache_hits'], second['cache_misses']), (6, 0))
        self.assertEqual(first['generation'], second['generation'])
        self.output = self.root / 'other build with spaces'
        third = self.run_build()
        self.assertEqual(first['generation'], third['generation'])
        package = build.verify_package(Path(third['package']))
        self.assertEqual(package['counts']['programs'], 3)
        self.assertEqual(package['source_map']['build_manifest'], 'main.lushader.json')
        self.assertEqual(len(package['recipes']), 4)
        self.assertIn('PipelineReadiness', package['checks_pending'])
        self.assertEqual(len({p['key'] for p in package['programs'] if p['id'] == 'Geometry'}), 2)

    def test_dxil_profile_requires_the_pinned_dxc_and_passes_it_only_to_dxil_stages(self):
        self.edit(lambda value: value.update(profiles=['wgsl', 'dxil']))
        with self.assertRaisesRegex(ToolingError, 'dxil requires --dxc-path'):
            self.run_build()
        dxc = self.root / 'dxc'
        dxc.mkdir()
        for library in ('dxcompiler.dll', 'dxil.dll'):
            (dxc / library).write_text(library)
        commands = []
        actual = self.stage

        def record(command, cancel):
            commands.append(command)
            actual(command, cancel)
        with patch.object(build, 'run_stage', record):
            first = self.run_build(dxc=dxc)
            self.assertEqual(first['cache_misses'], 6)
            stages = {}
            for command in commands:
                stages.setdefault(command[command.index('--graph-target') + 1], []).append(command)
            for command in stages['dxil']:
                self.assertEqual(Path(command[command.index('--dxc-path') + 1]), dxc.resolve())
            self.assertTrue(all('--dxc-path' not in command for command in stages['wgsl']))
            # A different signing validator changes only the DXIL stage identities.
            (dxc / 'dxil.dll').write_text('another validator')
            second = self.run_build(dxc=dxc)
        self.assertEqual((second['cache_hits'], second['cache_misses']), (3, 3))

    def test_sampled_texture_budgets_apply_to_selected_targets_and_accept_zero(self):
        value = self.value()
        key = build.sampled_resources.BUDGET
        target = value['profiles'][0]
        value['budgets'][key] = {target: 0}
        build.validate_manifest(value)
        for invalid in ([target], {target: True}, {target: -1}, {'dxil': 2}):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ToolingError, key):
                value['budgets'][key] = invalid
                build.validate_manifest(value)

    def test_offline_build_needs_no_native_client_and_ignores_unused_client_changes(self):
        self.assertFalse((self.helper / build.NATIVE_WORKER_HELPER).exists())
        first = self.run_build()
        client = self.helper / build.NATIVE_WORKER_HELPER
        client.write_text('unused native client')
        second = self.run_build()
        client.write_text('changed unused native client')
        third = self.run_build()
        self.assertEqual(first['generation'], second['generation'])
        self.assertEqual(first['generation'], third['generation'])
        self.assertEqual(0, second['cache_misses'])
        self.assertEqual(0, third['cache_misses'])

    def test_explicit_or_environment_worker_requires_its_sdk_client_and_preserves_publication(self):
        self.run_build()
        pointer = self.pointer()
        for uses_environment in (False, True):
            with self.subTest(environment=uses_environment):
                environment = {'LUDUS_SHADER_WORKER_SOCKET': '/unused/compiler.sock'} if uses_environment else {}
                options = {} if uses_environment else {'worker_socket': '/unused/compiler.sock'}
                with patch.dict(os.environ, environment):
                    with self.assertRaisesRegex(ToolingError, 'native_worker.py') as caught:
                        self.run_build(**options)
                self.assertEqual('RenderGraphBuildTools', caught.exception.code)
                self.assertEqual(pointer, self.pointer())

    def test_selected_upscaler_preserves_the_published_package_and_compiler_cache(self):
        from ludus_tools import render_graph_upscale as upscale
        self.run_build()
        pointer = self.pointer()
        value = json.loads(self.graph.read_text())
        value['version'] = 2
        configuration = value['configurations'][0]
        configuration['nodes'].append(upscale.new_node('fsr-1', 'upscale'))
        output = next(edge for edge in configuration['edges'] if edge['to'] == 'output.color')
        configuration['edges'].append({'from': output['from'], 'to': 'upscale.color'})
        configuration['edges'].append({'from': 'color.texture', 'to': 'upscale.destination'})
        output['from'] = 'upscale.color'
        self.graph.write_text(json.dumps(value))
        self.calls.clear()
        with self.assertRaisesRegex(ToolingError, 'backend is unavailable'):
            self.run_build()
        self.assertEqual(pointer, self.pointer())
        self.assertEqual([], self.calls)

    def test_native_client_is_hashed_when_worker_is_selected(self):
        client = self.helper / build.NATIVE_WORKER_HELPER
        client.write_text('native client')
        first, _ = build.tool_identity(self.helper, self.compiler, None, None, worker_socket='/unused/compiler.sock')
        self.assertIn('generator/render_graph_diagnostics.py', first)
        self.assertIn('generator/render_graph_endpoints.py', first)
        self.assertIn('generator/render_graph_upscale.py', first)
        client.write_text('changed native client')
        second, _ = build.tool_identity(self.helper, self.compiler, None, None, worker_socket='/unused/compiler.sock')
        self.assertNotEqual(first['helper/' + build.NATIVE_WORKER_HELPER],
                            second['helper/' + build.NATIVE_WORKER_HELPER])

    def test_tool_hashes_reuse_content_only_within_an_unchanged_file_identity(self):
        hashes = build.ToolFileHashes()
        first = hashes(self.compiler)
        alias = self.root / 'compiler-alias'
        alias.symlink_to(self.compiler)
        self.assertEqual(first, hashes(alias))
        self.assertEqual(1, len(hashes.values))
        stamp = self.compiler.stat()
        self.compiler.write_bytes(b'x' * stamp.st_size)
        os.utime(self.compiler, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        self.assertNotEqual(first, hashes(self.compiler))
        replacement = self.root / 'replacement'
        replacement.write_bytes(b'y' * stamp.st_size)
        os.replace(replacement, self.compiler)
        self.assertEqual(build.file_hash(self.compiler), hashes(alias))
        alias.unlink()
        alias.symlink_to(self.helper / build.HELPERS[0])
        self.assertEqual(build.file_hash(alias), hashes(alias))
        self.compiler.unlink()
        with self.assertRaises(OSError):
            hashes(self.compiler)

    def test_late_tool_edit_rejects_publication_and_discards_new_cache_entries(self):
        self.run_build()
        prior = self.pointer()
        previous_cache = {p.name for p in (self.output / 'cache').iterdir()}
        source = self.graph.parent / 'main_shaders/color.slang'
        source.write_text('// force a new stage\n')
        original_atomic = build.atomic
        def publish(path, data):
            original_atomic(path, data)
            if path.name == 'build-report.json':
                stamp = self.compiler.stat()
                self.compiler.write_bytes(b'x' * stamp.st_size)
                os.utime(self.compiler, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        with patch.object(build, 'atomic', side_effect=publish):
            with self.assertRaisesRegex(ToolingError, 'changed before publication'):
                self.run_build()
        self.assertEqual(prior, self.pointer())
        self.assertEqual(previous_cache, {p.name for p in (self.output / 'cache').iterdir()})

    def test_unstable_tool_hash_also_removes_new_cache_entries(self):
        cached = self.root / 'new-cache-entry'
        cached.mkdir()
        def unstable_hash(path):
            raise ToolingError('RenderGraphBuildStale', 'tool changed while hashing')
        with build.cache_writes({'compiler': self.compiler}, {'compiler': 'original'}, unstable_hash) as written:
            written.append(cached)
        self.assertFalse(cached.exists())

    def test_target_packing_is_independent_and_generated_cpp_is_documented(self):
        report = self.run_build()
        package = build.verify_package(Path(report['package']))
        offsets = {p['profile']: p['descriptor']['layouts'][0]['fields'][1]['offset']
                   for p in package['programs'] if p['id'] == 'Color'}
        self.assertEqual(offsets, {'metal': 16, 'wgsl': 12})
        header = (Path(report['package']) / 'schemas.h').read_text()
        self.assertIn('float32 tint[3]', header)
        self.assertIn('Pack_Color_metal_material', header)
        self.assertIn('output[16 + i]', header)
        self.assertNotIn('std::', header)
        self.assertIn('preserves all bytes on failure', header)

    def test_windows_path_limit_names_the_longest_staged_path_and_the_repair(self):
        # The Windows lane hit MAX_PATH with a 260-character include path (PR 1116); the cook
        # must say so instead of letting slangc report a missing include.
        short = Path('/build/graph/stage/Program-dxil/source/_ludus_forward/renderer_lit.slang')
        long = Path('/build/' + 'x' * 200 + '/stage/Program-dxil/source/_ludus_forward/renderer_deferred_material.slang')
        build.require_paths_within_windows_limit('Program', [short, long], limit=len(str(long)) + 1)
        with self.assertRaises(ToolingError) as failure:
            build.require_paths_within_windows_limit('Program', [short, long], limit=len(str(long)))
        message = str(failure.exception)
        self.assertIn(str(long), message)
        self.assertIn(str(len(str(long))), message)
        self.assertIn('shorter directory', message)
        self.assertNotIn(str(short), message)
        build.require_paths_within_windows_limit('Program', [])

    def test_stage_directories_do_not_grow_with_program_ids(self):
        # Batch 43822756663: the clustered ZPrepass cook staged
        # DeferredSurfaceChartGBufferFragment-dxil/source/_ludus_forward/renderer_atmosphere_transport.slang
        # at exactly 260 characters on Windows. Stage names come from the job index instead.
        self.assertEqual(build.stage_directory_name(12, 'dxil'), '12-dxil')
        self.assertNotEqual(build.stage_directory_name(0, 'dxil'), build.stage_directory_name(1, 'dxil'))
        self.assertNotEqual(build.stage_directory_name(0, 'dxil'), build.stage_directory_name(0, 'metal'))
        staged = []
        record = self.stage

        def stage(command, cancel):
            staged.append(Path(command[command.index('--source') + 1]).parent.parent.name)
            record(command, cancel)

        program_ids = {program['id'] for program in self.value()['programs']}
        with patch.object(build, 'run_stage', stage):
            report = self.run_build()
        self.assertEqual(len(staged), report['cache_misses'])
        self.assertEqual(len(set(staged)), len(staged))
        for name in staged:
            self.assertRegex(name, r'^[0-9]+-(metal|wgsl)$')
            self.assertFalse(any(identity in name for identity in program_ids), name)
        self.assertEqual(sorted(self.output.glob('.rg1-*')), [])

    def test_transitive_include_invalidation_only_rebuilds_affected_stage(self):
        color = self.graph.parent / 'main_shaders/color.slang'
        include = color.with_name('surface.slang')
        include.write_text('float factor() { return 1; }\n')
        color.write_text('#include "surface.slang"\n' + color.read_text())
        self.run_build()
        include.write_text('float factor() { return 2; }\n')
        changed = self.run_build()
        self.assertEqual((changed['cache_hits'], changed['cache_misses']), (4, 2))

    def test_schema_change_only_invalidates_using_programs(self):
        self.run_build()
        self.edit(lambda v: v['schemas'][2]['fields'].append({'id': 'extra', 'type': 'Float4'}))
        # Real helper reflects all fields; provide corresponding synthetic result.
        self.invalid_layout = True
        with self.assertRaisesRegex(ToolingError, 'field identities/types'):
            self.run_build()
        # Only the changed program's two stages recompile: one when the build has a single
        # lane, both when they compile concurrently and the second finishes beside the first.
        self.assertIn(len(self.calls) - 6, (1, 2))

    def test_concurrent_build_matches_a_serial_build(self):
        with patch.object(build, 'MAX_PARALLEL_STAGES', 1):
            serial = self.run_build()
        self.output = self.root / 'concurrent'
        with patch.object(build.os, 'cpu_count', return_value=16):
            concurrent = self.run_build()
        self.assertEqual((concurrent['cache_hits'], concurrent['cache_misses']), (0, 6))
        self.assertEqual(serial['generation'], concurrent['generation'])

    def test_concurrent_build_reports_the_first_failure_in_build_order(self):
        actual = self.stage

        def stage(command, cancel):
            target, kind = command[command.index('--graph-target') + 1], command[command.index('--graph-stage') + 1]
            if (target, kind) == ('metal', 'fragment'):
                time.sleep(0.2)  # The earlier stage fails last; it must still be the one reported.
                raise ToolingError('RenderGraphBuildShader', 'first failure')
            if (target, kind) == ('wgsl', 'vertex'):
                raise ToolingError('RenderGraphBuildShader', 'later failure')
            actual(command, cancel)
        with patch.object(build, 'run_stage', stage), patch.object(build.os, 'cpu_count', return_value=16):
            with self.assertRaisesRegex(ToolingError, 'first failure'):
                self.run_build()
        self.assertFalse((self.output / 'current.json').exists())

    def test_stages_sent_to_the_worker_never_exceed_its_lanes(self):
        active, peaks, lock = [0, 0], [0, 0], threading.Lock()

        def compile_program(program, schemas, closure, snapshot, work, *arguments):
            index = 1 if program.get('native_ray_pipeline') else 0
            with lock:
                active[index] += 1
                peaks[index] = max(peaks[index], active[index])
            time.sleep(0.05)
            with lock:
                active[index] -= 1
            output = work / 'artifact'
            output.mkdir()
            return output, {}
        jobs = [({'id': f'Program{i}', 'native_ray_pipeline': i % 2 == 1}, [], 'metal') for i in range(8)]
        stage = self.root / 'stage'
        stage.mkdir()
        timings = [None] * len(jobs)
        with patch.object(build, 'compile_program', compile_program):
            outcomes = build.compile_stages(jobs, stage, {}, None, self.helper, {}, None, worker_socket='worker',
                                            worker_identity='0' * 64, worker_lanes=2, lanes=8, stage_timings=timings)
        self.assertTrue(all(not isinstance(outcome, BaseException) for outcome in outcomes))
        self.assertEqual(peaks[0], 2)
        self.assertTrue(all(queued <= start < end for queued, start, end in timings))
        # With two lanes, the third worker stage must await at least one completion.
        native = sorted(timings[::2], key=lambda row: row[1])
        self.assertGreaterEqual(native[2][1], min(native[0][2], native[1][2]))
        # Native Metal ray pipelines compile in their own process, beside the worker's lanes.
        self.assertGreater(peaks[1], 1)

    def test_graph_layout_change_reuses_all_stage_artifacts(self):
        first = self.run_build()
        value = json.loads(self.graph.read_text())
        value['configurations'][0]['layout'] = {'nodes': []}
        # RG0 layout is opaque bounded JSON; use its accepted format.
        value['configurations'][0]['layout'] = {'positions': []}
        self.graph.write_text(json.dumps(value))
        second = self.run_build()
        self.assertEqual(second['cache_misses'], 0)
        self.assertNotEqual(first['generation'], second['generation'])

    def test_pipeline_state_change_reuses_stages_and_changes_recipe_key(self):
        first = build.verify_package(Path(self.run_build()['package']))
        self.edit(lambda v: v['techniques'][0]['recipes'][0].update(cull='None'))
        changed = self.run_build()
        second = build.verify_package(Path(changed['package']))
        self.assertEqual(changed['cache_misses'], 0)
        self.assertNotEqual(first['recipes'][0]['key'], second['recipes'][0]['key'])

    def inventory_without_timing(self, report):
        value = json.loads(json.dumps(report['inventory']))
        for artifact in value['artifacts']:
            artifact.pop('cache')
            artifact.pop('compile_seconds', None)
        for name in ('compiled', 'cache_hits', 'build_reuses'):
            value['counts'].pop(name)
        return value

    def test_inventory_links_root_choices_to_stage_artifacts_and_recipes(self):
        cold = self.run_build()
        package = build.verify_package(Path(cold['package']))
        inventory = cold['inventory']
        self.assertEqual({'authored_choices': 1, 'techniques': 2, 'unrouted_techniques': 1, 'stage_requests': 6,
                          'unique_artifacts': 6, 'compiled': 6, 'cache_hits': 0, 'build_reuses': 0, 'recipe_keys': 4,
                          'artifact_bytes': inventory['counts']['artifact_bytes']}, inventory['counts'])
        keys = {(entry['id'], entry['profile']): entry['key'] for entry in package['programs']}
        [choice] = inventory['choices']
        self.assertEqual(('Default', 'Main/raster/draw', 'Raster', 'DefaultStaticOpaque.ColorAndDepth', ['Default']),
                         (choice['configuration'], choice['node'], choice['kind'], choice['technique'], choice['recipe_ids']))
        for profile in ('metal', 'wgsl'):
            self.assertEqual({'vertex': keys['Geometry', profile], 'fragment': keys['Color', profile]},
                             choice['profiles'][profile]['stages'])
            self.assertEqual(sorted(r['key'] for r in package['recipes']
                                    if r['profile'] == profile and r['technique'] == choice['technique']),
                             choice['profiles'][profile]['recipes'])
        # A manifest technique without a root route is still cooked and visible.
        depth = next(t for t in inventory['techniques'] if t['id'] == 'DefaultStaticOpaque.DepthOnly')
        self.assertEqual((False, []), (depth['routed'], depth['choices']))
        self.assertEqual(keys['Depth', 'metal'], depth['profiles']['metal']['stages']['fragment'])
        # The vertex stage serves both techniques; only the color technique has a root route.
        vertex = next(a for a in inventory['artifacts'] if a['key'] == keys['Geometry', 'metal'])
        self.assertEqual(['DefaultStaticOpaque.ColorAndDepth', 'DefaultStaticOpaque.DepthOnly'], vertex['techniques'])
        self.assertEqual([{'configuration': 'Default', 'node': 'Main/raster/draw'}], vertex['choices'])
        programs = Path(cold['package']) / 'programs'
        for artifact in inventory['artifacts']:
            self.assertEqual(('miss', 1), (artifact['cache'], artifact['requests']))
            self.assertGreaterEqual(artifact['compile_seconds'], 0)
            self.assertEqual(sum(p.stat().st_size for p in (programs / artifact['key']).iterdir()), artifact['bytes'])
        self.assertEqual(sum(a['bytes'] for a in inventory['artifacts']), inventory['counts']['artifact_bytes'])
        self.assertEqual([], inventory['programs_without_artifacts'])
        # Report data, including timing and cache outcomes, stays out of the package and its identity.
        self.assertNotIn('inventory', package)
        warm = self.run_build()
        self.assertEqual(cold['generation'], warm['generation'])
        self.assertEqual((0, 6, 0), tuple(warm['inventory']['counts'][name] for name in ('compiled', 'cache_hits', 'build_reuses')))
        self.assertTrue(all(a['cache'] == 'hit' and 'compile_seconds' not in a for a in warm['inventory']['artifacts']))
        self.assertEqual(self.inventory_without_timing(cold), self.inventory_without_timing(warm))
        written = json.loads((self.output / 'build-report.json').read_text())
        self.assertEqual(warm['inventory'], written['inventory'])

    def test_inventory_charges_a_stage_shared_by_two_configurations_once(self):
        single = self.run_build()['inventory']
        value = json.loads(self.graph.read_text())
        value['configurations'].append({**value['configurations'][0], 'id': 'Second'})
        self.graph.write_text(json.dumps(value))
        self.edit(lambda v: v['budgets'].update(configurations=2))
        report = self.run_build()
        inventory = report['inventory']
        self.assertEqual(0, report['cache_misses'])
        self.assertEqual(2, inventory['counts']['authored_choices'])
        self.assertEqual([('Default', 'Main/raster/draw'), ('Second', 'Main/raster/draw')],
                         [(c['configuration'], c['node']) for c in inventory['choices']])
        self.assertEqual(inventory['choices'][0]['profiles'], inventory['choices'][1]['profiles'])
        both = [{'configuration': 'Default', 'node': 'Main/raster/draw'}, {'configuration': 'Second', 'node': 'Main/raster/draw'}]
        fragment = inventory['choices'][0]['profiles']['metal']['stages']['fragment']
        shared = next(a for a in inventory['artifacts'] if a['key'] == fragment)
        self.assertEqual((1, both), (shared['requests'], shared['choices']))
        for name in ('stage_requests', 'unique_artifacts', 'recipe_keys', 'artifact_bytes'):
            self.assertEqual(single['counts'][name], inventory['counts'][name])
        recipe = next(r for r in inventory['recipes'] if r['key'] in inventory['choices'][0]['profiles']['metal']['recipes'])
        self.assertEqual(both, recipe['choices'])

    def test_inventory_separates_cache_hits_from_reuse_within_one_build(self):
        def share_vertex(value):
            value['programs'].append({**value['programs'][0], 'id': 'GeometryCopy'})
            value['techniques'][1]['vertex'] = 'GeometryCopy'
        self.edit(share_vertex)
        cold = self.run_build()
        self.assertEqual(6, cold['cache_misses'])
        self.assertEqual((8, 6, 6, 0, 2), tuple(cold['inventory']['counts'][name] for name in (
            'stage_requests', 'unique_artifacts', 'compiled', 'cache_hits', 'build_reuses')))
        warm = self.run_build()
        self.assertEqual((8, 6, 0, 6, 2), tuple(warm['inventory']['counts'][name] for name in (
            'stage_requests', 'unique_artifacts', 'compiled', 'cache_hits', 'build_reuses')))
        for report, cache in ((cold, 'miss'), (warm, 'hit')):
            [vertex] = [a for a in report['inventory']['artifacts'] if a['profile'] == 'metal' and a['stage'] == 'vertex']
            self.assertEqual((['Geometry', 'GeometryCopy'], 2, cache), (vertex['programs'], vertex['requests'], vertex['cache']))

    def test_inventory_charges_compile_time_only_to_stages_an_edit_rebuilds(self):
        sources = self.graph.parent / 'main_shaders'
        include = sources / 'shared.slang'
        include.write_text('float SharedFactor() { return 1; }\n')
        for name in ('color.slang', 'depth.slang'):
            (sources / name).write_text('#include "shared.slang"\n' + (sources / name).read_text())
        first = build.verify_package(Path(self.run_build()['package']))
        before = {(p['id'], p['profile']): p['key'] for p in first['programs']}

        def rebuilt(report):
            package = build.verify_package(Path(report['package']))
            keys = {(p['id'], p['profile']): p['key'] for p in package['programs']}
            charged = {a['key'] for a in report['inventory']['artifacts'] if 'compile_seconds' in a}
            return {pair for pair, key in keys.items() if key in charged}, keys

        include.write_text('float SharedFactor() { return 2; }\n')
        charged, after = rebuilt(self.run_build())
        self.assertEqual({(p, t) for p in ('Color', 'Depth') for t in ('metal', 'wgsl')}, charged)
        self.assertEqual(before['Geometry', 'metal'], after['Geometry', 'metal'])
        depth = sources / 'depth.slang'
        depth.write_text(depth.read_text() + '// isolated edit\n')
        report = self.run_build()
        charged, _ = rebuilt(report)
        self.assertEqual({('Depth', 'metal'), ('Depth', 'wgsl')}, charged)
        self.assertEqual((2, 4), (report['inventory']['counts']['compiled'], report['inventory']['counts']['cache_hits']))

    def test_inventory_is_unchanged_by_a_pass_order_change(self):
        value = graph._root_asset('offscreen')
        configuration = value['configurations'][0]
        configuration['nodes'] += [
            {'id': 'prepass_depth', 'kind': 'Target', 'type': 'DepthTexture', 'format': 'Depth32Float', 'extent': [640, 480],
             'samples': 1, 'imported': False, 'initialized': False, 'presentation': False},
            {'id': 'prepass', 'kind': 'Subgraph', 'asset': 'rasterize.lurender.json', 'configuration': 'DepthOnly'},
            {'id': 'depth_output', 'kind': 'Export', 'type': 'DepthTexture'}]
        configuration['edges'] += [{'from': 'scene.scene', 'to': 'prepass.scene'}, {'from': 'camera.view', 'to': 'prepass.view'},
                                   {'from': 'prepass_depth.texture', 'to': 'prepass.depth'},
                                   {'from': 'prepass.depth', 'to': 'depth_output.texture'}]
        self.graph.write_bytes(graph.canonical_asset(value))
        first = self.run_build()
        prepass = ('prepass', 'prepass_depth', 'depth_output')
        configuration['nodes'] = ([node for node in configuration['nodes'] if node['id'] in prepass] +
                                  [node for node in configuration['nodes'] if node['id'] not in prepass])
        configuration['edges'].reverse()
        self.graph.write_bytes(graph.canonical_asset(value))
        second = self.run_build()
        passes = [[p['id'] for p in build.verify_package(Path(r['package']))['plans'][0]['passes'] if p['kind'] == 'Raster']
                  for r in (first, second)]
        self.assertEqual(['Main/raster/draw', 'Main/prepass/draw'], passes[0])
        self.assertEqual(['Main/prepass/draw', 'Main/raster/draw'], passes[1])
        self.assertEqual(0, second['cache_misses'])
        self.assertEqual(2, second['inventory']['counts']['authored_choices'])
        self.assertEqual(0, second['inventory']['counts']['unrouted_techniques'])
        self.assertEqual(self.inventory_without_timing(first), self.inventory_without_timing(second))

    def test_disconnected_color_never_creates_an_implicit_technique(self):
        self.graph = graph.new_workspace(self.root / 'depth_sources', output='depth')
        self.manifest = build.new_build_sources(self.graph, profiles=('metal', 'wgsl'))
        package = build.verify_package(Path(self.run_build()['package']))
        self.assertEqual(package['counts']['configurations'], 2)
        self.assertEqual(package['plans'][0]['techniques'], ['DefaultStaticOpaque.DepthOnly'])
        self.assertEqual(package['counts']['artifacts'], 6)

    def test_unused_color_with_depth_consumer_keeps_authored_color_stages(self):
        value = graph._root_asset('offscreen')
        config = value['configurations'][0]
        for node in config['nodes']:
            if node['id'] == 'camera':
                node['target_type'] = 'DepthTexture'
            if node['id'] == 'output':
                node['type'] = 'DepthTexture'
        for edge in config['edges']:
            if edge['to'] == 'camera.target':
                edge['from'] = 'depth.texture'
            if edge['to'] == 'output.texture':
                edge['from'] = 'raster.depth'
        self.graph.write_bytes(graph.canonical_asset(value))
        report = self.run_build()
        package = build.verify_package(Path(report['package']))
        self.assertEqual(package['plans'][0]['techniques'], ['DefaultStaticOpaque.ColorAndDepth'])
        raster = package['plans'][0]['passes'][0]
        self.assertIn('color', raster['attachments'])
        self.assertEqual(package['counts']['artifacts'], 6)

    def test_extent_and_inactive_camera_edits_reuse_all_stage_keys(self):
        self.run_build()
        value = json.loads(self.graph.read_text())
        nodes = value['configurations'][0]['nodes']
        for node in nodes:
            if node['kind'] == 'Target':
                node['extent'] = [320, 240]
        nodes.append({'id': 'OtherCamera', 'kind': 'Camera', 'active': False,
                      'role': 'Presentation', 'target_type': 'ColorTexture'})
        self.graph.write_bytes(graph.canonical_asset(value))
        self.assertEqual(self.run_build()['cache_misses'], 0)

    def test_corrupt_cache_artifact_rebuilds_only_its_stage(self):
        first = self.run_build()
        path = next((self.output / 'cache').glob('*/artifact.txt'))
        path.write_text('corruption')
        second = self.run_build()
        self.assertEqual(second['cache_misses'], 1)
        self.assertEqual(first['generation'], second['generation'])

    def share_stages(self):
        """Make later builds of this test share stages; return the store's directory."""
        self.shared = self.root / 'shared-stages'
        return self.shared

    def test_shared_stages_reproduce_the_generation_in_another_tree_without_compiling(self):
        alone = self.run_build()
        self.assertNotIn('shared_cache_hits', alone)
        shared = self.share_stages()
        self.output = self.root / 'first'
        first = self.run_build()
        self.assertEqual((first['cache_misses'], first['shared_cache_hits']), (alone['cache_misses'], 0))
        self.assertEqual(len(list(shared.iterdir())), first['cache_misses'])
        self.calls.clear()
        self.output = self.root / 'second'
        second = self.run_build()
        self.assertEqual(self.calls, [])
        self.assertEqual((second['cache_misses'], second['shared_cache_hits']), (0, first['cache_misses']))
        self.assertEqual({alone['generation'], first['generation']}, {second['generation']})
        build.verify_package(Path(second['package']))
        # The copied entries carry the tree's own identities, so the next build needs no shared store.
        third = self.run_build()
        self.assertEqual((third['cache_misses'], third['shared_cache_hits']), (0, 0))

    def test_changed_source_or_tool_never_reads_a_shared_stage(self):
        self.share_stages()
        built = self.run_build()['cache_misses']
        source = self.manifest.parent / 'main_shaders/color.slang'
        source.write_text(source.read_text() + '// edited\n')
        self.output = self.root / 'edited'
        edited = self.run_build()
        self.assertGreater(edited['cache_misses'], 0)
        self.assertEqual(edited['cache_misses'] + edited['shared_cache_hits'], built)
        for changed in (self.compiler, self.helper / 'compile_shader.py'):
            changed.write_text(changed.read_text() + '\n# changed tool\n')
            self.output = self.root / ('tool-' + changed.name)
            report = self.run_build()
            self.assertEqual((report['cache_misses'], report['shared_cache_hits']), (built, 0))

    def test_damaged_shared_stage_is_compiled_and_replaced(self):
        shared = self.share_stages()
        built = self.run_build()
        damaged = sorted(shared.iterdir())
        (damaged[0] / 'artifact.txt').write_text('other shader\n')
        (damaged[1] / 'cache.json').write_text('{broken')
        for attempt, misses in (('repair', 2), ('repaired', 0)):
            self.output = self.root / attempt
            report = self.run_build()
            self.assertEqual(report['cache_misses'], misses)
            self.assertEqual(report['generation'], built['generation'])

    def test_unusable_shared_directory_does_not_fail_the_build(self):
        self.share_stages().write_text('a file, not a directory')
        self.assertGreater(self.run_build()['cache_misses'], 0)

    def test_tool_change_during_a_build_removes_its_shared_stages(self):
        shared = self.share_stages()
        self.after_compile = lambda: self.compiler.write_text('replaced during the build')
        with self.assertRaisesRegex(ToolingError, 'toolchain changed'):
            self.run_build()
        self.assertEqual(list(shared.iterdir()), [])

    def test_shared_identity_ignores_only_the_luslc_binary(self):
        tools = {'tool/luslc': 'a', 'tool/slangc': 'b', 'generator/render_graph_language.py': 'c'}
        key_data = {'sources': {'main.lusl.slang': 'lowered'}, 'tools': tools}
        self.assertEqual(stage_cache.shared_identity(key_data),
                         {'sources': {'main.lusl.slang': 'lowered'},
                          'tools': {'tool/slangc': 'b', 'generator/render_graph_language.py': 'c'}})
        self.assertIn('tool/luslc', key_data['tools'])

    def test_cmake_shares_stages_only_when_a_directory_is_named(self):
        rule = (ROOT / 'cmake/LudusRenderGraph.cmake').read_text(encoding='utf-8')
        self.assertIn('    if(LUDUS_SHADER_STAGE_CACHE)\n'
                      '        list(APPEND arguments --shared-stages "${LUDUS_SHADER_STAGE_CACHE}")\n    endif()\n', rule)
        # Python never reads the environment: tests and tools in a CI job must not inherit its store.
        for name in ('render_graph_build.py', 'render_graph_stage_cache.py'):
            source = (ROOT / 'scripts/python/ludus_tools' / name).read_text(encoding='utf-8')
            self.assertNotRegex(source, r"environ[^\n]*LUDUS_SHADER_STAGE_CACHE")

    def test_pruning_keeps_the_most_recently_used_stages(self):
        shared = self.share_stages()
        self.run_build()
        entries = sorted(shared.iterdir())
        for age, entry in enumerate(entries):
            os.utime(entry, (1_000_000 - age, 1_000_000 - age))
        (shared / '.stage-interrupted').mkdir()
        size = stage_cache.entry_bytes(entries[0])
        self.assertEqual(stage_cache.prune(shared, size), (1, size, len(entries) - 1))
        self.assertEqual(list(shared.iterdir()), [entries[0]])
        self.assertEqual(stage_cache.prune(self.root / 'absent', size), (0, 0, 0))

    def test_pruning_after_a_build_bounds_the_stages_it_added(self):
        shared = self.share_stages()
        self.run_build()
        entries = list(shared.iterdir())
        size = max(stage_cache.entry_bytes(entry) for entry in entries)
        # The store itself never evicts, so a cold build exceeds any limit until it is pruned.
        self.assertGreater(sum(stage_cache.entry_bytes(entry) for entry in entries), size)
        _, kept, removed = stage_cache.prune(shared, size)
        self.assertLessEqual(kept, size)
        self.assertGreater(removed, 0)
        self.assertEqual(sum(stage_cache.entry_bytes(entry) for entry in shared.iterdir()), kept)

    def test_corrupt_cache_descriptor_rebuilds(self):
        self.run_build()
        path = next((self.output / 'cache').glob('*/cache.json'))
        value = json.loads(path.read_text())
        value['result']['entry'] = 'incorrect'
        path.write_text(json.dumps(value))
        self.assertEqual(self.run_build()['cache_misses'], 1)

    def test_cache_identity_with_integer_keys_and_tuples_hits_after_reading_back(self):
        # Shader-struct buffers record their bindings by integer slot and as tuples, which JSON stores as
        # string keys and lists. The stored entry must still hit, and a different identity must still miss.
        identity = {'program': {'native_graph_records': {1: ('shared.luslh', 'EdgesData', True)},
                                'native_graph_layouts': {7: [[16, {'kind': 'struct'}], True]}}}
        result = {'artifact': 'artifact.txt', 'stage': 'compute', 'target': 'metal'}
        with tempfile.TemporaryDirectory() as directory:
            entry = Path(directory)
            contents = {'stage.json': build.encoded(result), 'reflection.json': b'{}\n',
                        'wrapper.slang': b'// wrapper\n', 'artifact.txt': b'artifact\n'}
            for name, data in contents.items():
                (entry / name).write_bytes(data)
            files = {name: build.digest(data) for name, data in contents.items()}
            (entry / 'cache.json').write_bytes(build.encoded({'identity': identity, 'files': files, 'result': result}))
            self.assertEqual(result, build.checked_cache(entry, identity))
            other = {'program': {'native_graph_records': {2: ('shared.luslh', 'EdgesData', True)}}}
            self.assertIsNone(build.checked_cache(entry, other))

    def test_corrupt_cache_inventory_rebuilds(self):
        self.run_build()
        path = next((self.output / 'cache').glob('*/cache.json'))
        for bad in ('{broken', json.dumps({'identity': None, 'files': [1]})):
            path.write_text(bad)
            self.assertEqual(self.run_build()['cache_misses'], 1)

    def test_corrupt_package_is_rejected(self):
        path = Path(self.run_build()['package'])
        (path / 'schemas.h').write_text('broken')
        with self.assertRaisesRegex(ToolingError, 'digest mismatch'):
            build.verify_package(path)

    def test_package_extra_file_and_symlink_are_rejected(self):
        path = Path(self.run_build()['package'])
        (path / 'extra').write_text('untracked')
        with self.assertRaisesRegex(ToolingError, 'inventory mismatch'):
            build.verify_package(path)
        (path / 'extra').unlink()
        data = (path / 'schemas.h').read_bytes()
        (path / 'schemas.h').unlink()
        elsewhere = self.root / 'external.h'
        elsewhere.write_bytes(data)
        (path / 'schemas.h').symlink_to(elsewhere)
        with self.assertRaises(ToolingError):
            build.verify_package(path)

    def test_cancel_before_and_after_compilation_preserves_previous_package(self):
        self.run_build()
        prior = self.pointer()
        with self.assertRaisesRegex(ToolingError, 'cancelled'):
            self.run_build(cancel=lambda: True)
        self.assertEqual(prior, self.pointer())
        (self.graph.parent / 'main_shaders/color.slang').write_text('// edit\n')
        cancelled = [False]
        self.after_compile = lambda: cancelled.__setitem__(0, True)
        with self.assertRaisesRegex(ToolingError, 'cancelled'):
            self.run_build(cancel=lambda: cancelled[0])
        self.assertEqual(prior, self.pointer())
        self.assertFalse(list(self.output.glob('.rg1-*')))

    def test_stale_source_preserves_previous_package(self):
        self.run_build()
        prior = self.pointer()
        source = self.graph.parent / 'main_shaders/color.slang'
        source.write_text('// initial edit\n')
        self.after_compile = lambda: source.write_text('// newer edit\n')
        with self.assertRaisesRegex(ToolingError, 'changed during build'):
            self.run_build()
        self.assertEqual(prior, self.pointer())

    def test_stale_tools_preserves_previous_package(self):
        self.run_build()
        prior = self.pointer()
        source = self.graph.parent / 'main_shaders/color.slang'
        source.write_text('// edit\n')
        previous_cache = {p.name for p in (self.output / 'cache').iterdir()}
        self.after_compile = lambda: self.compiler.write_text('changed tool')
        with self.assertRaisesRegex(ToolingError, 'toolchain changed'):
            self.run_build()
        self.assertEqual(prior, self.pointer())
        self.assertEqual({p.name for p in (self.output / 'cache').iterdir()}, previous_cache)

    def test_shader_failure_preserves_previous_package(self):
        self.run_build()
        prior = self.pointer()
        self.compiler.write_text('different tool')
        with patch.object(build, 'run_stage', side_effect=ToolingError('RenderGraphBuildShader', 'compile failed')):
            with self.assertRaises(ToolingError):
                self.run_build()
        self.assertEqual(prior, self.pointer())

    def test_shader_failure_describes_which_copy_of_each_named_source_the_compiler_read(self):
        # Issue 3548: a compiler failure that does not reproduce must show whether its input differed from the sources.
        named = 'main_shaders/color.slang'

        def fail_after(change):
            def run_stage(command, cancel):
                change(Path(command[command.index('--source') + 1]).parent / named)
                raise ToolingError('RenderGraphBuildShader',
                                   f'shader helper: Ludus shader build: {named}(3): error 20001: unexpected')
            return run_stage

        for change, compiler_copy in ((lambda path: path.write_text('changed'), 'compiler copy differs: 7 bytes'),
                                      (lambda path: path.unlink(), 'compiler copy unreadable')):
            with patch.object(build, 'run_stage', side_effect=fail_after(change)):
                with self.assertRaises(ToolingError) as raised:
                    self.run_build()
            [line] = raised.exception.staged_sources
            self.assertTrue(line.startswith(f'staged {named}: snapshot '), line)
            self.assertIn(compiler_copy, line)
            self.assertTrue(line.endswith('; origin same'), line)
            self.assertNotIn(str(self.manifest.parent), line)

    def test_staged_source_report_names_at_most_the_first_sources_in_the_output(self):
        source = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, source)
        snapshot = build.Snapshot(source)
        compiled = {}
        for index in range(build.MAX_STAGED_SOURCE_REPORTS + 1):
            relative = f'file{index}.slang'
            compiled[relative] = b'text'
            (source / relative).write_bytes(b'text')
            snapshot.generated.add(relative)
        output = ' '.join(f'file{index}.slang(1): error' for index in reversed(range(len(compiled))))
        lines = build.describe_staged_sources(output, compiled, source, snapshot)
        self.assertEqual([f'staged file{index}.slang' for index in reversed(range(1, len(compiled)))],
                         [line.split(':')[0] for line in lines])
        self.assertTrue(all(line.endswith('compiler copy same; origin generated') for line in lines), lines)

    def test_failed_report_write_cannot_activate(self):
        self.run_build()
        prior = self.pointer()
        self.edit(lambda v: v['techniques'][0]['recipes'][0].update(cull='None'))
        with patch.object(build, 'atomic', side_effect=OSError('disk full')):
            with self.assertRaises(OSError):
                self.run_build()
        self.assertEqual(prior, self.pointer())

    def test_concurrent_writer_is_busy(self):
        self.output.mkdir()
        with build.BuildTreeLock(self.output):
            with self.assertRaisesRegex(ToolingError, 'another CLI'):
                self.run_build()

    def test_untracked_compiler_dependency_is_rejected(self):
        self.invalid_dependency = True
        with self.assertRaisesRegex(ToolingError, 'uncaptured dependency'):
            self.run_build()
        self.assertFalse((self.output / 'current.json').exists())

    def test_layout_and_stage_link_failure_preserve_prior_output(self):
        self.run_build()
        prior = self.pointer()
        self.compiler.write_text('edit identity')
        self.invalid_layout = True
        with self.assertRaisesRegex(ToolingError, 'field identities/types'):
            self.run_build()
        self.assertEqual(prior, self.pointer())
        self.invalid_layout = False
        self.invalid_links = True
        self.compiler.write_text('edit again')
        with self.assertRaisesRegex(ToolingError, 'stage links mismatch'):
            self.run_build()
        self.assertEqual(prior, self.pointer())

    def test_more_than_32_programs_build_publish_and_reuse_the_cache(self):
        program_count = 40
        value = self.value()
        template = value['programs'][0]
        while len(value['programs']) < program_count:
            value['programs'].append({**template, 'id': f'Additional{len(value["programs"])}'})
        value['budgets'].update(programs=program_count, artifacts=program_count * len(value['profiles']))
        self.manifest.write_text(json.dumps(value))
        first = self.run_build()
        package = build.verify_package(Path(first['package']))
        self.assertEqual(program_count, package['counts']['programs'])
        self.assertEqual(program_count * len(value['profiles']), package['counts']['artifacts'])
        self.assertEqual(program_count, package['budgets']['programs'])
        self.calls.clear()
        second = self.run_build()
        self.assertEqual(first['generation'], second['generation'])
        self.assertEqual(0, second['cache_misses'])
        self.assertFalse(self.calls)

    def test_program_budget_has_no_fixed_ceiling_but_requires_a_positive_integer(self):
        for budget in (33, 1000, 2 ** 40):
            with self.subTest(budget=budget):
                value = self.value()
                value['budgets']['programs'] = budget
                build.validate_manifest(value)
        for budget in (0, -1, True, False, 33.5, '33', None):
            with self.subTest(budget=budget):
                value = self.value()
                value['budgets']['programs'] = budget
                with self.assertRaisesRegex(ToolingError, 'budget programs: positive integer required'):
                    build.validate_manifest(value)

    def test_program_growth_checks_the_authored_program_budget_before_compilation(self):
        self.run_build()
        previous = self.pointer()
        value = self.value()
        template = value['programs'][0]
        while len(value['programs']) < 33:
            value['programs'].append({**template, 'id': f'Additional{len(value["programs"])}'})
        value['budgets'].update(programs=32)
        self.manifest.write_text(json.dumps(value))
        self.calls.clear()
        with self.assertRaisesRegex(ToolingError, '33 exceeds authored budget 32; increase budgets.programs to at least 33'):
            self.run_build()
        self.assertFalse(self.calls)
        self.assertEqual(previous, self.pointer())

    def test_target_artifacts_and_pipelines_are_derived_not_authored(self):
        # Programs x profiles and recipes x profiles follow from the manifest. A legacy authored value
        # below either product is ignored instead of failing the build after programs were added.
        value = self.value()
        artifacts = len(value['programs']) * len(value['profiles'])
        value['budgets'].update(artifacts=max(1, artifacts - 1), pipelines=1)
        build.validate_manifest(value)
        del value['budgets']['artifacts'], value['budgets']['pipelines']
        build.validate_manifest(value)
        template = value['programs'][0]
        value['budgets']['programs'] = build.LIMITS['artifacts']
        while len(value['programs']) * len(value['profiles']) <= build.LIMITS['artifacts']:
            value['programs'].append({**template, 'id': f'Additional{len(value["programs"])}'})
        with self.assertRaisesRegex(ToolingError, f'over the supported {build.LIMITS["artifacts"]}; reuse compatible programs'):
            build.validate_manifest(value)

    def test_capacity_and_configuration_budgets_fail_before_compilation(self):
        for key in build.LIMITS:
            value = self.value()
            value['budgets'][key] = 0
            with self.assertRaises(ToolingError):
                build.validate_manifest(value)
        for key in build.AUTHORED_BUDGETS:
            value = self.value()
            del value['budgets'][key]
            with self.assertRaises(ToolingError):
                build.validate_manifest(value)
        self.edit(lambda v: v['budgets'].update(programs=1))
        with self.assertRaisesRegex(ToolingError, 'authored budget'):
            self.run_build()
        self.assertFalse(self.calls)

    def test_unreferenced_imported_configurations_do_not_spend_the_configuration_budget(self):
        rasterize = self.graph.with_name('rasterize.lurender.json')
        value = json.loads(rasterize.read_text())
        template = value['configurations'][0]
        while len(value['configurations']) < graph.MAX_CONFIGURATIONS:
            value['configurations'].append({**template, 'id': f'Unused{len(value["configurations"])}'})
        rasterize.write_text(json.dumps(value))
        package = build.verify_package(Path(self.run_build()['package']))
        self.assertEqual(2, package['counts']['graph_configurations'])

    def test_reachable_imported_configurations_do_not_spend_the_configuration_budget(self):
        value = json.loads(self.graph.read_text())
        value['configurations'].append({**value['configurations'][0], 'id': 'Second'})
        self.graph.write_text(json.dumps(value))
        self.edit(lambda v: v['budgets'].update(configurations=2))
        package = build.verify_package(Path(self.run_build()['package']))
        self.assertEqual(2, package['counts']['root_configurations'])
        self.assertEqual(3, package['counts']['graph_configurations'])

    def test_root_configurations_spend_the_configuration_budget(self):
        value = json.loads(self.graph.read_text())
        value['configurations'].append({**value['configurations'][0], 'id': 'Second'})
        self.graph.write_text(json.dumps(value))
        self.edit(lambda v: v['budgets'].update(configurations=1))
        with self.assertRaises(ToolingError) as caught:
            self.run_build()
        self.assertEqual('RenderGraphBuildCapacity', caught.exception.code)
        self.assertFalse(self.calls)

    def test_no_missing_or_unused_stage_programs(self):
        for change in (lambda v: v['techniques'][0].update(fragment='Missing'),
                       lambda v: v['techniques'][0].update(vertex='Color'),
                       lambda v: v['techniques'][0].update(configuration='Implicit'),
                       lambda v: v['programs'][0].update(output='Color')):
            value = self.value(); change(value)
            with self.assertRaises(ToolingError):
                build.validate_manifest(value)

    def test_registered_draft_callbacks_do_not_require_techniques_or_compile(self):
        program = {'id': 'DraftMiss', 'stage': 'miss', 'source': 'draft.slang',
                   'function': 'ShaderMain', 'input': 'Ray', 'output': 'Color', 'bindings': []}
        (self.graph.parent / 'draft.slang').write_text('// unfinished authoring draft')
        self.edit(lambda value: value['programs'].append(program))
        build.validate_manifest(self.value())
        result = self.run_build()
        self.assertEqual(result['cache_misses'], 6)
        self.assertEqual(len(self.calls), 6)
        self.assertTrue(all('unfinished authoring draft' not in code for _, _, code in self.calls))
        self.assertEqual(['DraftMiss'], result['inventory']['programs_without_artifacts'])

    def test_incomplete_pipeline_reports_missing_stages_instead_of_unused_programs(self):
        fixture = ROOT / 'tests/sdk_consumer/rg2/raytracing/main.lurender.json'
        value = json.loads(fixture.read_text())
        node = next(node for node in value['configurations'][0]['nodes'] if node['kind'] == 'RayTracingPipeline')
        node['shaders'] = [shader for shader in node['shaders'] if shader['stage'] != 'miss']
        self.graph.write_text(json.dumps(value))
        for shader in node['shaders']:
            program = {'id': shader['program'], 'stage': shader['stage'], 'source': shader['program'] + '.slang',
                       'function': 'ShaderMain', 'bindings': [],
                       'input': 'RayLaunch' if shader['stage'] == 'ray_generation' else 'RayHit',
                       'output': 'Ray' if shader['stage'] == 'ray_generation' else 'Color'}
            (self.graph.parent / program['source']).write_text('// unfinished callback')
            self.edit(lambda value: value['programs'].append(program))
        with self.assertRaises(ToolingError) as failure:
            self.run_build()
        self.assertEqual('RenderGraphIncompletePipeline', failure.exception.code)
        self.assertIn('miss', str(failure.exception))
        self.assertFalse(self.calls)

    def test_structs_resources_arrays_and_matrix_profiles_are_closed(self):
        for bad in ('Bool', 'Float4x4', 'Float4Array', 'Pointer', 'Texture2D'):
            value = self.value()
            value['schemas'][2]['fields'][0]['type'] = bad
            with self.assertRaises(ToolingError):
                build.validate_manifest(value)
        self.edit(lambda v: v['schemas'][0].update(id='class'))
        with self.assertRaises(ToolingError):
            self.run_build()

    def test_shader_include_escape_dynamic_import_and_recursion_fail(self):
        source = self.graph.parent / 'main_shaders/color.slang'
        for text in ('#include "../../external.slang"', '#include MACRO', 'import outside;', '#include "color.slang"'):
            source.write_text(text)
            with self.assertRaises(ToolingError):
                self.run_build()
        outside = self.root / 'external.slang'
        outside.write_text('external')
        link = source.with_name('external.slang'); link.symlink_to(outside)
        source.write_text('#include "external.slang"')
        with self.assertRaisesRegex(ToolingError, 'symlink escapes'):
            self.run_build()

    def test_graph_selecting_undeclared_technique_fails(self):
        self.edit(lambda v: (v['techniques'].pop(0), v['programs'].pop(1)))
        with self.assertRaisesRegex(ToolingError, 'undeclared technique') as caught:
            self.run_build()
        self.assertIn('DefaultStaticOpaque.ColorAndDepth', str(caught.exception))
        self.assertIn('main.lushader.json', str(caught.exception))
        self.assertIn('rasterize.lurender.json', str(caught.exception))
        self.assertFalse(self.calls)

    def test_duplicate_nonfinite_and_unknown_json_fields_fail(self):
        for raw in ('{"version":1,"version":1}', '{"version":NaN}', '{broken'):
            self.manifest.write_text(raw)
            with self.assertRaises(ToolingError):
                self.run_build()

    def test_software_ray_metal_rejects_native_resources_and_preserves_binding_gaps(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import verify_ray_compute_metal
        interface = {'entries': [{'binding': 0, 'kind': 'UniformBuffer'},
                                  {'binding': 6, 'kind': 'StorageReadWrite'}]}
        code = 'kernel void Main(constant float4* parameters [[buffer(0)]], device uint4* values [[buffer(6)]]) {}'
        self.assertEqual('Main', verify_ray_compute_metal(code, interface, False))
        with self.assertRaisesRegex(RuntimeError, 'binding differs'):
            verify_ray_compute_metal(code.replace('buffer(6)', 'buffer(5)'), interface, False)
        with self.assertRaisesRegex(RuntimeError, 'must not require native'):
            verify_ray_compute_metal('#include <metal_raytracing>\n' + code, interface, False)
        interface['entries'].append({'binding': 5, 'kind': 'RayScene'})
        with self.assertRaisesRegex(RuntimeError, 'must not require native'):
            verify_ray_compute_metal(code, interface, False)

    def test_native_ray_metal_keeps_every_query_out_of_line(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import isolate_metal_ray_queries
        # SPIRV-Cross's shape: every helper behind a force-inline line, bodies braced in the first column.
        helper = ('static inline __attribute__((always_inline))\n'
                  'uint Shade(uint value)\n{\n    return value * 2u;\n}\n\n'
                  'static inline __attribute__((always_inline))\n'
                  'uint TraceNative(float3 origin)\n{\n'
                  '    raytracing::intersection_query<raytracing::instancing, raytracing::triangle_data> query;\n'
                  '    return 0u;\n}\n\n')
        kernel = 'kernel void main0(uint3 id [[thread_position_in_grid]])\n{\n    uint hit = TraceNative(float3(0));\n}\n'
        isolated = isolate_metal_ray_queries(helper + kernel)
        self.assertEqual(isolated.count('__attribute__((noinline))\nuint TraceNative('), 1)
        self.assertEqual(isolated.count('static inline __attribute__((always_inline))\nuint Shade('), 1)
        self.assertEqual(isolate_metal_ray_queries(kernel), kernel)
        inlined = kernel.replace('    uint hit', '    raytracing::intersection_query<raytracing::instancing> query;\n    uint hit')
        with self.assertRaisesRegex(RuntimeError, 'inlined into the Metal kernel'):
            isolate_metal_ray_queries(helper + inlined)
        with self.assertRaisesRegex(RuntimeError, 'outside a translated function'):
            isolate_metal_ray_queries('raytracing::intersection_query<raytracing::instancing> query;\n' + kernel)
        with self.assertRaisesRegex(RuntimeError, 'not delimited'):
            isolate_metal_ray_queries(helper[:helper.rindex('}')])

    @staticmethod
    def spirv_functions(functions):
        """Encode (result id, OpName or None, function control) records as a minimal SPIR-V module."""
        import struct
        words = [0x07230203, 0x00010300, 0, 64, 0]
        for identity, name, _ in functions:
            if name is None:
                continue
            encoded = name.encode() + b'\0'
            encoded += b'\0' * ((-len(encoded)) % 4)
            name_words = struct.unpack('<' + 'I' * (len(encoded) // 4), encoded)
            words += [((2 + len(name_words)) << 16) | 5, identity, *name_words]
        for identity, _, control in functions:
            words += [(5 << 16) | 54, 1, identity, control, 63]
        return struct.pack('<' + 'I' * len(words), *words)

    @staticmethod
    def spirv_names(module):
        import struct
        words = struct.unpack('<' + 'I' * (len(module) // 4), module)
        names, offset = {}, 5
        while offset < len(words):
            count = words[offset] >> 16
            if words[offset] & 65535 == 5:
                names[words[offset + 1]] = struct.pack('<' + 'I' * (count - 2), *words[offset + 2:offset + count]).split(b'\0')[0].decode()
            offset += count
        return names

    def test_translated_metal_preserves_spirv_dontinline_controls(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import name_spirv_dontinline_functions, restore_spirv_metal_noinline
        module, names = name_spirv_dontinline_functions(self.spirv_functions([(2, 'TraceWave', 2), (3, 'Shade', 0)]))
        self.assertEqual(names, ['LudusNoinline2_TraceWave'])
        self.assertEqual(self.spirv_names(module), {2: 'LudusNoinline2_TraceWave', 3: 'Shade'})
        prefix = 'static inline __attribute__((always_inline))\n'
        code = prefix + 'uint LudusNoinline2_TraceWave(uint value)\n{\nreturn value;\n}\n'
        unrelated = prefix + 'uint Shade(uint value)\n{\nreturn value;\n}\n'
        result = restore_spirv_metal_noinline(code + unrelated, names)
        self.assertIn('__attribute__((noinline))\nuint LudusNoinline2_TraceWave(', result)
        self.assertIn(prefix + 'uint Shade(', result)
        with self.assertRaisesRegex(RuntimeError, 'missing or ambiguous'):
            restore_spirv_metal_noinline(unrelated, names)
        with self.assertRaisesRegex(RuntimeError, 'Malformed'):
            name_spirv_dontinline_functions(b'bad')

    def test_translated_metal_isolates_namespaced_and_repeated_dontinline_functions(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import name_spirv_dontinline_functions, restore_spirv_metal_noinline
        # Merged graph sources are module-qualified, and Slang emits some isolated routines twice
        # under one name; SPIRV-Cross would spell those StoreFgPhoton and StoreFgPhoton_1, or keep
        # one overloaded name. Unique names locate each copy, never the ordinary helper.
        module, names = name_spirv_dontinline_functions(self.spirv_functions([
            (7, 'GraphSource0.TryLoadShadingPoint', 2), (8, 'StoreFgPhoton', 2),
            (9, 'StoreFgPhoton', 2), (10, 'StoreFgPhoton', 0), (11, 'spv::__Reserved(f1;', 2)]))
        self.assertEqual(names, ['LudusNoinline11_spv_Reserved_f1', 'LudusNoinline7_GraphSource0_TryLoadShadingPoint',
                                 'LudusNoinline8_StoreFgPhoton', 'LudusNoinline9_StoreFgPhoton'])
        self.assertEqual(self.spirv_names(module)[10], 'StoreFgPhoton')
        prefix = 'static inline __attribute__((always_inline))\n'
        code = ''.join(prefix + f'void {name}(uint value)\n{{\n}}\n' for name in names)
        helper = prefix + 'void StoreFgPhoton(uint value)\n{\n}\n'
        result = restore_spirv_metal_noinline(code + helper, names)
        for name in names:
            self.assertEqual(result.count(f'__attribute__((noinline))\nvoid {name}('), 1)
        self.assertEqual(result.count(prefix + 'void StoreFgPhoton('), 1)
        self.assertEqual(result.count(prefix), 1)
        with self.assertRaisesRegex(RuntimeError, 'LudusNoinline8_StoreFgPhoton is missing or ambiguous'):
            restore_spirv_metal_noinline(code + prefix + 'void LudusNoinline8_StoreFgPhoton(uint value)\n{\n}\n', names)
        with self.assertRaisesRegex(RuntimeError, 'no name'):
            name_spirv_dontinline_functions(self.spirv_functions([(7, 'Shade', 2), (8, None, 2)]))

    def test_forward_metal_arrays_are_opt_in_and_independently_sized(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import metal_layouts
        interface = {'entries': [{'name': 'material', 'size': 48, 'offsets': {'Tint': 0, 'Lights': 16}}]}
        raw = {'parameters': [{'name': 'material', 'type': {'elementType': {'name': 'Material'}}}]}
        code = 'struct Material_0 { float4 Tint_0; array<float4, int(2)> Lights_0; };'
        with self.assertRaisesRegex(RuntimeError, 'scalar/vector'):
            metal_layouts(code, interface, raw)
        metal_layouts(code, interface, raw, allows_arrays=True)
        with self.assertRaisesRegex(RuntimeError, 'packing differs'):
            metal_layouts(code.replace('int(2)', 'int(3)'), interface, raw, allows_arrays=True)

    def test_malformed_members_report_explicit_schema_errors(self):
        for change in (lambda v: v.update(profiles=[{}]), lambda v: v['programs'][0].update(input={}),
                       lambda v: v['techniques'][0].update(vertex=[]), lambda v: v['programs'][1]['bindings'][0].update(schema=[])):
            value = self.value(); change(value)
            with self.assertRaises(ToolingError):
                build.validate_manifest(value)

    def test_metal_emitted_layout_and_reflection_must_agree(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import metal_layouts, varying_interface
        interface = {'entries': [{'name': 'material', 'size': 32, 'offsets': {'tint': 0, 'gain': 16}}]}
        raw = {'parameters': [{'name': 'material', 'type': {'elementType': {'name': 'Material'}}}]}
        code = 'struct Material_0 { float3 tint_0; float gain_0; };'
        metal_layouts(code, interface, raw)
        with self.assertRaisesRegex(RuntimeError, 'packing differs'):
            metal_layouts(code.replace('float3', 'float2'), interface, raw)
        with self.assertRaisesRegex(RuntimeError, 'scalar/vector'):
            metal_layouts(code.replace('float gain_0', 'int gain_0'), interface, raw)
        vector = {'kind': 'vector', 'elementCount': 4, 'elementType': {'scalarType': 'float32'}}
        point = {'result': {'type': {'kind': 'struct', 'fields': [
            {'type': vector, 'semanticName': 'SV_POSITION'},
            {'type': vector, 'semanticName': 'COLOR', 'binding': {'kind': 'varyingOutput', 'index': 0}}]}}}
        self.assertEqual(varying_interface(point, 'vertex'), [{'location': 0, 'type': 'Float4'}])

    def test_glsl_depth_fragment_can_drop_unused_varyings(self):
        import sys
        sys.path.insert(0, str(ROOT / 'cmake/shaders'))
        from compile_graph_stage import verify_glsl_links
        color = {'location': 0, 'type': 'Float4'}
        self.assertEqual(verify_glsl_links([color], [], 'fragment'), [])
        self.assertEqual(verify_glsl_links([color], [color], 'vertex'), [color])
        with self.assertRaisesRegex(RuntimeError, 'stage links differ'):
            verify_glsl_links([color], [], 'vertex')
        for emitted in ([{'location': 0, 'type': 'Float3'}],
                        [{'location': 1, 'type': 'Float4'}], [color, color]):
            with self.subTest(emitted=emitted), self.assertRaisesRegex(RuntimeError, 'stage links differ'):
                verify_glsl_links([color], emitted, 'fragment')

    def test_cancel_terminates_and_reaps_compiler_process_group(self):
        import sys
        with self.assertRaisesRegex(ToolingError, 'cancelled'):
            # Supply source metadata expected by the diagnostics mapper; the
            # interpreter process itself sleeps without launching a real tool.
            self.runner.stop()
            build.run_stage([sys.executable, '-c', 'import time; time.sleep(60)', '--source', str(self.graph)], lambda: True)

    def test_source_limits_and_output_root_guard(self):
        source = self.graph.parent / 'main_shaders/color.slang'
        source.write_bytes(b' ' * (build.MAX_FILE + 1))
        with self.assertRaisesRegex(ToolingError, 'byte limit'):
            self.run_build()
        source.write_text('')
        self.output = self.root
        with self.assertRaisesRegex(ToolingError, 'contain source root'):
            self.run_build()

    def test_sdk_helpers_have_their_own_file_limit(self):
        # Engine helpers (scene_shader.slang) outgrow an authored source's budget, which the
        # Editor mirrors; only sources captured as SDK helpers take MAX_HELPER_FILE.
        self.assertGreater(build.MAX_HELPER_FILE, build.MAX_FILE)
        helper = self.root / 'sdk_helper.slang'
        helper.write_bytes(b' ' * (build.MAX_FILE + 1))
        snapshot = build.Snapshot(self.manifest.parent)
        data = build.read(helper, build.MAX_HELPER_FILE)
        snapshot.capture('_ludus_ray/sdk_helper.slang', data, external=helper)
        snapshot.verify()
        with self.assertRaisesRegex(ToolingError, 'per-file limit'):
            build.Snapshot(self.manifest.parent).capture('authored.slang', data)
        oversized = b' ' * (build.MAX_HELPER_FILE + 1)
        with self.assertRaisesRegex(ToolingError, 'helper file limit'):
            build.Snapshot(self.manifest.parent).capture('_ludus_ray/large.slang', oversized, external=helper)

    def test_modules_lowered_from_lusl_have_their_own_byte_limit(self):
        # A LUSL source and the Slang it lowers to are one authored source: a package that fits
        # as Slang must still fit after its programs move to LUSL.
        snapshot = build.Snapshot(self.manifest.parent)
        chunk = b' ' * build.MAX_FILE
        for index in range(build.MAX_BYTES // build.MAX_FILE):
            snapshot.capture(f'authored{index}.lusl', chunk)
        self.assertEqual(build.MAX_BYTES, snapshot.total)
        for index in range(build.MAX_GENERATED_BYTES // build.MAX_FILE):
            snapshot.capture(f'authored{index}.lusl.slang', chunk, generated=True)
        self.assertEqual((build.MAX_BYTES, build.MAX_GENERATED_BYTES), (snapshot.total, snapshot.generated_total))
        captured = set(snapshot.files)
        with self.assertRaisesRegex(ToolingError, rf'extra.lusl.slang: generated source byte limit exceeded.*'
                                                  rf'\({build.MAX_GENERATED_BYTES}\).*Remove Unused Shaders'):
            snapshot.capture('extra.lusl.slang', b' ', generated=True)
        with self.assertRaisesRegex(ToolingError, 'extra.lusl: source byte limit exceeded'):
            snapshot.capture('extra.lusl', b' ')
        self.assertEqual(captured, set(snapshot.files))
        self.assertEqual((build.MAX_BYTES, build.MAX_GENERATED_BYTES), (snapshot.total, snapshot.generated_total))

    def add_shader_dependencies(self, program, count):
        source = self.manifest.parent / program['source']
        includes = []
        for index in range(count):
            dependency = source.with_name(f'{source.stem}_dependency{index}.slang')
            dependency.write_text('// independent captured dependency\n')
            includes.append(f'#include "{dependency.name}"\n')
        source.write_text(''.join(includes) + source.read_text())

    def test_independent_stage_closures_share_a_larger_package_snapshot(self):
        for program in self.value()['programs'][:2]:
            self.add_shader_dependencies(program, PREVIOUS_SNAPSHOT_FILE_LIMIT // 2)
        with patch.object(build, 'compile_program', wraps=build.compile_program) as compile_program:
            result = self.run_build()
        package = build.verify_package(Path(result['package']))
        self.assertGreater(len(package['provenance']), PREVIOUS_SNAPSHOT_FILE_LIMIT)
        self.assertLessEqual(len(package['provenance']), build.MAX_FILES)
        self.assertTrue(all(len(call.args[2]) + 1 <= PREVIOUS_SNAPSHOT_FILE_LIMIT
                            for call in compile_program.call_args_list))
        self.assertEqual(6, len(self.calls))

    def test_multilibrary_sized_build_crosses_former_source_and_artifact_limits(self):
        # Reproduce both screenshot counts using real capture, compilation orchestration,
        # publication and verification. The compiler fixture only replaces external tool IO.
        value = self.value()
        original = value['programs'][1]
        for index in range(67 - len(value['programs'])):
            program = {**original, 'id': f'LibraryColor{index}',
                       'source': f'main_shaders/library_color{index}.slang'}
            (self.manifest.parent / program['source']).write_text(
                (self.manifest.parent / original['source']).read_text())
            value['programs'].append(program)
        value['budgets']['programs'] = len(value['programs'])
        self.manifest.write_bytes(build.encoded(value))
        for program in value['programs'][:2]:
            self.add_shader_dependencies(program, 32)
        (self.helper / 'visibility_buffer.slang').write_text('// SDK helper\n')
        result = self.run_build()
        package = build.verify_package(Path(result['package']))
        self.assertEqual(134, package['counts']['artifacts'])
        self.assertGreaterEqual(len(package['provenance']), 132)
        self.assertEqual(len(package['provenance']), len(list((Path(result['package']) / 'sources').rglob('*.*'))))
        self.assertEqual(0, self.run_build()['cache_misses'])

    def test_large_inventory_verification_uses_its_own_bound(self):
        # Integrity metadata has its own encoded bound; it is not an authored shader file.
        stage = self.root / 'inventory'
        stage.mkdir()
        inventory = {}
        for index in range(1200):
            relative = f'programs/{index:04d}/' + 'a' * 64 + '.txt'
            path = stage / relative
            path.parent.mkdir(parents=True)
            path.write_bytes(b'artifact')
            inventory[relative] = build.digest(b'artifact')
        descriptor = build.encoded({'version': build.VERSION})
        (stage / 'package.json').write_bytes(descriptor)
        inventory['package.json'] = build.digest(descriptor)
        encoded = build.encoded(inventory)
        self.assertGreater(len(encoded), build.MAX_FILE)
        self.assertLessEqual(len(encoded), build.MAX_PACKAGE_INDEX_BYTES)
        (stage / 'integrity.json').write_bytes(encoded)
        generation = self.root / build.identity(inventory)
        stage.rename(generation)
        self.assertEqual({'version': build.VERSION}, build.verify_package(generation))

    def test_aggregate_byte_limit_still_preserves_publication(self):
        self.run_build()
        prior = self.pointer()
        self.calls.clear()
        program = self.value()['programs'][0]
        self.add_shader_dependencies(program, build.MAX_BYTES // build.MAX_FILE)
        source = self.manifest.parent / program['source']
        for dependency in source.parent.glob(source.stem + '_dependency*.slang'):
            dependency.write_bytes(b' ' * build.MAX_FILE)
        with self.assertRaisesRegex(ToolingError, 'source byte limit exceeded') as caught:
            self.run_build()
        self.assertEqual('RenderGraphBuildCapacity', caught.exception.code)
        self.assertIn(f'more than one build snapshot holds ({build.MAX_BYTES})', str(caught.exception))
        self.assertIn('Remove Unused Shaders', str(caught.exception))
        self.assertEqual(prior, self.pointer())
        self.assertFalse(self.calls)

    def test_aggregate_file_limit_still_preserves_publication(self):
        self.run_build()
        prior = self.pointer()
        self.calls.clear()
        for program in self.value()['programs'][:2]:
            self.add_shader_dependencies(program, build.MAX_FILES // 2)
        with self.assertRaisesRegex(ToolingError, rf'the most one build snapshot holds \({build.MAX_FILES}\)') as caught:
            self.run_build()
        self.assertEqual('RenderGraphBuildCapacity', caught.exception.code)
        self.assertIn(f'already reads {build.MAX_FILES} manifest and shader files', str(caught.exception))
        self.assertIn('Remove Unused Shaders', str(caught.exception))
        self.assertEqual(prior, self.pointer())
        self.assertFalse(self.calls)

    def test_cli_build_and_verify_use_shared_backend(self):
        from contextlib import redirect_stdout
        import io
        args = ['--json', 'render-graph', 'build', str(self.manifest), str(self.output),
                '--helper', str(self.helper), '--compiler', str(self.compiler)]
        with redirect_stdout(io.StringIO()) as stream:
            self.assertEqual(main(args), 0)
        report = json.loads(stream.getvalue())['build']
        with redirect_stdout(io.StringIO()) as stream:
            self.assertEqual(main(['--json', 'render-graph', 'verify-package', report['package']]), 0)
        self.assertEqual(json.loads(stream.getvalue())['package']['stage'], 'RG1')

    def test_template_never_overwrites_existing_sources(self):
        prior = self.manifest.read_bytes()
        with self.assertRaises(ToolingError):
            build.new_build_sources(self.graph)
        self.assertEqual(prior, self.manifest.read_bytes())


class AtomicReplaceTests(unittest.TestCase):
    def test_a_short_refusal_is_waited_out(self):
        replace = os.replace
        refusals = [PermissionError(13, 'Access is denied'), PermissionError(13, 'Access is denied')]

        def refuse_twice(source, destination):
            if refusals:
                raise refusals.pop()
            replace(source, destination)

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'saved.json'
            path.write_bytes(b'before')
            with patch.object(build, 'REPLACE_RETRY_SECONDS', 30.0), patch('os.replace', side_effect=refuse_twice):
                build.atomic(path, b'after')
            self.assertEqual(path.read_bytes(), b'after')
            self.assertEqual([item.name for item in Path(directory).iterdir()], ['saved.json'])

    def test_a_lasting_refusal_is_reported_and_keeps_the_file(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'saved.json'
            path.write_bytes(b'before')
            with patch.object(build, 'REPLACE_RETRY_SECONDS', 0.05), \
                    patch('os.replace', side_effect=PermissionError(13, 'Access is denied')) as replace:
                with self.assertRaises(PermissionError):
                    build.atomic(path, b'after')
            self.assertGreater(replace.call_count, 1)
            self.assertEqual(path.read_bytes(), b'before')
            self.assertEqual([item.name for item in Path(directory).iterdir()], ['saved.json'])


@unittest.skipUnless(os.environ.get('LUDUS_RG1_SLANG'), 'set LUDUS_RG1_SLANG for pinned compiler acceptance')
class CompilerAcceptance(unittest.TestCase):
    def test_real_metal_debug_request_preserves_the_ordinary_artifact(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            options = self._compiler_options(root)
            manifest = build.new_build_sources(graph.new_workspace(root / 'source'), profiles=('metal',))
            output = root / 'build'
            ordinary = build.build_package(manifest, output, **options)
            debug = build.build_package(manifest, output, shader_debug=True, **options)
            restored = build.build_package(manifest, output, **options)
            self.assertEqual(ordinary['generation'], restored['generation'])
            self.assertNotEqual(ordinary['generation'], debug['generation'])
            self.assertEqual(0, restored['cache_misses'])
            for report, level in ((ordinary, 'none'), (debug, 'standard')):
                for program in build.verify_package(Path(report['package']))['programs']:
                    self.assertEqual({'debug_information': level, 'optimization': 'default'},
                                     program['descriptor']['compiler_options'])

    def test_shared_masked_coverage_invalidates_both_fragment_stages(self):
        fixtures = ROOT / 'tests/sdk_consumer/rg2'
        profiles = os.environ.get('LUDUS_RG1_TARGETS', 'metal,wgsl').split(',')
        shared_source = (fixtures / 'masked_coverage.slang').read_text()
        coverage_test = 'value.PositionMesh.x < mask.Threshold'
        self.assertIn(coverage_test, shared_source)
        changed_source = shared_source.replace(coverage_test, 'value.PositionMesh.x > mask.Threshold')
        broken_source = shared_source.replace('mask.Threshold', 'mask.UnknownThreshold')
        broken_line = next(line for line, value in enumerate(broken_source.splitlines(), 1)
                           if 'mask.UnknownThreshold' in value)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            options = self._compiler_options(root)
            for fixture in ('masked_color', 'masked_depth'):
                with self.subTest(fixture=fixture):
                    source = root / fixture
                    shutil.copytree(fixtures / fixture, source)
                    template = (source / 'main.lushader.json.in').read_text()
                    manifest = source / 'main.lushader.json'
                    manifest.write_text(template.replace('@RG2_TEST_PROFILES@', json.dumps(profiles)))
                    coverage = source / 'main_shaders/coverage.slang'
                    coverage.write_text(shared_source)
                    output = root / (fixture + '-build')

                    first = build.build_package(manifest, output, **options)
                    warm = build.build_package(manifest, output, **options)
                    self.assertEqual(first['generation'], warm['generation'])
                    self.assertEqual(0, warm['cache_misses'])
                    routed = 'DefaultStaticMasked.' + ('ColorAndDepth' if fixture == 'masked_color' else 'DepthOnly')
                    for report, compiled in ((first, 3 * len(profiles)), (warm, 0)):
                        inventory = report['inventory']
                        self.assertEqual((1, 2, 1, compiled, 2 * len(profiles)), tuple(inventory['counts'][name] for name in (
                            'authored_choices', 'techniques', 'unrouted_techniques', 'compiled', 'recipe_keys')))
                        self.assertEqual(routed, inventory['choices'][0]['technique'])
                        self.assertTrue(all(artifact['bytes'] > 0 for artifact in inventory['artifacts']))
                        self.assertEqual(compiled, sum('compile_seconds' in a for a in inventory['artifacts']))

                    coverage.write_text(changed_source)
                    edited = build.build_package(manifest, output, **options)
                    self.assertEqual(len(profiles), edited['cache_hits'])
                    self.assertEqual(2 * len(profiles), edited['cache_misses'])
                    before = build.verify_package(Path(first['package']))
                    after = build.verify_package(Path(edited['package']))
                    keys = {(entry['id'], entry['profile']): entry['key'] for entry in before['programs']}
                    descriptors = {(entry['id'], entry['profile']): entry['descriptor'] for entry in before['programs']}
                    charged = {a['key'] for a in edited['inventory']['artifacts'] if 'compile_seconds' in a}
                    for entry in after['programs']:
                        self.assertEqual(entry['id'] == 'Geometry',
                                         entry['key'] == keys[entry['id'], entry['profile']])
                        self.assertEqual(entry['id'] != 'Geometry', entry['key'] in charged)
                        # A coverage edit keeps the reflected uniform layout and stage links.
                        for field in ('layouts', 'links'):
                            self.assertEqual(descriptors[entry['id'], entry['profile']].get(field), entry['descriptor'].get(field))

                    pointer = (output / 'current.json').read_bytes()
                    coverage.write_text(broken_source)
                    with self.assertRaises(ToolingError) as caught:
                        build.build_package(manifest, output, **options)
                    location = caught.exception.location
                    self.assertIsNotNone(location)
                    self.assertEqual('main_shaders/coverage.slang', location['source'])
                    self.assertEqual(broken_line, location['line'])
                    self.assertEqual(pointer, (output / 'current.json').read_bytes())

    def _compiler_options(self, root):
        helper = Path(os.environ['LUDUS_RG1_HELPER']) if os.environ.get('LUDUS_RG1_HELPER') else root / 'sdk'
        if not os.environ.get('LUDUS_RG1_HELPER'):
            helper.mkdir()
            for name in build.HELPERS:
                shutil.copy(ROOT / ('config' if name.endswith('.json') else 'cmake/shaders') / name, helper / name)
        return dict(helper=helper, compiler=os.environ['LUDUS_RG1_SLANG'], validator=os.environ.get('LUDUS_RG1_VALIDATOR'),
                    spirv_cross=os.environ.get('LUDUS_RG1_CROSS'))

    def test_real_target_entries_layouts_determinism_and_generated_cpp(self):
        profiles = os.environ.get('LUDUS_RG1_TARGETS', 'metal,wgsl').split(',')
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            options = self._compiler_options(temp)
            root = graph.new_workspace(temp / 'source')
            manifest = build.new_build_sources(root, profiles=profiles)
            first = build.build_package(manifest, temp / 'one', **options)
            second = build.build_package(manifest, temp / 'two', **options)
            self.assertEqual(first['generation'], second['generation'])
            warm = build.build_package(manifest, temp / 'one', **options)
            self.assertEqual(warm['cache_misses'], 0)
            # A real compiler error maps through the helper's prefixed report to its source line.
            color = root.parent / 'main_shaders/color.slang'
            broken = color.read_text().replace('material.tint', 'undefinedTint')
            color.write_text(broken)
            with self.assertRaises(ToolingError) as caught:
                build.build_package(manifest, temp / 'broken', **options)
            line, text = next((i, text) for i, text in enumerate(broken.splitlines(), 1) if 'undefinedTint' in text)
            # The helper maps Slang's caret to the token's one-based column and length.
            self.assertEqual({'source': 'main_shaders/color.slang', 'line': line,
                              'column': text.index('undefinedTint') + 1, 'length': len('undefinedTint')},
                             caught.exception.location)
            self.assertNotIn(str(temp.resolve()), caught.exception.message)
            self.assertNotIn(str(temp), caught.exception.message)
            color.write_text(broken.replace('undefinedTint', 'material.tint'))
            package = build.verify_package(Path(first['package']))
            self.assertEqual(package['counts']['artifacts'], 3 * len(profiles))
            for program in package['programs']:
                self.assertTrue(program['descriptor']['entry'])
                if program['id'] == 'Color':
                    layout = program['descriptor']['layouts'][0]
                    self.assertEqual(layout['fields'][1]['offset'], 16 if program['profile'] == 'metal' else 12)
            # Compile and execute generated SDK packers with the caller's pinned
            # native compiler when available; reject short outputs without writes.
            if os.environ.get('LUDUS_RG1_CXX'):
                import subprocess
                source = temp / 'pack.cpp'
                labels = [f"Pack_Color_{p}_material" for p in profiles]
                source.write_text('#include "schemas.h"\nusing namespace ludus;\nusing namespace ludus::render_graph_generated;\n'
                                  'int main() { Material m{}; m.tint[0]=1; m.gain=2; foundation::uint8 bytes[32]{};\n' +
                                  '\n'.join(f'if ({label}(m, bytes, 1) || bytes[0] != 0 || !{label}(m, bytes, 32)) return 1;' for label in labels) + '\nreturn 0; }\n')
                subprocess.run([os.environ['LUDUS_RG1_CXX'], '-std=c++23', '-fno-exceptions', '-Wall', '-Wextra', '-Werror',
                                '-I' + str(ROOT / 'modules/foundation/base/include'), '-I' + first['package'],
                                str(source), '-o', str(temp / 'pack')], check=True)
                subprocess.run([str(temp / 'pack')], check=True)


class InstalledToolsTests(unittest.TestCase):
    """Exercise the host launcher and the SDK's smaller set of graph modules."""

    def test_relocated_cli_and_native_job_golden_cases(self):
        import subprocess
        import sys
        from test_render_graph_bindings import FIXTURE, stage_project

        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name) / "project"
        fixture = json.loads(FIXTURE.read_text())
        policy = fixture["bindings"]
        stage_project(root, fixture)

        # CI installs ludus on PATH for the host package suite. A source-only
        # run can also use the module without changing the working directory.
        launcher = shutil.which("ludus")
        command = [launcher] if launcher else [sys.executable, "-m", "ludus_tools"]
        # A redirected console may not represent the project's Unicode paths.
        env = dict(os.environ, PYTHONNOUSERSITE="1", PYTHONIOENCODING="ascii")
        env.pop("PYTHONPATH", None)
        if not launcher:
            env["PYTHONPATH"] = str(ROOT / "scripts/python")

        def run(action, *arguments, data=None, status=0):
            result = subprocess.run([*command, "--json", "render-graph", action, "--project", str(root),
                                     *arguments], cwd=root.parent, env=env, input=data, capture_output=True)
            self.assertEqual(result.returncode, status, (result.stdout, result.stderr))
            return json.loads(result.stdout)

        self.assertEqual(run("save-bindings", data=json.dumps(policy).encode())["bindings"], policy)
        described = run("describe-bindings")["bindings"]
        self.assertEqual((described["present"], described["document"], described["error"]), (True, policy, None))
        self.assertIn("graphs/Common 共用/main.lurender.json", [item["root"] for item in described["candidates"]])
        original = (root / "ludus.rendering.json").read_bytes()
        root = root.rename(root.with_name("relocated project"))
        def arguments(row):
            kind = "world" if "world" in row else "scene"
            args = ["--" + kind, row[kind]]
            if "request" in row:
                args.extend(["--graph", row["request"]])
            if "select" in row:
                args.extend(["--configuration", row["select"]])
            return kind, args

        for row in fixture["cases"]:
            with self.subTest(row=row):
                kind, args = arguments(row)
                if "error" in row:
                    error = run("resolve", *args, status=1)["error"]
                    self.assertEqual(error["location"]["field"], row["error"])
                    self.assertIn("Choose", error["message"])
                else:
                    answer = run("resolve", *args)["bindings"]
                    for field in ("graph", "configuration", "allowed"):
                        self.assertEqual(answer[field], row[field])
                    self.assertEqual(answer["target"], {kind: row[kind]})
                    self.assertEqual(answer["root"], policy["graphs"].get(row["graph"]))
        (root / "meter.luau").write_text("error('resolution must never run this script')")
        (root / "ludus.render-scripts.json").write_text(json.dumps(fixture["scripts"]))
        for row in fixture["script_cases"]:
            with self.subTest(row=row):
                _, args = arguments(row)
                if "error" in row:
                    error = run("resolve-scripts", *args, status=1)["error"]
                    self.assertEqual(error["location"]["field"], row["error"])
                else:
                    answer = run("resolve-scripts", *args)["bindings"]
                    self.assertEqual(answer["scripts"]["version"], 1)
                    self.assertEqual(answer["scripts"]["invocations"], row["invocations"])
                    self.assertEqual(run("resolve-scripts", *args)["bindings"], answer)
        self.assertEqual((root / "ludus.rendering.json").read_bytes(), original)

    def test_relocated_render_variables(self):
        import subprocess
        import sys
        from test_render_variables import stage, resolve
        from ludus_tools import render_variable_header

        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name) / "project"
        draft = stage(root)
        launcher = shutil.which("ludus")
        command = [launcher] if launcher else [sys.executable, "-m", "ludus_tools"]
        env = dict(os.environ, PYTHONNOUSERSITE="1", PYTHONIOENCODING="ascii", PYTHONOPTIMIZE="1")
        env.pop("PYTHONPATH", None)
        if not launcher:
            env["PYTHONPATH"] = str(ROOT / "scripts/python")

        def run(action, *args, data=None, status=0):
            result = subprocess.run([*command, "--json", "render-graph", action, "--project", str(root), *args],
                                    cwd=root.parent, env=env, input=data, capture_output=True)
            self.assertEqual(result.returncode, status, (result.stdout, result.stderr))
            return json.loads(result.stdout)

        selected = ("--world", "slit.world.json", "--configuration", "Default")
        sidecar = "ludus.render-scripts.json"
        preview = run("save-scripts", data=json.dumps(draft).encode())["document"]
        self.assertFalse((root / sidecar).exists())
        applied = run("save-scripts", "--apply", data=json.dumps(preview).encode())["document"]
        self.assertEqual(preview, applied)
        header = render_variable_header.generate(resolve(root))
        root = root.rename(root.with_name("moved project"))
        self.assertEqual(run("compile-variables", *selected)["header"], header)
        applied["variables"][0]["name"] = "Renamed"
        run("save-scripts", "--apply", data=json.dumps(applied).encode())
        self.assertEqual(run("compile-variables", *selected)["header"], header)
        original = (root / sidecar).read_bytes()
        for changes in ({"type": "Float64"}, {"scope": "Graph"}, {"default": 1e100}, {"readers": []}):
            with self.subTest(changes=changes), patch.dict(applied["variables"][0], changes):
                error = run("save-scripts", "--apply", data=json.dumps(applied).encode(), status=1)["error"]
                self.assertEqual(error["code"], "RenderGraphScript")
                self.assertEqual((root / sidecar).read_bytes(), original)
        reader, writer, _ = applied["attachments"]
        with patch.dict(writer, targets=[{"world": "third.world.json"}]):
            error = run("save-scripts", "--apply", data=json.dumps(applied).encode(), status=1)["error"]
            self.assertIn("missing active input", error["message"])
        with (patch.dict(applied["variables"][0], writer="gallery", readers=["producer"]),
              patch.dict(reader["bindings"][0], access="Write"),
              patch.dict(writer["bindings"][0], access="Read")):
            error = run("save-scripts", "--apply", data=json.dumps(applied).encode(), status=1)["error"]
            self.assertIn("cyclic", error["message"])
        self.assertEqual((root / sidecar).read_bytes(), original)
        source = root / "owner.cpp"
        source.write_text(source.read_text().replace("Collection", "Stale"))
        self.assertIn("variables", run("resolve-scripts", *selected)["bindings"]["scripts"])
        self.assertIn("save-scripts", run("compile-variables", *selected, status=1)["error"]["message"])

    def test_installed_modules_import_without_the_source_tree(self):
        # A module-level import of an uninstalled module (render_graph_layout) only failed in the
        # batch's installed-SDK consumers; integration PRs do not run them.
        import re
        import subprocess
        import sys
        listing = re.search(r'install\(FILES (scripts/python/ludus_tools/__init__\.py.*?)\s+DESTINATION '
                            r'"\$\{CMAKE_INSTALL_LIBDIR\}/cmake/Ludus/render_graph/ludus_tools"\)',
                            (ROOT / 'CMakeLists.txt').read_text(), re.DOTALL)
        self.assertIsNotNone(listing, 'CMakeLists.txt no longer installs ludus_tools for render graphs')
        with tempfile.TemporaryDirectory() as temporary:
            package = Path(temporary) / 'ludus_tools'
            package.mkdir()
            for name in listing.group(1).split():
                shutil.copy(ROOT / name, package)
            # build.py's own imports, resolved against only the installed copy (-E -s also drop
            # PYTHONPATH and user site-packages, which may hold the full ludus_tools).
            probe = ('import sys; sys.path.insert(0, sys.argv[1]); '
                     'from ludus_tools import render_graph_build, render_graph_execution, render_graph_bindings, render_graph_scripts, render_variable_header, render_callbacks; '
                     'modules = (render_graph_bindings, render_graph_build, render_graph_scripts, render_variable_header, render_callbacks); '
                     'sys.exit(0 if all(m.__file__.startswith(sys.argv[1]) for m in modules) else 1)')
            result = subprocess.run([sys.executable, '-O', '-E', '-s', '-c', probe, temporary],
                                    capture_output=True, text=True, check=False)
            self.assertEqual(0, result.returncode, result.stderr)


if __name__ == '__main__':
    unittest.main()
