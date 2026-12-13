"""Bounded client of the headless native Slang worker; no engine/editor startup."""
import json
import hashlib
import os
from pathlib import Path, PurePosixPath
import posixpath
import re
import socket
import struct
import time

MAX_MESSAGE_BYTES = 16 * 1024 * 1024
# The worker's request limits (MAX_SOURCE_FILES and MAX_SOURCE_BYTES in
# ludus/tooling/shader_compiler/compiler.hpp); one file is reserved for the generated defines root.
MAX_SOURCE_FILES = 256
MAX_SOURCE_BYTES = 4 * 1024 * 1024
DEFINES_ROOT = '__ludus_defines.slang'
INCLUDE_PATTERN = re.compile(r'^(\s*#\s*include\s+")([^"\n]+)"', re.M)
# Include files a shader may reach: Slang sources, and the C headers and .inc fragments shared with
# C++ (for example renderer/detail/deferred_binding_slots.inc). The Editor's preview snapshot
# (apps/editor/src/preview_shader_build.cpp, GetPreviewShaderIncludePatterns) captures the same suffixes.
SHADER_INCLUDE_SUFFIXES = ('.slang', '.h', '.inc')
# Windows workers listen on a local named pipe; elsewhere the endpoint is a Unix socket path.
PIPE_PREFIX = '\\\\.\\pipe\\'
# ERROR_PIPE_BUSY: every listening instance is serving, as a full Unix listen backlog would be.
PIPE_BUSY = 231
# Status::InvalidRequest: the worker read no valid request, so it could not echo the identity.
STATUS_INVALID_REQUEST = 2


class PipeStream:
    """Blocking named-pipe client with the socket calls exchange needs."""

    def __init__(self, endpoint, timeout):
        deadline = time.monotonic() + timeout
        while True:
            try:
                self._file = open(endpoint, 'r+b', buffering=0)
                return
            except OSError as error:
                if getattr(error, 'winerror', None) != PIPE_BUSY or time.monotonic() >= deadline:
                    raise
                time.sleep(0.01)

    def sendall(self, data):
        view = memoryview(data)
        while view:
            view = view[self._file.write(view):]

    def recv(self, count):
        return self._file.read(count) or b''

    def close(self):
        self._file.close()

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        self.close()


def connect(endpoint, timeout=120):
    """Open one worker connection; a pipe waits only for a free instance, not for replies."""
    if os.name == 'nt' and str(endpoint).startswith(PIPE_PREFIX):
        return PipeStream(str(endpoint), timeout)
    stream = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        stream.settimeout(timeout)
        stream.connect(str(endpoint))
    except OSError:
        stream.close()
        raise
    return stream


def receive(stream, count):
    result = bytearray()
    while len(result) < count:
        data = stream.recv(count - len(result))
        if not data:
            raise RuntimeError('Native shader worker disconnected')
        result.extend(data)
    return bytes(result)


