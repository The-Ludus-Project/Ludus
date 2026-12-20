"""Qualification evidence must reject fabricated outcomes or profile/target drift."""
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import play_capture
import qualify


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.profile = qualify.profile(qualify.ROOT / 'config/behavior_qualification.json')
        self.target = {'os': 'Linux', 'arch': 'x86_64', 'pointer_bits': 64}
        cases = []
        for name in qualify.CASES:
            ready = 0 if name.endswith('.dormant') else 100 if name.endswith('.encounter') else 1
            cases.append({'name': name, 'ready': ready, 'dormant': 1100 - ready,
                          'commands': 300 * ready if name.endswith('.operation') else 3 * ready if name.endswith('.encounter') else 0,
                          'interactions': 100 * ready if name.endswith(('.scalar', '.encounter')) else 0,
                          'opened': ready if name.endswith('.encounter') else 0, 'entity_checks': ready * 300,
                          'aligned_requests': 0, 'aligned_requested_bytes': 0, 'boundary_live_max_bytes': 0,
                          'vm_batch_peak_max_bytes': 64 if name == 'luau.transient' else 0,
                          'batches_above_boundaries': 300 if name == 'luau.transient' else 0, 'ledger_checked_batches': 0,
                          'collector_steps': 900 if name == 'luau.transient' else 0,
                          'batches_with_collection': 200 if name == 'luau.transient' else 0,
                          'collector_step_max_ns': 40 if name == 'luau.transient' else 0,
                          'collector_batch_p99_ns': 50 if name == 'luau.transient' else 0,
                          'collector_batch_max_ns': 60 if name == 'luau.transient' else 0,
                          'samples_ns': list(range(300)), 'p50_ns': 149, 'p95_ns': 284, 'p99_ns': 296, 'worst_ns': 299})
        self.value = {'version': 1, 'instrumented': False, 'target': self.target, 'samples': 300, 'warmup': 30,
                      'active': 100, 'inactive': 1000, 'contract': 'a' * 64, 'package': 'b' * 64, 'cases': cases,
                      'equivalence': True, 'live_after_close': 0}

    def test_complete_evidence_and_counting_pair(self):
        qualify.measurements(self.value, self.profile, False, self.target)
        counting = copy.deepcopy(self.value)
        counting['instrumented'] = True
        for case in counting['cases']:
            case['ledger_checked_batches'] = 300
        counting['cases'][1]['aligned_requests'] = 10
        counting['cases'][1]['aligned_requested_bytes'] = 160
        qualify.measurements(counting, self.profile, True, self.target)
        qualify.paired(self.value, counting)

    def test_missing_duplicate_unknown_and_wrong_target_rejected(self):
        variants = []
        value = copy.deepcopy(self.value); value['cases'].pop(); variants.append(value)
        value = copy.deepcopy(self.value); value['cases'][1] = value['cases'][0]; variants.append(value)
        value = copy.deepcopy(self.value); value['cases'][0]['name'] = 'managed.encounter'; variants.append(value)
        value = copy.deepcopy(self.value); value['target'] = {'os': 'Linux', 'arch': 'arm64', 'pointer_bits': 64}; variants.append(value)
        for value in variants:
            with self.subTest(value=value['target']), self.assertRaises(ValueError):
                qualify.measurements(value, self.profile, False, self.target)

    def test_samples_percentiles_semantics_and_retirement_rejected(self):
        for name, change in [('p99_ns', 1), ('samples_ns', [1]), ('commands', 1), ('aligned_requests', 1),
                             ('boundary_live_max_bytes', self.profile['heap_limit_bytes'] + 1)]:
            value = copy.deepcopy(self.value); value['cases'][0][name] = change
            with self.subTest(name=name), self.assertRaises(ValueError):
                qualify.measurements(value, self.profile, False, self.target)
        value = copy.deepcopy(self.value); value['live_after_close'] = 1
        with self.assertRaises(ValueError): qualify.measurements(value, self.profile, False, self.target)
        value = copy.deepcopy(self.value); value['cases'][-1]['entity_checks'] = 1
        with self.assertRaises(ValueError): qualify.measurements(value, self.profile, False, self.target)

    def test_batch_peak_and_ledger_rejected_when_inconsistent(self):
        transient = qualify.CASES.index('luau.transient')
        for index, name, change in [(transient, 'batches_above_boundaries', 0), (transient, 'vm_batch_peak_max_bytes', 0),
                                    (0, 'vm_batch_peak_max_bytes', 8), (1, 'ledger_checked_batches', 300),
                                    (transient, 'vm_batch_peak_max_bytes', self.profile['heap_limit_bytes'] + 1)]:
            value = copy.deepcopy(self.value); value['cases'][index][name] = change
            with self.subTest(name=name, index=index), self.assertRaises(ValueError):
                qualify.measurements(value, self.profile, False, self.target)
        counting = copy.deepcopy(self.value); counting['instrumented'] = True
        with self.assertRaises(ValueError):
            qualify.measurements(counting, self.profile, True, self.target)
        # Luau paces its collector by elapsed time, so the counting run's byte figures may differ from the timed run's.
        counting = copy.deepcopy(self.value)
        counting['cases'][transient]['vm_batch_peak_max_bytes'] += 1
        counting['cases'][transient]['boundary_live_max_bytes'] += 1
        qualify.paired(self.value, counting)

    def test_collector_pauses_rejected_when_inconsistent(self):
        transient = qualify.CASES.index('luau.transient')
        native = qualify.CASES.index('native.encounter')
        dormant = qualify.CASES.index('luau.dormant')
        for index, name, change in [(transient, 'collector_steps', 0), (transient, 'batches_with_collection', 301),
                                    (transient, 'collector_step_max_ns', 61), (transient, 'collector_batch_max_ns', 300),
                                    (transient, 'collector_batch_p99_ns', 61), (native, 'collector_steps', 1),
                                    (dormant, 'collector_steps', 1), (0, 'collector_batch_max_ns', 1)]:
            value = copy.deepcopy(self.value); value['cases'][index][name] = change
            with self.subTest(name=name, index=index), self.assertRaises(ValueError):
                qualify.measurements(value, self.profile, False, self.target)
        # Luau paces its collector by elapsed time, so steps and pauses may differ between the timed and counting runs.
        counting = copy.deepcopy(self.value)
        counting['cases'][transient]['collector_steps'] += 1
        counting['cases'][transient]['collector_batch_max_ns'] = 70
        qualify.paired(self.value, counting)

    def test_counting_mismatch_and_duplicate_json_rejected(self):
        counting = copy.deepcopy(self.value); counting['cases'][1]['entity_checks'] += 1
        with self.assertRaises(ValueError): qualify.paired(self.value, counting)
        with self.assertRaises(ValueError): qualify.parse('{"version":1,"version":1}')
        with self.assertRaises(ValueError): qualify.parse('{"value":NaN}')

    def test_cook_pointer_rejects_path_and_schema_drift(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            valid = {'version': 1, 'key': 'a' * 64, 'directory': 'a' * 64}
            (root / 'current.json').write_text(json.dumps(valid))
            self.assertEqual(qualify.cook_pointer(root), 'a' * 64)
            for key, value in [('directory', '../outside'), ('version', True), ('key', '../outside')]:
                broken = dict(valid); broken[key] = value
                (root / 'current.json').write_text(json.dumps(broken))
                with self.subTest(key=key), self.assertRaises(ValueError):
                    qualify.cook_pointer(root)

    def test_profile_rejects_fictional_capacity_or_product_budget(self):
        for name, value in [('active_encounters', True), ('samples', 0), ('inactive_encounters', 10000),
                            ('timing_policy', 'mandatory-game-budget'), ('unqualified', [])]:
            changed = copy.deepcopy(self.profile); changed[name] = value
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / 'profile.json'; path.write_text(json.dumps(changed))
                with self.subTest(name=name), self.assertRaises(ValueError): qualify.profile(path)


def why_section(package, consistent, request_evidence=True):
    """Build a why section from the reviewed answers of a package, as the replay prints it."""
    cases = []
    for index, name in enumerate(qualify.DOOR_WHY_CASES):
        answer = qualify.DOOR_WHY[package][name]
        if answer is None:
            cases.append({'name': name, 'run': False})
            continue
        item = {'name': name, 'run': True, 'execution': 4 + index, 'nearest': copy.deepcopy(answer[0]),
                'earliest': copy.deepcopy(answer[1]), 'consistent': consistent[index]}
        if answer[0]['decision'] == 'rejected':
            item['rejection'] = qualify.DOOR_REJECTION
        cases.append(item)
    return {'question_tick': 7, 'request_evidence': request_evidence, 'cases': cases}


class DoorReplayTests(unittest.TestCase):
    """Door replay reports must agree with their own divergences and with the fixture bounds."""

    def setUp(self):
        self.passed = {'threshold': 3, 'journey_ticks': 14, 'checkpoint_tick': 6, 'journey': {'first_divergent_tick': 0},
                       'restored': {'first_divergent_tick': 0},
                       'matrix': {'seeded': True, 'max_events': 4, 'sequences': 120, 'failures': 0, 'shortest': [],
                                  'divergence': {'first_divergent_tick': 0}},
                       'why': why_section('repaired', (True, True, True)), 'passed': True}
        missed = {'first_divergent_tick': 7, 'input': 'press',
                  'expected': {'interactions': 3, 'commands': 1, 'door_open': True},
                  'observed': {'interactions': 3, 'commands': 0, 'door_open': False}}
        self.narrow = copy.deepcopy(self.passed)
        self.narrow.update({'journey': copy.deepcopy(missed), 'restored': copy.deepcopy(missed), 'passed': False})
        self.narrow['matrix'].update({'failures': 90, 'shortest': ['press'], 'divergence': dict(missed, first_divergent_tick=1)})
        self.narrow['why'] = why_section('narrow', (False, True, False))
        self.player = copy.deepcopy(self.passed)
        self.player['why'] = why_section('player', (True, True, True))
        # A replay target without request evidence, such as a player that publishes no door request.
        self.unrecorded = copy.deepcopy(self.passed)
        self.unrecorded['why'] = why_section('repaired', (True, True, True), request_evidence=False)
        quiesced = self.unrecorded['why']['cases'][1]
        quiesced['nearest'] = qualify.explained('unrecorded', 7, 2)
        self.unrecorded['why']['cases'][2] = {'name': 'rejected', 'run': False}
        self.manifest = {'source_revision': 'f' * 40}
        self.instances = {'threshold': 3, 'label': 'Door', 'ids': [1, 2], 'rows': 5, 'checkpoint_row': 3,
                          'uninterrupted': {'first_divergent_row': 0}, 'restored': {'first_divergent_row': 0}, 'passed': True}
        missed_instance = {'first_divergent_row': 4, 'target': 1, 'instance': 1, 'own_target': True,
                           'expected': {'interactions': 3, 'commands': 1, 'door_open': True},
                           'observed': {'interactions': 3, 'commands': 0, 'door_open': False}}
        self.narrow_instances = dict(self.instances, uninterrupted=missed_instance, restored=copy.deepcopy(missed_instance),
                                     passed=False)

    def test_passed_and_diverged_reports_accepted(self):
        qualify.door_report(self.passed, 3)
        qualify.door_report(self.narrow, 3)
        early = copy.deepcopy(self.passed)
        opened = {'first_divergent_tick': 5, 'input': 'press', 'expected': {'interactions': 2, 'commands': 0, 'door_open': False},
                  'observed': {'interactions': 2, 'commands': 1, 'door_open': True}}
        early.update({'journey': opened, 'restored': copy.deepcopy(opened), 'passed': False})
        early['matrix'].update({'seeded': False, 'sequences': 0})
        early['why'] = why_section('accepted', (False, False, False))
        qualify.door_report(early, 3)
        qualify.door_report(self.player, 3)
        qualify.door_report(self.unrecorded, 3)

    def test_fabricated_verdicts_and_corpus_rejected(self):
        variants = []
        value = copy.deepcopy(self.narrow); value['passed'] = True; variants.append(value)
        value = copy.deepcopy(self.passed); value['matrix']['sequences'] = 119; variants.append(value)
        value = copy.deepcopy(self.passed); value['matrix']['seeded'] = False; variants.append(value)
        value = copy.deepcopy(self.narrow); value['matrix']['shortest'] = []; variants.append(value)
        value = copy.deepcopy(self.narrow); value['matrix']['shortest'] = ['release']; variants.append(value)
        value = copy.deepcopy(self.narrow); value['journey']['observed'] = value['journey']['expected']; variants.append(value)
        value = copy.deepcopy(self.narrow); value['journey']['input'] = 'jump'; variants.append(value)
        value = copy.deepcopy(self.passed); value['journey_ticks'] = 13; variants.append(value)
        value = copy.deepcopy(self.passed); value['extra'] = 1; variants.append(value)
        for index, value in enumerate(variants):
            with self.subTest(index=index), self.assertRaises(ValueError):
                qualify.door_report(value, 3)
        with self.assertRaises(ValueError):
            qualify.door_report(self.passed, 2)

    def test_provider_and_player_envelopes_checked(self):
        provider = {'version': 1, 'asset': 256, 'report': self.passed, 'instances': self.instances, 'live_after_close': 0}
        qualify.provider_replay(json.dumps(provider), 3)
        for key, change in [('asset', 257), ('live_after_close', 64), ('instances', None)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                qualify.provider_replay(json.dumps(dict(provider, **{key: change})), 3)
        player = {'version': 1, 'identity': 'f' * 40 + '|Release', 'package': 'c' * 64, 'generations': 129, 'report': self.player,
                  'instances': self.instances, 'single_door_checkpoint_restored': True}
        qualify.player_replay(json.dumps(player), 3, self.manifest, 'c' * 64)
        for key, change in [('identity', 'e' * 40 + '|Release'), ('package', 'd' * 64), ('generations', 126),
                            ('report', self.unrecorded), ('instances', dict(self.instances, ids=[1, 1])),
                            ('single_door_checkpoint_restored', False)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                qualify.player_replay(json.dumps(dict(player, **{key: change})), 3, self.manifest, 'c' * 64)

    def test_instance_reports_checked(self):
        qualify.instance_report(self.instances, 3)
        qualify.instance_report(self.narrow_instances, 3)
        foreign = copy.deepcopy(self.narrow_instances)
        foreign['uninterrupted'].update({'own_target': False, 'target': 2, 'instance': 2,
                                         'observed': foreign['uninterrupted']['expected']})
        qualify.instance_report(foreign, 3)
        variants = []
        value = copy.deepcopy(self.narrow_instances); value['passed'] = True; variants.append(value)
        value = copy.deepcopy(self.instances); value['ids'] = [1, 1]; variants.append(value)
        value = copy.deepcopy(self.instances); value['label'] = 'Door 2'; variants.append(value)
        value = copy.deepcopy(self.instances); value['checkpoint_row'] = 2; variants.append(value)
        value = copy.deepcopy(self.narrow_instances); value['restored']['observed'] = value['restored']['expected']; variants.append(value)
        value = copy.deepcopy(self.narrow_instances); value['restored']['instance'] = 3; variants.append(value)
        value = copy.deepcopy(foreign); value['uninterrupted']['instance'] = 1; variants.append(value)
        value = copy.deepcopy(self.narrow_instances); value['uninterrupted']['first_divergent_row'] = 6; variants.append(value)
        for index, value in enumerate(variants):
            with self.subTest(index=index), self.assertRaises(ValueError):
                qualify.instance_report(value, 3)
        with self.assertRaises(ValueError):
            qualify.instance_report(self.instances, 2)

    def test_why_answers_match_reviewed_tables(self):
        self.assertEqual([item['case'] for item in qualify.explain_door(self.passed, 'repaired', None, None)], ['quiesced', 'rejected'])
        self.assertEqual(len(qualify.explain_door(self.narrow, 'narrow', None, None)), 3)
        player = qualify.explain_door(self.player, 'player', None, None)
        self.assertEqual([item['nearest']['decision'] for item in player], ['below-threshold', 'rejected'])
        self.assertIsNone(player[1]['rule'])
        for report, package in [(self.passed, 'narrow'), (self.narrow, 'repaired'), (self.unrecorded, 'player')]:
            with self.subTest(package=package), self.assertRaises(ValueError):
                qualify.explain_door(report, package, None, None)

    def test_fabricated_why_answers_rejected(self):
        def case(value, name):
            return next(item for item in value['why']['cases'] if item['name'] == name)
        variants = []
        value = copy.deepcopy(self.passed); case(value, 'quiesced')['consistent'] = False; variants.append(value)
        value = copy.deepcopy(self.passed); del case(value, 'rejected')['rejection']; variants.append(value)
        value = copy.deepcopy(self.passed); case(value, 'rejected')['rejection'] = 'InvalidEntity'; variants.append(value)
        value = copy.deepcopy(self.passed); value['why']['request_evidence'] = False; variants.append(value)
        value = copy.deepcopy(self.unrecorded); value['why']['request_evidence'] = True; variants.append(value)
        value = copy.deepcopy(self.passed); case(value, 'quiesced')['earliest']['tick'] = 8; variants.append(value)
        value = copy.deepcopy(self.passed); case(value, 'quiesced')['earliest']['decision'] = 'undetermined'; variants.append(value)
        value = copy.deepcopy(self.passed); case(value, 'journey')['earliest'] = case(value, 'quiesced')['earliest']; variants.append(value)
        value = copy.deepcopy(self.player); case(value, 'rejected')['nearest'] = case(value, 'journey')['nearest']; variants.append(value)
        value = copy.deepcopy(self.passed); value['why']['cases'].pop(); variants.append(value)
        value = copy.deepcopy(self.passed); value['why']['question_tick'] = 5; variants.append(value)
        for index, value in enumerate(variants):
            with self.subTest(index=index), self.assertRaises(ValueError):
                qualify.door_report(value, 3)



class PlayCaptureTests(unittest.TestCase):
    """Capture checks on the trace that the scripted-game debug module returns for three presses."""

    def setUp(self):
        self.trace = {'version': 1, 'action': 'trace', 'provider': 'luau', 'session': '0000000000000003',
                      'package': 'a' * 64, 'execution': '0000000000000001', 'restored': False, 'pending': False,
                      'initial': {'tick': 0, 'interactions': [0, 0], 'applied': [0, 0]}, 'last_frame': 4, 'dropped': 0,
                      'events': [['interact', 1, 1], ['decision', 1, 0, 1, 0, 0, 0],
                                 ['interact', 2, 1], ['decision', 2, 0, 2, 0, 0, 0],
                                 ['interact', 3, 1], ['decision', 3, 0, 3, 1, 200, 0]]}
        self.capture = play_capture.make_capture(self.trace, qualify.CAPTURE_EXPECTED,
                                                 {'interaction': 3, 'asset': play_capture.DOOR_ASSET, 'line': 21})

    def test_complete_capture_is_accepted(self):
        self.assertEqual(play_capture.check_capture(self.capture, 'a' * 64), self.capture)
        rows = play_capture.decisions(self.capture)
        self.assertEqual(play_capture.commands(rows), [3])
        self.assertTrue(play_capture.meets_expectation(self.capture, rows))
        self.assertEqual(play_capture.frames(self.capture), '040040040')

    def test_incomplete_capture_names_each_missing_input(self):
        for field, value, reason in (('pending', True, 'stopped in the debugger'), ('dropped', 3, 'were not recorded'),
                                     ('expected', None, 'expected command count'), ('bookmark', None, 'no bookmark')):
            capture = copy.deepcopy(self.capture)
            capture[field] = value
            with self.assertRaises(play_capture.CaptureError) as raised:
                play_capture.check_capture(capture, 'a' * 64)
            self.assertEqual(raised.exception.kind, 'incomplete')
            self.assertTrue(any(reason in item for item in raised.exception.reasons), raised.exception.reasons)
        restored = copy.deepcopy(self.capture)
        restored['initial']['restored'] = True
        self.assertIn('restored checkpoint', ' '.join(play_capture.missing_inputs(restored)))

    def test_revision_mismatch_requires_a_fresh_capture(self):
        for package, provider in (('b' * 64, 'luau'), ('a' * 64, 'native')):
            with self.assertRaises(play_capture.CaptureError) as raised:
                play_capture.check_capture(self.capture, package, provider)
            self.assertEqual(raised.exception.kind, 'mismatch')
            self.assertIn('capture Play again', raised.exception.reasons[0])

    def test_input_edges_replay_as_held_frames(self):
        capture = copy.deepcopy(self.capture)
        # Interact on the second door while the lock is held, then a debugger press while the lock stays held.
        capture['events'] = [['edge', 4, 1], ['edge', 5, 7], ['edge', 6, 1], ['interact', 6, 1],
                             ['decision', 1, 1, 1, 0, 200, 5], ['decision', 2, 0, 1, 0, 0, 0]]
        self.assertEqual(play_capture.frames(capture), '171041')
        self.assertEqual(play_capture.count_interactions(capture), 2)

    def test_bookmark_refuses_changed_input_before_starting_a_host(self):
        for held in (5, 6, 7):
            for press in (1, 3):
                with self.subTest(held=held, press=press), patch.object(play_capture, 'DebugHost') as host:
                    capture = copy.deepcopy(self.capture)
                    capture['events'][2 * (press - 1)] = ['edge', press, held]
                    play_capture.check_capture(capture, capture['package'])
                    self.assertIn(str(held), play_capture.frames(capture))
                    with self.assertRaisesRegex(play_capture.CaptureError, f'press {press}'):
                        play_capture.replay_to_bookmark(None, None, None, capture)
                    host.assert_not_called()

    def test_bookmark_ignores_modifiers_outside_fresh_presses(self):
        self.capture['events'] = [['edge', 1, 4], ['edge', 2, 7], ['edge', 3, 1], ['interact', 3, 1],
                                  ['edge', 4, 4]]
        self.assertEqual(play_capture.count_interactions(self.capture), 3)
        self.assertEqual(list(play_capture.interaction_actions(self.capture)), [4, 4, 4])

    def test_narrow_replay_misses_the_stated_command(self):
        rows = [[1, 0, 1, 0, 0, 0], [2, 0, 2, 0, 0, 0], [3, 0, 3, 0, 0, 0]]
        self.assertFalse(play_capture.meets_expectation(self.capture, rows))


class LauncherTests(unittest.TestCase):
    def test_launcher_imports_the_harness_modules_from_any_directory(self):
        # CI runs scripts/script-qualification from the repository root, where play_capture is not importable.
        launcher = qualify.ROOT / 'scripts/script-qualification'
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run([sys.executable, str(launcher), '--help'], cwd=directory, capture_output=True,
                                    text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('--sdk', result.stdout)


if __name__ == '__main__':
    unittest.main()
