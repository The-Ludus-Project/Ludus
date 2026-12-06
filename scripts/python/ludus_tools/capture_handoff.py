"""Handoff notes that cite one detached capture and find it again after its bundles move (G4).

A note names one finding, the exact bundle it was made from and one viewer event or labeled
pass. The bundle id is a hash of the native manifest and artifact (graphics_capture.describe_binding),
so a note resolves to the same capture in any directory, and never to another capture with the same
World and target name. The contract is in docs/architecture/graphics-debugging.md,
"Hand off a capture finding".
"""

from __future__ import annotations

from pathlib import Path
import re

from . import graphics_capture as capture
from .errors import ToolingError

HANDOFF_FORMAT = 'ludus-capture-handoff'
VERSION = 1
# Bounds of one search, so a note never walks an unbounded tree.
MAX_BUNDLES = 256
MAX_SEARCH_DEPTH = 4
MAX_TEXT_BYTES = 4096
BUNDLE_ID = re.compile(r'[0-9a-f]{64}')
# Manifest fields a reader uses to tell two captures apart; absent ones are recorded as None.
IDENTITY_FIELDS = ('targetRole', 'targetName', 'world', 'producerIdentity', 'surfaceGeneration',
                   'hostedGeneration', 'hostedSequence', 'session', 'request', 'capturedFrame', 'backend', 'tool')
# Fields that tell captures with the same World and target name apart in a missing-capture report.
DISTINGUISHING_FIELDS = ('producerIdentity', 'surfaceGeneration', 'hostedGeneration', 'hostedSequence',
                         'session', 'request', 'capturedFrame')


def require(condition, message):
    if not condition:
        raise ToolingError('GraphicsCaptureHandoff', message)


def is_text(value):
    return type(value) is str and value != '' and len(value.encode()) <= MAX_TEXT_BYTES


def identify(native):
    """The identity fields of a native manifest, as a note records them."""
    return {field: native.get(field) for field in IDENTITY_FIELDS}


def check_evidence(evidence):
    require(type(evidence) is dict and len(evidence) == 1, 'Name one viewer event or one labeled pass.')
    if 'event' in evidence:
        require(type(evidence['event']) is int and evidence['event'] >= 0, 'A viewer event is a nonnegative number.')
    else:
        require(is_text(evidence.get('pass')), 'A labeled pass is a nonempty name.')
    return evidence


def write_note(bundle, output, finding, *, event=None, pass_name=None):
    """Write a handoff note citing the verified bundle at `bundle` and return it."""
    require(is_text(finding), 'Describe the finding in at most 4096 bytes.')
    require((event is None) != (pass_name is None), 'Name exactly one viewer event or labeled pass.')
    evidence = check_evidence({'event': event} if event is not None else {'pass': pass_name})
    summary = capture.verify(bundle)
    note = {'format': HANDOFF_FORMAT, 'version': VERSION, 'finding': finding,
            'capture': {'id': summary['id'], **identify(summary['capture'])}, 'evidence': evidence}
    require(not output.exists(), f'{output} already exists. Choose a new note path.')
    output.write_bytes(capture.encode(note))
    return note


def read_note(path):
    _, note = capture.load_document(path)
    require(note.get('format') == HANDOFF_FORMAT and type(note.get('version')) is int and note['version'] == VERSION,
            f'Expected a version {VERSION} capture handoff note.')
    require(is_text(note.get('finding')), 'The note states no finding.')
    cited = note.get('capture')
    require(type(cited) is dict and type(cited.get('id')) is str and BUNDLE_ID.fullmatch(cited['id']) is not None,
            'The note cites no capture bundle id.')
    require(set(cited) <= {'id', *IDENTITY_FIELDS}, 'The note cites unknown capture fields.')
    check_evidence(note.get('evidence'))
    return note


def find_bundles(root):
    """Bundle directories under `root`, at most MAX_SEARCH_DEPTH levels down, without following links."""
    found = []
    pending = [(root, 0)]
    while pending:
        directory, depth = pending.pop()
        if (directory / capture.BUNDLE_NAME).is_file():
            found.append(directory)
            require(len(found) <= MAX_BUNDLES, f'More than {MAX_BUNDLES} capture bundles under {root}.')
            continue
        if depth == MAX_SEARCH_DEPTH:
            continue
        for child in sorted(directory.iterdir()):
            if child.is_dir() and not child.is_symlink():
                pending.append((child, depth + 1))
    # The shallowest copy first, so a bundle beside the note wins over a nested copy of it.
    return sorted(found, key=lambda directory: (len(directory.relative_to(root).parts), directory.as_posix()))


def describe_candidate(root, directory):
    """A bundle's id and identity, read without verifying its files."""
    try:
        _, saved = capture.load_document(directory / capture.BUNDLE_NAME)
    except ToolingError as error:
        return {'bundle': directory.relative_to(root).as_posix(), 'id': None, 'unreadable': str(error)}
    native = saved.get('native') if type(saved.get('native')) is dict else {}
    return {'bundle': directory.relative_to(root).as_posix(), 'id': saved.get('id'), **identify(native)}


def describe_lookalike(candidate, cited):
    """A same-named capture's distinguishing fields, and which of them differ from the cited capture's.

    Per-process counters such as session and request often repeat across producers, so `differs` names
    only the fields a reader can use to tell this capture from the cited one.
    """
    described = {field: candidate[field] for field in ('bundle', 'id', *DISTINGUISHING_FIELDS)}
    described['differs'] = [field for field in DISTINGUISHING_FIELDS
                            if cited.get(field) is not None and candidate[field] != cited[field]]
    return described


def resolve(note_path, root):
    """Find the bundle a handoff note cites under `root`.

    Returns status resolved (the verified bundle and its viewer artifact), missing (no bundle has the
    cited id; captures with the same World and target name are listed with the fields that tell them
    apart, never resolved) or unverifiable (the cited bundle is present but its files changed).
    """
    note = read_note(note_path)
    cited = note['capture']
    candidates = [describe_candidate(root, directory) for directory in find_bundles(root)]
    matches = [candidate for candidate in candidates if candidate['id'] == cited['id']]
    lookalikes = [describe_lookalike(candidate, cited)
                  for candidate in candidates if candidate['id'] != cited['id'] and candidate.get('targetName') is not None
                  and candidate.get('targetName') == cited.get('targetName')
                  and candidate.get('world') == cited.get('world')]
    result = {'finding': note['finding'], 'evidence': note['evidence'], 'cited': cited, 'lookalikes': lookalikes}
    if not matches:
        return {**result, 'status': 'missing'}
    # Equal ids are equal manifests and artifacts, so any copy is the cited capture.
    bundle = matches[0]['bundle']
    try:
        summary = capture.verify(root / bundle)
    except ToolingError as error:
        return {**result, 'status': 'unverifiable', 'bundle': bundle, 'reason': str(error)}
    recorded = identify(summary['capture'])
    require(all(recorded[field] == value for field, value in cited.items() if field != 'id'),
            'The note cites this bundle but records different capture fields. Write the note again from the bundle.')
    return {**result, 'status': 'resolved', 'bundle': bundle, 'viewerArtifact': f"{bundle}/{summary['viewerArtifact']}",
            'copies': [match['bundle'] for match in matches[1:]]}
