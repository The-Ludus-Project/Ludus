"""Copied templates upgrade by exact content, without replacing authored shader edits."""
import hashlib
import json
import shutil
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph
from ludus_tools import render_graph_template_update as upgrade
from ludus_tools.errors import ToolingError


class RestirTemplateUpdateTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name) / 'graph'
        graph.new_workspace(self.root, output='offscreen', renderer_static=True,
                            profiles=('metal', 'wgsl'), template='restir-di')
        self.manifest = self.root / 'main.lushader.json'
        self.initial = self.root / 'main_shaders/initial.lusl'
        self.helper = self.initial.with_name('initial_emitter_sampling.luslh')
        self.updated = self.initial.read_bytes()
        self.previous = (Path(__file__).with_name('fixtures') / 'restir_initial_v1.slang').read_bytes()
        self.assertEqual(hashlib.sha256(self.previous).hexdigest(), upgrade.RESTIR_INITIAL_V1_SHA256)
        self.initial.write_bytes(self.previous)
        self.helper.unlink()
        self.reservoir_helper = self.initial.with_name('initial_reservoir.luslh')
        self.reservoir_helper.unlink()
        self.provider = self.initial.with_name('standard_emitter_proposal.luslh')
        self.provider.unlink()
        self.binding = self.initial.with_name('initial_candidate_proposal.luslh')
        self.binding.unlink()

    def test_preview_apply_backup_and_idempotence(self):
        before = self.manifest.read_bytes()
        result = upgrade.update_restir_sampling(self.manifest)
        self.assertFalse(result['applied'])
        self.assertEqual(self.initial.read_bytes(), self.previous)
        self.assertFalse(self.helper.exists())
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertTrue(result['applied'])
        self.assertEqual(self.initial.read_bytes(), self.updated)
        self.assertTrue(self.helper.exists())
        self.assertTrue(self.reservoir_helper.exists())
        self.assertEqual((Path(result['backup']) / 'main_shaders/initial.lusl').read_bytes(), self.previous)
        self.assertEqual(self.manifest.read_bytes(), before)
        self.assertFalse(upgrade.update_restir_sampling(self.manifest, apply=True)['updates'])

    def test_previous_batched_callback_upgrades_with_its_complete_helper_closure(self):
        previous = (Path(__file__).with_name('fixtures') / 'restir_initial_v2.slang').read_bytes()
        self.assertEqual(hashlib.sha256(previous).hexdigest(), upgrade.RESTIR_INITIAL_V2_SHA256)
        self.initial.write_bytes(previous)
        older_backup = self.root / 'out/template-updates/restir-initial-sampling-v2/main_shaders/initial.slang'
        older_backup.parent.mkdir(parents=True)
        older_backup.write_bytes(self.previous)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertTrue(result['applied'])
        self.assertEqual(self.initial.read_bytes(), self.updated)
        self.assertTrue(self.helper.exists())
        self.assertTrue(self.reservoir_helper.exists())
        self.assertEqual(older_backup.read_bytes(), self.previous)
        self.reservoir_helper.write_bytes(b'// authored initial reservoir helper')
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(self.reservoir_helper.read_bytes(), b'// authored initial reservoir helper')

    def test_unbraced_callback_gains_its_block_beside_an_older_backup(self):
        block = (b'    {\n        GenerateInitialReservoir(', b'inout inoutQueries);\n    }\n')
        braced = self.read_fixture('restir_initial_v4.lusl')
        self.assertEqual([braced.count(part) for part in block], [1, 1])
        previous = braced.replace(block[0], b'        GenerateInitialReservoir(').replace(
            block[1], b'inout inoutQueries);\n')
        self.assertEqual(hashlib.sha256(previous).hexdigest(), upgrade.RESTIR_INITIAL_V3_SHA256)
        # A package that already took the previous upgrade keeps that backup of its first callback.
        older_backup = self.root / 'out/template-updates/restir-initial-sampling-v5/main_shaders/initial.lusl'
        older_backup.parent.mkdir(parents=True)
        older_backup.write_bytes(self.previous)
        self.initial.write_bytes(previous)
        preview = upgrade.update_restir_sampling(self.manifest)
        self.assertIn('main_shaders/initial.lusl', preview['updates'])
        self.assertEqual(preview['custom_sources_preserved'], [])
        self.assertEqual(self.initial.read_bytes(), previous)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(self.initial.read_bytes(), self.updated)
        self.assertEqual((Path(result['backup']) / 'main_shaders/initial.lusl').read_bytes(), previous)
        self.assertEqual(older_backup.read_bytes(), self.previous)

    def test_sources_from_before_named_arguments_upgrade_together(self):
        shipped = {self.initial: ('restir_initial_v4.lusl', (upgrade.RESTIR_INITIAL_V4_SHA256,)),
                   self.helper: ('restir_initial_emitter_sampling_v3.luslh', upgrade.RESTIR_ALIAS_HELPER_SHA256),
                   self.reservoir_helper: ('restir_initial_reservoir_v2.luslh', upgrade.RESTIR_INITIAL_RESERVOIR_SHA256),
                   self.provider: ('restir_standard_emitter_proposal_v1.luslh', upgrade.RESTIR_STANDARD_PROPOSAL_SHA256),
                   self.initial.with_name(upgrade.RESTIR_EMITTER_SAMPLING): (
                       'restir_emitter_sampling_v1.luslh', upgrade.RESTIR_EMITTER_SAMPLING_SHA256)}
        for path, (fixture, revisions) in shipped.items():
            path.write_bytes(self.read_fixture(fixture))
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), revisions[-1])
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        for path, (fixture, _) in shipped.items():
            self.assertIn(f'main_shaders/{path.name}', result['updates'])
            self.assertEqual((Path(result['backup']) / 'main_shaders' / path.name).read_bytes(), self.read_fixture(fixture))
            self.assertNotIn(b'inoutQueries', path.read_bytes())
        self.assertFalse(upgrade.update_restir_sampling(self.manifest, apply=True)['updates'])

    def test_an_edited_emitter_sampling_mode_is_left_to_the_argument_migration(self):
        edited = self.read_fixture('restir_emitter_sampling_v1.luslh') + b'// authored mode\n'
        emitter = self.initial.with_name(upgrade.RESTIR_EMITTER_SAMPLING)
        emitter.write_bytes(edited)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertTrue(result['applied'])
        self.assertNotIn(f'main_shaders/{emitter.name}', result['updates'])
        self.assertEqual(emitter.read_bytes(), edited)

    @staticmethod
    def read_fixture(name):
        return (Path(__file__).with_name('fixtures') / name).read_bytes()

    def test_custom_callback_and_conflicting_helper_are_preserved(self):
        custom = self.previous + b'// authored change\n'
        self.initial.write_bytes(custom)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(result['custom_sources_preserved'], ['main_shaders/initial.lusl'])
        self.assertEqual(self.initial.read_bytes(), custom)
        self.initial.write_bytes(self.previous)
        self.helper.write_bytes(b'// authored helper\n')
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(self.initial.read_bytes(), self.previous)
        self.assertEqual(self.helper.read_bytes(), b'// authored helper\n')

    def test_write_failure_rolls_back_new_helper_and_preserves_original(self):
        with patch.object(upgrade.build, 'atomic', side_effect=OSError('injected publication failure')):
            with self.assertRaises(OSError):
                upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertFalse(self.helper.exists())
        self.assertFalse(self.reservoir_helper.exists())
        self.assertFalse(self.provider.exists())
        self.assertFalse(self.binding.exists())
        self.assertEqual(self.initial.read_bytes(), self.previous)

    def test_editor_save_lock_and_escaping_sources_are_rejected(self):
        lock = self.root / '.ludus-editor-render-graph.lock'
        lock.write_text('active editor save')
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(self.initial.read_bytes(), self.previous)
        lock.unlink()
        data = json.loads(self.manifest.read_text())
        next(p for p in data['programs'] if p['stage'] == 'closest_hit')['source'] = '../outside.slang'
        self.manifest.write_text(json.dumps(data))
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)

    def test_current_callback_repairs_missing_helper_but_preserves_modified_helper(self):
        self.initial.write_bytes(self.updated)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(result['updates'], ['main_shaders/initial_candidate_proposal.luslh',
                                             'main_shaders/initial_emitter_sampling.luslh',
                                             'main_shaders/initial_reservoir.luslh',
                                             'main_shaders/standard_emitter_proposal.luslh'])
        self.assertTrue(self.helper.exists())
        self.assertTrue(self.reservoir_helper.exists())
        self.assertTrue(self.provider.exists())
        self.assertTrue(self.binding.exists())
        self.helper.write_text('// custom helper')
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(self.helper.read_text(), '// custom helper')

    def test_shipped_alias_helper_upgrades_by_exact_content_with_backup(self):
        alias = (Path(__file__).with_name('fixtures') / 'restir_initial_emitter_alias.slang').read_bytes()
        self.assertEqual(hashlib.sha256(alias).hexdigest(), upgrade.RESTIR_ALIAS_HELPER_SHA256[0])
        self.check_alias_upgrade(alias)

    def test_shipped_alias_helper_with_uniform_sampling_names_upgrades(self):
        alias = (Path(__file__).with_name('fixtures') / 'restir_initial_emitter_alias.slang').read_bytes()
        alias = alias.replace(b'SampleSceneRandom(queries)', b'SampleUniformFloat01(queries)')
        alias = alias.replace(b'SampleSceneRandom(queries, 0u, emitterCount)', b'SampleUniformUInt(queries, 0u, emitterCount)')
        self.assertEqual(hashlib.sha256(alias).hexdigest(), upgrade.RESTIR_ALIAS_HELPER_SHA256[1])
        self.check_alias_upgrade(alias)

    def test_previous_initial_reservoir_gains_the_proposal_binding(self):
        # A package created before the binding: current callback and alias helper, previous reservoir helper.
        previous = (Path(__file__).with_name('fixtures') / 'restir_initial_reservoir_v1.luslh').read_bytes()
        self.assertEqual(hashlib.sha256(previous).hexdigest(), upgrade.RESTIR_INITIAL_RESERVOIR_SHA256[0])
        graph.new_workspace(self.root.with_name('current'), output='offscreen', renderer_static=True,
                            profiles=('metal', 'wgsl'), template='restir-di')
        current = self.root.with_name('current') / 'main_shaders'
        self.initial.write_bytes(self.updated)
        self.helper.write_bytes((current / self.helper.name).read_bytes())
        self.reservoir_helper.write_bytes(previous)
        preview = upgrade.update_restir_sampling(self.manifest)
        self.assertEqual(preview['updates'], ['main_shaders/initial_candidate_proposal.luslh',
                                              'main_shaders/initial_reservoir.luslh',
                                              'main_shaders/standard_emitter_proposal.luslh'])
        self.assertEqual(self.reservoir_helper.read_bytes(), previous)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual((Path(result['backup']) / 'main_shaders' / self.reservoir_helper.name).read_bytes(), previous)
        for path in (self.reservoir_helper, self.provider, self.binding):
            self.assertEqual(path.read_bytes(), (current / path.name).read_bytes())
        self.assertFalse(upgrade.update_restir_sampling(self.manifest, apply=True)['updates'])

    def test_existing_proposal_binding_keeps_the_project_provider(self):
        self.initial.write_bytes(self.updated)
        authored = b'#include "authored.luslh"\n#define INITIAL_CANDIDATE_PROPOSAL Authored\n'
        self.binding.write_bytes(authored)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertNotIn('main_shaders/initial_candidate_proposal.luslh', result['updates'])
        self.assertEqual(self.binding.read_bytes(), authored)
        # The engine's default provider is replaced only by exact shipped content.
        self.provider.write_bytes(b'// edited default provider\n')
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual(self.provider.read_bytes(), b'// edited default provider\n')

    def check_alias_upgrade(self, alias):
        self.initial.write_bytes(self.updated)
        self.helper.write_bytes(alias)
        preview = upgrade.update_restir_sampling(self.manifest)
        self.assertIn('main_shaders/initial_emitter_sampling.luslh', preview['updates'])
        self.assertEqual(self.helper.read_bytes(), alias)
        result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertEqual((Path(result['backup']) / 'main_shaders' / self.helper.name).read_bytes(), alias)
        self.assertIn(b'EvaluatePreparedCategoricalPmf', self.helper.read_bytes())
        self.assertFalse(upgrade.update_restir_sampling(self.manifest, apply=True)['updates'])

    def test_nested_backup_symlink_cannot_write_outside_package(self):
        backup = self.root / 'out/template-updates/restir-initial-sampling-v7'
        backup.mkdir(parents=True)
        outside = Path(self.directory.name) / 'outside'
        outside.mkdir()
        (backup / 'main_shaders').symlink_to(outside, target_is_directory=True)
        with self.assertRaises(ToolingError):
            upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertFalse((outside / 'initial.lusl').exists())
        self.assertEqual(self.initial.read_bytes(), self.previous)

    def test_installed_template_closure_can_upgrade_copied_source(self):
        # Match the installed SDK's tools/ludus_tools + tools/templates layout.
        installed = Path(self.directory.name) / 'sdk/tools'
        module = installed / 'ludus_tools/render_graph_templates.py'
        module.parent.mkdir(parents=True)
        module.touch()
        source = Path(upgrade.templates.__file__).resolve().parents[3] / 'modules/graphics/renderer/render_graphs/restir_di'
        shutil.copytree(source, installed / 'templates/restir_di')
        with patch.object(upgrade.templates, '__file__', str(module)):
            result = upgrade.update_restir_sampling(self.manifest, apply=True)
        self.assertTrue(result['applied'])
        self.assertEqual(self.initial.read_bytes(), self.updated)
        self.assertTrue(self.helper.exists())
        self.assertTrue(self.reservoir_helper.exists())
        self.assertTrue(self.binding.exists())

    def test_failed_exclusive_publication_leaves_no_partial_helper(self):
        target = self.root / 'new.slang'
        with patch.object(upgrade.os, 'link', side_effect=OSError('injected publication failure')):
            with self.assertRaises(OSError):
                upgrade.publish_new(target, b'complete shader bytes')
        self.assertFalse(target.exists())
        self.assertEqual(list(self.root.glob('.template-update-*')), [])
        target.write_bytes(b'authored')
        with self.assertRaises(FileExistsError):
            upgrade.publish_new(target, b'replacement')
        self.assertEqual(target.read_bytes(), b'authored')
