"""Shared capture plan and admission checks for the native opacity fixture."""
import hashlib
import json
import re

SCENES = ('empty', 'opaque', 'masked', 'mixed')
EXTENT = 512
SAMPLES = 48
TIMING_SAMPLES = SAMPLES - 8
PANELS = ('rgba', 'linear.bin', 'gpu.bin', 'wall.bin', 'setup.bin', 'preview.txt')
CHECKS = ('preview.txt', 'reference.txt')
# Freeze these before running either layout. The small independent CPU/GPU
# regression uses the same linear tolerances and its own two-level display bound.
POLICY = {'max_display_delta': 0, 'linear_absolute': 0.001, 'linear_relative': 0.005,
          'minimum_gpu_ratio': 1.05}


def digest(path):
    checksum = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(1024 * 1024), b''):
            checksum.update(block)
    return checksum.hexdigest()


def plan(runs):
    """Directory, layout and scene in execution order. None runs the whole oracle."""
    yield 'check-A', 'A', None
    yield 'check-B', 'B', None
    for scene in SCENES:
        for number in range(1, runs + 1):
            order = [('control', 'A'), ('before', 'A'), ('after', 'B')]
            for role, layout in order if number % 2 else reversed(order):
                yield f'{role}-{number}', layout, scene


def run_id(session, directory, scene):
    return f'{session}-{directory}-{scene or "oracle"}'


def panels(directory, scene):
    for name in SCENES if scene is None else (scene,):
        for suffix in CHECKS if scene is None else PANELS:
            yield directory / f'{name}.{suffix}', name, suffix in CHECKS


def receipt_adapter(data, identity, scene, layout, is_check):
    # WriteReceipt in ray_opacity_tests.cpp writes actual capture values, then
    # backend, driver ID/version and the device UUID, LUID or Metal registry ID.
    workload = '64 64 16' if is_check else f'{EXTENT} {EXTENT} {SAMPLES}'
    prefix = f'{identity} {scene} {layout} {workload} 2 2 1 '
    record = data.decode('ascii')
    adapter = record.removeprefix(prefix)
    if (not record.startswith(prefix) or not re.fullmatch(r'\d+ \d+ \d+ [a-f0-9]{32}', adapter)
            or adapter.endswith('0' * 32)):
        raise ValueError(f'{identity}: wrong run, layout, workload or adapter for {scene}')
    return adapter


def read_panel(path, hashes):
    if path.is_symlink() or not path.is_file():
        raise ValueError(f'{path}: missing or linked artifact')
    data = path.read_bytes()
    if hashes is not None and hashlib.sha256(data).hexdigest() != hashes.get(path):
        raise ValueError(f'{path}: stale or modified artifact')
    return data


def inspect_run(root, session, directory, layout, scene):
    """Bind a successful process to its panels before running the next one."""
    identity = run_id(session, directory, scene)
    hashes = {}
    adapters = set()
    for path, name, is_receipt in panels(root / directory, scene):
        data = read_panel(path, None)
        if is_receipt:
            adapters.add(receipt_adapter(data, identity, name, layout, scene is None))
        hashes[path.name] = hashlib.sha256(data).hexdigest()
    if len(adapters) != 1:
        raise ValueError(f'{identity}: adapter changed during correctness checks')
    return adapters.pop(), hashes


def validate(before, after):
    """Check every receipt and return hashes to check on the bytes actually decoded."""
    root = before[0].parent
    runs = len(before)
    for directories, role in ((before, 'before'), (after, 'after')):
        if list(directories) != [root / f'{role}-{number}' for number in range(1, runs + 1)]:
            raise ValueError('Supply the complete ordered before/after directories from one measurement')
    metadata = json.loads((root / 'measurement.json').read_text(encoding='utf-8'))
    if not isinstance(metadata, dict):
        raise ValueError('Invalid measurement manifest')
    session = metadata.get('session')
    if (not isinstance(session, str) or not re.fullmatch('[0-9a-f]{32}', session)
            or metadata.get('runs') != runs or runs % 2 or metadata.get('policy') != POLICY
            or metadata.get('executable_sha256') != digest(root / 'benchmark-tests')):
        raise ValueError('Incomplete or incompatible measurement, policy or executable')
    records = metadata.get('records')
    if not isinstance(records, dict):
        raise ValueError('Missing run records')
    hashes = {}
    invocations = list(plan(runs))
    if len(records) != len(invocations):
        raise ValueError('Incomplete measurement or unexpected run records')
    for directory, layout, scene in invocations:
        identity = run_id(session, directory, scene)
        record = records.get(identity)
        if not isinstance(record, dict):
            raise ValueError(f'{identity}: missing run record')
        for path, name, is_receipt in panels(root / directory, scene):
            hashes[path] = record.get(path.name)
            if is_receipt:
                adapter = receipt_adapter(read_panel(path, hashes), identity, name, layout, scene is None)
                if adapter != metadata.get('adapter'):
                    raise ValueError(f'{identity}: adapter changed')
    return hashes
