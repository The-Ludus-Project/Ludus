"""Keep the published S5 exercise and installed S7 door fixture in agreement."""
import json
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import qualify


LAUNCHER = qualify.ROOT / 'scripts/script-qualification'
RELEASE = qualify.ROOT / 'out/install/linux-clang-release'


class Checkpoints(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def test_independent_projects_share_everything_except_the_door_threshold(self):
        original = self.root / 'sample'
        qualify.copy_sample(original)
        (original / 'CMakeUserPresets.json').write_text('local settings')
        (original / '.ludus').mkdir()
        (original / '.ludus/local.json').write_text('private settings')
        setup = original / 'CMakePresets.json'
        setup.write_text(setup.read_text() + '\n')
        with patch.object(qualify, 'SAMPLE', original):
            for name, threshold in [('three', 3), ('two', 2)]:
                stage = self.root / name
                qualify.prepare_checkpoint(stage, name)
                self.assertEqual((stage / setup.name).read_bytes(), setup.read_bytes())
                self.assertFalse((stage / 'CMakeUserPresets.json').exists())
                self.assertFalse((stage / '.ludus').exists())
                value, rule = qualify.door_rule(stage)
                self.assertEqual((rule['id'], rule['threshold']), ('0000000000000030', threshold))
                rule['threshold'] = 2
                self.assertEqual(value, qualify.document(original / qualify.GRAPH))
                package = qualify.behavior_workspace.cook.package(stage / 'behaviors/package.json')
                self.assertEqual([entry.get('graph') for entry in package
                                  if int(entry['asset'], 16) == qualify.DOOR_SEQUENCE_ASSET], ['encounter.json'])

        def inventory(root):
            return {path.relative_to(root): qualify.digest(path) for path in root.rglob('*') if path.is_file()}
        two = inventory(self.root / 'two')
        three = inventory(self.root / 'three')
        self.assertNotEqual(two.pop(qualify.GRAPH), three.pop(qualify.GRAPH))
        self.assertEqual(two, three)

    def test_published_examples_match_the_fixture_and_cook(self):
        guide = (qualify.ROOT / 'docs/architecture/behavior-s5.md').read_text(encoding='utf-8')
        for name, threshold in qualify.CHECKPOINTS.items():
            stage = self.root / name
            qualify.prepare_checkpoint(stage, name)
            graph, rule = qualify.door_rule(stage)
            lowered, _ = qualify.behavior_graph.lower(graph, 'Event')
            self.assertIn(f'if state.Interactions >= {threshold} and not state.OpenRequested then', lowered)
            self.assertIn(rule['id'], guide)
            row = next(line for line in guide.splitlines() if line.startswith(f'| `{name}` |'))
            tick = qualify.DOOR_WHY['accepted' if name == 'two' else 'repaired']['journey'][0]['tick']
            self.assertIn(f'Checkpoint {name} PASS: opened at tick {tick} after {threshold} fresh presses.', row)
        self.assertEqual(re.findall(r'"\$player" --trace (\d+)', guide), [qualify.HELD, qualify.PRESSED_AGAIN])
        self.assertIn('Behavior cook failed: integer out of range', guide)

    def test_restarting_never_overwrites_an_existing_project(self):
        output = qualify.ROOT / 'out'
        output.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=output) as directory:
            stage = Path(directory) / 'checkpoint'
            command = [sys.executable, str(LAUNCHER), '--prepare-only', '--output', stage, '--checkpoint']
            subprocess.run([*command, 'two'], check=True, capture_output=True)
            saved = stage / qualify.GRAPH
            saved.write_text('reader draft')
            result = subprocess.run([*command, 'three'], text=True, capture_output=True, check=False)
            self.assertEqual(result.returncode, 1)
            self.assertIn('preserve existing edits', result.stderr)
            self.assertEqual(saved.read_text(), 'reader draft')

    def test_saved_graph_must_match_the_selected_checkpoint_even_under_optimization(self):
        stage = self.root / 'door'
        qualify.prepare_checkpoint(stage, 'three')
        graph = stage / qualify.GRAPH
        saved = graph.read_bytes()
        qualify.prepare_checkpoint(self.root / 'copy', 'three', graph)
        self.assertEqual(graph.read_bytes(), saved)
        command = [sys.executable, '-O', '-c',
                   'from pathlib import Path; import sys, qualify; '
                   'qualify.prepare_checkpoint(Path(sys.argv[1]), "three", qualify.SAMPLE / qualify.GRAPH)',
                   self.root / 'wrong']
        result = subprocess.run(command, cwd=Path(qualify.__file__).parent, text=True, capture_output=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Checkpoint three expects', result.stderr)
        self.assertRaisesRegex(ValueError, 'Checkpoint two expects', qualify.prepare_checkpoint,
                               self.root / 'wrong', 'two', graph)

    def test_failed_edit_uses_the_cooker_diagnostic(self):
        stage = self.root / 'invalid'
        qualify.prepare_checkpoint(stage, 'two')
        value, rule = qualify.door_rule(stage)
        rule['threshold'] = 11
        (stage / qualify.GRAPH).write_text(json.dumps(value))
        with self.assertRaisesRegex(ValueError, 'integer out of range'):
            qualify.behavior_workspace.cook.package(stage / 'behaviors/package.json')

    def test_missing_behavior_and_missing_host_tools_have_a_repair(self):
        manifest = self.root / 'share/Ludus/LudusSdkManifest.json'
        manifest.parent.mkdir(parents=True)
        components = ['GameApi', 'GameHost', 'FoundationParsingJson']
        for missing in ("SDK lacks required components: ['Behavior']", 'Behavior SDK cook modules missing'):
            manifest.write_text(json.dumps(dict(name='Ludus', version='0.1.0', target_triple='x86_64-linux-gnu',
                                                sdk_variant='test', build_flavor='Release', components=components)))
            result = subprocess.run([sys.executable, '-O', str(LAUNCHER), '--checkpoint', 'three',
                                     '--output', 'out/checkpoint-test', '--sdk', str(self.root)],
                                    cwd=qualify.ROOT, capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 1)
            self.assertIn(missing, result.stderr)
            self.assertIn('--sdk', result.stderr)
            components.append('Behavior')

    def test_hold_does_not_count_and_wrong_package_is_rejected(self):
        rows = [[1, 0, 1, 0, 0, 0], [2, 0, 2, 0, 0, 0]]

        def check(frames, key='current'):
            value = {'package': key, 'trace': {'frames': len(frames), 'decisions': rows}}
            qualify.check_checkpoint_trace(json.dumps(value), frames, 'current', 3)
        check(qualify.HELD)
        with self.assertRaises(ValueError):
            check(qualify.HELD, 'stale')
        with self.assertRaises(ValueError):
            check(qualify.PRESSED_AGAIN)
        rows.append([3, 0, 3, 1, 200, 0])
        check(qualify.PRESSED_AGAIN)
        with self.assertRaises(ValueError):
            check(qualify.HELD)

    @unittest.skipUnless((RELEASE / 'share/Ludus/behavior/profile.json').is_file(),
                         'requires the S7 installed Behavior Release SDK')
    def test_installed_release_from_each_checkpoint(self):
        # The S7 lane installs this SDK before discovery. Start with the edited version.
        with tempfile.TemporaryDirectory(dir=qualify.ROOT / 'out') as directory:
            for name in ('three', 'two'):
                stage = Path(directory) / name
                output = Path(directory) / (name + '-release')
                subprocess.run([sys.executable, str(LAUNCHER), '--checkpoint', name,
                                '--prepare-only', '--output', stage], check=True)
                subprocess.run([sys.executable, str(LAUNCHER), '--checkpoint', name, '--sdk', RELEASE,
                                '--saved-graph', stage / qualify.GRAPH, '--output', output], check=True)
                run = output / qualify.document(output / 'current.json')['run']
                evidence = qualify.document(run / 'evidence.json')
                self.assertEqual(evidence['checkpoint']['name'], name)
                self.assertEqual(evidence['release']['archive_sha256'], qualify.digest(run / 'scripted-game-release.zip'))
                self.assertEqual(evidence['release']['executions'][1]['replay']['package'],
                                 evidence['checkpoint']['package'])


if __name__ == '__main__':
    unittest.main()
