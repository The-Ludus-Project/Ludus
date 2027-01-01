"""S7 installed-SDK reference evidence; timings are not game or device certification."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import shlex
import subprocess
import sys
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts/python'))
# scripts/script-qualification runs this file with runpy, which leaves its directory off sys.path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ludus_tools import behavior_graph, behavior_workspace, project_setup
from ludus_tools.identity import load_prefix_manifest
from ludus_tools.package_native import validate_native
from ludus_tools.package_verify import inventory
from ludus_tools.errors import ToolingError
import play_capture

CASES = ('native.empty', 'luau.empty', 'native.scalar', 'luau.scalar', 'native.operation', 'luau.operation',
         'luau.transient', 'native.encounter', 'luau.encounter', 'graph.encounter', 'native.dormant', 'luau.dormant', 'graph.dormant')
# Door replay fixture (examples/scripted-game/benchmarks/door_fixture.h). The
# harness checks the fields of each report; the executables own the oracle.
DOOR_EVENTS = ('idle', 'press', 'hold', 'release', 'focus-loss')
DOOR_JOURNEY_TICKS = 14
DOOR_CHECKPOINT_TICK = 6
DOOR_MATRIX_EVENTS = 4
DOOR_MATRIX_SEQUENCES = 120
DOOR_SEQUENCE_ASSET = 0x100
DOOR_OPEN_NODE = '0000000000000040'
ACCEPTED_THRESHOLD = 2
REQUESTED_THRESHOLD = 3
# Fixture ticks of the second and third fresh presses, and a threshold the graph rejects.
ACCEPTED_OPEN_TICK = 5
REQUESTED_OPEN_TICK = 7
INVALID_THRESHOLD = 11
CHECKPOINTS = {'two': ACCEPTED_THRESHOLD, 'three': REQUESTED_THRESHOLD}
SAMPLE = ROOT / 'examples/scripted-game'
GRAPH = Path('behaviors/encounter.json')
# Two-instance variant (door_fixture.h): two doors share the sequence and a display label.
DOOR_INSTANCE_IDS = [1, 2]
DOOR_INSTANCE_LABEL = 'Door'
DOOR_INSTANCE_ROWS = 5
DOOR_INSTANCE_CHECKPOINT_ROW = 3
# Rows where a package that is not the requested rule first differs: the accepted rule opens the first
# instance on its second press, the narrow rule misses its third.
DOOR_INSTANCE_EARLY_ROW = 2
DOOR_INSTANCE_MISSED_ROW = 4
# Why-cases ask why the door is closed at the requested opening tick (door_fixture.h).
DOOR_QUESTION_TICK = REQUESTED_OPEN_TICK
DOOR_WHY_CASES = ('journey', 'quiesced', 'rejected')
DOOR_DECISIONS = ('none', 'opened', 'not-evaluated', 'below-threshold', 'rejected', 'unrecorded', 'undetermined')
DOOR_REJECTION = 'MissingCapability'
DOOR_IF_NODE_DECISIONS = ('below-threshold',)
DOOR_REQUEST_DECISIONS = ('rejected',)
# Play capture (play_capture.py): three debugger presses of the repaired build. The reviewer
# states independently that the door opens once, on the third interaction's tick.
CAPTURE_INTERACTIONS = 3
CAPTURE_EXPECTED = {'commands': 1, 'tick': 3}
# The bookmark stops the third press at the door rule, before its decision.
CAPTURE_STOP_INTERACTIONS = CAPTURE_INTERACTIONS - 1


def explained(kind, tick, interactions):
    return {'decision': kind, 'tick': tick, 'interactions': interactions}


OPENED_AT_ACCEPTED = explained('opened', ACCEPTED_OPEN_TICK, ACCEPTED_THRESHOLD)
OPENED_AT_REQUESTED = explained('opened', REQUESTED_OPEN_TICK, REQUESTED_THRESHOLD)
# The quiesced second press never reaches the rule: one interaction after it, two after the third press.
QUIESCED_TICK = ACCEPTED_OPEN_TICK
QUIESCED_INTERACTIONS = 2
QUIESCED_NEAREST = explained('below-threshold', DOOR_QUESTION_TICK, QUIESCED_INTERACTIONS)
QUIESCED_EARLIEST = explained('not-evaluated', QUIESCED_TICK, QUIESCED_INTERACTIONS - 1)
# Reviewed answers per package, independent of the C++ fixture tables: (nearest, earliest) per why-case.
DOOR_WHY = {
    'accepted': {'journey': (OPENED_AT_ACCEPTED, OPENED_AT_ACCEPTED),
                 'quiesced': (explained('opened', DOOR_QUESTION_TICK, QUIESCED_INTERACTIONS),) * 2,
                 'rejected': (OPENED_AT_ACCEPTED, OPENED_AT_ACCEPTED)},
    'narrow': {'journey': (explained('below-threshold', DOOR_QUESTION_TICK, REQUESTED_THRESHOLD),) * 2,
               'quiesced': (QUIESCED_NEAREST, QUIESCED_EARLIEST),
               'rejected': (explained('below-threshold', DOOR_QUESTION_TICK, REQUESTED_THRESHOLD),) * 2},
    'repaired': {'journey': (OPENED_AT_REQUESTED, OPENED_AT_REQUESTED),
                 'quiesced': (QUIESCED_NEAREST, QUIESCED_EARLIEST),
                 'rejected': (explained('rejected', DOOR_QUESTION_TICK, REQUESTED_THRESHOLD),) * 2},
}
# The packaged player publishes its last door request in its checkpoint and locks a door while A/Left is held, so it
# answers every why-case like the repaired provider replay.
DOOR_WHY['player'] = DOOR_WHY['repaired']
# Generations the packaged player's two-door variant creates: two fresh runs and one restore.
DOOR_PLAYER_INSTANCE_GENERATIONS = 3
REPLAY_DIVERGED = 7
TESTS = ['scripted_game_static', 'scripted_game_equivalence', 'scripted_game_allocations', 'scripted_game_door_replay',
         'scripted_game_release_semantics']
PROFILE_KEYS = {'version', 'workload', 'scope', 'active_encounters', 'inactive_encounters', 'samples',
                'warmup_samples', 'heap_limit_bytes', 'safepoints', 'proposed_tick_budget_ns', 'timing_policy', 'unqualified'}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def unique(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, 'duplicate JSON field: ' + key)
        result[key] = value
    return result


def document(path):
    require(path.stat().st_size <= 16 * 1024 * 1024, 'oversized evidence input')
    return parse(path.read_text())


def parse(text):
    return json.loads(text, object_pairs_hook=unique,
                      parse_constant=lambda value: (_ for _ in ()).throw(ValueError('nonfinite JSON: ' + value)))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def integer(value, low=0, high=(1 << 64) - 1):
    require(type(value) is int and low <= value <= high, 'integer outside qualification bounds')
    return value


def profile(path):
    value = document(path)
    require(type(value) is dict and set(value) == PROFILE_KEYS, 'unknown or missing qualification fields')
    integer(value['version'], 1, 1)
    require(value['workload'] == 'scripted-game-reference-1' and value['scope'] == 'reference-fixture-not-game-capacity', 'unsupported workload')
    integer(value['samples'], 100, 1000)
    integer(value['warmup_samples'], 1, 1000)
    integer(value['active_encounters'], 1, 4096)
    integer(value['inactive_encounters'], 0, 4095)
    require(value['active_encounters'] + value['inactive_encounters'] <= 4096, 'encounter capacity')
    integer(value['heap_limit_bytes'], 65536, 64 * 1024 * 1024)
    integer(value['safepoints'], 1, 4294967295)
    integer(value['proposed_tick_budget_ns'], 1)
    require(value['timing_policy'] == 'report-only', 'reference profile cannot assert a product timing budget')
    require(value['unqualified'] == ['game-derived-budgets', '10000-waiting-tasks',
                                    'human-designer-usability', 'physical-device-release'], 'qualification gaps changed')
    return value


def measurements(value, workload, instrumented, target):
    require(type(value) is dict and set(value) == {'version', 'instrumented', 'target', 'samples', 'warmup', 'active',
                                                   'inactive', 'contract', 'package', 'cases', 'equivalence', 'live_after_close'}, 'measurement envelope')
    require(value['version'] == 1 and type(value['version']) is int and value['instrumented'] is instrumented, 'measurement version/probe mismatch')
    require(value['equivalence'] is True and integer(value['live_after_close']) == 0, 'provider retirement/equivalence failed')
    require(value['target'] == target and set(value['target']) == {'os', 'arch', 'pointer_bits'}, 'executed target mismatch')
    for field, source in [('samples', 'samples'), ('warmup', 'warmup_samples'), ('active', 'active_encounters'), ('inactive', 'inactive_encounters')]:
        require(type(value[field]) is int and value[field] == workload[source], 'compiled workload mismatch: ' + field)
    for field in ('contract', 'package'):
        require(type(value[field]) is str and len(value[field]) == 64 and all(c in '0123456789abcdef' for c in value[field]), 'invalid cook identity')
    require(type(value['cases']) is list and len(value['cases']) == len(CASES), 'case inventory')
    keys = {'name', 'ready', 'dormant', 'commands', 'interactions', 'opened', 'entity_checks', 'aligned_requests',
            'aligned_requested_bytes', 'boundary_live_max_bytes', 'vm_batch_peak_max_bytes', 'batches_above_boundaries',
            'ledger_checked_batches', 'collector_steps', 'batches_with_collection', 'collector_step_max_ns',
            'collector_batch_p99_ns', 'collector_batch_max_ns', 'samples_ns', 'p50_ns', 'p95_ns', 'p99_ns', 'worst_ns'}
    for item, expected in zip(value['cases'], CASES):
        require(type(item) is dict and set(item) == keys and item['name'] == expected, 'missing/duplicate/reordered case')
        ready = 0 if expected.endswith('.dormant') else workload['active_encounters'] if expected.endswith('.encounter') else 1
        require(integer(item['ready']) == ready and integer(item['dormant']) == workload['active_encounters'] + workload['inactive_encounters'] - ready, 'ready/dormant mismatch')
        for name in keys - {'name', 'samples_ns'}:
            integer(item[name])
        require(type(item['samples_ns']) is list and len(item['samples_ns']) == workload['samples'], 'sample count mismatch')
        samples = sorted(integer(sample) for sample in item['samples_ns'])
        for percentile in (50, 95, 99):
            require(item[f'p{percentile}_ns'] == samples[math.ceil(len(samples) * percentile / 100) - 1], 'incorrect percentile')
        require(item['worst_ns'] == samples[-1], 'incorrect maximum')
        require(item['boundary_live_max_bytes'] <= workload['heap_limit_bytes'], 'VM boundary bytes exceed cap')
        # VM-accounted bytes: the in-batch high water covers every boundary sample.
        require(item['boundary_live_max_bytes'] <= item['vm_batch_peak_max_bytes'] <= workload['heap_limit_bytes'],
                'VM batch peak below its boundary samples or above the cap')
        require(item['batches_above_boundaries'] <= workload['samples'], 'more peak batches than samples')
        require(item['ledger_checked_batches'] == (workload['samples'] if instrumented else 0),
                'allocation ledger did not cross-check every counted batch')
        if expected.startswith('native.'):
            require(item['vm_batch_peak_max_bytes'] == 0 and item['batches_above_boundaries'] == 0, 'native case charged VM bytes')
        if ready == 0:
            require(item['batches_above_boundaries'] == 0, 'dormant batch allocated')
        if expected == 'luau.transient':
            require(item['batches_above_boundaries'] > 0 and item['vm_batch_peak_max_bytes'] > item['boundary_live_max_bytes'],
                    'transient fixture never peaked above its boundary samples')
        # Collector pause time: Luau incremental steps inside the batch, distinct from live bytes and allocation traffic.
        require(item['batches_with_collection'] <= min(workload['samples'], item['collector_steps']), 'more collecting batches than steps/samples')
        require(item['collector_step_max_ns'] <= item['collector_batch_max_ns'] <= item['worst_ns'], 'collector step/batch pause exceeds its batch')
        require(item['collector_batch_p99_ns'] <= item['collector_batch_max_ns'], 'collector pause percentile above its maximum')
        require((item['collector_steps'] == 0) == (item['batches_with_collection'] == 0), 'collector steps without a collecting batch')
        if item['collector_steps'] == 0:
            require(item['collector_step_max_ns'] == item['collector_batch_max_ns'] == item['collector_batch_p99_ns'] == 0, 'pause without a collector step')
        if expected.startswith('native.') or ready == 0:
            require(item['collector_steps'] == 0, 'native/dormant case ran the collector')
        if expected == 'luau.transient':
            require(item['collector_steps'] > 0, 'transient fixture never ran the collector')
        if expected.startswith('native.') or ready == 0:
            require(item['aligned_requests'] == 0 and item['aligned_requested_bytes'] == 0, 'native/dormant VM allocation')
        if not instrumented:
            require(item['aligned_requests'] == 0 and item['aligned_requested_bytes'] == 0, 'timed executable has a counting probe')
        interactions = ready * ((workload['samples'] - 1) % 100 + 1) if expected.endswith(('.scalar', '.encounter')) else 0
        opened = ready if expected.endswith('.encounter') and (workload['samples'] - 1) % 100 + 1 >= 2 else 0
        commands = workload['samples'] * ready if expected.endswith('.operation') else (workload['samples'] + 98) // 100 * ready if expected.endswith('.encounter') else 0
        require((item['commands'], item['interactions'], item['opened']) == (commands, interactions, opened), 'unexpected reference outcome')
        if ready == 0:
            require(item['commands'] == item['interactions'] == item['opened'] == item['entity_checks'] == 0, 'dormant execution')
    return value


def paired(timing, counting):
    require(timing['contract'] == counting['contract'] and timing['package'] == counting['package'], 'counting/timing cook mismatch')
    for left, right in zip(timing['cases'], counting['cases']):
        # VM byte figures are not compared: Luau paces its collector by elapsed time, so they vary between runs.
        for key in ('name', 'ready', 'dormant', 'commands', 'interactions', 'opened', 'entity_checks'):
            require(left[key] == right[key], 'counting changed semantics: ' + key)
    for names in [('native.empty', 'luau.empty'), ('native.scalar', 'luau.scalar'), ('native.operation', 'luau.operation'),
                  ('native.encounter', 'luau.encounter', 'graph.encounter')]:
        cases = [next(item for item in timing['cases'] if item['name'] == name) for name in names]
        require(all((item['commands'], item['interactions'], item['opened']) ==
                    (cases[0]['commands'], cases[0]['interactions'], cases[0]['opened']) for item in cases), 'native/text/sequence measured outcome mismatch')


def observation(value):
    require(type(value) is dict and set(value) == {'interactions', 'commands', 'door_open'}, 'door observation fields')
    integer(value['interactions'], 0, 100)
    integer(value['commands'], 0, 100)
    require(type(value['door_open']) is bool, 'door state must be a boolean')
    return value


def divergence(value, ticks):
    require(type(value) is dict, 'door divergence must be an object')
    tick = integer(value.get('first_divergent_tick'), 0, ticks)
    if tick == 0:
        require(set(value) == {'first_divergent_tick'}, 'a matched replay reports no divergence detail')
        return value
    require(set(value) == {'first_divergent_tick', 'input', 'expected', 'observed'}, 'door divergence fields')
    require(value['input'] in DOOR_EVENTS, 'unknown door input event')
    expected = observation(value['expected'])
    require(expected['door_open'] == (expected['commands'] != 0), 'fixture door state must follow its commands')
    require(observation(value['observed']) != expected, 'a divergence must differ from the fixture')
    return value


def explanation(value):
    require(type(value) is dict and set(value) == {'decision', 'tick', 'interactions'} and value['decision'] in DOOR_DECISIONS,
            'door explanation fields')
    integer(value['tick'], 0, DOOR_QUESTION_TICK)
    integer(value['interactions'], 0, DOOR_QUESTION_TICK)
    require((value['tick'] == 0) == (value['decision'] in ('none', 'undetermined')), 'door explanation tick')
    return value


def why(value):
    """Validate the why-case answers; a case a target cannot apply reports only that it did not run."""
    require(type(value) is dict and set(value) == {'question_tick', 'request_evidence', 'cases'}, 'door why fields')
    require(value['question_tick'] == DOOR_QUESTION_TICK and type(value['request_evidence']) is bool, 'door why question changed')
    cases = value['cases']
    require(type(cases) is list and [item.get('name') for item in cases] == list(DOOR_WHY_CASES), 'door why cases changed')
    for item in cases:
        require(type(item.get('run')) is bool, 'door why run flag')
        if not item['run']:
            require(set(item) == {'name', 'run'}, 'a case that did not run reports no answer')
            continue
        nearest = explanation(item.get('nearest'))
        earliest = explanation(item.get('earliest'))
        expected = {'name', 'run', 'execution', 'nearest', 'earliest', 'consistent'}
        if nearest['decision'] == 'rejected':
            expected.add('rejection')
            require(item.get('rejection') == DOOR_REJECTION, 'door rejection status')
        require(set(item) == expected and type(item['consistent']) is bool, 'door why case fields')
        integer(item['execution'], 1)
        hidden = {'below-threshold', 'rejected'}
        require(value['request_evidence'] or not ({nearest['decision'], earliest['decision']} & hidden),
                'request decisions reported without request evidence')
        require(not value['request_evidence'] or not ({nearest['decision'], earliest['decision']} & {'unrecorded', 'undetermined'}),
                'request evidence reported as missing')
        require((nearest['decision'] == 'opened') == (earliest['decision'] == 'opened') and
                (nearest['decision'] != 'opened' or nearest == earliest), 'door opening explained inconsistently')
        require(earliest['tick'] <= nearest['tick'] or earliest['decision'] == 'undetermined', 'earliest prerequisite after nearest decision')
    require(any(item['run'] for item in cases), 'no why-case ran')
    return value


def why_answers(report):
    """Map each run why-case to its (nearest, earliest) answer; None when the target did not run it."""
    return {item['name']: (item['nearest'], item['earliest']) if item['run'] else None for item in report['why']['cases']}


def door_report(value, threshold):
    """Validate one door replay report against the fixture's closed shape and the requested threshold."""
    require(type(value) is dict and set(value) == {'threshold', 'journey_ticks', 'checkpoint_tick', 'journey', 'restored',
                                                   'matrix', 'why', 'passed'}, 'door replay report fields')
    require(integer(value['threshold'], 1, 10) == threshold, 'door replay used another threshold')
    require(value['journey_ticks'] == DOOR_JOURNEY_TICKS and value['checkpoint_tick'] == DOOR_CHECKPOINT_TICK,
            'door fixture journey changed')
    journey = divergence(value['journey'], DOOR_JOURNEY_TICKS)
    restored = divergence(value['restored'], DOOR_JOURNEY_TICKS)
    matrix = value['matrix']
    require(type(matrix) is dict and set(matrix) == {'seeded', 'max_events', 'sequences', 'failures', 'shortest', 'divergence'},
            'door matrix fields')
    require(type(matrix['seeded']) is bool and matrix['max_events'] == DOOR_MATRIX_EVENTS, 'door matrix bounds changed')
    require(integer(matrix['sequences']) == (DOOR_MATRIX_SEQUENCES if matrix['seeded'] else 0), 'door matrix corpus changed')
    require(integer(matrix['failures']) <= matrix['sequences'], 'more matrix failures than sequences')
    shortest = matrix['shortest']
    require(type(shortest) is list and len(shortest) <= DOOR_MATRIX_EVENTS and all(event in DOOR_EVENTS for event in shortest),
            'invalid shortest failing input')
    found = divergence(matrix['divergence'], DOOR_MATRIX_EVENTS)
    require((matrix['failures'] == 0) == (shortest == []) == (found['first_divergent_tick'] == 0), 'inconsistent matrix failure')
    if shortest:
        require(found['first_divergent_tick'] <= len(shortest) and found['input'] == shortest[found['first_divergent_tick'] - 1],
                'matrix divergence outside its input')
    # A matrix is seeded exactly when the checkpointed run reached the reviewed state.
    require(matrix['seeded'] == (restored['first_divergent_tick'] == 0 or restored['first_divergent_tick'] > DOOR_CHECKPOINT_TICK),
            'matrix seeding contradicts the checkpointed run')
    answers = why(value['why'])
    consistent = all(item['consistent'] for item in answers['cases'] if item['run'])
    passed = (journey['first_divergent_tick'] == 0 and restored['first_divergent_tick'] == 0 and matrix['seeded'] and
              matrix['failures'] == 0 and consistent)
    require(value['passed'] is passed, 'door replay verdict contradicts its divergences')
    return value