def compile_stage(endpoint, args, lock, artifact, reflection, depfile):
    root = Path(args.source).parent
    files = {}
    for path in sorted(root.rglob('*')):
        if path.is_file():
            if path.is_symlink():
                raise RuntimeError('Native shader snapshot cannot contain symlinks')
            files[path.relative_to(root).as_posix()] = path.read_text(encoding='utf-8')
    require_request_bounds(files)
    request = {'version': 1, 'identity': 1, 'source': Path(args.source).name, 'entry': args.name,
               'stage': {'vertex': 0, 'fragment': 1, 'compute': 2}[args.graph_stage],
               'target': {'spirv': 0, 'glsl': 0, 'wgsl': 1, 'metal': 2, 'dxil': 4}[args.graph_target], 'files': files}
    if getattr(args, 'shader_debug', False):
        request['debug_information'] = True
    if getattr(args, 'graph_software_rays', False) and args.graph_target not in ('wgsl', 'dxil'):
        request['target'] = 0  # Ordinary SPIR-V compute before Metal translation; no ray capability.
    if getattr(args, 'native_ray_queries', False):
        request['target'] = 3  # Native SPIR-V 1.5 query profile, also used before Metal translation.
    result = exchange(endpoint, request)
    if result.get('compiler') != lock['slang']['version']:
        raise RuntimeError('Native shader worker version differs from SDK pin')
    if args.worker_identity and result.get('implementation') != args.worker_identity:
        raise RuntimeError('Native shader worker changed during build')
    if result['status'] != 0:
        raise RuntimeError('\n' + (result.get('diagnostics') or 'Native shader worker rejected request'))
    binary = bytes.fromhex(result['artifact'])
    reflected = bytes.fromhex(result['reflection'])
    if not binary or not reflected or max(len(binary), len(reflected)) > 2 * 1024 * 1024:
        raise RuntimeError('Native shader worker returned invalid artifact bounds')
    artifact.write_bytes(binary)
    reflection.write_bytes(reflected)
    # All possible compiler inputs were supplied through its closed filesystem.
    # Reporting the captured closure is conservative and includes every real input.
    escaped = [str(root / path).replace('\\', '\\\\').replace(' ', '\\ ') for path in files]
    depfile.write_text('artifact: ' + ' '.join(escaped) + '\n')


def require_request_bounds(files):
    """Name the counts when a stage snapshot exceeds what one worker request accepts.

    The worker cannot echo the identity of a request it cannot read, so checking here keeps
    the failure a stated limit rather than an unmatched reply.
    """
    total = sum(len(text.encode('utf-8')) for text in files.values())
    if len(files) > MAX_SOURCE_FILES or total > MAX_SOURCE_BYTES:
        raise RuntimeError(f'Native shader snapshot has {len(files)} files and {total} source bytes; one worker '
                           f'request accepts at most {MAX_SOURCE_FILES} files and {MAX_SOURCE_BYTES} bytes. '
                           'Remove includes the program does not use and build again.')


def exchange(endpoint, request):
    payload = json.dumps(request).encode('utf-8')
    if len(payload) > MAX_MESSAGE_BYTES:
        raise RuntimeError('Native shader snapshot exceeds protocol limit')
    with connect(endpoint) as stream:
        stream.sendall(struct.pack('<I', len(payload)) + payload)
        size, = struct.unpack('<I', receive(stream, 4))
        if size == 0 or size > MAX_MESSAGE_BYTES:
            raise RuntimeError('Native shader worker returned an invalid frame size')
        result = json.loads(receive(stream, size))
    if result.get('version') != 1:
        raise RuntimeError('Native shader worker protocol mismatch')
    if result.get('identity') != request['identity']:
        # A request the worker cannot read comes back unidentified; report the worker's reason.
        if result.get('identity') == 0 and result.get('status') == STATUS_INVALID_REQUEST and result.get('diagnostics'):
            raise RuntimeError(result['diagnostics'])
        raise RuntimeError('Native shader worker protocol mismatch')
    return result


