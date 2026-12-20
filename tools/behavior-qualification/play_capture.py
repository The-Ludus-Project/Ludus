"""Play captures of the scripted-game door: record, check, replay and return to a bookmark.

A capture is the bounded trace the game's debug module records for one Play generation
(input edges, debugger interactions and door decisions) together with its package and
provider identity, the reviewer's stated expectation and a bookmark. The Editor writes the
same file from Script Debug; this module drives the same host channel headlessly for the
Linux qualification job.

Thanks to Brian Burg, Richard Bailey, Amy J. Ko and Michael D. Ernst, "Interactive
Record/Replay for Web Application Debugging", UIST 2013, for replaying recorded inputs to a
breakpoint, and to Andreas Krämer, Joel Brandt and Jan Borchers, "Using Runtime Traces to
Improve Documentation and Unit Test Authoring", CHI 2016, for seeding a test from one
recorded run. The capture keeps only input edges and decisions; it is not a full trace.
"""
from __future__ import annotations

import json
import socket
import struct
import subprocess
import time
from pathlib import Path

FORMAT = 'ludus.play-capture'
VERSION = 1
PROVIDER = 'luau'
# Shared with examples/scripted-game/src/play_trace.h and the Editor's capture writer.
MAX_EVENTS = 48
MAX_FILE_BYTES = 65536
DOOR_ASSET = '0000000000000100'
# HeldActions bits of examples/scripted-game/src/door_input.h.
INTERACT_ACTION = 1 << 2
# Seconds the host may take to answer one control request.
HOST_TIMEOUT = 30
LENGTH = struct.Struct('<I')
ZERO_ID = '0000000000000000'


class CaptureError(ValueError):
    """A capture that cannot serve as evidence; `kind` is 'incomplete', 'mismatch' or 'unsupported'."""

    def __init__(self, kind, reasons):
        super().__init__(kind + ': ' + '; '.join(reasons))
        self.kind = kind
        self.reasons = list(reasons)


def make_capture(trace, expected=None, bookmark=None):
    """Turn a game `trace` reply into a capture with the reviewer's expectation and bookmark."""
    return {'format': FORMAT, 'version': VERSION, 'provider': trace['provider'], 'package': trace['package'],
            'session': trace['session'], 'execution': trace['execution'],
            'initial': {'restored': trace['restored'], **trace['initial']},
            'pending': trace['pending'], 'dropped': trace['dropped'], 'last_frame': trace['last_frame'],
            'events': trace['events'], 'expected': expected, 'bookmark': bookmark}


def missing_inputs(capture):
    """Return why a capture is incomplete as evidence, empty when it is complete."""
    reasons = []
    if capture.get('format') != FORMAT or capture.get('version') != VERSION:
        return ['not a version 1 Play capture']
    if capture['dropped'] != 0:
        reasons.append(f"{capture['dropped']} trace entries past {MAX_EVENTS} were not recorded")
    if capture['pending'] is True:
        reasons.append('an invocation was stopped in the debugger; its decision is missing')
    if capture['initial']['restored'] is True:
        reasons.append('the run starts from a restored checkpoint; its earlier inputs are missing')
    if any(event[0] == 'interact' and event[2] != 1 for event in capture['events']):
        reasons.append('an interaction applied more than one press; replay delivers single presses')
    if not any(event[0] == 'decision' for event in capture['events']):
        reasons.append('no door decision was recorded')
    expected = capture.get('expected')
    if type(expected) is not dict or set(expected) != {'commands', 'tick'}:
        reasons.append('the reviewer has not stated the expected command count and tick')
    bookmark = capture.get('bookmark')
    if type(bookmark) is not dict or set(bookmark) != {'interaction', 'asset', 'line'}:
        reasons.append('no bookmark names the interaction and line to stop at')
    elif bookmark['interaction'] < 1 or bookmark['interaction'] > count_interactions(capture):
        reasons.append('the bookmark names an interaction the capture does not contain')
    return reasons


def check_capture(capture, package, provider=PROVIDER):
    """Accept a complete capture of `package` under `provider`, or raise CaptureError naming the repair."""
    if capture.get('provider') != provider or capture.get('package') != package:
        raise CaptureError('mismatch', [f"captured {capture.get('provider')} package {capture.get('package')}, "
                                        f"current {provider} package {package}; capture Play again"])
    reasons = missing_inputs(capture)
    if reasons:
        raise CaptureError('incomplete', reasons)
    return capture