def instance_divergence(value):
    require(type(value) is dict, 'instance divergence must be an object')
    row = integer(value.get('first_divergent_row'), 0, DOOR_INSTANCE_ROWS)
    if row == 0:
        require(set(value) == {'first_divergent_row'}, 'a matched instance replay reports no divergence detail')
        return value
    require(set(value) == {'first_divergent_row', 'target', 'instance', 'own_target', 'expected', 'observed'},
            'instance divergence fields')
    require(value['target'] in DOOR_INSTANCE_IDS and value['instance'] in DOOR_INSTANCE_IDS, 'unknown door instance')
    require(type(value['own_target']) is bool, 'instance command target flag')
    expected = observation(value['expected'])
    observed = observation(value['observed'])
    if value['own_target']:
        require(observed != expected, 'an instance divergence must differ from the table')
    else:
        require(value['instance'] == value['target'], 'a foreign door command is reported on the receiving instance')
    return value


def instance_report(value, threshold):
    """Validate the two-instance variant report of a provider replay."""
    require(type(value) is dict and set(value) == {'threshold', 'label', 'ids', 'rows', 'checkpoint_row', 'uninterrupted',
                                                   'restored', 'passed'}, 'instance report fields')
    require(value['threshold'] == threshold, 'instance replay used another threshold')
    require(value['label'] == DOOR_INSTANCE_LABEL and value['ids'] == DOOR_INSTANCE_IDS and value['rows'] == DOOR_INSTANCE_ROWS and
            value['checkpoint_row'] == DOOR_INSTANCE_CHECKPOINT_ROW, 'two-instance variant changed')
    uninterrupted = instance_divergence(value['uninterrupted'])
    restored = instance_divergence(value['restored'])
    passed = uninterrupted['first_divergent_row'] == 0 and restored['first_divergent_row'] == 0
    require(value['passed'] is passed, 'instance replay verdict contradicts its divergences')
    return value


