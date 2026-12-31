"""External capture controls. Keep selection and replay outside the authored graph."""
from __future__ import annotations

import json
from pathlib import Path
import re

from . import render_graph as graph
from . import render_graph_build as build
from . import render_graph_executors as executors
from .errors import ToolingError


def _check(condition, message):
    if not condition:
        raise ToolingError('RenderGraphPlacement', message)


def _unique(pairs):
    result = dict(pairs)
    _check(len(result) == len(pairs), 'Remove duplicate execution fields.')
    return result


def single_cpu():
    return {'placement': 'single', 'allowed': ['cpu'], 'schedule': 'serial', 'pins': [],
            'default': 0, 'adapters': [], 'expected': None}


def read_controls(path):
    """A stored report freezes every assignment. Never re-run automatic selection on replay."""
    if path is None:
        return None
    try:
        data = json.loads(build.read(Path(path), build.MAX_PACKAGE_INDEX_BYTES).decode('utf-8'),
                          object_pairs_hook=_unique)
    except (UnicodeError, ValueError, RecursionError, OSError) as error:
        raise ToolingError('RenderGraphPlacement', f'Choose a valid UTF-8 execution request. {error}') from error
    _check(isinstance(data, dict), 'Choose a JSON object with placement, allowed, schedule and pins.')
    digest = data.get('digest')
    allowed = data.get('allowed')
    _check(isinstance(allowed, list) and allowed and allowed[0] == 'cpu' and
           all(isinstance(device, str) and re.fullmatch(r'gpu:(0|[1-9][0-9]{0,8})', device)
               for device in allowed[1:]) and len(set(allowed)) == len(allowed),
           'List cpu first for host shaders, followed by unique gpu:N catalog entries for offscreen exports.')
    schedule = data.get('schedule', 'serial')
    _check(schedule in ('serial', 'concurrent'), 'Select serial or concurrent scheduling.')
    if 'digest' in data:
        passes = data.get('passes')
        _check(isinstance(digest, list) and len(digest) == 32 and any(digest) and
               all(type(item) is int and 0 <= item <= 255 for item in digest) and
               isinstance(passes, list) and 0 < len(passes) <= graph.MAX_PASSES and
               all(isinstance(item, dict) and type(item.get('owner')) is int and
                   0 <= item['owner'] < len(allowed) and isinstance(item.get('pass'), str) for item in passes),
               'Re-export the accepted assignment before replaying it.')
        pins = [{'pass': item['pass'], 'executor': allowed[item['owner']]} for item in passes]
        placement = 'explicit'
        default = 'cpu'
    else:
        _check(set(data) <= {'placement', 'allowed', 'schedule', 'default', 'pins'},
               'Use only placement, allowed, schedule, default and pins in an execution request.')
        pins = data.get('pins', [])
        placement = data.get('placement', 'single')
        default = data.get('default', 'cpu')
    _check(placement in ('single', 'explicit', 'automatic') and (placement != 'single' or len(allowed) == 1),
           'Select a single executor or choose explicit or automatic placement.')
    _check(default in allowed, f'Allow {default} or choose an allowed default executor.')
    _check(isinstance(pins, list) and len(pins) <= graph.MAX_PASSES, 'Use one pin per pass or co-located group.')
    assignments = []
    for pin in pins:
        _check(isinstance(pin, dict) and set(pin) in ({'pass', 'executor'}, {'group', 'executor'}),
               'Give each pin a pass or group and an executor.')
        name = pin.get('pass', pin.get('group'))
        _check(isinstance(name, str) and name and pin['executor'] in allowed,
               f"{name} cannot run on {pin['executor']}. Choose an allowed executor or remove the pin.")
        assignments.append({'name': name, 'group': 'group' in pin, 'owner': allowed.index(pin['executor'])})
    return {'placement': placement, 'allowed': allowed, 'schedule': schedule, 'pins': assignments,
            'default': allowed.index(default), 'adapters': [int(item[4:]) for item in allowed[1:]],
            'expected': digest}


def capture_request(controls, plan, view, helper):
    """Only call after fresh admission. Use the same version and co-location tables as executor_header."""
    if controls is None:
        return None
    operations = [{**item, 'id': item['node'], 'persistent_buffers': item.get('ray', {}).get('buffers', [])}
                  for item in plan['passes']]
    fused = {item[key]['id']: item['id'] for item in operations for key in ('accumulation', 'tone_mapping')
             if key in item}
    rows = [{'node': item['id'], **({'fused_with': fused[item['id']]} if item['id'] in fused else {})}
            for item in operations]
    description = {'plan': {**plan, 'passes': operations}, 'passes': rows, 'view': view}
    if any('accumulation' in item for item in operations):
        description['accumulation_stride'] = executors._accumulation_stride(helper)
    identities, order, resources, uses = executors._topology_tables(description, {})
    if controls['expected'] is not None:
        _check([pin['name'] for pin in controls['pins']] == [item['id'] for item in operations],
               'The pass list changed. Validate and export a new assignment.')
    # Exclude temporary compiler paths and native library bytes. The trust gate checks them independently.
    identity = build.identity({'view': view, **{key: plan[key] for key in (
        'configuration', 'host_target', 'adapter_version', 'provenance', 'settings_digest', 'flags', 'requirements')}})
    return {**controls, 'identity': list(bytes.fromhex(identity)), 'configuration': plan['configuration'],
            'passes': [{'name': name, 'group': group, 'output': output, 'kind': operation['kind'],
                        'float64': operation['requirements']['float64']}
                       for (name, group, output), operation in zip(identities, operations)],
            'order': order,
            'uses': [dict(zip(('pass', 'resource', 'read', 'write', 'stored'), row)) for row in uses],
            'resources': [dict(zip(('name', 'format', 'width', 'height', 'stride', 'initialized',
                                    'imported', 'history', 'version', 'local'), row)) for row in resources],
            'outputs': [next(index for index, resource in enumerate(resources) if resource[0] == key)
                        if any(root['resource'] == key for root in plan['roots']) else None
                        for key in plan['resources']]}