def interaction_actions(capture):
    """Yield the action mask at each fresh press, including debugger presses on the unlocked first door."""
    held = 0
    for event in capture['events']:
        if event[0] == 'interact':
            yield INTERACT_ACTION
        elif event[0] == 'edge':
            if event[2] & INTERACT_ACTION and not held & INTERACT_ACTION:
                yield event[2]
            held = event[2]


def count_interactions(capture):
    """Fresh presses of the interact action, from the debugger or input edges."""
    return sum(1 for _ in interaction_actions(capture))


def frames(capture):
    """Return the HeldActions frames that deliver the capture's inputs to a fresh generation, one digit each.

    Only held-action changes matter to the game, so each edge is one frame. A debugger interaction
    targets the first, unlocked door: it becomes a release, an interact press and the held state again.
    """
    held = 0
    values = []
    for event in capture['events']:
        if event[0] == 'edge':
            held = event[2]
            values.append(held)
        elif event[0] == 'interact':
            values.extend([0, INTERACT_ACTION, held])
    return ''.join(str(value) for value in values)


def decisions(capture):
    """Decisions of a capture as [tick, door, interactions, applied, request, status] rows."""
    return [event[1:] for event in capture['events'] if event[0] == 'decision']


def commands(rows):
    """Ticks at which a decision applied a door command."""
    applied = {}
    ticks = []
    for tick, door, _, count, _, _ in rows:
        if count > applied.get(door, 0):
            ticks.append(tick)
        applied[door] = count
    return ticks


def meets_expectation(capture, rows):
    """Whether replayed decision rows apply exactly the stated number of commands, the last at the stated tick."""
    ticks = commands(rows)
    expected = capture['expected']
    return len(ticks) == expected['commands'] and (expected['commands'] == 0 or ticks[-1] == expected['tick'])


def write_capture(path, capture):
    data = (json.dumps(capture, indent=2) + '\n').encode()
    if len(data) > MAX_FILE_BYTES:
        raise CaptureError('incomplete', ['capture exceeds its file bound'])
    Path(path).write_bytes(data)


def read_capture(path):
    data = Path(path).read_bytes()
    if len(data) > MAX_FILE_BYTES:
        raise CaptureError('incomplete', ['capture exceeds its file bound'])
    return json.loads(data)


def replay_rows(text):
    """Decision rows of a `--trace`/`--replay-trace` report."""
    value = json.loads(text)
    trace = value['trace']
    if type(trace) is not dict or set(trace) != {'frames', 'decisions'}:
        raise ValueError('trace replay fields')
    return trace['decisions']


class DebugHost:
    """One headless game host driven over its control socket, as the Editor's Play session drives it."""

    def __init__(self, build, game, work):
        parent, child = socket.socketpair()
        self.log = open(Path(work) / 'play-capture-host.log', 'wb')
        argv = [str(Path(build) / (game + '_host')), '--module', str(Path(build) / module_file(game)),
                '--control-fd', str(child.fileno()), '--project-id', '0000000000000002', '--game-id', '0000000000000003',
                '--project-epoch', '0000000000000001', '--generation', '0000000000000001', '--headless']
        self.process = subprocess.Popen(argv, pass_fds=(child.fileno(),), cwd=build, stdout=self.log, stderr=self.log)
        child.close()
        self.socket = parent
        self.socket.settimeout(HOST_TIMEOUT)
        self.buffer = b''
        self.request = 0
        self.session = None
        while self.session is None:
            event = self.read()
            if event.get('event') == 'SessionReady':
                self.session = event['session']
        self.status = self.debug({'version': 1, 'action': 'inspect'})

    def read(self):
        deadline = time.monotonic() + HOST_TIMEOUT
        while len(self.buffer) < LENGTH.size or len(self.buffer) < LENGTH.size + LENGTH.unpack_from(self.buffer)[0]:
            if time.monotonic() > deadline:
                raise TimeoutError('game host did not answer')
            chunk = self.socket.recv(65536)
            if not chunk:
                raise ConnectionError('game host closed its control socket')
            self.buffer += chunk
        size = LENGTH.unpack_from(self.buffer)[0]
        data = self.buffer[LENGTH.size:LENGTH.size + size]
        self.buffer = self.buffer[LENGTH.size + size:]
        return json.loads(data)

    def send(self, command, **fields):
        self.request += 1
        request = f'{self.request:016x}'
        data = json.dumps({'protocol': 1, 'session': self.session, 'epoch': '0000000000000001', 'request': request,
                           'command': command, **fields}, separators=(',', ':')).encode()
        self.socket.sendall(LENGTH.pack(len(data)) + data)
        return request

    def debug(self, payload):
        """Send one Script Debug request; return its reply, or raise when the module rejects it."""
        request = self.send('ScriptDebug', expected_generation='0000000000000001', extension=1,
                            payload=json.dumps(payload, separators=(',', ':')))
        while True:
            event = self.read()
            if event.get('event') == 'CommandResult' and event.get('request') == request:
                if event['status'] != 'Ok':
                    raise ValueError('script debug ' + payload['action'] + ' rejected: ' + event.get('message', ''))
                reply = json.loads(event['message'])
                if payload['action'] != 'trace':
                    self.status = reply
                return reply

    def command(self, action, **fields):
        return self.debug({'version': 1, 'action': action, 'session': self.status['session'],
                           'execution': self.status['execution'], 'stop': self.status['stop'], **fields})

    def interact(self):
        return self.command('interact', asset=DOOR_ASSET, amount=1)

    def close(self):
        try:
            self.send('Stop')
            self.process.wait(timeout=HOST_TIMEOUT)
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.socket.close()
            self.log.close()