def provider_replay(text, threshold):
    """Validate the isolated provider replay of a cooked candidate: the door fixture and the two-instance variant."""
    value = parse(text)
    require(type(value) is dict and set(value) == {'version', 'asset', 'report', 'instances', 'live_after_close'},
            'provider replay fields')
    require(value['version'] == 1 and value['asset'] == DOOR_SEQUENCE_ASSET, 'provider replay asset changed')
    require(integer(value['live_after_close']) == 0, 'provider replay retained VM bytes')
    report = door_report(value['report'], threshold)
    report['instances'] = instance_report(value['instances'], threshold)
    return report


def player_replay(text, threshold, manifest, package):
    """Validate the packaged player's replay and its build and package identities."""
    value = parse(text)
    require(type(value) is dict and set(value) == {'version', 'identity', 'package', 'generations', 'report', 'instances',
                                                   'single_door_checkpoint_restored'}, 'player replay fields')
    require(value['version'] == 1 and type(value['identity']) is str and value['identity'].startswith(manifest['source_revision'] + '|'),
            'player built from another SDK')
    require(value['package'] == package, 'player embeds another behavior package')
    report = door_report(value['report'], threshold)
    require(report['why']['request_evidence'] is True, 'packaged player published no door request evidence')
    seeded = report['matrix']['sequences']
    cases = sum(1 for item in report['why']['cases'] if item['run'])
    require(integer(value['generations']) == 3 + seeded + cases + DOOR_PLAYER_INSTANCE_GENERATIONS, 'player generation count')
    instance_report(value['instances'], threshold)
    require(value['single_door_checkpoint_restored'] is True, 'packaged player lost a single-door checkpoint')
    return value