def capture_include_closure(source, roots):
    """Return (files, origins) for source and every quoted include it reaches.

    Includes resolve against the including file's directory, then the roots, as Slang
    resolves them. Every quoted include is followed, including ones inside inactive
    preprocessor branches, so the snapshot is a superset of what the compiler reads.
    Unrelated files under the roots are not captured, so renderer growth does not reach
    the worker's file limit. Names keep their root-relative spelling; a name with
    different contents under two roots is rejected when the closure reaches it.
    Lowered LUSL may name a physical path relative to its generated directory.
    Map those includes to captured names only when the file is under a supplied root.
    """
    candidates = {}
    names_by_path = {}
    for root in roots:
        for path in sorted(root.rglob('*')):
            if path.suffix not in SHADER_INCLUDE_SUFFIXES or not path.is_file():
                continue
            relative = path.relative_to(root)
            if any(part.startswith('.') or part == 'out' for part in relative.parts):
                continue
            name = relative.as_posix()
            candidates.setdefault(name, []).append(path)
            names_by_path.setdefault(path, name)
    if source not in candidates or DEFINES_ROOT in candidates:
        raise RuntimeError('Native shader root is missing or uses a reserved filename')
    files = {}
    origins = {}
    total = 0
    pending = [source]
    while pending:
        name = pending.pop(0)
        if name in files:
            continue
        paths = candidates[name]
        if any(path.is_symlink() for path in paths):
            raise RuntimeError('Native shader include roots cannot contain symlinks')
        texts = {path.read_text(encoding='utf-8') for path in paths}
        if len(texts) != 1:
            raise RuntimeError('Ambiguous native shader include: ' + name)
        text = texts.pop()

        def capture_include(match):
            include = match[2]
            beside = posixpath.normpath((PurePosixPath(name).parent / include).as_posix())
            if beside in candidates:
                pending.append(beside)
            elif include in candidates:
                pending.append(include)
            elif Path(include).is_absolute() or '..' in PurePosixPath(include).parts:
                relocated = {names_by_path.get(Path(os.path.abspath(path.parent / include))) for path in paths}
                if len(relocated) != 1:
                    raise RuntimeError('Ambiguous native shader include: ' + include)
                target = relocated.pop()
                if target is not None:
                    pending.append(target)
                    virtual_include = posixpath.relpath(target, PurePosixPath(name).parent.as_posix())
                    return f'{match[1]}{virtual_include}"'
            return match[0]

        text = INCLUDE_PATTERN.sub(capture_include, text)
        total += len(text.encode('utf-8'))
        if len(files) + 1 >= MAX_SOURCE_FILES or total > MAX_SOURCE_BYTES:
            raise RuntimeError('Native shader include closure exceeds the worker request bounds')
        files[name] = text
        origins[name] = paths[0]
    return files, origins


def compile_raster_stage(endpoint, args, lock, stage, entry, target, artifact, reflection, depfile, extra):
    """Capture the source's include closure from its renderer/custom roots, then use the same native API.

    Explicit roots retain their relative names; ambiguous names are rejected when reached.
    No caller working directory or uncaptured include can enter the worker.
    """
    roots = [Path(args.source).resolve().parent, *(Path(p).resolve() for p in args.include)]
    source = Path(args.source).name
    files, origins = capture_include_closure(source, roots)
    defines = []
    for argument in extra:
        if argument.startswith('-D'):
            name, separator, value = argument[2:].partition('=')
            if not name or any(c in name + value for c in '\n\r\0'):
                raise RuntimeError('Invalid native shader preprocessor definition')
            defines.append('#define ' + name + ' ' + (value if separator else '1'))
    files[DEFINES_ROOT] = '\n'.join(defines) + '\n#include "' + source + '"\n'
    request = {'version': 1, 'identity': 1, 'source': DEFINES_ROOT, 'entry': entry,
               'stage': {'vertex': 0, 'fragment': 1, 'compute': 2}[stage],
               'target': {'spirv': 0, 'wgsl': 1, 'metal': 2}[target], 'files': files}
    result = exchange(endpoint, request)
    if result.get('compiler') != lock['slang']['version']:
        raise RuntimeError('Native shader worker version differs from SDK pin')
    if result['status'] != 0:
        raise RuntimeError('\n' + (result.get('diagnostics') or 'Native shader worker rejected request'))
    artifact.write_bytes(bytes.fromhex(result['artifact']))
    reflection.write_bytes(bytes.fromhex(result['reflection']))
    mask = bytes.fromhex(result['source_read_mask'])
    if len(mask) != len(files) or any(value not in (0, 1) for value in mask):
        raise RuntimeError('Invalid native shader dependency mask')
    escaped = [str(origins[name]).replace('\\', '\\\\').replace(' ', '\\ ')
               for index, name in enumerate(files) if name in origins and mask[index]]
    depfile.write_text('artifact: ' + ' '.join(escaped) + '\n')

    return {'implementation': result['implementation'], 'library_inventory_sha256': result['library_inventory_sha256'],
            'entry': entry, 'stage': stage, 'target': target,
            'sources': {name: hashlib.sha256(text.encode()).hexdigest() for name, text in files.items()}}