def module_file(game):
    return {'win32': game + '.dll', 'darwin': game + '.so'}.get(__import__('sys').platform, game + '.so')


def capture_play(build, game, work, interactions, expected, line):
    """Play `interactions` debugger presses in a fresh host and return the capture, bookmarked before the last."""
    host = DebugHost(build, game, work)
    try:
        for _ in range(interactions):
            host.interact()
        capture = make_capture(host.debug({'version': 1, 'action': 'trace'}), expected,
                               {'interaction': interactions, 'asset': DOOR_ASSET, 'line': line})
        # A capture taken while the next press is stopped at the bookmark lacks that decision.
        host.command('breakpoint', asset=DOOR_ASSET, line=line, enabled=True)
        host.interact()
        incomplete = make_capture(host.debug({'version': 1, 'action': 'trace'}), expected, capture['bookmark'])
        host.command('continue')
        return capture, incomplete
    finally:
        host.close()


def stop_state(status):
    """The parts of a debugger stop a bookmark replay must reproduce."""
    frame = (status.get('frames') or [{}])[0]
    return {'line': frame.get('line'), 'invocation_tick': status.get('invocation_tick'), 'tick': status.get('tick'),
            'interactions': status.get('interactions'), 'staged_commands': status.get('staged_commands'),
            'applied': status.get('applied'), 'partial': status.get('partial')}


def replay_to_bookmark(build, game, work, capture):
    """Restart, replay the captured presses before the bookmark, stop at its line twice and resume once.

    Returns both stops and the resumed decisions; the caller compares them with the uninterrupted capture.
    """
    # Thanks to Ricardo Sisnett, "Bots at Work: Lessons on Deploying ML Bots in Your Game",
    # GDC 2023, slides 38–46, https://media.gdcvault.com/gdc2023/Slides/Bots_at_Work_Ricardo_Sisnett.pdf#page=45
    # for separating player actions from key polling. Only substitute equivalent debugger presses.
    for press, actions in enumerate(interaction_actions(capture), start=1):
        if actions != INTERACT_ACTION:
            raise CaptureError('unsupported', [
                f'Cannot replay press {press} with a lock or second door selected. '
                'Capture a new run using Space alone or Interact, or replay the held-action frames.'])
    bookmark = capture['bookmark']
    host = DebugHost(build, game, work)
    try:
        if host.status['package'] != capture['package'] or host.status['provider'] != capture['provider']:
            raise CaptureError('mismatch', [f"host runs package {host.status['package']}, capture recorded "
                                            f"{capture['package']}; capture Play again"])
        stops = []
        resumed = None
        for attempt in range(2):
            host.command('restart')
            for _ in range(bookmark['interaction'] - 1):
                host.interact()
            host.command('breakpoint', asset=bookmark['asset'], line=bookmark['line'], enabled=True)
            stops.append(stop_state(host.interact()))
            host.command('breakpoint', asset=bookmark['asset'], line=bookmark['line'], enabled=False)
            if attempt == 1:
                host.command('continue')
                resumed = make_capture(host.debug({'version': 1, 'action': 'trace'}))
            else:
                host.command('continue')
        return stops, decisions(resumed)
    finally:
        host.close()