def run(command, cwd, label, timeout=180):
    start = time.perf_counter_ns()
    result = subprocess.run(list(map(str, command)), cwd=cwd, capture_output=True, text=True, timeout=timeout)
    elapsed = time.perf_counter_ns() - start
    (cwd / (label + '.log')).write_text(result.stdout + result.stderr)
    require(result.returncode == 0, label + ' failed:\n' + (result.stdout + result.stderr)[-8192:])
    return result.stdout, elapsed


def atomic(path, content):
    with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, prefix='.' + path.name, delete=False) as handle:
        handle.write(content)
        temporary = Path(handle.name)
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def cook_pointer(directory):
    pointer = document(directory / 'current.json')
    require(set(pointer) == {'version', 'key', 'directory'} and type(pointer['version']) is int and pointer['version'] == 1, 'invalid cook pointer')
    key = pointer['key']
    require(type(key) is str and len(key) == 64 and all(c in '0123456789abcdef' for c in key) and pointer['directory'] == key, 'invalid cook directory')
    return pointer['key']


def iteration(work, source, sdk, python, observer):
    project = work / 'iteration'
    shutil.copytree(source, project, ignore=shutil.ignore_patterns('out', 'CMakeUserPresets.json'))
    resource = sdk / 'share/Ludus/behavior'
    command = [python, resource / 'behavior_cook.py', *behavior_workspace.arguments(project, work, sdk)]
    # The project's metadata target is encounter; keep this independent from
    # the already-built and packaged baseline project.
    output = work / 'encounter'
    run(command, work, 'iteration-baseline')
    baseline = cook_pointer(output)
    script = project / 'behaviors/encounter.luau'
    text = script.read_text()
    require(text.count('>= 2') == 1, 'reference edit is ambiguous')
    start = time.perf_counter_ns()
    atomic(script, text.replace('>= 2', '>= 3'))
    _, cook_ns = run(command, work, 'iteration-cook')
    key = cook_pointer(output)
    require(key != baseline, 'meaningful edit reused baseline')
    package = output / key / 'behavior.lupack'
    _, observe_ns = run([observer, '--observe-edit', package], work, 'iteration-observe')
    elapsed = time.perf_counter_ns() - start
    before = (output / 'current.json').read_bytes()
    atomic(script, script.read_text() + '\nlocal invalid: number = "wrong"\n')
    rejected = subprocess.run(list(map(str, command)), cwd=work, capture_output=True, text=True, timeout=180)
    require(rejected.returncode != 0 and (output / 'current.json').read_bytes() == before, 'failed edit replaced published cook')
    # Existing immutable candidate still executes the saved behavior.
    run([observer, '--observe-edit', package], work, 'iteration-retained')
    atomic(script, text.replace('>= 2', '>= 3'))
    graph = project / 'behaviors/encounter.json'
    value = document(graph)
    value['layout']['positions'][0]['x'] += 10
    atomic(graph, json.dumps(value, indent=2) + '\n')
    _, layout_ns = run(command, work, 'iteration-layout')
    require(cook_pointer(output) == key, 'layout-only edit invalidated bytecode')
    return {'metric': 'save-cook-fresh-process-provider-observation', 'save_to_observed_ns': elapsed,
            'cook_ns': cook_ns, 'observe_process_ns': observe_ns, 'baseline_key': baseline, 'edited_key': key,
            'edited_package_sha256': digest(package), 'failed_candidate_retained': True, 'layout_key_reused': True,
            'layout_cook_ns': layout_ns}


def replay(observer, package, threshold, work, label):
    """Run the isolated provider replay; a divergence is a result, not a tool failure."""
    result = subprocess.run(list(map(str, [observer, '--replay', package, threshold])), cwd=work, capture_output=True,
                            text=True, timeout=180)
    (work / (label + '.log')).write_text(result.stdout + result.stderr)
    require(result.returncode in (0, REPLAY_DIVERGED), label + ' failed:\n' + (result.stdout + result.stderr)[-8192:])
    report = provider_replay(result.stdout, threshold)
    require((report['passed'] and report['instances']['passed']) is (result.returncode == 0),
            label + ' exit status contradicts its report')
    return report


def door_rule(project):
    """Return the If node that governs the door command in the authored sequence."""
    value = document(project / GRAPH)
    parents = [node for node in value['nodes'] if node['kind'] == 'If' and DOOR_OPEN_NODE in node['children']]
    require(len(parents) == 1, 'door rule is ambiguous')
    return value, parents[0]


def candidate(project, work, command, threshold, label):
    """Save a door threshold edit and cook it in isolation from the running build."""
    value, rule = door_rule(project)
    rule['threshold'] = threshold
    atomic(project / GRAPH, json.dumps(value, indent=2) + '\n')
    result = subprocess.run(list(map(str, command)), cwd=work, capture_output=True, text=True, timeout=180)
    (work / (label + '.log')).write_text(result.stdout + result.stderr)
    return result.returncode == 0


def rule_link(output, key, node_id=None):
    """Link a replay to an authored node, the door rule by default, through the candidate's paired cook source map.

    The link names the node's first compiled line: for the door command, its request call.
    """
    evidence = document(output / key / 'evidence.json')
    program = [item for item in evidence['programs'] if int(item['asset'], 16) == DOOR_SEQUENCE_ASSET]
    require(len(program) == 1, 'door sequence missing from the cook')
    graph, rule = door_rule(output.parent / 'project')
    node = rule if node_id is None else next((item for item in graph['nodes'] if item['id'] == node_id), None)
    require(node is not None, 'linked node missing from the graph')
    lines = sorted(span['compiled_line'] for span in program[0]['maps'] if span['node'] == node['id'] and span['port'] == node['ports']['in'])
    require(len(lines) == 1 or (node_id is not None and lines), node['kind'] + ' node has no source map')
    link = {'node': node['id'], 'kind': node['kind'], 'compiled_line': lines[0], 'generated': program[0]['generated']}
    if node is rule:
        link['threshold'] = rule['threshold']
    return link


def explain_door(report, package, output, key):
    """Check a package's why-case answers against the reviewed table and link each failed decision to its node."""
    answers = why_answers(report)
    expected = DOOR_WHY[package]
    require(answers == expected, package + ' why-case answers differ from the reviewed table: ' + json.dumps(answers))
    explanations = []
    for item in report['why']['cases']:
        if not item['run'] or item['nearest']['decision'] == 'opened':
            continue
        entry = {'case': item['name'], 'execution': item['execution'], 'nearest': item['nearest'], 'earliest': item['earliest']}
        decision = item['nearest']['decision']
        if output is not None and decision in DOOR_IF_NODE_DECISIONS:
            entry['rule'] = rule_link(output, key)
        elif output is not None and decision in DOOR_REQUEST_DECISIONS:
            entry['rule'] = rule_link(output, key, DOOR_OPEN_NODE)
            entry['rejection'] = item['rejection']
        else:
            # Without request evidence or a source map the rule path is unavailable, not guessed.
            entry['rule'] = None
        explanations.append(entry)
    return explanations


def door_journey(work, source, sdk, python, observer):
    """Edit the door rule from two to three interactions, checking each candidate before activation."""
    door = work / 'door'
    project = door / 'project'
    shutil.copytree(source, project, ignore=shutil.ignore_patterns('out', 'CMakeUserPresets.json'))
    resource = sdk / 'share/Ludus/behavior'
    command = [python, resource / 'behavior_cook.py', *behavior_workspace.arguments(project, door, sdk)]
    output = door / 'encounter'
    run(command, door, 'door-accepted-cook')
    accepted = cook_pointer(output)
    # The saved build opens on the second interaction: the third-interaction oracle
    # names the early opening and does not seed the matrix from a wrong state.
    baseline = replay(observer, output / accepted / 'behavior.lupack', REQUESTED_THRESHOLD, door, 'door-accepted-replay')
    require(baseline['journey']['first_divergent_tick'] == ACCEPTED_OPEN_TICK and baseline['matrix']['seeded'] is False,
            'accepted two-interaction build no longer opens early against the requested outcome')
    explain_door(baseline, 'accepted', output, accepted)
    require(baseline['instances']['uninterrupted']['first_divergent_row'] == DOOR_INSTANCE_EARLY_ROW and
            baseline['instances']['restored']['first_divergent_row'] == DOOR_INSTANCE_EARLY_ROW,
            'accepted build no longer opens the first instance early')
    # A strict-valid but too narrow rule misses the next legal fresh press.
    require(candidate(project, door, command, REQUESTED_THRESHOLD + 1, 'door-narrow-cook'), 'narrow candidate did not cook')
    narrow = cook_pointer(output)
    narrow_report = replay(observer, output / narrow / 'behavior.lupack', REQUESTED_THRESHOLD, door, 'door-narrow-replay')
    require(narrow_report['passed'] is False and narrow_report['journey']['first_divergent_tick'] == REQUESTED_OPEN_TICK and
            narrow_report['matrix']['shortest'] == ['press'], 'narrow candidate escaped the door oracle')
    narrow_rule = rule_link(output, narrow)
    narrow_why = explain_door(narrow_report, 'narrow', output, narrow)
    require(all(narrow_report['instances'][run]['first_divergent_row'] == DOOR_INSTANCE_MISSED_ROW and
                narrow_report['instances'][run]['own_target'] for run in ('uninterrupted', 'restored')),
            'narrow candidate escaped the two-instance table')
    # An invalid edit publishes nothing; the last accepted candidate still runs.
    require(candidate(project, door, command, INVALID_THRESHOLD, 'door-invalid-cook') is False, 'invalid door threshold was accepted')
    require(cook_pointer(output) == narrow, 'invalid door candidate replaced the published cook')
    retained = replay(observer, output / narrow / 'behavior.lupack', REQUESTED_THRESHOLD, door, 'door-retained-replay')
    require(retained == narrow_report, 'retained candidate changed behavior')
    require(candidate(project, door, command, REQUESTED_THRESHOLD, 'door-repaired-cook'), 'repaired candidate did not cook')
    repaired = cook_pointer(output)
    repaired_report = replay(observer, output / repaired / 'behavior.lupack', REQUESTED_THRESHOLD, door, 'door-repaired-replay')
    require(repaired_report['passed'] is True, 'repaired door rule failed the fixture')
    repaired_why = explain_door(repaired_report, 'repaired', output, repaired)
    require(repaired_report['instances']['passed'] is True, 'repaired door rule failed the two-instance table')
    return {'fixture': 'examples/scripted-game/benchmarks/door_fixture.h', 'asset': DOOR_SEQUENCE_ASSET,
            'accepted': {'key': accepted, 'threshold': ACCEPTED_THRESHOLD, 'replay': baseline},
            'narrow': {'key': narrow, 'rule': narrow_rule, 'replay': narrow_report, 'why': narrow_why},
            'invalid': {'threshold': INVALID_THRESHOLD, 'published': False, 'retained_key': narrow},
            'repaired': {'key': repaired, 'rule': rule_link(output, repaired), 'replay': repaired_report, 'why': repaired_why},
            'graph': document(project / 'behaviors/encounter.json')}


def apply_door_edit(source, door, cmake, build):
    """Save the repaired rule into the qualified project and rebuild its Release players."""
    atomic(source / 'behaviors/encounter.json', json.dumps(door['graph'], indent=2) + '\n')
    run([cmake, '--build', build, '--target', 'scripted_game_shipping', 'scripted_game_release_verify'], source, 'door-build')
    require(cook_pointer(build / 'encounter') == door['repaired']['key'], 'packaged build cooked another candidate than the replay')


# Space has mask 4 in src/door_input.h. After two presses hold it or release and press again.
HELD = '40444'
PRESSED_AGAIN = '40404'


def check_checkpoint_trace(text, frames, package, threshold):
    value = parse(text)
    require(value['package'] == package and value['trace']['frames'] == len(frames),
            'trace used another package or frame count')
    rows = play_capture.replay_rows(text)
    count = ACCEPTED_THRESHOLD if frames == HELD else REQUESTED_THRESHOLD
    expected = [[press, 0, press, int(press >= threshold)] for press in range(1, count + 1)]
    require([row[:4] for row in rows] == expected, f'unexpected door decisions for {frames}: {rows}')
    return rows


def release(work, source, cmake, build, manifest, package, threshold, play=None):
    payload = work / 'payload'
    run([cmake, '--install', build, '--prefix', payload, '--component', 'GameRelease', '--strip'], work, 'install-player')
    require(manifest['build_flavor'] == 'Release' and not any(manifest['sanitizers'].values()), 'release must use a nonsanitized Release SDK')
    require(manifest['target_os'] == 'Linux' and manifest['target_arch'] == 'x86_64', 'first S7 packaging policy is Linux x86_64 only')
    external = validate_native(payload, 'bin/scripted_game')
    for executable in ('scripted_game', 'scripted_game_release_verify'):
        symbols, _ = run(['nm', '-C', build / ('scripted_game' if executable == 'scripted_game' else 'benchmarks/scripted_game_release_verify')], work, 'symbols-' + executable)
        require('ludus::' in symbols, 'unstripped symbol audit is empty')
        require(not any(marker in symbols for marker in ('Luau::compile(', 'Luau::Compiler', 'Luau::Ast', 'Luau::CodeGen', 'QApplication', 'QWidget')), 'unselected compiler/codegen/Qt closure')
    require((payload / 'licenses/Ludus/Luau/LICENSE.txt').is_file() and (payload / 'licenses/Ludus/Luau/lua_LICENSE.txt').is_file(), 'Luau player notices missing')
    records = inventory(payload)
    allowed = {'bin/scripted_game', 'bin/scripted_game_release_verify', 'NOTICE.txt'}
    require(all(item['path'] in allowed or item['path'].startswith('licenses/Ludus/') for item in records), 'unexpected player file')
    archive = work / 'scripted-game-release.zip'
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as writer:
        for item in records:
            writer.write(payload / item['path'], item['path'])
    extracted = work / 'extracted'
    extracted.mkdir()
    with zipfile.ZipFile(archive) as reader:
        reader.extractall(extracted)
    for item in records:
        (extracted / item['path']).chmod(item['mode'])
    require(inventory(extracted) == records, 'archive changed player content')
    # Execute with only the declared system runtime available. Build/project/SDK
    # files are hidden during execution, not just omitted from the archive.
    hidden = []
    for path in (source, work / 'sdk'):
        moved = path.with_name(path.name + '.hidden')
        path.rename(moved)
        hidden.append((path, moved))
    try:
        env = {key: value for key, value in os.environ.items() if key not in {'LD_LIBRARY_PATH', 'LD_PRELOAD', 'LUDUS_SDK_PREFIX', 'PYTHONPATH'}}
        env['PATH'] = '/usr/bin:/bin'
        executions = []
        checks = [('scripted_game', '--headless', '--max-frames', '2'),
                  ('scripted_game_release_verify', '--threshold', str(threshold))]
        traces = [play['frames']] if play is not None else [HELD, PRESSED_AGAIN]
        checks.extend(('scripted_game_release_verify', '--trace', frames) for frames in traces)
        for args in checks:
            result = subprocess.run([str(extracted / 'bin' / args[0]), *args[1:]], cwd=extracted,
                                    env=env, capture_output=True, text=True, timeout=60)
            require(result.returncode == 0, 'extracted player failed: ' + result.stderr[-8192:])
            executions.append({'entry': 'bin/' + args[0], 'arguments': list(args[1:]), 'exit_code': result.returncode})
            if args[1] == '--trace':
                if play is None:
                    rows = check_checkpoint_trace(result.stdout, args[2], package, threshold)
                else:
                    rows = play_capture.replay_rows(result.stdout)
                    require(rows == play_capture.decisions(play['capture']), 'extracted player diverged from the captured Play run')
                executions[-1]['decisions'] = rows
            elif args[0] == 'scripted_game_release_verify':
                player = player_replay(result.stdout, threshold, manifest, package)
                require(player['report']['passed'] and player['instances']['passed'], 'extracted door replay failed')
                executions[-1]['replay'] = player
                expected = 'player' if threshold == REQUESTED_THRESHOLD else 'accepted'
                executions[-1]['why'] = explain_door(player['report'], expected, None, None)
    finally:
        for path, moved in reversed(hidden):
            moved.rename(path)
    return {'policy': 'linux-x64-headless-reference-release-1', 'archive_sha256': digest(archive),
            'archive_bytes': archive.stat().st_size, 'files': records, 'system_libraries': external,
            'executions': executions, 'game_state_verified': True}


def trace_replay(command, cwd, label):
    """Run one `--trace`/`--replay-trace` replay and return its decision rows."""
    text, _ = run(command, cwd, label)
    return play_capture.replay_rows(text)


def play_journey(work, source, cmake, build, door, observer):
    """Capture Play of the repaired build, check it, replay it in the provider and return to its bookmark."""
    run([cmake, '--build', build, '--target', 'scripted_game_module', 'scripted_game_host'], source, 'play-build')
    output = work / 'door' / 'encounter'
    line = rule_link(output, door['repaired']['key'])['compiled_line']
    capture, incomplete = play_capture.capture_play(build, 'scripted_game', work, CAPTURE_INTERACTIONS,
                                                    CAPTURE_EXPECTED, line)
    play_capture.write_capture(work / 'play-capture.json', capture)
    play_capture.check_capture(capture, door['repaired']['key'])
    rows = play_capture.decisions(capture)
    require(play_capture.meets_expectation(capture, rows), 'captured Play run differs from the stated expectation')
    refusals = {}
    for kind, value, package in (('incomplete', incomplete, door['repaired']['key']), ('mismatch', capture, door['narrow']['key'])):
        try:
            play_capture.check_capture(value, package)
            raise ValueError(kind + ' capture was accepted as evidence')
        except play_capture.CaptureError as error:
            require(error.kind == kind, kind + ' capture refused as ' + error.kind)
            refusals[kind] = error.reasons
    frames = play_capture.frames(capture)
    replays = {}
    for name in ('repaired', 'narrow'):
        package = output / door[name]['key'] / 'behavior.lupack'
        replayed = trace_replay([observer, '--replay-trace', package, frames], work, 'play-replay-' + name)
        replays[name] = {'decisions': replayed, 'commands': play_capture.commands(replayed),
                         'passed': replayed == rows and play_capture.meets_expectation(capture, replayed)}
    require(replays['repaired']['passed'] is True, 'captured Play run failed against the accepted script')
    require(replays['narrow']['passed'] is False, 'narrow candidate passed the captured Play run')
    stops, resumed = play_capture.replay_to_bookmark(build, 'scripted_game', work, capture)
    require(stops[0] == stops[1], 'bookmark replay stopped in different states')
    require(stops[0]['line'] == line and stops[0]['partial'] is True and
            stops[0]['interactions'] == CAPTURE_STOP_INTERACTIONS and stops[0]['staged_commands'] == 0 and
            int(stops[0]['invocation_tick'], 16) == CAPTURE_INTERACTIONS, 'bookmark replay stopped elsewhere')
    require(resumed == rows, 'resumed bookmark replay differs from the uninterrupted capture')
    return {'capture': capture, 'capture_sha256': digest(work / 'play-capture.json'), 'frames': frames,
            'refused': refusals, 'replays': replays, 'bookmark': {'stops': stops, 'resumed': resumed}}


def check_sources(source, tools, work):
    from formatting import format_source
    formatter = tools / 'bin/clang-format'
    tidy = tools / 'bin/clang-tidy'
    require(formatter.is_file() and tidy.is_file(), 'prepare pinned format/tidy tools')
    for path in sorted((source / 'benchmarks').glob('*')):
        if path.suffix in ('.cpp', '.h'):
            require(path.read_text() == format_source(path.read_text(), path, str(formatter)), 'format mismatch: ' + str(path))
    entries = document(source / 'out/build/compile_commands.json')
    for index, entry in enumerate(entries):
        flags = shlex.split(entry['command'])[1:]
        clean = []
        cursor = 0
        while cursor < len(flags):
            flag = flags[cursor]
            if flag == '-o':
                cursor += 2
                continue
            if flag not in ('-c', entry['file']) and not flag.startswith('@'):
                clean.append(flag)
            cursor += 1
        run([tidy, entry['file'], '--quiet', '--warnings-as-errors=*', '--', *clean], work, 'tidy-' + str(index))


def cpu_model():
    path = Path('/proc/cpuinfo')
    if path.is_file():
        for line in path.read_text().splitlines():
            if line.startswith('model name') and ':' in line:
                return line.split(':', 1)[1].strip()
    return platform.processor() or 'unavailable'


def copy_sample(destination):
    shutil.copytree(SAMPLE, destination, ignore=shutil.ignore_patterns(
        'out', 'CMakeUserPresets.json', '.ludus', '.vscode', 'compile_commands.json'))


def prepare_checkpoint(destination, name, saved_graph=None):
    """Materialize the complete SDK consumer without importing local setup or executing user build files."""
    expected = CHECKPOINTS[name]
    graph, rule = door_rule(SAMPLE)
    require(rule['threshold'] == ACCEPTED_THRESHOLD, 'scripted-game must start at the reviewed two-press rule')
    rule['threshold'] = expected
    if saved_graph is not None:
        require(saved_graph.stat().st_size <= behavior_graph.MAX_BYTES, 'saved graph exceeds the sequence limit')
        saved = behavior_graph.parse(saved_graph.read_text(encoding='utf-8'))
        require(behavior_graph.executable(saved) == behavior_graph.executable(graph),
                f'Checkpoint {name} expects the sample with threshold {expected} at {rule["id"]}. '
                'Check the selected file and Save asset before retrying.')
        graph = saved
    copy_sample(destination)
    atomic(destination / GRAPH, json.dumps(graph, indent=2) + '\n')


def check_checkpoint_sdk(sdk):
    _, descriptor, _ = project_setup.supported_project(SAMPLE, 'linux-clang-release')
    try:
        identity = load_prefix_manifest(sdk)
        project_setup.validate_native_identity(identity, descriptor)
        behavior_workspace.arguments(SAMPLE, SAMPLE / 'out', sdk)
    except (ToolingError, ValueError) as error:
        raise ValueError(f'{error}. Select the Behavior-enabled Linux Release install with --sdk '
                         '(see S7 reference acceptance).') from error
    print(f'Behavior SDK: {sdk} ({identity.source_revision}, {identity.flavor})', flush=True)


def qualify(args):
    output = args.output.resolve()
    require(output.is_relative_to(ROOT / 'out') and output != ROOT / 'out',
            'output must be a task-owned directory under out/')
    if args.prepare_only:
        require(not output.exists(), 'choose a new checkpoint directory to preserve existing edits')
        prepare_checkpoint(output, args.checkpoint)
        print(f'Open {output / "ludus.project.json"}')
        return
    workload = profile(args.profile)
    sdk = args.sdk.resolve()
    if args.checkpoint:
        check_checkpoint_sdk(sdk)
    manifest_path = sdk / 'share/Ludus/LudusSdkManifest.json'
    manifest = document(manifest_path)
    require('Behavior' in manifest['components'], 'opt-in Behavior SDK required')
    require(manifest['target_os'] == 'Linux' and manifest['target_arch'] == 'x86_64', 'first S7 reference runner supports Linux x86_64')
    if not args.verify_only:
        require(manifest['build_flavor'] == 'Release' and not any(manifest['sanitizers'].values()), 'timing/release qualification requires a nonsanitized Release SDK')
    tools = ROOT / 'out/host-tools'
    cmake, ninja, python, compiler = (tools / path for path in ('venv/bin/cmake', 'venv/bin/ninja', 'venv/bin/python', 'bin/clang++'))
    require(all(path.is_file() for path in (cmake, ninja, python, compiler)), 'prepare pinned host tools explicitly')
    require(not output.is_relative_to(sdk), 'choose an output directory outside the SDK')
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=output, prefix='run-'))
    evidence = work / 'evidence.json'
    copied_sdk = work / 'sdk'
    shutil.copytree(sdk, copied_sdk, symlinks=True)
    source = work / 'project'
    if args.checkpoint:
        prepare_checkpoint(source, args.checkpoint, args.saved_graph)
    else:
        copy_sample(source)
    sources = {str(path.relative_to(source)): digest(path) for path in sorted(source.rglob('*')) if path.is_file()}
    cache = {'CMAKE_BUILD_TYPE': manifest['build_type'], 'CMAKE_CXX_COMPILER': str(compiler), 'CMAKE_MAKE_PROGRAM': str(ninja),
             'CMAKE_PREFIX_PATH': str(copied_sdk), 'CMAKE_EXPORT_COMPILE_COMMANDS': 'ON', 'SCRIPTED_GAME_QUALIFICATION': 'ON'}
    if args.checkpoint:
        threshold = CHECKPOINTS[args.checkpoint]
        cache['SCRIPTED_GAME_DOOR_CHECKPOINT'] = str(threshold)
    for setting, field in [('SAMPLES', 'samples'), ('WARMUP', 'warmup_samples'), ('ACTIVE', 'active_encounters'),
                           ('INACTIVE', 'inactive_encounters'), ('HEAP', 'heap_limit_bytes'), ('SAFEPOINTS', 'safepoints')]:
        cache['SCRIPTED_GAME_' + setting] = str(workload[field])
    presets = {'version': 6, 'configurePresets': [{'name': 'qualification', 'generator': 'Ninja', 'binaryDir': '${sourceDir}/out/build', 'cacheVariables': cache}],
               'buildPresets': [{'name': 'qualification', 'configurePreset': 'qualification'}],
               'testPresets': [{'name': 'qualification', 'configurePreset': 'qualification', 'output': {'outputOnFailure': True}}]}
    (source / 'CMakeUserPresets.json').write_text(json.dumps(presets, indent=2) + '\n')
    for kind in ('configure', 'build', 'test'):
        listed, _ = run([cmake, '--list-presets=' + kind], source, 'presets-' + kind)
        require('"qualification"' in listed, f'missing {kind} preset for qualification')
    _, configure_ns = run([cmake, '--preset', 'qualification'], source, 'configure')
    _, build_ns = run([cmake, '--build', '--preset', 'qualification', '--parallel', '2'], source, 'build')
    tests_text, _ = run([tools / 'venv/bin/ctest', '--preset', 'qualification', '--show-only=json-v1'], source, 'test-inventory')
    tests = [item['name'] for item in parse(tests_text)['tests']]
    expected_tests = (['scripted_game_static', 'scripted_game_door_replay', 'scripted_game_release_semantics']
                      if args.checkpoint else TESTS)
    require(tests == expected_tests, 'acceptance test inventory changed')
    run([tools / 'venv/bin/ctest', '--preset', 'qualification', '--no-tests=error'], source, 'test')
    build = source / 'out/build'
    commands = document(build / 'compile_commands.json')
    require(commands and all([flag for flag in shlex.split(entry['command']) if flag in ('-fexceptions', '-fno-exceptions')][-1:] == ['-fno-exceptions'] for entry in commands), 'consumer exceptions policy mismatch')
    if args.check:
        check_sources(source, tools, work)
    report = {'version': 1, 'status': 'passed', 'scope': workload['scope'], 'profile_sha256': digest(args.profile), 'profile': workload,
              'host': {'system': platform.platform(), 'machine': platform.machine(), 'processor': cpu_model()},
              'sdk_manifest_sha256': digest(manifest_path), 'sdk': manifest, 'sources': sources,
              'build': {'configure_ns': configure_ns, 'build_ns': build_ns, 'exception_free': True, 'compile_commands_sha256': digest(build / 'compile_commands.json')}, 'correctness_only': args.verify_only, 'format_tidy_checked': args.check,
              'acceptance': {'tests': tests, 'test_log_sha256': digest(source / 'test.log')}}
    if args.checkpoint:
        package = cook_pointer(build / 'encounter')
        observer = build / 'benchmarks/scripted_game_qualification'
        provider = replay(observer, build / 'encounter' / package / 'behavior.lupack', threshold, work, 'checkpoint')
        require(provider['passed'] and provider['instances']['passed'], 'checkpoint failed the door fixture')
        expected = OPENED_AT_REQUESTED if threshold == REQUESTED_THRESHOLD else OPENED_AT_ACCEPTED
        require(why_answers(provider)['journey'] == (expected, expected), 'unexpected opening tick')
        report['scope'] = 'scripted-game-door-checkpoint'
        report['checkpoint'] = {'name': args.checkpoint, 'threshold': threshold, 'package': package, 'replay': provider}
        report['release'] = release(work, source, cmake, build, manifest, package, threshold)
    elif not args.verify_only:
        target = {'os': manifest['target_os'], 'arch': manifest['target_arch'], 'pointer_bits': 64}
        timing_text, _ = run([build / 'benchmarks/scripted_game_qualification', '--measure'], work, 'timing')
        counting_text, _ = run([build / 'benchmarks/scripted_game_allocations', '--measure'], work, 'counting')
        timing = measurements(parse(timing_text), workload, False, target)
        counting = measurements(parse(counting_text), workload, True, target)
        paired(timing, counting)
        cook = build / 'benchmarks/qualification'
        key = cook_pointer(cook)
        require(timing['package'] == key, 'executed measurement has stale cook')
        cook_evidence = document(cook / key / 'evidence.json')
        require(cook_evidence['key'] == key and cook_evidence['outputs'] == {p.name: digest(p) for p in (cook / key).iterdir() if p.name != 'evidence.json'}, 'benchmark cook artifact integrity')
        report['cook'] = cook_evidence
        report['timing'] = timing
        report['allocation_counts'] = counting
        report['proposed_budget_results'] = {case['name']: case['p99_ns'] <= workload['proposed_tick_budget_ns'] for case in timing['cases'] if case['name'].endswith('.encounter')}
        report['artifacts'] = {str(path.relative_to(work)): {'sha256': digest(path), 'bytes': path.stat().st_size} for path in
            (build / 'benchmarks/scripted_game_qualification', build / 'benchmarks/scripted_game_allocations', build / 'scripted_game')}
        report['door'] = door_journey(work, source, copied_sdk, python, build / 'benchmarks/scripted_game_qualification')
        apply_door_edit(source, report['door'], cmake, build)
        report['play'] = play_journey(work, source, cmake, build, report['door'],
                                      build / 'benchmarks/scripted_game_qualification')
        report['release'] = release(work, source, cmake, build, manifest, report['door']['repaired']['key'],
                                    REQUESTED_THRESHOLD, report['play'])
        report['iteration'] = iteration(work, source, copied_sdk, python, build / 'benchmarks/scripted_game_qualification')
    atomic(evidence, json.dumps(report, sort_keys=True, indent=2) + '\n')
    atomic(output / 'current.json', json.dumps({'version': 1, 'run': work.name, 'evidence_sha256': digest(evidence)}) + '\n')
    if args.checkpoint:
        opened = why_answers(provider)['journey'][0]
        print(f'Checkpoint {args.checkpoint} PASS: opened at tick {opened["tick"]} '
              f'after {opened["interactions"]} fresh presses. Package {package}')
        print(f'Extracted Release evidence: {evidence}')
    else:
        print('S7 reference qualification PASS: ' + str(evidence))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk', type=Path)
    parser.add_argument('--checkpoint', choices=CHECKPOINTS, help='Build and replay one scripted-game door checkpoint')
    parser.add_argument('--prepare-only', action='store_true', help='Write just the editable checkpoint to a new --output')
    parser.add_argument('--saved-graph', type=Path, help='Use this saved encounter.json with the stock checkpoint project')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--profile', type=Path, default=ROOT / 'config/behavior_qualification.json')
    parser.add_argument('--verify-only', action='store_true')
    parser.add_argument('--check', action='store_true', help='Check sample formatting and every consumer translation unit with pinned tidy')
    args = parser.parse_args()
    if args.prepare_only and (not args.checkpoint or args.saved_graph or args.sdk or args.check):
        parser.error('--prepare-only takes --checkpoint and --output only')
    if not args.prepare_only and not args.sdk:
        parser.error('--sdk is required to run acceptance')
    if args.saved_graph and not args.checkpoint:
        parser.error('--saved-graph requires --checkpoint')
    if args.checkpoint and args.verify_only:
        parser.error('checkpoint acceptance requires an extracted Release run')
    try:
        qualify(args)
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError, ToolingError) as error:
        print('S7 qualification failed: ' + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
