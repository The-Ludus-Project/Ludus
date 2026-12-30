"""Offline CPU artifact builder and admission service for Ludus render graphs (CPU2).

Reuses render_graph_build's manifest validation, source snapshot, include closures,
settings constants and LUSL lowering while branching before GPU profile checks.
Compiles host-specific shared libraries (`shader-sharedlib`), checks host reflection
independently of GPU layouts, records per-pass/per-program requirements and source
mappings in a portable plan separate from executable bytes, and enforces an explicit
trust and authentication boundary before admitting any artifact package.

No GPU compilation, device enumeration or native code loading (`dlopen`) occurs here.
See docs/architecture/render-graph-authoring.md#cpu-execution-of-a-graph.
"""
from __future__ import annotations

from copy import deepcopy
import hashlib
import hmac
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

from . import render_graph as graph
from . import render_graph_buffers as buffers
from . import render_graph_build as build
from . import render_graph_language as language
from . import render_graph_ray as ray
from . import render_graph_ray_invocation as invocation
from . import render_graph_scene as scene_bundle
from .buildlock import BuildTreeLock
from .errors import ToolingError

# Mirrors modules/content/render_graph_format/include/ludus/content/render_graph_format/cpu_artifact.h.
CPU_ARTIFACT_VERSION = 3
CPU_ADAPTER_VERSION = 4
CPU_DISPATCH_VERSION = 1
CPU_GROUP_RANGE_DIMENSIONS = 3
MAX_CPU_BINDINGS = 32
MAX_CPU_ARTIFACT_BYTES = build.MAX_ARTIFACT_BYTES
CPU_LAYOUT_MAGIC = 0x4C4B434C
CPU_LAYOUT_VERSION = 2
CPU_PARAMETER_NAME_BYTES = 64
CPU_LAYOUT_HEADER_BYTES = 76
CPU_PARAMETER_RECORD_BYTES = 96
CPU_STAGE_FIELD_RECORD_BYTES = 20
MAX_CPU_STAGE_LOCATIONS = 16
MAX_CPU_GLOBAL_BYTES = 512
CPU_KERNEL_FAILURE_SYMBOL = 'LudusCpuTakeAccessFailures'
# CpuParameterKind, CpuResourceAccess, CpuComponentType, CpuTextureFormat, CpuStage and CpuInterpolation values of
# that header.
CPU_PARAMETER_KINDS = {'ConstantBuffer': 0, 'StructuredBuffer': 1, 'ByteAddressBuffer': 2, 'Texture2D': 3,
                       'StorageTexture2D': 4, 'Sampler': 5, 'StageInput': 6, 'StageOutput': 7, 'StageCoverage': 8}
CPU_RESOURCE_ACCESSES = {'read': 0, 'readWrite': 1, 'constant': 2}
CPU_COMPONENT_TYPES = {None: 0, 'float32': 1, 'uint32': 2}
CPU_TEXTURE_FORMATS = {None: 0, 'rgba8': 1, 'rgba16f': 2, 'rgba32f': 3, 'r32f': 4, 'r32ui': 5, 'rgba32ui': 6}
CPU_STAGES = {'compute': 0, 'vertex': 1, 'fragment': 2}
CPU_STAGE_DIRECTIONS = {'input': 0, 'output': 1}
CPU_INTERPOLATIONS = {'None': 0, 'Perspective': 1, 'Flat': 2, 'Position': 3}
# Globals that the raster wrappers declare. The raster executor owns them, so a render graph never binds them.
STAGE_INPUT_NAME = 'inputValues'
STAGE_OUTPUT_NAME = 'outputValues'
STAGE_COVERAGE_NAME = 'coverageValues'
STAGE_BUFFERS = {STAGE_INPUT_NAME: ('StageInput', 'read'), STAGE_OUTPUT_NAME: ('StageOutput', 'readWrite'),
                 STAGE_COVERAGE_NAME: ('StageCoverage', 'readWrite')}
_LAYOUT_HEADER = struct.Struct('<11I32s')
_PARAMETER_RECORD = struct.Struct(f'<8I{CPU_PARAMETER_NAME_BYTES}s')
_STAGE_FIELD_RECORD = struct.Struct('<5I')
LAYOUT_FILE_NAME = 'layout.bin'
# Force-included before Slang's generated C++; it checks every buffer and array index.
KERNEL_PRELUDE_NAME = 'cpu_kernel_prelude.h'

CPU_TARGET = 'cpu'
CPU_STAGE_TARGET = 'cpu-stages'
CPU_PACKAGE_KIND = 'CpuArtifactPackage'
CPU_FORMAT_NAME = 'shader-sharedlib'
DEFAULT_FP_MODE = 'precise'
DEFAULT_OPTIMIZATION = '2'
SUPPORTED_FP_MODES = ('precise', 'default', 'fast')
SUPPORTED_OPTIMIZATIONS = ('0', '1', '2', '3')
EVALUATE_STAGE_ENTRY = 'EvaluateStage'
DEFAULT_MAX_TEXTURE_EXTENT = 16384
DEFAULT_MAX_STORAGE_BYTES = ray.MAX_BUFFER_BYTES
DEFAULT_MAX_WORKGROUP_SIZE = (64, 64, 1)
DEFAULT_MAX_WORKGROUP_INVOCATIONS = 64
DEFAULT_MAX_LOCAL_PAYLOAD_BYTES = ray.MAX_LOCAL_PAYLOAD_BYTES
DEFAULT_TRUST_MODE = 'deny_all'
TRUST_MODES = ('deny_all', 'untrusted_project', 'authenticated')
TRUST_ENVELOPE_VERSION = 1
TRUST_ALGORITHM = 'hmac-sha256'
TRUST_FILE_NAME = 'trust.json'
STAGE_TIMEOUT_SECONDS = 120
HEX_DIGEST_PATTERN = re.compile(r'^[a-f0-9]{64}$')
PROGRAM_REQUIREMENTS = ('float64', 'group_barriers', 'storage_atomics', 'group_atomics', 'derivatives')
# scene_interface limits that the kernel enforces per launch item.
RAY_QUERY_BUDGETS = ('surface_queries', 'visibility_queries', 'line_queries')
PORTABLE_BUILT_INS = frozenset(('Clear', 'Accumulate', 'ToneMap', 'Upscale', 'Antialias', 'Raster', 'RayTracing',
                                'Present', 'Export'))

# slangc compiles this kernel with the host C++ compiler it selects for `shader-sharedlib`; the exported
# text records that compiler's own predefined macros. The library is read as bytes and never loaded.
DOWNSTREAM_PROBE_ENTRY = 'ProbeMain'
DOWNSTREAM_PROBE_SOURCE = '''RWStructuredBuffer<uint> Output;

[shader("compute")]
[numthreads(1, 1, 1)]
void ProbeMain()
{
    __requirePrelude(R"(
#define LUDUS_PROBE_TEXT_(value) #value
#define LUDUS_PROBE_TEXT(value) LUDUS_PROBE_TEXT_(value)
#if defined(__clang__)
#define LUDUS_PROBE_COMPILER "clang " LUDUS_PROBE_TEXT(__clang_major__) "." \\
    LUDUS_PROBE_TEXT(__clang_minor__) "." LUDUS_PROBE_TEXT(__clang_patchlevel__)
#elif defined(__GNUC__)
#define LUDUS_PROBE_COMPILER "gcc " LUDUS_PROBE_TEXT(__GNUC__) "." \\
    LUDUS_PROBE_TEXT(__GNUC_MINOR__) "." LUDUS_PROBE_TEXT(__GNUC_PATCHLEVEL__)
#elif defined(_MSC_FULL_VER) && defined(_M_ARM64)
#define LUDUS_PROBE_COMPILER "msvc " LUDUS_PROBE_TEXT(_MSC_FULL_VER) "." LUDUS_PROBE_TEXT(_MSC_BUILD) " arm64"
#elif defined(_MSC_FULL_VER) && defined(_M_X64)
#define LUDUS_PROBE_COMPILER "msvc " LUDUS_PROBE_TEXT(_MSC_FULL_VER) "." LUDUS_PROBE_TEXT(_MSC_BUILD) " x64"
#else
#error unrecognized host C++ compiler
#endif
#if defined(_MSC_VER)
#define LUDUS_PROBE_EXPORT extern "C" __declspec(dllexport)
#else
#define LUDUS_PROBE_EXPORT extern "C" __attribute__((visibility("default")))
#endif
LUDUS_PROBE_EXPORT const char LudusDownstreamCompiler[] = "ludus-downstream-compiler:" LUDUS_PROBE_COMPILER ";";
)");
    Output[0] = 1;
}
'''
_DOWNSTREAM_PROBE_RECORD = re.compile(
    rb'ludus-downstream-compiler:(?:(clang|gcc) ([0-9]+(?:\.[0-9]+)*)|(msvc) ([0-9.]+) (x64|arm64));')
# Driver names slangc searches on PATH. Its g++ entry replaces an equal clang++ entry (Apple ships both).
# Thanks to the Slang contributors, *slang-gcc-compiler-util.cpp* and *slang-downstream-compiler-util.cpp*, v2026.1.2
# (https://github.com/shader-slang/slang/tree/v2026.1.2/source/compiler-core), for the `-v` identification and
# selection rules. Ludus asks slangc for the result through the probe instead of repeating that selection.
DOWNSTREAM_DRIVERS = ('g++', 'clang++')
_DRIVER_VERSION = re.compile(r'^.*\b(clang|gcc|Apple LLVM) version ([0-9]+(?:\.[0-9]+)*).*$', re.M)
_DRIVER_TARGET = re.compile(r'^Target: *(\S+)\s*$', re.M)
DOWNSTREAM_REPAIR = ('install the C++ compiler this slangc uses and put it on PATH: g++ 9 or newer on Linux, the Xcode '
                     'command line tools on macOS, or the Visual Studio C++ tools on Windows')

# Scalar mappings between Slang CPU reflection JSON and fixed host byte widths.
SCALAR_BYTES = {
    'bool': 1,
    'int8': 1,
    'uint8': 1,
    'int16': 2,
    'uint16': 2,
    'float16': 2,
    'int32': 4,
    'uint32': 4,
    'float32': 4,
    'int64': 8,
    'uint64': 8,
    'float64': 8,
}
SCHEMA_SCALARS = {
    'Float32': ('float32', 1),
    'Float2': ('float32', 2),
    'Float3': ('float32', 3),
    'Float4': ('float32', 4),
    'UInt32': ('uint32', 1),
    'UInt2': ('uint32', 2),
    'UInt3': ('uint32', 3),
    'UInt4': ('uint32', 4),
    'Int32': ('int32', 1),
    'Int2': ('int32', 2),
    'Int3': ('int32', 3),
    'Int4': ('int32', 4),
}

# Slang's C++ target implements neither Interlocked functions nor Atomic<T> (error 36107). These generated
# equivalents call cpu_kernel_prelude.h, so authored and engine shader sources compile unchanged.
ATOMIC_OPERATIONS = (('Add', 'add'), ('And', 'and'), ('Or', 'or'), ('Xor', 'xor'), ('Min', 'min'), ('Max', 'max'),
                     ('Exchange', 'exchange'))
ATOMIC_SCALARS = ('uint', 'int')

# Semantic feature probes evaluated only on reachable shader definitions.
_COMMENTS_AND_STRINGS = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"', re.S)
_FLOAT64_TOKEN = re.compile(r'\b(?:double(?:[234](?:x[234])?)?|float64(?:x[234])?|Complex64|asdouble)\b')
_BARRIER_TOKEN = re.compile(
    r'\b(?:GroupMemoryBarrierWithGroupSync|AllMemoryBarrierWithGroupSync|'
    r'DeviceMemoryBarrierWithGroupSync|GroupMemoryBarrier|AllMemoryBarrier|DeviceMemoryBarrier)\b')
_ATOMIC_TOKEN = re.compile(
    r'\bInterlocked(?:Add|And|Or|Xor|Min|Max|Exchange|CompareExchange|CompareStore)\b')
_ATOMIC_STORAGE_TOKEN = re.compile(r'\bAtomic\s*<')
_GROUP_SHARED_DECLARATION = re.compile(r'\bgroupshared\s+([^;=\[]*?)\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^;]*?\]\s*)*[;=]')
_ATOMIC_BUFFER_DECLARATION = re.compile(
    r'\bRWStructuredBuffer\s*<\s*Atomic\s*<[^<>]*>\s*>\s*([A-Za-z_][A-Za-z0-9_]*)')
_DERIVATIVE_TOKEN = re.compile(r'\b(?:ddx|ddy|ddx_coarse|ddx_fine|ddy_coarse|ddy_fine|fwidth|fwidth_coarse|'
                               r'fwidth_fine)\b')
# These methods select a level from quad derivatives. SampleLevel, SampleGrad and SampleCmpLevelZero name theirs.
_IMPLICIT_LEVEL_TOKEN = re.compile(r'(?<=\.)(?:Sample|SampleBias|SampleCmp|CalculateLevelOfDetail|'
                                   r'CalculateLevelOfDetailUnclamped)(?=\s*\()')
# The same methods in Slang's emitted C++, which spells a call of an authored method differently.
_IMPLICIT_LEVEL_CALL = re.compile(r'[.>](Sample|SampleBias|SampleCmp)\(')
_IDENTIFIER_TOKEN = re.compile(r'\b[A-Za-z_][A-Za-z0-9_]*\b')
_FUNCTION_HEAD = re.compile(
    r'(?:^|[;\n}])\s*(?:\[[^\]]*\]\s*)*(?:static\s+|inline\s+|export\s+|noinline\s+)*'
    r'(?:[A-Za-z_][A-Za-z0-9_<>:,\s]*?)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\([^;{}]*\)\s*(?::\s*[A-Za-z0-9_]+)?\s*\{',
    re.S)
_STRUCT_HEAD = re.compile(r'\bstruct\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?::\s*[^{]+)?\{')
_CONST_DECL = re.compile(
    r'(?:^|[;\n}])\s*(?:static\s+)?const\s+([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*([^;]+);')
# A scene kernel includes each authored source in its own namespace and calls its functions by qualified name.
_AUTHORED_CALLBACK = re.compile(r'\bGraphSource[0-9]+::([A-Za-z_][A-Za-z0-9_]*)\s*\(')
_LINE_DIRECTIVE = re.compile(r'#line ([0-9]+) "([^"]+)"')
_CONTROL_KEYWORDS = frozenset(('if', 'for', 'while', 'switch', 'else', 'do', 'return', 'struct', 'class', 'namespace', 'cbuffer'))
_NON_CODE_FILES = ('.json', '.h')


def _fail_cpu(code, where, message, *, diagnostics=None, location=None):
    error = ToolingError('RenderGraphCpu' + code, (f'{where}: {message}')[:4096], location=location)
    if diagnostics is not None:
        error.diagnostics = diagnostics
    raise error


def _require_cpu(condition, code, where, message, *, diagnostics=None, location=None):
    if not condition:
        _fail_cpu(code, where, message, diagnostics=diagnostics, location=location)


def _normalize_os(raw_platform):
    if raw_platform.startswith('darwin'):
        return 'darwin'
    if raw_platform.startswith('linux'):
        return 'linux'
    if raw_platform in ('win32', 'cygwin', 'windows'):
        return 'windows'
    return raw_platform.lower()


def _normalize_arch(raw_machine):
    machine = raw_machine.lower()
    if machine in ('amd64', 'x86_64'):
        return 'x86_64'
    if machine in ('aarch64', 'arm64'):
        return 'arm64'
    return machine


def _default_isa(arch):
    if arch == 'arm64':
        return 'aarch64-neon'
    if arch == 'x86_64':
        return 'x86_64-sse2'
    return arch


def _default_abi(os_name, arch, pointer_bytes):
    model = 'llp64' if os_name == 'windows' and pointer_bytes == 8 else ('lp64' if pointer_bytes == 8 else 'ilp32')
    return f'{model}-{os_name}-{arch}'


def library_suffix(os_name=None):
    os_name = os_name or _normalize_os(sys.platform)
    if os_name == 'darwin':
        return '.dylib'
    if os_name == 'windows':
        return '.dll'
    return '.so'


def host_profile(*, os_name=None, architecture=None, abi=None, isa=None, pointer_bytes=None, endian=None,
                 fp_mode=DEFAULT_FP_MODE, optimization=DEFAULT_OPTIMIZATION, float64=True,
                 max_workgroup_size=DEFAULT_MAX_WORKGROUP_SIZE,
                 max_workgroup_invocations=DEFAULT_MAX_WORKGROUP_INVOCATIONS,
                 max_bindings=MAX_CPU_BINDINGS, max_storage_bytes=DEFAULT_MAX_STORAGE_BYTES,
                 max_texture_extent=DEFAULT_MAX_TEXTURE_EXTENT,
                 max_local_payload_bytes=DEFAULT_MAX_LOCAL_PAYLOAD_BYTES,
                 max_surface_queries=ray.SCENE_QUERY_LIMITS['MAX_SURFACE_QUERIES'],
                 max_visibility_queries=ray.SCENE_QUERY_LIMITS['MAX_VISIBILITY_QUERIES'],
                 max_line_queries=ray.SCENE_QUERY_LIMITS['MAX_LINE_QUERIES'],
                 max_artifact_bytes=MAX_CPU_ARTIFACT_BYTES,
                 supported_features=None):
    """Describe one CPU execution target deterministically without device enumeration."""
    _require_cpu(fp_mode in SUPPORTED_FP_MODES, 'Configuration', 'fp_mode',
                 f"unsupported fp_mode '{fp_mode}'; expected one of {SUPPORTED_FP_MODES}")
    optimization = str(optimization)
    _require_cpu(optimization in SUPPORTED_OPTIMIZATIONS, 'Configuration', 'optimization',
                 f"unsupported optimization '{optimization}'; expected one of {SUPPORTED_OPTIMIZATIONS}")
    resolved_os = _normalize_os(os_name if os_name is not None else sys.platform)
    resolved_arch = _normalize_arch(architecture if architecture is not None else platform.machine())
    resolved_ptr = pointer_bytes if pointer_bytes is not None else struct.calcsize('P')
    _require_cpu(resolved_ptr in (4, 8), 'Configuration', 'pointer_bytes', 'pointer width must be 4 or 8 bytes')
    resolved_endian = endian if endian is not None else sys.byteorder
    resolved_isa = isa if isa is not None else _default_isa(resolved_arch)
    resolved_abi = abi if abi is not None else _default_abi(resolved_os, resolved_arch, resolved_ptr)
    features = {
        'float64': bool(float64),
        'software_ray_queries': True,
        'raster_stage_wrappers': True,
        'hardware_ray_queries': False,
        'hardware_ray_pipeline': False,
        'storage_atomics': True,
        'group_barriers': True,
        'group_atomics': True,
        'derivatives': False,
        'metalfx_spatial': False,
    }
    if supported_features:
        for key, value in supported_features.items():
            _require_cpu(type(value) is bool, 'Configuration', f'supported_features.{key}', 'Boolean required')
            features[key] = value
    if not float64:
        features['float64'] = False
    return {
        'os': resolved_os,
        'architecture': resolved_arch,
        'abi': resolved_abi,
        'isa': resolved_isa,
        'pointer_bytes': resolved_ptr,
        'endian': resolved_endian,
        'target_format': CPU_FORMAT_NAME,
        'fp_mode': fp_mode,
        'optimization': optimization,
        'adapter_version': CPU_ADAPTER_VERSION,
        'supported_stages': ['vertex', 'fragment', 'compute'],
        'supported_features': features,
        'max_workgroup_size': list(max_workgroup_size),
        'max_workgroup_invocations': int(max_workgroup_invocations),
        'max_bindings': int(max_bindings),
        'max_storage_bytes': int(max_storage_bytes),
        'max_texture_extent': int(max_texture_extent),
        'max_local_payload_bytes': int(max_local_payload_bytes),
        'max_surface_queries': int(max_surface_queries),
        'max_visibility_queries': int(max_visibility_queries),
        'max_line_queries': int(max_line_queries),
        'max_artifact_bytes': int(max_artifact_bytes),
    }


def host_target_identity(host):
    """Return the immutable target-compatibility fields included in cache keys and trust envelopes."""
    return {
        'os': host['os'],
        'architecture': host['architecture'],
        'abi': host['abi'],
        'isa': host['isa'],
        'pointer_bytes': host['pointer_bytes'],
        'endian': host['endian'],
        'target_format': host['target_format'],
    }


def _strip_comments_and_strings(text):
    """Blank comments and string literals while keeping newlines intact for exact line mapping."""
    return _COMMENTS_AND_STRINGS.sub(lambda match: re.sub(r'[^\n]', ' ', match[0]), text)


def _match_brace(text, open_index):
    depth = 0
    for index in range(open_index, len(text)):
        char = text[index]
        if char == '{':
            depth += 1
        elif char == '}':
            depth -= 1
            if depth == 0:
                return index
    return -1


def _extract_definitions(closure, snapshot):
    """Index top-level functions, structs and constants across a program's captured closure."""
    functions = {}
    structs = {}
    constants = {}
    for relative in closure:
        if relative.endswith(_NON_CODE_FILES):
            continue
        raw = snapshot.files.get(relative)
        if raw is None:
            continue
        try:
            text = _strip_comments_and_strings(raw.decode('utf-8'))
        except UnicodeError:
            continue
        for match in _STRUCT_HEAD.finditer(text):
            name = match[1]
            open_brace = text.find('{', match.start())
            close_brace = _match_brace(text, open_brace)
            if close_brace != -1:
                line = text.count('\n', 0, match.start()) + 1
                structs.setdefault(name, []).append((relative, line, text[match.start():close_brace + 1]))
        for match in _FUNCTION_HEAD.finditer(text):
            name = match[1]
            if name in _CONTROL_KEYWORDS:
                continue
            open_brace = match.end() - 1
            close_brace = _match_brace(text, open_brace)
            if close_brace != -1:
                line = text.count('\n', 0, match.start()) + 1
                functions.setdefault(name, []).append((relative, line, text[match.start():close_brace + 1]))
        for match in _CONST_DECL.finditer(text):
            type_name = match[1]
            const_name = match[2]
            if type_name in _CONTROL_KEYWORDS:
                continue
            line = text.count('\n', 0, match.start()) + 1
            constants.setdefault(const_name, []).append((relative, line, match[0]))
    return functions, structs, constants


def _collect_global_storage(closure, snapshot):
    """Name the globals whose declaration decides an atomic update's storage class.

    Returns {name: (is_group_shared, is_atomic, source, line)} for `groupshared` variables and for buffers
    of Atomic<T>, whose method calls (`counters[0].add(1)`) carry no Interlocked token.
    """
    storage = {}
    for relative in closure:
        raw = snapshot.files.get(relative)
        if raw is None or relative.endswith(_NON_CODE_FILES):
            continue
        try:
            text = _strip_comments_and_strings(raw.decode('utf-8'))
        except UnicodeError:
            continue
        for match in _GROUP_SHARED_DECLARATION.finditer(text):
            is_atomic = _ATOMIC_STORAGE_TOKEN.search(match[1]) is not None
            storage[match[2]] = (True, is_atomic, relative, text.count('\n', 0, match.start()) + 1)
        for match in _ATOMIC_BUFFER_DECLARATION.finditer(text):
            storage.setdefault(match[1], (False, True, relative, text.count('\n', 0, match.start()) + 1))
    return storage


def _map_lowered_finding(finding, snapshot):
    """Name the authored file and line of a finding in Slang that luslc lowered, from its #line directives."""
    if not finding['source'].endswith('.lusl.slang'):
        return finding
    lines = snapshot.files[finding['source']].decode('utf-8').split('\n')
    for index in range(finding['line'] - 2, -1, -1):
        directive = _LINE_DIRECTIVE.match(lines[index])
        if directive is not None:
            # The directive numbers the line after it.
            return {**finding, 'source': directive[2], 'line': int(directive[1]) + finding['line'] - index - 2}
    return finding


def _scan_reachable_requirements(entry_names, closure, snapshot, *, stage):
    """Derive semantic feature requirements by walking only definitions reachable from entry_names."""
    functions, structs, constants = _extract_definitions(closure, snapshot)
    global_storage = _collect_global_storage(closure, snapshot)
    reachable_storage = {}
    queue = [name for name in entry_names if name in functions]
    visited_functions = set()
    visited_structs = set()
    visited_constants = set()
    findings = {
        'float64': [],
        'group_barriers': [],
        'storage_atomics': [],
        'group_atomics': [],
        'derivatives': [],
    }

    def record(feature, source, base_line, snippet, pattern):
        match = pattern.search(snippet)
        if match is not None:
            line = base_line + snippet.count('\n', 0, match.start())
            findings[feature].append({'source': source, 'line': line, 'symbol': match[0]})

    def check_snippet(source, base_line, snippet):
        record('float64', source, base_line, snippet, _FLOAT64_TOKEN)
        record('group_barriers', source, base_line, snippet, _BARRIER_TOKEN)
        record('storage_atomics', source, base_line, snippet, _ATOMIC_TOKEN)
        if stage == 'fragment':
            record('derivatives', source, base_line, snippet, _DERIVATIVE_TOKEN)
            # `proposal.Sample(...)` can also call an authored method. _compile_cpu_stage checks what was emitted.
            method = _IMPLICIT_LEVEL_TOKEN.search(snippet)
            if method is not None and method[0] not in functions:
                record('derivatives', source, base_line, snippet, _IMPLICIT_LEVEL_TOKEN)
        for identifier in set(_IDENTIFIER_TOKEN.findall(snippet)):
            if identifier in global_storage:
                reachable_storage[identifier] = global_storage[identifier]
            if identifier in functions and identifier not in visited_functions:
                queue.append(identifier)
            if identifier in structs and identifier not in visited_structs:
                visited_structs.add(identifier)
                for struct_source, struct_line, struct_body in structs[identifier]:
                    check_snippet(struct_source, struct_line, struct_body)
            if identifier in constants and identifier not in visited_constants:
                visited_constants.add(identifier)
                for const_source, const_line, const_body in constants[identifier]:
                    check_snippet(const_source, const_line, const_body)

    while queue:
        current = queue.pop(0)
        if current in visited_functions:
            continue
        visited_functions.add(current)
        for source, line, body in functions[current]:
            check_snippet(source, line, body)

    # Fallback: if an entry point wasn't matched syntactically (e.g. macro-generated, or defined by a scene
    # kernel's generated wrapper), scan only the files that name it for explicit requirement tokens while
    # ignoring comments and strings.
    unresolved = [name for name in entry_names if name not in functions]
    if unresolved:
        for relative in closure:
            if relative.endswith(_NON_CODE_FILES):
                continue
            raw = snapshot.files.get(relative)
            if raw is None:
                continue
            try:
                text = _strip_comments_and_strings(raw.decode('utf-8'))
            except UnicodeError:
                continue
            if any(re.search(r'\b' + re.escape(entry) + r'\b', text) for entry in unresolved):
                reachable_storage.update({name: value for name, value in global_storage.items() if value[2] == relative})
                for feature, pattern in (
                    ('float64', _FLOAT64_TOKEN),
                    ('group_barriers', _BARRIER_TOKEN),
                    ('storage_atomics', _ATOMIC_TOKEN),
                    ('derivatives', _DERIVATIVE_TOKEN if stage == 'fragment' else None),
                ):
                    if pattern is None:
                        continue
                    match = pattern.search(text)
                    if match is not None:
                        findings[feature].append({
                            'source': relative,
                            'line': text.count('\n', 0, match.start()) + 1,
                            'symbol': match[0],
                        })

    # A lexical scan cannot tell which operand an atomic updates. Conservatively require
    # group atomics whenever an atomic call accompanies reachable groupshared storage.
    for name, (is_group_shared, is_atomic, source, line) in sorted(reachable_storage.items()):
        finding = {'source': source, 'line': line, 'symbol': name}
        if is_group_shared and (is_atomic or findings['storage_atomics']):
            findings['group_atomics'].append(finding)
        elif is_atomic and not is_group_shared:
            findings['storage_atomics'].append(finding)

    return {
        'float64': bool(findings['float64']),
        'group_barriers': bool(findings['group_barriers']),
        'storage_atomics': bool(findings['storage_atomics']),
        'group_atomics': bool(findings['group_atomics']),
        'derivatives': bool(findings['derivatives']),
        'evidence': {key: _map_lowered_finding(value[0], snapshot) for key, value in findings.items() if value},
    }


def _program_entry_names(program):
    if 'ray_wrapper' in program:
        # Only the generated wrapper calls the authored callbacks, and it is not part of the captured closure.
        callbacks = sorted(set(_AUTHORED_CALLBACK.findall(program['ray_wrapper'])))
        return ['EvaluateGraphRay', 'rgEntry', program['function'], *callbacks]
    if 'forward_wrapper' in program:
        return ['rgEntry', program['function']]
    return [program['function']]


def _program_workgroup_size(program):
    if program['stage'] == 'compute':
        return list(program.get('ray_workgroup', program.get('workgroup', ray.DEFAULT_WORKGROUP_SIZE)))
    return [1, 1, 1]


def _program_entry_symbol(program):
    return 'rgEntry' if program['stage'] == 'compute' else EVALUATE_STAGE_ENTRY


def _program_source_label(program):
    return program.get('language_source', program['source'])


def _make_violation(configuration, node, source, missing_requirement, required, available, repair, *,
                    program=None, line=None):
    location = {'source': source}
    if line is not None:
        location['line'] = line
    record = {
        'configuration': configuration,
        'node': node,
        'program': program,
        'source': source,
        'missing_requirement': missing_requirement,
        'required': required,
        'available': available,
        'repair': repair,
        'location': location,
    }
    return record


def _format_violation(violation):
    where = f"{violation['configuration']}#{violation['node']}"
    if violation['program']:
        where += f" ({violation['program']})"
    source = violation['source']
    if 'line' in violation['location']:
        source += f":{violation['location']['line']}"
    return (f"{where} [{source}]: missing '{violation['missing_requirement']}' "
            f"(required {violation['required']}, available {violation['available']}). "
            f"Repair: {violation['repair']}")


def _check_feature_requirement(violations, *, configuration, node, program_id, source, requirements,
                               host, feature, label, repair):
    if requirements.get(feature) and not host['supported_features'].get(feature, False):
        evidence = requirements.get('evidence', {}).get(feature, {})
        mapped_source = evidence.get('source', source)
        if mapped_source.endswith('.lusl.slang'):
            mapped_source = mapped_source.removesuffix('.slang')
        violations.append(_make_violation(
            configuration, node, mapped_source, feature, f'{label} = True', f'{label} = False', repair,
            program=program_id, line=evidence.get('line')))


def describe_ray_pass(plan, operation, technique, programs, ray_profiles):
    """Describe what one portable ray pass dispatches, in the values CpuRayPassDescription takes.

    The kernel identity and program index select the authored callbacks. The traversal and query budgets are
    compiled into that kernel and recorded for inspection; a CPU build never substitutes either.
    """
    kernel, program = ray.find_compute_kernel(ray_profiles, plan, operation, build)
    interface = (technique or {}).get('scene_interface', {})
    launch = {key: operation[key] for key in ('work_items', 'dimensions') if key in operation}
    return {
        'device': CPU_TARGET,
        'kernel': kernel,
        'program': program,
        'traversal': invocation.resolve_traversal(operation['pipeline']),
        'group_size': list(_program_workgroup_size(programs[kernel])),
        'launch': launch,
        'accumulation_samples': operation.get('accumulation', {}).get('samples', 0),
        'tone_mapping_exposure': float(operation.get('tone_mapping', {}).get('exposure', 0)),
        'scene_data': operation.get('scene_data', scene_bundle.ALL_DATA),
        'query_budgets': {key: interface.get(key, 0) for key in RAY_QUERY_BUDGETS},
        'buffers': [{'resource': use['resource'], 'slot': use.get('binding_slot', use['slot']),
                     'input_version': use.get('input_version'), 'output_version': use.get('output_version')}
                    for use in operation.get('persistent_buffers', ())],
    }


def analyze_plan(plan, programs, techniques, schemas, closures, snapshot, *, host, settings=(), ray_profiles=(),
                 stage_nodes=None):
    """Derive requirements, source mappings and whole-plan admission against one CPU profile.

    Validates every reachable pass and program before any compilation or dispatch.
    A stage-only build checks just the requested shader nodes against the original linked configuration.
    Resource limits for such a build belong to per-pass eligibility at the requested view size.
    Never modifies the plan, never falls back to another device or lower precision,
    and collects all violations into the returned report. ray_profiles, the linked ray kernels
    from prepare_sources, adds the kernel, callback program and traversal of each portable ray pass.
    """
    configuration = plan['configuration']
    violations = []
    pass_records = []
    program_records = {}
    aggregated = {
        'float64': False,
        'hardware_ray_queries': False,
        'hardware_ray_pipeline': False,
        'software_ray_queries': False,
        'group_barriers': False,
        'storage_atomics': False,
        'group_atomics': False,
        'derivatives': False,
        'built_ins': [],
    }
    settings_digest = build.identity(list(settings))

    # Resource-level limits checked against the single CPU profile.
    resources = plan.get('resources', {}) if stage_nodes is None else {}
    for resource_name, resource in sorted(resources.items()):
        kind = resource.get('type', '')
        owner_pass = next((operation for operation in plan['passes']
                           if resource_name in json.dumps(operation, sort_keys=True)), None)
        node_id = owner_pass['id'] if owner_pass else '<resources>'
        source = owner_pass.get('source', plan.get('asset', configuration)) if owner_pass else plan.get('asset', configuration)
        if kind == 'Buffer':
            byte_capacity = resource.get('width', 0)
            if 'stride' in resource and 'count' in resource:
                if resource['count'] == 'ColorTarget':
                    owner_pass = next((operation for operation in plan['passes']
                                       if any(use['resource'] == resource_name
                                              for use in operation.get('buffers', {}).values())), None)
                    if owner_pass is None:
                        continue
                byte_capacity = max(byte_capacity, graph.resolve_structured_buffer_bytes(resources, owner_pass, resource))
            if byte_capacity > host['max_storage_bytes']:
                violations.append(_make_violation(
                    configuration, node_id, source, 'resource_limit.max_storage_bytes',
                    byte_capacity, host['max_storage_bytes'],
                    f"reduce Buffer '{resource_name}' size to at most {host['max_storage_bytes']} bytes or select a device with more memory"))
        elif kind in ('ColorTexture', 'DepthTexture', 'StorageTexture'):
            width = resource.get('width', 0)
            height = resource.get('height', 0)
            max_dimension = max(width, height)
            if max_dimension > host['max_texture_extent']:
                violations.append(_make_violation(
                    configuration, node_id, source, 'resource_limit.max_texture_extent',
                    max_dimension, host['max_texture_extent'],
                    f"reduce texture '{resource_name}' dimensions to at most {host['max_texture_extent']} pixels or select a capable device"))

    for operation in plan['passes']:
        node_id = operation['id']
        if stage_nodes is not None and node_id not in stage_nodes:
            continue
        kind = operation['kind']
        source = operation.get('source', plan.get('asset', configuration))
        technique_id = operation.get('technique')
        technique = techniques.get(technique_id) if technique_id else None
        pass_requirements = {
            'float64': False,
            'hardware_ray_queries': False,
            'hardware_ray_pipeline': False,
            'software_ray_queries': False,
            'group_barriers': False,
            'storage_atomics': False,
            'group_atomics': False,
            'derivatives': False,
        }
        pass_programs = []
        ray_launch = None

        if kind not in PORTABLE_BUILT_INS:
            violations.append(_make_violation(
                configuration, node_id, source, f'built_in.{kind}', kind, 'unsupported on CPU',
                f"replace '{kind}' with a supported portable node or select a GPU that implements it"))
        elif kind not in aggregated['built_ins']:
            aggregated['built_ins'].append(kind)

        algorithm = operation.get('algorithm', '')
        if (technique_id and technique_id.startswith('MetalFxSpatial')) or algorithm.startswith('MetalFxSpatial'):
            if not host['supported_features'].get('metalfx_spatial', False):
                violations.append(_make_violation(
                    configuration, node_id, source, 'metalfx_spatial', True, False,
                    'replace MetalFX Spatial upscale with BilinearUpscale or run on a Metal-capable GPU'))

        if kind == 'RayTracing':
            pipeline = operation['pipeline']
            execution_type = invocation.resolve_type(pipeline)
            traversal = invocation.resolve_traversal(pipeline)
            if execution_type == invocation.HARDWARE_PIPELINE:
                pass_requirements['hardware_ray_pipeline'] = True
                pass_requirements['hardware_ray_queries'] = True
                aggregated['hardware_ray_pipeline'] = True
                aggregated['hardware_ray_queries'] = True
                if not host['supported_features'].get('hardware_ray_pipeline', False):
                    violations.append(_make_violation(
                        configuration, node_id, source, 'hardware_ray_pipeline',
                        'RayTracing (hardware pipeline)', False,
                        'select Compute invocation with ComputeBvh or TriangleLoop traversal, or run on a capable GPU'))
            elif traversal == invocation.NATIVE_QUERY:
                pass_requirements['hardware_ray_queries'] = True
                aggregated['hardware_ray_queries'] = True
                if not host['supported_features'].get('hardware_ray_queries', False):
                    violations.append(_make_violation(
                        configuration, node_id, source, 'hardware_ray_queries',
                        'NativeQuery (hardware inline ray query)', False,
                        'switch traversal to ComputeBvh or TriangleLoop for portable execution, or select a GPU with inline ray queries'))
            else:
                pass_requirements['software_ray_queries'] = True
                aggregated['software_ray_queries'] = True

            group_size = pipeline.get('state', {}).get('group_size', list(ray.DEFAULT_WORKGROUP_SIZE))
            invocations = group_size[0] * group_size[1] * group_size[2]
            if invocations > host['max_workgroup_invocations']:
                violations.append(_make_violation(
                    configuration, node_id, source, 'resource_limit.max_workgroup_invocations',
                    invocations, host['max_workgroup_invocations'],
                    f"reduce workgroup size {group_size} so X*Y*Z <= {host['max_workgroup_invocations']}"))
            for axis, extent in enumerate(group_size):
                if extent > host['max_workgroup_size'][axis]:
                    violations.append(_make_violation(
                        configuration, node_id, source, f'resource_limit.max_workgroup_size[{axis}]',
                        extent, host['max_workgroup_size'][axis],
                        f"reduce workgroup axis {axis} to at most {host['max_workgroup_size'][axis]}"))

            if technique and 'scene_interface' in technique:
                interface = technique['scene_interface']
                local_payload = interface.get('local_payload_bytes', 0)
                if local_payload > host['max_local_payload_bytes']:
                    violations.append(_make_violation(
                        configuration, node_id, source, 'resource_limit.max_local_payload_bytes',
                        local_payload, host['max_local_payload_bytes'],
                        f"reduce scene_interface.local_payload_bytes to at most {host['max_local_payload_bytes']}"))
                for field in RAY_QUERY_BUDGETS:
                    limit_key = f'max_{field}'
                    requested = interface.get(field, 0)
                    if requested > host[limit_key]:
                        violations.append(_make_violation(
                            configuration, node_id, source, f'resource_limit.{limit_key}',
                            requested, host[limit_key],
                            f"reduce scene_interface.{field} to at most {host[limit_key]}"))

            if ray_profiles and pass_requirements['software_ray_queries']:
                ray_launch = describe_ray_pass(plan, operation, technique, programs, ray_profiles)
                pass_programs.append(ray_launch['kernel'])
            assigned_programs = [shader['program'] for shader in pipeline.get('shaders', [])]
            for pid in assigned_programs:
                if pid in programs:
                    pass_programs.append(pid)
            if not pass_programs:
                for pid, program in sorted(programs.items()):
                    if program['stage'] == 'compute' and 'ray_wrapper' in program:
                        pass_programs.append(pid)
        elif technique is not None:
            for stage in ('vertex', 'fragment'):
                if stage in technique and technique[stage] in programs:
                    pass_programs.append(technique[stage])

        for use in operation.get('external_inputs', ()):
            violations.append(_make_violation(
                configuration, node_id, source, 'external_input', use['resource'], 'unsupported on CPU',
                f"replace the external Buffer on port '{use['port']}' with graph-owned storage, or select a GPU"))

        # Check pass binding count against host budget.
        pass_bindings = (len(operation.get('persistent_buffers', ())) +
                         len(operation.get('storage_textures', ())) +
                         len(buffers.get_sampled_textures(operation)))
        for pid in pass_programs:
            pass_bindings += len(programs[pid].get('bindings', ()))
        if pass_bindings > host['max_bindings']:
            violations.append(_make_violation(
                configuration, node_id, source, 'resource_limit.max_bindings',
                pass_bindings, host['max_bindings'],
                f"reduce bindings on pass '{node_id}' to at most {host['max_bindings']}"))

        # Check each reachable program referenced by this pass.
        for pid in pass_programs:
            program = programs[pid]
            if 'forward_wrapper' in program:
                violations.append(_make_violation(
                    configuration, node_id, source, 'forward_scene_interface', True, False,
                    'use a raster technique whose vertex and fragment programs declare schemas, or select a GPU target; '
                    'the CPU executor does not provide the forward scene, light and shadow bindings', program=pid))
                continue
            if pid not in program_records:
                closure = closures[pid]
                entry_names = _program_entry_names(program)
                reqs = _scan_reachable_requirements(entry_names, closure, snapshot, stage=program['stage'])
                program_source = _program_source_label(program)
                program_records[pid] = {
                    'id': pid,
                    'stage': program['stage'],
                    'entry': _program_entry_symbol(program),
                    'function': program['function'],
                    'workgroup_size': _program_workgroup_size(program),
                    'source': program_source,
                    'compiled_source': program['source'],
                    'requirements': {key: reqs[key] for key in PROGRAM_REQUIREMENTS},
                    'evidence': reqs['evidence'],
                    'source_map': {
                        'source': program_source,
                        'function': program['function'],
                        'input_schema': program['input'],
                        'output_schema': program['output'],
                        'closure': {path: build.digest(snapshot.files[path]) for path in closure},
                    },
                    'settings_digest': settings_digest,
                }
            record = program_records[pid]
            reqs = record['requirements']
            # Raster wrappers evaluate a single value with no authored workgroup.
            group_host = host if record['stage'] == 'compute' else {'supported_features': {}}
            for key in PROGRAM_REQUIREMENTS:
                if reqs[key]:
                    pass_requirements[key] = True
                    aggregated[key] = True
            _check_feature_requirement(
                violations, configuration=configuration, node=node_id, program_id=pid, source=record['source'],
                requirements={**reqs, 'evidence': record['evidence']}, host=host, feature='float64',
                label='float64',
                repair='select a CPU or GPU with native binary64 support, or author float32 arithmetic explicitly')
            _check_feature_requirement(
                violations, configuration=configuration, node=node_id, program_id=pid, source=record['source'],
                requirements={**reqs, 'evidence': record['evidence']}, host=group_host, feature='group_barriers',
                label='group_barriers',
                repair='use a compute stage on a host supporting group barriers')
            _check_feature_requirement(
                violations, configuration=configuration, node=node_id, program_id=pid, source=record['source'],
                requirements={**reqs, 'evidence': record['evidence']}, host=group_host, feature='group_atomics',
                label='group_atomics',
                repair='use a compute stage on a host supporting group atomics')
            _check_feature_requirement(
                violations, configuration=configuration, node=node_id, program_id=pid, source=record['source'],
                requirements={**reqs, 'evidence': record['evidence']}, host=host, feature='storage_atomics',
                label='storage_atomics',
                repair='remove the Interlocked update or select a device with storage atomics')
            _check_feature_requirement(
                violations, configuration=configuration, node=node_id, program_id=pid, source=record['source'],
                requirements={**reqs, 'evidence': record['evidence']}, host=host, feature='derivatives',
                label='derivatives',
                repair='remove ddx/ddy/fwidth from fragment stages, replace Sample and SampleBias with SampleLevel, or '
                       'select a GPU target; the CPU rasterizer does not evaluate 2x2 quads')

        record = {
            'node': node_id,
            # Preserve the selected DAG separately from the physical dispatch order. Accumulate and
            # ToneMap own semantic versions even when the scene kernel executes them in one dispatch.
            'dependencies': operation.get('dependencies', []),
            **{key: operation[key] for key in ('attachments', 'visibility', 'visibility_depth', 'resource',
                'version', 'accumulation', 'tone_mapping', 'storage_texture', 'storage_textures',
                'sampled_textures', 'external_inputs', 'buffers', 'view', 'scene') if key in operation},
            'kind': kind,
            'technique': technique_id,
            'source': source,
            'programs': pass_programs,
            'requirements': pass_requirements,
            **({'ray': ray_launch} if ray_launch is not None else {}),
        }
        if kind == 'Raster' and technique is not None and 'attachments' in operation:
            # Fixed-function state that the host reproduces in CpuRasterPass: the recipes that the GPU package uses.
            record['raster'] = {'recipes': technique['recipes'], 'attachments': operation['attachments']}
        pass_records.append(record)

    return {
        'configuration': configuration,
        'settings_digest': settings_digest,
        'passes': pass_records,
        'programs': program_records,
        'requirements': aggregated,
        'violations': violations,
    }


def _raise_if_violations(analysis):
    violations = analysis['violations']
    if not violations:
        return
    summary = '; '.join(_format_violation(item) for item in violations[:4])
    if len(violations) > 4:
        summary += f' (+{len(violations) - 4} more)'
    _fail_cpu('Admission', analysis['configuration'], summary,
              diagnostics=violations, location=violations[0]['location'])


def cpu_atomic_source():
    """Return Slang declarations that implement Interlocked functions and Atomic<T> for the C++ target."""
    # This prelude is generated only for CPU builds. Use the default target arm because Slang
    # checks every arm of an authored __target_switch, including LUSL's SPIR-V exchange loop.
    # Constraining these intrinsics to cpp makes even that inactive arm fail capability checking.
    lines = ['// Generated CPU atomics; see cmake/shaders/cpu_kernel_prelude.h.', 'struct LudusCpuAtomic<T>', '{',
             '    T Value;', '};']
    for scalar in ATOMIC_SCALARS:
        methods = []
        for name, method in ATOMIC_OPERATIONS:
            function = f'LudusCpuAtomic{name}'
            interlocked = f'LudusCpuInterlocked{name}'
            lines += [f'{scalar} {function}(__ref {scalar} destination, {scalar} value)',
                      '{', '    __target_switch', '    {', '    default:',
                      f'        __intrinsic_asm "::ludus_cpu_kernel::Atomic{name}($0, $1)";', '    }', '}',
                      f'void {interlocked}(__ref {scalar} destination, {scalar} value) {{ {function}(destination, value); }}',
                      f'void {interlocked}(__ref {scalar} destination, {scalar} value, out {scalar} outOriginal)'
                      f' {{ outOriginal = {function}(destination, value); }}']
            methods.append(f'    [mutating] {scalar} {method}({scalar} value) {{ return {function}(this.Value, value); }}')
        exchange = 'LudusCpuAtomicCompareExchange'
        lines += [f'{scalar} {exchange}(__ref {scalar} destination, {scalar} comparison, {scalar} value)',
                  '{', '    __target_switch', '    {', '    default:',
                  '        __intrinsic_asm "::ludus_cpu_kernel::AtomicCompareExchange($0, $1, $2)";', '    }', '}',
                  f'void LudusCpuInterlockedCompareExchange(__ref {scalar} destination, {scalar} comparison, '
                  f'{scalar} value, out {scalar} outOriginal) {{ outOriginal = {exchange}(destination, comparison, value); }}',
                  f'void LudusCpuInterlockedCompareStore(__ref {scalar} destination, {scalar} comparison, {scalar} value)'
                  f' {{ {exchange}(destination, comparison, value); }}',
                  f'extension LudusCpuAtomic<{scalar}>', '{', *methods,
                  f'    [mutating] {scalar} compareExchange({scalar} comparison, {scalar} value)'
                  f' {{ return {exchange}(this.Value, comparison, value); }}',
                  f'    [mutating] {scalar} sub({scalar} value) {{ return LudusCpuAtomicAdd(this.Value, {scalar}(0) - value); }}',
                  f'    [mutating] {scalar} load() {{ return LudusCpuAtomicOr(this.Value, {scalar}(0)); }}',
                  f'    [mutating] void store({scalar} value) {{ LudusCpuAtomicExchange(this.Value, value); }}', '}']
    # Raw buffers call the same operations as methods on a byte offset; HLSL defines them for unsigned words.
    lines += ['extension RWByteAddressBuffer', '{']
    for name, operands, call in (
            *((name, 'uint value', 'value') for name, _ in ATOMIC_OPERATIONS),
            ('CompareExchange', 'uint comparison, uint value', 'comparison, value')):
        values = ', '.join(f'${index + 2}' for index in range(call.count(',') + 1))
        function = f'LudusCpuRaw{name}'
        store = 'CompareStore' if name == 'CompareExchange' else name
        lines += [f'    uint {function}(uint offset, {operands})', '    {', '        __target_switch', '        {',
                  '        default:', f'            __intrinsic_asm "::ludus_cpu_kernel::Atomic{name}'
                  f'(::ludus_cpu_kernel::GetRawWord($0, $1), {values})";', '        }', '    }',
                  f'    void LudusCpuInterlocked{store}(uint offset, {operands}) {{ {function}(offset, {call}); }}',
                  f'    void LudusCpuInterlocked{name}(uint offset, {operands}, out uint outOriginal)'
                  f' {{ outOriginal = {function}(offset, {call}); }}']
    lines += ['}', '#define Atomic LudusCpuAtomic',
              'void LudusCpuGroupSync() { __target_switch { default: '
              '__intrinsic_asm "::ludus_cpu_kernel::Sync()"; } }',
              'void LudusCpuFence() { __target_switch { default: '
              '__intrinsic_asm "::ludus_cpu_kernel::Fence()"; } }']
    for scope in ('Group', 'Device', 'All'):
        lines += [f'#define {scope}MemoryBarrierWithGroupSync LudusCpuGroupSync',
                  f'#define {scope}MemoryBarrier LudusCpuFence']
    for name in [item[0] for item in ATOMIC_OPERATIONS] + ['CompareExchange', 'CompareStore']:
        lines.append(f'#define Interlocked{name} LudusCpuInterlocked{name}')
    return '\n'.join(lines) + '\n'


def cpu_stage_wrapper(program, schemas):
    """Wrap authored vertex/fragment bodies as host-callable compute kernels; keep compute intact."""
    base_source = cpu_atomic_source() + build.shader_source(program, schemas)
    stage = program['stage']
    if stage == 'compute':
        return base_source, 'rgEntry', _program_workgroup_size(program)
    inputs = f"StructuredBuffer<{program['input']}> {STAGE_INPUT_NAME};"
    if stage == 'vertex':
        return (base_source + f"""
{inputs}
RWStructuredBuffer<{program['output']}> {STAGE_OUTPUT_NAME};
[numthreads(1, 1, 1)]
void {EVALUATE_STAGE_ENTRY}(uint3 index : SV_DispatchThreadID)
{{
    {STAGE_OUTPUT_NAME}[index.x] = rgEntry({STAGE_INPUT_NAME}[index.x]);
}}
""", EVALUATE_STAGE_ENTRY, [1, 1, 1])
    if stage == 'fragment' and program['output'] in ('Color', 'Depth'):
        # A compute kernel has no `discard`. Record it and keep running, as a GPU helper lane does after a demotion.
        # The prelude then ignores failed bounds checks until the fragment ends, and the host drops its color and
        # depth. Raster programs cannot write any other resource.
        discard = """void LudusCpuDiscard() { __target_switch { default: __intrinsic_asm "::ludus_cpu_kernel::Discard()"; } }
uint LudusCpuTakeDiscard() { __target_switch { default: __intrinsic_asm "::ludus_cpu_kernel::TakeDiscard()"; } }
#define discard LudusCpuDiscard()
"""
        has_color = program['output'] == 'Color'
        outputs = f'RWStructuredBuffer<float4> {STAGE_OUTPUT_NAME};\n' if has_color else ''
        result = f'{STAGE_OUTPUT_NAME}[index.x] = ' if has_color else ''
        return (discard + base_source + f"""
{inputs}
{outputs}RWStructuredBuffer<uint> {STAGE_COVERAGE_NAME};
[numthreads(1, 1, 1)]
void {EVALUATE_STAGE_ENTRY}(uint3 index : SV_DispatchThreadID)
{{
    {result}rgEntry({STAGE_INPUT_NAME}[index.x]);
    {STAGE_COVERAGE_NAME}[index.x] = 1u - LudusCpuTakeDiscard();
}}
""", EVALUATE_STAGE_ENTRY, [1, 1, 1])
    _fail_cpu('UnsupportedStage', program['id'],
              f"stage '{stage}' with output '{program.get('output')}' has no CPU wrapper")


def _expected_type_layout(reflected_type, where):
    """Validate and normalize one reflected host type (scalar, vector, matrix, or struct)."""
    _require_cpu(type(reflected_type) is dict, 'Reflection', where, 'type descriptor must be an object')
    kind = reflected_type.get('kind')
    if kind == 'scalar':
        scalar = reflected_type.get('scalarType')
        _require_cpu(scalar in SCALAR_BYTES, 'Reflection', where, f"unsupported scalar type '{scalar}'")
        return {'kind': 'scalar', 'scalarType': scalar, 'byteSize': SCALAR_BYTES[scalar], 'alignment': SCALAR_BYTES[scalar]}
    if kind == 'vector':
        count = reflected_type.get('elementCount')
        _require_cpu(type(count) is int and 2 <= count <= 4, 'Reflection', where, f'invalid vector length {count}')
        element = _expected_type_layout(reflected_type.get('elementType'), where)
        _require_cpu(element['kind'] == 'scalar', 'Reflection', where, 'vector element must be scalar')
        return {
            'kind': 'vector',
            'elementCount': count,
            'elementType': element['scalarType'],
            'byteSize': element['byteSize'] * count,
            'alignment': element['alignment'],
        }
    if kind == 'matrix':
        rows = reflected_type.get('rowCount')
        columns = reflected_type.get('columnCount')
        _require_cpu(type(rows) is int and type(columns) is int and 1 <= rows <= 4 and 1 <= columns <= 4,
                     'Reflection', where, f'invalid matrix shape {rows}x{columns}')
        element = _expected_type_layout(reflected_type.get('elementType'), where)
        _require_cpu(element['kind'] == 'scalar', 'Reflection', where, 'matrix element must be scalar')
        return {
            'kind': 'matrix',
            'rowCount': rows,
            'columnCount': columns,
            'elementType': element['scalarType'],
            'byteSize': element['byteSize'] * rows * columns,
            'alignment': element['alignment'],
        }
    if kind == 'array':
        count = reflected_type.get('elementCount')
        element = _expected_type_layout(reflected_type.get('elementType'), where)
        stride = (element['byteSize'] + element['alignment'] - 1) // element['alignment'] * element['alignment']
        # An unsized array reflects a zero count; it has no host size to check against.
        _require_cpu(type(count) is int and count > 0, 'Reflection', where, f'invalid array length {count}')
        _require_cpu(reflected_type.get('uniformStride') == stride, 'Reflection', where,
                     f"array stride {reflected_type.get('uniformStride')} does not match {stride}")
        return {
            'kind': 'array',
            'elementCount': count,
            'elementType': element,
            'stride': stride,
            'byteSize': stride * count,
            'alignment': element['alignment'],
        }
    if kind == 'struct':
        fields = reflected_type.get('fields')
        _require_cpu(type(fields) is list and fields, 'Reflection', where, 'struct fields must be nonempty list')
        normalized_fields = []
        occupied = []
        max_alignment = 1
        max_end = 0
        for field in fields:
            _require_cpu(type(field) is dict and type(field.get('name')) is str, 'Reflection', where, 'invalid struct field')
            field_where = f"{where}.{field['name']}"
            binding = field.get('binding', {})
            _require_cpu(binding.get('kind') == 'uniform', 'Reflection', field_where, 'struct field must have uniform binding')
            offset = binding.get('offset')
            size = binding.get('size')
            field_type = _expected_type_layout(field.get('type'), field_where)
            _require_cpu(type(offset) is int and offset >= 0 and type(size) is int and size == field_type['byteSize'],
                         'Reflection', field_where, f"field size/offset mismatch (offset={offset}, size={size}, expected={field_type['byteSize']})")
            align = field_type['alignment']
            _require_cpu(offset % align == 0, 'Reflection', field_where, f'field offset {offset} is not aligned to {align} bytes')
            end = offset + size
            _require_cpu(all(end <= start or offset >= prior_end for start, prior_end in occupied),
                         'Reflection', field_where, 'struct fields overlap')
            occupied.append((offset, end))
            max_alignment = max(max_alignment, align)
            max_end = max(max_end, end)
            normalized_fields.append({'name': field['name'], 'offset': offset, 'size': size, 'type': field_type})
        struct_size = (max_end + max_alignment - 1) // max_alignment * max_alignment
        return {
            'kind': 'struct',
            'name': reflected_type.get('name', ''),
            'byteSize': struct_size,
            'alignment': max_alignment,
            'fields': normalized_fields,
        }
    _fail_cpu('Reflection', where, f"unsupported reflected type kind '{kind}'")


def _check_schema_matches_struct(layout, schema, where):
    _require_cpu(layout['kind'] == 'struct', 'Reflection', where, f"expected struct for schema '{schema['id']}'")
    fields = {field['name']: field for field in layout['fields']}
    expected_fields = schema['fields']
    _require_cpu(set(fields) == {item['id'] for item in expected_fields},
                 'Reflection', where, f"reflected fields do not match schema '{schema['id']}'")
    for expected in expected_fields:
        scalar, count = SCHEMA_SCALARS[expected['type']]
        actual = fields[expected['id']]['type']
        if count == 1:
            _require_cpu(actual['kind'] == 'scalar' and actual['scalarType'] == scalar,
                         'Reflection', f"{where}.{expected['id']}",
                         f"expected scalar {scalar} for schema field '{expected['id']}'")
        else:
            _require_cpu(actual['kind'] == 'vector' and actual['elementCount'] == count and
                         actual['elementType'] == scalar,
                         'Reflection', f"{where}.{expected['id']}",
                         f"expected vector {scalar}x{count} for schema field '{expected['id']}'")


def _expected_texel(kind_info, where):
    """Return (component type, component count) of a texture's shader-visible texel."""
    texel = _expected_type_layout(kind_info.get('resultType'), where)
    _require_cpu(texel['kind'] in ('scalar', 'vector'), 'Reflection', where, 'texture texel must be a scalar or vector')
    component = texel['scalarType'] if texel['kind'] == 'scalar' else texel['elementType']
    _require_cpu(component in ('float32', 'uint32'), 'Reflection', where,
                 f"unsupported texel component '{component}'; CPU textures hold float or uint components")
    return component, texel.get('elementCount', 1)


def encode_cpu_layout(layout, layout_digest):
    """Serialize a verified host layout as the `layout.bin` records that the C++ executor reads."""
    parameters = layout['parameters']
    data = _LAYOUT_HEADER.pack(
        CPU_LAYOUT_MAGIC, CPU_LAYOUT_VERSION, CPU_ADAPTER_VERSION, layout['pointer_bytes'], len(parameters),
        layout['global_bytes'], *layout['workgroup_size'], CPU_STAGES[layout['stage']], len(layout['fields']),
        bytes.fromhex(layout_digest))
    for parameter in parameters:
        texel = parameter.get('texel', {})
        data += _PARAMETER_RECORD.pack(
            CPU_PARAMETER_KINDS[parameter['kind']], CPU_RESOURCE_ACCESSES[parameter['access']], parameter['offset'],
            parameter['size'], parameter['stride'], CPU_COMPONENT_TYPES[texel.get('component')], texel.get('count', 0),
            CPU_TEXTURE_FORMATS[texel.get('format')], parameter['name'].encode('utf-8'))
    for field in layout['fields']:
        data += _STAGE_FIELD_RECORD.pack(CPU_STAGE_DIRECTIONS[field['direction']],
                                         CPU_INTERPOLATIONS[field['interpolation']], field['location'],
                                         field['offset'], field['components'])
    return data


def _describe_stage_fields(direction, schema, element, where):
    """Locate one stage element's schema fields in its verified host layout."""
    offsets = {field['name']: field['offset'] for field in element['fields']}
    fields = []
    for item in schema['fields']:
        scalar, count = SCHEMA_SCALARS[item['type']]
        _require_cpu(scalar == 'float32', 'Reflection', f"{where}.{item['id']}",
                     f"stage field type '{item['type']}' is not a float32 scalar or vector")
        is_position = item['semantic'] == 'SV_Position'
        if is_position:
            interpolation = 'Position'
        elif schema['role'] == 'Vertex':
            interpolation = 'None'
        else:
            interpolation = item.get('interpolation', 'Perspective')
        fields.append({'name': item['id'], 'direction': direction, 'interpolation': interpolation,
                       'location': 0 if is_position else item['location'], 'offset': offsets[item['id']],
                       'components': count})
    return fields


def verify_host_reflection(raw_reflection, *, entry, workgroup_size, schemas, program, host):
    """Independently validate Slang's CPU reflection JSON and return a portable host_layout descriptor."""
    where = program['id']
    _require_cpu(host['pointer_bytes'] in (4, 8), 'Reflection', where, 'invalid host pointer width')
    _require_cpu(type(raw_reflection) is dict, 'Reflection', where, 'reflection JSON must be an object')
    points = raw_reflection.get('entryPoints')
    _require_cpu(type(points) is list and len(points) == 1, 'Reflection', where,
                 'CPU artifact reflection must contain exactly one entry point')
    point = points[0]
    _require_cpu(point.get('name') == entry and point.get('stage') == 'compute', 'Reflection', where,
                 f"expected compute entry '{entry}'")
    _require_cpu(point.get('threadGroupSize') == list(workgroup_size), 'Reflection', where,
                 f"threadGroupSize {point.get('threadGroupSize')} does not match expected {list(workgroup_size)}")
    # Slang derives these system values from ComputeThreadVaryingInput, without entry parameter storage.
    system_values = ('SV_DISPATCHTHREADID', 'SV_GROUPID', 'SV_GROUPTHREADID', 'SV_GROUPINDEX')
    for parameter in point.get('parameters', ()):
        _require_cpu(parameter.get('semanticName') in system_values, 'Reflection', where,
                     f"unsupported entry parameter semantic '{parameter.get('semanticName')}'")
    parameters = raw_reflection.get('parameters', [])
    _require_cpu(type(parameters) is list, 'Reflection', where, 'reflection parameters must be a list')
    _require_cpu(len(parameters) <= host['max_bindings'], 'Reflection', where,
                 f"{len(parameters)} globals exceed the limit of {host['max_bindings']} bindings; "
                 'remove unused resources from the shader')
    entry_bindings = point.get('bindings', [])
    # A storage texture repeats its declared image format in the entry binding.
    _require_cpu(entry_bindings == [{key: p[key] for key in ('name', 'binding', 'format') if key in p} for p in parameters],
                 'Reflection', where, 'entry point bindings disagree with global parameters')

    declared_constants = {binding['id']: schemas[binding['schema']] for binding in program.get('bindings', ())}
    buffer_slot_size = host['pointer_bytes'] + host['pointer_bytes']
    occupied_globals = []
    seen_names = set()
    normalized_parameters = []
    stage = program['stage']
    stage_fields = []

    for parameter in parameters:
        name = parameter.get('name')
        _require_cpu(type(name) is str and name and name not in seen_names, 'Reflection', where,
                     f"duplicate or invalid parameter name '{name}'")
        seen_names.add(name)
        _require_cpu(len(name.encode('utf-8')) < CPU_PARAMETER_NAME_BYTES, 'Reflection', where,
                     f"parameter name '{name}' exceeds {CPU_PARAMETER_NAME_BYTES - 1} bytes; shorten it")
        param_where = f'{where}.{name}'
        binding = parameter.get('binding', {})
        _require_cpu(binding.get('kind') == 'uniform', 'Reflection', param_where, 'global must have uniform host binding')
        offset = binding.get('offset')
        size = binding.get('size')
        kind_info = parameter.get('type', {})
        kind = kind_info.get('kind')
        shape = kind_info.get('baseShape')
        texel = None
        if kind == 'constantBuffer':
            expected_size = host['pointer_bytes']
            _require_cpu(type(offset) is int and offset >= 0 and offset % host['pointer_bytes'] == 0 and
                         size == expected_size,
                         'Reflection', param_where,
                         f'constant buffer global must have size {expected_size} aligned to {host["pointer_bytes"]}')
            element_layout = _expected_type_layout(kind_info.get('elementType'), param_where)
            if name in declared_constants:
                _check_schema_matches_struct(element_layout, declared_constants[name], param_where)
            access = 'constant'
            parameter_kind = 'ConstantBuffer'
            normalized_type = element_layout
        elif kind == 'resource' and shape == 'structuredBuffer':
            _require_cpu(type(offset) is int and offset >= 0 and offset % host['pointer_bytes'] == 0 and
                         size == buffer_slot_size,
                         'Reflection', param_where,
                         f'structured buffer global must have size {buffer_slot_size} aligned to {host["pointer_bytes"]}')
            access = kind_info.get('access', 'read')
            _require_cpu(access in ('read', 'readWrite'), 'Reflection', param_where, f"unsupported access '{access}'")
            element_layout = _expected_type_layout(kind_info.get('resultType'), param_where)
            parameter_kind = 'StructuredBuffer'
            if stage != 'compute' and name in STAGE_BUFFERS:
                parameter_kind, expected_access = STAGE_BUFFERS[name]
                _require_cpu(access == expected_access, 'Reflection', param_where,
                             f"stage buffer access '{access}' does not match '{expected_access}'")
                direction, schema_name = (('input', program['input']) if name == STAGE_INPUT_NAME else
                                          ('output', program['output']))
                if name == STAGE_COVERAGE_NAME:
                    _require_cpu(element_layout['kind'] == 'scalar' and element_layout['scalarType'] == 'uint32',
                                 'Reflection', param_where, 'fragment coverage must be one uint')
                elif direction == 'output' and stage == 'fragment':
                    _require_cpu(element_layout['kind'] == 'vector' and element_layout['elementCount'] == 4 and
                                 element_layout['elementType'] == 'float32',
                                 'Reflection', param_where, 'fragment color must be one float4')
                else:
                    _check_schema_matches_struct(element_layout, schemas[schema_name], param_where)
                    stage_fields += _describe_stage_fields(direction, schemas[schema_name], element_layout, param_where)
            normalized_type = element_layout
        elif kind == 'resource' and shape == 'byteAddressBuffer':
            _require_cpu(type(offset) is int and offset >= 0 and offset % host['pointer_bytes'] == 0 and
                         size == buffer_slot_size,
                         'Reflection', param_where,
                         f'raw buffer global must have size {buffer_slot_size} aligned to {host["pointer_bytes"]}')
            access = kind_info.get('access', 'read')
            _require_cpu(access in ('read', 'readWrite'), 'Reflection', param_where, f"unsupported access '{access}'")
            parameter_kind = 'ByteAddressBuffer'
            normalized_type = {'kind': 'bytes', 'byteSize': 1, 'alignment': 1}
        elif kind == 'resource' and shape == 'texture2D' and not kind_info.get('array') and not kind_info.get('multisample'):
            _require_cpu(type(offset) is int and offset >= 0 and offset % host['pointer_bytes'] == 0 and
                         size == host['pointer_bytes'],
                         'Reflection', param_where,
                         f'texture global must have size {host["pointer_bytes"]} aligned to {host["pointer_bytes"]}')
            access = kind_info.get('access', 'read')
            _require_cpu(access in ('read', 'readWrite'), 'Reflection', param_where, f"unsupported access '{access}'")
            parameter_kind = 'StorageTexture2D' if access == 'readWrite' else 'Texture2D'
            component, count = _expected_texel(kind_info, param_where)
            texture_format = parameter.get('format')
            _require_cpu(texture_format in CPU_TEXTURE_FORMATS, 'Reflection', param_where,
                         f"unsupported storage format '{texture_format}'; expected one of "
                         f"{sorted(item for item in CPU_TEXTURE_FORMATS if item)}")
            texel = {'component': component, 'count': count, 'format': texture_format}
            normalized_type = None
        elif kind == 'samplerState':
            _require_cpu(type(offset) is int and offset >= 0 and offset % host['pointer_bytes'] == 0 and
                         size == host['pointer_bytes'],
                         'Reflection', param_where,
                         f'sampler global must have size {host["pointer_bytes"]} aligned to {host["pointer_bytes"]}')
            access = 'read'
            parameter_kind = 'Sampler'
            normalized_type = None
        else:
            _fail_cpu('Reflection', param_where, f"unsupported global resource shape '{kind_info}'")
        _require_cpu(stage == 'compute' or access != 'readWrite' or name in STAGE_BUFFERS, 'Reflection', param_where,
                     f'a {stage} stage cannot write a storage resource on the CPU; write it from a compute pass')
        end = offset + size
        _require_cpu(all(end <= start or offset >= prior_end for start, prior_end in occupied_globals),
                     'Reflection', param_where, 'global parameter bindings overlap')
        occupied_globals.append((offset, end))
        record = {'name': name, 'kind': parameter_kind, 'access': access, 'offset': offset, 'size': size, 'stride': 0}
        if normalized_type is not None:
            alignment = normalized_type['alignment']
            record['stride'] = (normalized_type['byteSize'] + alignment - 1) // alignment * alignment
            record['element'] = normalized_type
        if texel is not None:
            record['texel'] = texel
        normalized_parameters.append(record)

    if stage != 'compute':
        expected_buffers = {STAGE_INPUT_NAME}
        if stage == 'vertex' or program['output'] == 'Color':
            expected_buffers.add(STAGE_OUTPUT_NAME)
        if stage == 'fragment':
            expected_buffers.add(STAGE_COVERAGE_NAME)
        _require_cpu(expected_buffers == seen_names & set(STAGE_BUFFERS), 'Reflection', where,
                     f'{stage} stage buffers do not match {sorted(expected_buffers)}')
        # Inputs come first in the serialized field list.
        stage_fields.sort(key=lambda field: CPU_STAGE_DIRECTIONS[field['direction']])

    layout = {
        'adapter_version': CPU_ADAPTER_VERSION,
        'stage': stage,
        'fields': stage_fields,
        'pointer_bytes': host['pointer_bytes'],
        'entry': entry,
        'workgroup_size': list(workgroup_size),
        'global_bytes': max((end for _, end in occupied_globals), default=0),
        'parameters': normalized_parameters,
    }
    _require_cpu(layout['global_bytes'] <= MAX_CPU_GLOBAL_BYTES, 'Reflection', where,
                 f"global parameter block of {layout['global_bytes']} bytes exceeds {MAX_CPU_GLOBAL_BYTES}")
    return layout, build.identity(layout)


def stage_cache_key(*, program, used_schemas, closure_digests, settings_digest, wrapper_source, prelude_digest,
                    host, tools, downstream_compiler, configuration, configuration_reads=None):
    """Build a deterministic cache identity covering every input that affects CPU codegen."""
    data = {
        'version': CPU_ARTIFACT_VERSION,
        'adapter_version': CPU_ADAPTER_VERSION,
        'target': CPU_TARGET,
        'target_format': host['target_format'],
        'configuration': configuration,
        'program': {key: value for key, value in program.items() if key != 'id'},
        'schemas': used_schemas,
        'sources': closure_digests,
        'settings_digest': settings_digest,
        'wrapper_digest': build.digest(wrapper_source.encode('utf-8')),
        'prelude_digest': prelude_digest,
        'flags': {'fp_mode': host['fp_mode'], 'optimization': host['optimization']},
        'host_target': host_target_identity(host),
        'downstream_compiler': downstream_compiler,
        'tools': {key: value for key, value in sorted(tools.items())
                  if key in ('tool/slangc', 'tool/luslc', 'generator/render_graph_build.py',
                             'generator/render_graph_cpu.py', 'generator/render_graph_language.py')
                  or key.startswith('slang/')},
    }
    if configuration_reads:
        data['lusl_configuration_reads'] = configuration_reads
    return build.identity(data), data


def _cpu_tool_identity(helper, compiler, *, luslc=None, hash_file=build.file_hash):
    hashes, paths = build.tool_identity(helper, compiler, validator=None, cross=None, hash_file=hash_file, luslc=luslc)
    self_path = Path(__file__).resolve()
    paths['generator/render_graph_cpu.py'] = self_path
    hashes['generator/render_graph_cpu.py'] = hash_file(self_path)
    prelude_path = helper / KERNEL_PRELUDE_NAME
    _require_cpu(prelude_path.is_file(), 'Configuration', KERNEL_PRELUDE_NAME,
                 'the helper directory has no CPU kernel prelude; select the shaders directory of a current SDK')
    paths[f'helper/{KERNEL_PRELUDE_NAME}'] = prelude_path
    hashes[f'helper/{KERNEL_PRELUDE_NAME}'] = hash_file(prelude_path)
    return hashes, paths


def _include_prelude(code, prelude, *, phased):
    """Include the checked prelude before Slang's generated C++.

    An include works for every downstream compiler. slangc puts its Visual Studio options after `/link`, where
    cl.exe does not see them, so `/FI` and `/D` would have no effect.
    """
    define = '#define LUDUS_CPU_PHASED\n' if phased else ''
    return f'{define}#include "{Path(prelude).resolve().as_posix()}"\n{code}'


def _downstream_environment(host, *, phased):
    """Return the environment for slangc, with coroutines enabled for a synchronizing kernel on Windows."""
    if host['os'] != 'windows' or not phased:
        return None
    # slangc fixes /std:c++17 for Visual Studio. cl.exe reads further options from CL, before its command line.
    return {**os.environ, 'CL': f"/await:strict {os.environ.get('CL', '')}".strip()}


def _read_driver_identity(executable):
    """Return a compiler driver's family, version and target from its `-v` output, or None if unrecognized.

    Install directories, configure options and the selected GCC installation are machine paths and are omitted.
    """
    try:
        completed = subprocess.run([str(executable), '-v'], capture_output=True, text=True, errors='replace',
                                   timeout=STAGE_TIMEOUT_SECONDS, check=False, env={**os.environ, 'LC_ALL': 'C'})
    except (OSError, subprocess.TimeoutExpired):
        return None
    version = _DRIVER_VERSION.search(completed.stderr)
    target = _DRIVER_TARGET.search(completed.stderr)
    if completed.returncode != 0 or version is None or target is None:
        return None
    return {
        'family': 'gcc' if version[1] == 'gcc' else 'clang',
        'version': version[2],
        'description': version[0].strip(),
        'target': target[1],
    }


def resolve_downstream_compiler(compiler, host, *, cancel=None):
    """Identify the host C++ compiler that slangc runs to produce shared libraries.

    slangc prefers the compiler family it was built with, so PATH order alone does not reveal its
    choice. A probe library compiled by slangc names the family and version; the matching driver on
    PATH then supplies its full version text and target. Returns the path-independent identity and
    the driver path to watch for changes, or None for MSVC, which slangc locates without PATH.
    """
    where = 'host C++ compiler'
    with tempfile.TemporaryDirectory(prefix='ludus-cpu-probe-') as directory:
        source = Path(directory) / 'probe.slang'
        library = Path(directory) / ('probe' + library_suffix(host['os']))
        source.write_text(DOWNSTREAM_PROBE_SOURCE, encoding='utf-8')
        build.checkpoint(cancel)
        try:
            completed = subprocess.run(
                [str(compiler), str(source), '-stage', 'compute', '-entry', DOWNSTREAM_PROBE_ENTRY,
                 '-target', host['target_format'], '-O0', '-o', str(library)],
                capture_output=True, text=True, errors='replace', timeout=STAGE_TIMEOUT_SECONDS, check=False)
        except (OSError, subprocess.TimeoutExpired) as error:
            _fail_cpu('Compiler', where, f'slangc failed to execute while resolving the host C++ compiler: {error}')
        if completed.returncode != 0 or not library.is_file():
            output_text = ((completed.stderr or '') + (completed.stdout or '')).strip()
            _fail_cpu('Compiler', where, 'slangc could not build a probe library with a host C++ compiler '
                      f'({output_text or f"slangc exited with {completed.returncode}"}); {DOWNSTREAM_REPAIR}')
        record = _DOWNSTREAM_PROBE_RECORD.search(build.read(library, host['max_artifact_bytes']))
    _require_cpu(record is not None, 'Compiler', where,
                 f'the probe library does not identify the compiler that slangc ran; {DOWNSTREAM_REPAIR}')
    if record[3] is not None:
        version = record[4].decode('ascii')
        return {'family': 'msvc', 'version': version, 'description': f'MSVC {version}',
                'target': record[5].decode('ascii')}, None
    family = record[1].decode('ascii')
    version = record[2].decode('ascii')
    for name in DOWNSTREAM_DRIVERS:
        build.checkpoint(cancel)
        executable = shutil.which(name)
        identity = _read_driver_identity(executable) if executable is not None else None
        if identity is not None and (identity['family'], identity['version']) == (family, version):
            return identity, Path(executable)
    _fail_cpu('Compiler', where, f'slangc compiled with {family} {version}, but no {" or ".join(DOWNSTREAM_DRIVERS)} '
              f'on PATH reports that version; {DOWNSTREAM_REPAIR}')


# Slang v2026.1.2 emits each groupshared global as a pointer in KernelContext, initialized with
# the address of a lane-local variable. Ordinary static shader variables are by value and must stay
# private. Check both sides of each binding before replacing the local with a reference to group data.
_CONTEXT = re.compile(r'^struct KernelContext_\d+\n\{\n(.*?)^\};', re.M | re.S)
_SHARED_BINDING = re.compile(r'^    \(&kernelContext_\d+\)->(\w+) = &(\w+);$', re.M)
_SYNC = '::ludus_cpu_kernel::Sync();'


def _lower_cpu_group(code, entry, size, program_id, host):
    """Adapt the pinned cpp emitter's lane and group functions, retaining its range ABI."""
    def require(condition, reason):
        _require_cpu(condition, 'Admission', program_id, f'CPU workgroup: {reason}; use the pinned Slang '
                     'compiler and put synchronization directly in the compute entry point')

    contexts = _CONTEXT.findall(code)
    fields = {}
    for context in contexts:
        for line in context.splitlines():
            if '*' in line and 'GlobalParams_' not in line:
                field = re.fullmatch(r'    ([\w<>, ]+?) *\* (\w+);', line)
                require(field is not None, 'unsupported kernel context pointer')
                fields[field[2]] = field[1]
    bindings = _SHARED_BINDING.findall(code)
    phased = _SYNC in code
    if not fields and not bindings and not phased:
        return code, False

    require(entry == 'rgEntry', 'synchronization requires a compute program')
    require(len(contexts) <= 1 and len(bindings) == len(fields) and
            set(fields) == {field for field, _ in bindings}, 'unrecognized group storage')
    require(len(size) == 3 and all(type(axis) is int and axis > 0 for axis in size), 'invalid group dimensions')
    x, y, z = size
    count = x * y * z
    require(count <= min(DEFAULT_MAX_WORKGROUP_INVOCATIONS, host['max_workgroup_invocations']),
            'group exceeds the CPU lane limit')
    require(not phased or host['supported_features'].get('group_barriers', False), 'host disallows barriers')
    # The lane must keep its own varying input alive across suspension. The other two pointers
    # refer to the caller's pass bindings, which remain leased through the entire group range.
    signature = re.search(rf'^void _{entry}\(void\* (\w+), void\* (\w+), void\* (\w+)\)\n\{{\n', code, re.M)
    require(signature is not None, 'unknown lane signature')
    end = code.find('\n}\n', signature.end())
    exported = f'SLANG_PRELUDE_EXPORT\nvoid {entry}('
    launch = code.find(exported, end)
    require(end >= 0 and launch > end and f'{entry}_Group(&groupVaryingInput, entryPointParams, globalParams);'
            in code[launch:], 'unknown range launcher')
    body = code[signature.end():end]
    require(body.count(_SYNC) == code.count(_SYNC), 'barrier in an out-of-line helper')
    require(_SHARED_BINDING.findall(body) == bindings, 'group storage outside the lane entry')
    members = []
    for field, local in bindings:
        members.append(f'{fields[field]} {local};')
        body, matches = re.subn(rf'^    {re.escape(fields[field])} +{local};$',
                                f'    {fields[field]}& {local} = sharedData.{local};', body, flags=re.M)
        require(matches == 1, f'unknown storage declaration for {field}')

    result = 'void'
    setup = run = assign = ''
    if phased:
        # Use static site IDs as well as the dynamic iteration count. Each resume advances
        # precisely one phase, including for loops with lane-local state live across iterations.
        result = '::ludus_cpu_kernel::Lane'
        body = re.sub(r'\breturn;', 'co_return;', body)
        sites = iter(range(1, body.count(_SYNC) + 1))
        body = re.sub(re.escape(_SYNC), lambda _: f'co_yield {next(sites)}u;', body)
        setup = f'::ludus_cpu_kernel::Group<{count}> group;'
        assign = 'group.Lanes[index] = '
        run = 'group.Run();'

    lowered = f"""
struct LudusCpuShared
{{
    {' '.join(members)}
}};
static_assert(sizeof(LudusCpuShared) <= 32768, "CPU group scratch exceeds 32 KiB");

static {result} _{entry}(ComputeThreadVaryingInput laneInput, void* {signature[2]}, void* {signature[3]},
                      LudusCpuShared& sharedData)
{{
    void* {signature[1]} = &laneInput;
{body}
}}

static void {entry}_Group(ComputeVaryingInput* varyingInput, void* entryPointParams, void* globalParams)
{{
    LudusCpuShared sharedData = {{}};
    {setup}
    for (uint32_t index = 0; index < {count}; ++index)
    {{
        ComputeThreadVaryingInput lane = {{}};
        lane.groupID = varyingInput->startGroupID;
        lane.groupThreadID.x = index % {x};
        lane.groupThreadID.y = (index / {x}) % {y};
        lane.groupThreadID.z = index / {x * y};
        {assign}_{entry}(lane, entryPointParams, globalParams, sharedData);
    }}
    {run}
}}
"""
    return code[:signature.start()] + lowered + code[launch:], phased


def _adapt_cpu_range(code, entry, program_id):
    """Match CpuKernelFunction exactly, including when UBSan checks indirect calls."""
    # The host passes CpuGroupRange, not an instance of Slang's ComputeVaryingInput.
    # Copy the six words into the emitter's own type instead of aliasing the two.
    signature = (f'void {entry}(ComputeVaryingInput* varyingInput, void* entryPointParams, void* globalParams)\n'
                 '{\n    ComputeVaryingInput vi = *varyingInput;')
    _require_cpu(code.count(signature) == 1, 'Compiler', program_id,
                 'unknown CPU range entry ABI; use the pinned Slang compiler')
    return code.replace(signature, f'''void {entry}(void* groupRange, void* entryPointParams, void* globalParams)
{{
    static_assert(sizeof(ComputeVaryingInput) == 2 * {CPU_GROUP_RANGE_DIMENSIONS} * sizeof(uint32_t),
                  "CPU group range layout changed");
    ComputeVaryingInput vi;
    memcpy(&vi, groupRange, sizeof(vi));''')


def _compile_cpu_stage(program, wrapper_source, entry, workgroup_size, closure, snapshot, work, compiler,
                       host, cancel, prelude):
    source_dir = work / 'source'
    compiled = build.stage_shader_sources(source_dir, closure, snapshot, program.get('source_overrides', {}), program['id'])
    wrapper_path = source_dir / 'wrapper.slang'
    wrapper_path.write_text(wrapper_source, encoding='utf-8')
    output_dir = work / 'artifact'
    output_dir.mkdir(parents=True)
    artifact_name = 'stage' + library_suffix(host['os'])
    artifact_path = output_dir / artifact_name
    reflection_path = output_dir / 'reflection.json'
    depfile_path = output_dir / 'stage.d'

    def compile_stage(command, environment=None):
        build.checkpoint(cancel)
        try:
            completed = subprocess.run(command, capture_output=True, text=True, timeout=STAGE_TIMEOUT_SECONDS,
                                       check=False, env=environment)
        except (OSError, subprocess.TimeoutExpired) as error:
            _fail_cpu('Compiler', program['id'], f'CPU shader compilation failed to execute: {error}')
        if completed.returncode != 0:
            output_text = (completed.stderr or '') + (completed.stdout or '')
            diagnostics = build.map_shader_diagnostics(output_text, program, CPU_TARGET, closure, compiled)
            location = next((item['location'] for item in diagnostics if 'location' in item), {'source': _program_source_label(program)})
            _fail_cpu('Compiler', program['id'], output_text.strip() or f'slangc exited with {completed.returncode}',
                      diagnostics=diagnostics, location=location)

    # Inspect emitted storage even when a macro or include hid it from the source feature scan.
    # Keep slangc in charge of both downstream compiler selection and target-specific library flags.
    cpp_path = work / 'kernel.cpp'
    options = ['-stage', 'compute', '-entry', entry, '-fp-mode', host['fp_mode'], f'-O{host["optimization"]}']
    compile_stage([str(compiler), str(wrapper_path), *options, '-target', 'cpp', '-o', str(cpp_path),
                   '-reflection-json', str(reflection_path), '-depfile', str(depfile_path)])
    build.verify_shader_dependencies(depfile_path, closure, source_dir, wrapper_path, program['id'])
    depfile_path.unlink()
    emitted = cpp_path.read_text(encoding='utf-8')
    if program['stage'] != 'compute':
        # The source scan is lexical. A macro can still hide a call that selects its level from quad derivatives.
        implicit = _IMPLICIT_LEVEL_CALL.search(emitted)
        _require_cpu(implicit is None, 'Derivatives', program['id'],
                     f"{implicit[1] if implicit else ''} selects its level from derivatives, which the CPU rasterizer "
                     'does not evaluate; use SampleLevel or select a GPU target',
                     location={'source': _program_source_label(program)})
    code, phased = _lower_cpu_group(emitted, entry, workgroup_size, program['id'], host)
    code = _include_prelude(_adapt_cpu_range(code, entry, program['id']), prelude, phased=phased)
    cpp_path.write_text(code, encoding='utf-8')
    flags = []
    if phased and host['os'] != 'windows':
        flags = ['-Xgenericcpp', '-std=c++20', '-Xgenericcpp', '-fno-exceptions']
    compile_stage([str(compiler), '-lang', 'cpp', str(cpp_path), *options, '-pass-through', 'genericcpp',
                   '-target', host['target_format'], '-o', str(artifact_path), *flags],
                  _downstream_environment(host, phased=phased))
    build.require(artifact_path.is_file(), 'Compiler', program['id'], 'CPU compiler produced no artifact library')
    artifact_bytes = artifact_path.stat().st_size
    _require_cpu(artifact_bytes <= host['max_artifact_bytes'], 'Capacity', program['id'],
                 f"CPU artifact size {artifact_bytes} exceeds limit {host['max_artifact_bytes']} bytes")
    # Without the prelude every index is unchecked, so check the library that the host C++ compiler produced.
    _require_cpu(CPU_KERNEL_FAILURE_SYMBOL.encode('ascii') in artifact_path.read_bytes(), 'Compiler', program['id'],
                 'the kernel library does not export its access check; install the C++ compiler that the pinned '
                 'slangc selects by default (GCC or Clang on macOS and Linux, Visual Studio on Windows)')
    (output_dir / 'wrapper.slang').write_text(wrapper_source, encoding='utf-8')
    return output_dir, artifact_name, reflection_path


def _checked_cpu_cache(path, expected_identity, host):
    try:
        meta = build.document(build.read(path / 'cache.json'), str(path))
        if (type(meta) is not dict or build.encoded(meta.get('identity')) != build.encoded(expected_identity) or
                type(meta.get('files')) is not dict or not meta['files']):
            return None
        for relative, expected_hash in meta['files'].items():
            if (type(relative) is not str or type(expected_hash) is not str or
                    HEX_DIGEST_PATTERN.fullmatch(expected_hash) is None or
                    relative in ('.', '..') or Path(relative).name != relative or
                    (path / relative).is_symlink() or
                    build.digest(build.read(path / relative, host['max_artifact_bytes'])) != expected_hash):
                return None
        descriptor = build.document(build.read(path / 'stage.json'), 'cached cpu stage')
        if descriptor != meta['result'] or not {'stage.json', LAYOUT_FILE_NAME, 'reflection.json', 'wrapper.slang', descriptor['artifact']} <= set(meta['files']):
            return None
        return descriptor
    except (ToolingError, KeyError, TypeError, OSError):
        return None


def build_cpu_package(manifest, output, *, helper, compiler, configuration='Default', root=None, cancel=None,
                      luslc=None, lusl_style=None, bounds_checks=False, host=None, saved_buffer_layouts=(),
                      stage_nodes=None):
    """Build and atomically publish CPU artifacts for one selected configuration.

    Does not run any GPU compiler or enumerate GPU devices; slangc only reflects the layout of Buffer records, so
    that CPU and GPU kernels address the same bytes. Rejects unmet requirements
    for the whole configuration plan before compiling any stage. Preserves the prior
    `current.json` pointer on any error, stale input or cancellation.

    With stage_nodes, publish a separately signable stage set under output/stages.
    It cannot replace or execute as a whole CPU configuration.
    """
    started = time.monotonic()
    manifest = Path(manifest).resolve()
    helper = Path(helper).resolve()
    output = Path(output).resolve()
    compiler = Path(compiler).resolve()
    resolved_host = deepcopy(host) if host is not None else host_profile()
    lusl_style = lusl_style or os.environ.get('LUDUS_LUSL_STYLE') or 'strict'

    build.checkpoint(cancel)
    snapshot, value, schemas, programs, techniques, counts, closures, plans, library, graph_path, ray_profiles = (
        build.prepare_sources(
            manifest, helper, root=root, luslc=luslc, lusl_style=lusl_style, bounds_checks=bounds_checks,
            compiler=compiler, cancel=cancel, saved_buffer_layouts=saved_buffer_layouts,
            check_gpu_profiles=False, configuration=configuration))
    plan = plans[0]
    manifest_label = manifest.relative_to(snapshot.root).as_posix()
    settings = value.get('settings', [])

    if stage_nodes is not None:
        live = {entry['id'] for entry in plan['passes'] if entry['kind'] in ('Raster', 'RayTracing')}
        _require_cpu(isinstance(stage_nodes, (list, tuple)) and 0 < len(stage_nodes) <= len(live) and
                     all(isinstance(node, str) and node in live for node in stage_nodes) and
                     len(stage_nodes) == len(set(stage_nodes)), 'Configuration', configuration,
                     'select unique live shader pass IDs for a CPU stage package')
        stage_nodes = frozenset(stage_nodes)
        output = output / 'stages'
    # Validate all requested shaders before compilation. A whole CPU run still checks every pass.
    analysis = analyze_plan(plan, programs, techniques, schemas, closures, snapshot, host=resolved_host,
                            settings=settings, ray_profiles=ray_profiles, stage_nodes=stage_nodes)
    _raise_if_violations(analysis)

    hash_file = build.ToolFileHashes()
    tool_hashes, tool_paths = _cpu_tool_identity(helper, compiler, luslc=snapshot.language_tool, hash_file=hash_file)
    prelude_digest = build.identity({
        name: tool_hashes[f'helper/{name}'] for name in (*build.HELPERS, KERNEL_PRELUDE_NAME)
        if f'helper/{name}' in tool_hashes
    })

    downstream_compiler, downstream_path = resolve_downstream_compiler(compiler, resolved_host, cancel=cancel)
    # Watch the driver with the other tools so a mid-build replacement discards this job's cache writes.
    # Its file hash stays out of the package: the recorded identity is its version text and target.
    watched_paths = dict(tool_paths)
    watched_hashes = dict(tool_hashes)
    if downstream_path is not None:
        watched_paths['host/downstream-compiler'] = downstream_path
        watched_hashes['host/downstream-compiler'] = hash_file(downstream_path)

    build.require(not snapshot.root.is_relative_to(output), 'Source', str(output), 'output must not contain source root')
    output.mkdir(parents=True, exist_ok=True)
    with BuildTreeLock(output), build.cache_writes(watched_paths, watched_hashes, hash_file) as written_cache:
        build.checkpoint(cancel)
        cache = output / 'cache'
        generations = output / 'generations'
        cache.mkdir(exist_ok=True)
        generations.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='.cpu-', dir=output) as stage_dir:
            stage_root = Path(stage_dir)
            _, record_layouts = buffers.resolve_record_layouts(plans, snapshot, stage_root, compiler, cancel, build,
                                                               programs, closures, schemas)
            hits = 0
            misses = 0
            loaded_keys = set()
            entries = {}
            descriptors = {}
            requests = {}
            for pid, program_record in sorted(analysis['programs'].items()):
                build.checkpoint(cancel)
                program = programs[pid]
                closure = closures[pid]
                if program.get('native_graph_records'):
                    program = {**program, 'ray_wrapper': buffers.define_record_storage(program, record_layouts, build,
                                                                                       CPU_TARGET)}
                wrapper_source, entry, workgroup_size = cpu_stage_wrapper(program, schemas)
                used = {program['input'], *(binding['schema'] for binding in program.get('bindings', ()))}
                if program['stage'] == 'vertex':
                    used.add(program['output'])
                used_schemas = [schemas[name] for name in sorted(used) if name in schemas]
                configuration_reads = language.configuration_reads(snapshot, closure)
                key, key_data = stage_cache_key(
                    program=program, used_schemas=used_schemas,
                    closure_digests=program_record['source_map']['closure'],
                    settings_digest=analysis['settings_digest'],
                    wrapper_source=wrapper_source, prelude_digest=prelude_digest,
                    host=resolved_host, tools=tool_hashes, downstream_compiler=downstream_compiler,
                    configuration=configuration,
                    configuration_reads=configuration_reads)
                entries[pid] = key
                if key in descriptors:
                    hits += 1
                    requests[pid] = 'reuse'
                    continue
                cached = _checked_cpu_cache(cache / key, key_data, resolved_host)
                if cached is not None:
                    hits += 1
                    requests[pid] = 'reuse' if key in loaded_keys else 'hit'
                    loaded_keys.add(key)
                    descriptors[key] = cached
                    continue
                work = stage_root / f'compile-{len(descriptors)}-{misses}'
                artifacts, artifact_name, reflection_path = _compile_cpu_stage(
                    program, wrapper_source, entry, workgroup_size, closure, snapshot, work, compiler,
                    resolved_host, cancel, helper / KERNEL_PRELUDE_NAME)
                raw_reflection = build.document(build.read(reflection_path, resolved_host['max_artifact_bytes']),
                                                f'{pid} reflection')
                host_layout, layout_digest = verify_host_reflection(
                    raw_reflection, entry=entry, workgroup_size=workgroup_size, schemas=schemas,
                    program=program, host=resolved_host)
                descriptor = {
                    'version': CPU_ARTIFACT_VERSION,
                    'adapter_version': CPU_ADAPTER_VERSION,
                    'target': CPU_TARGET,
                    'target_format': resolved_host['target_format'],
                    'stage': program['stage'],
                    'entry': entry,
                    'workgroup_size': workgroup_size,
                    'downstream_compiler': downstream_compiler,
                    'artifact': artifact_name,
                    'artifact_sha256': build.digest(build.read(artifacts / artifact_name, resolved_host['max_artifact_bytes'])),
                    'artifact_bytes': (artifacts / artifact_name).stat().st_size,
                    'host_layout': host_layout,
                    'layout_digest': layout_digest,
                    'source_map': {
                        'source': program_record['source'],
                        'function': program['function'],
                        'wrapper': 'wrapper.slang',
                    },
                    'requirements': program_record['requirements'],
                    'key': key,
                }
                (artifacts / LAYOUT_FILE_NAME).write_bytes(encode_cpu_layout(host_layout, layout_digest))
                (artifacts / 'stage.json').write_bytes(build.encoded(descriptor))
                files = {
                    path.name: build.digest(build.read(path, resolved_host['max_artifact_bytes']))
                    for path in sorted(artifacts.iterdir()) if path.is_file()
                }
                (artifacts / 'cache.json').write_bytes(build.encoded({
                    'identity': key_data,
                    'files': files,
                    'result': descriptor,
                }))
                build.checkpoint(cancel)
                saved = cache / key
                if saved.exists():
                    shutil.rmtree(saved)
                os.replace(artifacts, saved)
                written_cache.append(saved)
                misses += 1
                requests[pid] = 'miss'
                descriptors[key] = descriptor

            # Build portable plan metadata separately from executable stage libraries.
            package = stage_root / 'package'
            package.mkdir()
            for key in sorted(descriptors):
                shutil.copytree(cache / key, package / 'programs' / key, ignore=shutil.ignore_patterns('cache.json'))

            portable_passes = []
            for item in analysis['passes']:
                portable_passes.append({
                    **item,
                    'artifact_keys': {pid: entries[pid] for pid in item['programs']},
                })
            portable_programs = []
            for pid, program_record in sorted(analysis['programs'].items()):
                key = entries[pid]
                portable_programs.append({
                    'id': pid,
                    'stage': program_record['stage'],
                    'entry': program_record['entry'],
                    'workgroup_size': program_record['workgroup_size'],
                    'key': key,
                    'source_map': program_record['source_map'],
                    'bindings': programs[pid].get('bindings', []),
                    'requirements': program_record['requirements'],
                    'layout_digest': descriptors[key]['layout_digest'],
                })

            portable_plan = {
                'version': CPU_ARTIFACT_VERSION,
                'adapter_version': CPU_ADAPTER_VERSION,
                'kind': CPU_PACKAGE_KIND,
                'target': CPU_TARGET if stage_nodes is None else CPU_STAGE_TARGET,
                'target_format': resolved_host['target_format'],
                'id': value['id'],
                'configuration': configuration,
                'host_target': host_target_identity(resolved_host),
                'flags': {'fp_mode': resolved_host['fp_mode'], 'optimization': resolved_host['optimization']},
                'settings_digest': analysis['settings_digest'],
                'requirements': analysis['requirements'],
                'passes': portable_passes,
                'resources': plan['resources'],
                'roots': plan['roots'],
                'programs': portable_programs,
                'schemas': value['schemas'],
                'provenance': {path: build.digest(data) for path, data in sorted(snapshot.files.items())},
                'tools': tool_hashes,
                'downstream_compiler': downstream_compiler,
                'source_map': {
                    'build_manifest': manifest_label,
                    'root_graph': library.label(graph_path),
                    'programs': {pid: record['source_map'] for pid, record in sorted(analysis['programs'].items())},
                },
            }
            plan_bytes = build.encoded(portable_plan)
            plan_digest = build.digest(plan_bytes)
            (package / 'plan.json').write_bytes(plan_bytes)

            integrity = {
                path.relative_to(package).as_posix(): build.digest(build.read(path, resolved_host['max_artifact_bytes']))
                for path in sorted(package.rglob('*')) if path.is_file()
            }
            build.require(len(integrity) <= build.MAX_PACKAGE_FILES and
                          sum(path.stat().st_size for path in package.rglob('*') if path.is_file()) <= build.MAX_PACKAGE_BYTES,
                          'Capacity', 'cpu package', 'CPU package inventory/byte budget exceeded')
            generation_key = build.identity(integrity)
            (package / 'integrity.json').write_bytes(build.encoded(integrity))

            build.checkpoint(cancel)
            snapshot.verify()
            build.require(all(hash_file(path) == watched_hashes[key] for key, path in watched_paths.items()),
                          'Stale', 'toolchain', 'toolchain changed during CPU build')
            generation = generations / generation_key
            if generation.exists():
                verify_cpu_package(generation)
            else:
                os.replace(package, generation)

            report = {
                'package': str(generation),
                'generation': generation_key,
                'plan_digest': plan_digest,
                'configuration': configuration,
                'host_target': host_target_identity(resolved_host),
                'cache_hits': hits,
                'cache_misses': misses,
                'requests': requests,
                'artifact_keys': entries,
                'requirements': analysis['requirements'],
                'counts': {
                    'passes': len(portable_passes),
                    'programs': len(portable_programs),
                    'unique_artifacts': len(descriptors),
                },
                'elapsed_seconds': time.monotonic() - started,
            }
            build.atomic(output / 'build-report.json', build.encoded(report))
            build.checkpoint(cancel)
            snapshot.verify()
            build.require(all(hash_file(path) == watched_hashes[key] for key, path in watched_paths.items()),
                          'Stale', 'toolchain', 'toolchain changed before CPU publication')
            build.atomic(output / 'current.json', build.encoded({
                'version': CPU_ARTIFACT_VERSION,
                'generation': generation_key,
            }))
            return report


def resolve_cpu_generation(path):
    """Resolve either an immutable generation directory or a build output with current.json."""
    path = Path(path).resolve()
    if (path / 'current.json').is_file():
        pointer = build.document(build.read(path / 'current.json'), 'current cpu generation')
        build.keys(pointer, ('version', 'generation'), 'current cpu generation')
        _require_cpu(pointer['version'] == CPU_ARTIFACT_VERSION and type(pointer['generation']) is str and
                     HEX_DIGEST_PATTERN.fullmatch(pointer['generation']) is not None,
                     'Package', str(path), 'invalid CPU generation pointer')
        path = path / 'generations' / pointer['generation']
    return path


def verify_cpu_package(path):
    """Verify a CPU artifact generation's bounded inventory and digests without trusting or loading code."""
    path = resolve_cpu_generation(path)
    inventory = build.document(build.read(path / 'integrity.json', build.MAX_PACKAGE_INDEX_BYTES), 'cpu integrity')
    _require_cpu(type(inventory) is dict and len(inventory) <= build.MAX_PACKAGE_FILES,
                 'Package', str(path), 'bounded integrity inventory required')
    actual = set()
    total = 0
    visited = 0
    for artifact in path.rglob('*'):
        visited += 1
        _require_cpu(visited <= build.MAX_PACKAGE_FILES * 2, 'Capacity', str(path), 'directory inventory budget exceeded')
        _require_cpu(not artifact.is_symlink(), 'Package', str(artifact), 'symlink artifact is unsupported')
        if artifact.is_file():
            relative = artifact.relative_to(path).as_posix()
            if relative == TRUST_FILE_NAME:
                # Detached authentication envelope is verified separately by admit_cpu_package.
                continue
            actual.add(relative)
            total += artifact.stat().st_size
            _require_cpu(len(actual) <= build.MAX_PACKAGE_FILES + 1 and
                         total <= build.MAX_PACKAGE_BYTES + build.MAX_PACKAGE_INDEX_BYTES,
                         'Capacity', str(path), 'CPU package inventory/byte budget exceeded')
    _require_cpu(actual == set(inventory) | {'integrity.json'}, 'Package', str(path), 'CPU package inventory mismatch')
    for relative, expected_hash in inventory.items():
        rel_path = Path(relative)
        _require_cpu(not rel_path.is_absolute() and '..' not in rel_path.parts and
                     not (path / rel_path).is_symlink() and
                     (path / rel_path).resolve().is_relative_to(path),
                     'Package', relative, 'invalid artifact path')
        _require_cpu(build.digest(build.read(path / rel_path, MAX_CPU_ARTIFACT_BYTES)) == expected_hash,
                     'Package', relative, 'artifact digest mismatch')
    _require_cpu(build.identity(inventory) == path.name, 'Package', str(path), 'generation identity mismatch')
    plan = build.document(build.read(path / 'plan.json', MAX_CPU_ARTIFACT_BYTES), 'cpu plan')
    _require_cpu(type(plan) is dict and plan.get('kind') == CPU_PACKAGE_KIND and
                 plan.get('version') == CPU_ARTIFACT_VERSION and
                 plan.get('target') in (CPU_TARGET, CPU_STAGE_TARGET),
                 'Package', str(path), 'invalid CPU package descriptor')
    return plan


def _trust_signing_payload(*, key_id, generation, host_target, adapter_version, integrity_digest, project_id=None):
    payload = {
        'version': TRUST_ENVELOPE_VERSION,
        'algorithm': TRUST_ALGORITHM,
        'key_id': key_id,
        'generation': generation,
        'host_target': host_target,
        'adapter_version': adapter_version,
        'integrity_digest': integrity_digest,
    }
    if project_id is not None:
        payload['project_id'] = project_id
    return build.encoded(payload)


def sign_cpu_package(path, *, key_id, signing_key, project_id=None):
    """Attach a detached HMAC-SHA256 trust envelope for authenticated deployment tooling/tests."""
    _require_cpu(type(key_id) is str and bool(key_id), 'Trust', 'key_id', 'nonempty key_id required')
    _require_cpu(isinstance(signing_key, (bytes, bytearray)) and len(signing_key) >= 16,
                 'Trust', 'signing_key', 'signing key must be at least 16 bytes')
    generation_path = resolve_cpu_generation(path)
    plan = verify_cpu_package(generation_path)
    integrity_bytes = build.read(generation_path / 'integrity.json', build.MAX_PACKAGE_INDEX_BYTES)
    integrity_digest = build.digest(integrity_bytes)
    payload = _trust_signing_payload(
        key_id=key_id,
        generation=generation_path.name,
        host_target=plan['host_target'],
        adapter_version=plan['adapter_version'],
        integrity_digest=integrity_digest,
        project_id=project_id,
    )
    signature = hmac.new(bytes(signing_key), payload, hashlib.sha256).hexdigest()
    envelope = {
        'version': TRUST_ENVELOPE_VERSION,
        'algorithm': TRUST_ALGORITHM,
        'key_id': key_id,
        'generation': generation_path.name,
        'host_target': plan['host_target'],
        'adapter_version': plan['adapter_version'],
        'integrity_digest': integrity_digest,
        'signature': signature,
    }
    if project_id is not None:
        envelope['project_id'] = project_id
    build.atomic(generation_path / TRUST_FILE_NAME, build.encoded(envelope))
    return envelope


def _verify_trust(generation_path, plan, trust_policy, *, expected_project_id=None):
    _require_cpu(type(trust_policy) is dict, 'Trust', str(generation_path), 'explicit trust policy required')
    mode = trust_policy.get('mode', DEFAULT_TRUST_MODE)
    _require_cpu(mode in TRUST_MODES, 'Trust', str(generation_path), f"unknown trust mode '{mode}'")
    if mode == 'deny_all':
        _fail_cpu('Trust', str(generation_path),
                  'native CPU artifacts are denied by default trust policy; provide an authenticated deployment')
    if mode == 'untrusted_project':
        _fail_cpu('Trust', str(generation_path),
                  'refusing native CPU artifacts from an untrusted project or cache; matching hashes do not establish trust')
    trust_file = generation_path / TRUST_FILE_NAME
    _require_cpu(trust_file.is_file() and not trust_file.is_symlink(), 'Trust', str(generation_path),
                 'unauthenticated CPU package: missing trust.json envelope')
    envelope = build.document(build.read(trust_file), str(trust_file))
    _require_cpu(type(envelope) is dict and envelope.get('version') == TRUST_ENVELOPE_VERSION and
                 envelope.get('algorithm') == TRUST_ALGORITHM,
                 'Trust', str(generation_path), 'unsupported trust envelope version or algorithm')
    key_id = envelope.get('key_id')
    trusted_keys = trust_policy.get('trusted_keys', {})
    revoked_key_ids = set(trust_policy.get('revoked_key_ids', ()))
    _require_cpu(type(key_id) is str and key_id in trusted_keys and key_id not in revoked_key_ids,
                 'Trust', str(generation_path), f"signing key '{key_id}' is unknown or revoked")
    _require_cpu(envelope.get('generation') == generation_path.name, 'Trust', str(generation_path),
                 'trust envelope generation does not match package identity')
    _require_cpu(envelope.get('adapter_version') == plan['adapter_version'] and
                 envelope.get('host_target') == plan['host_target'],
                 'Trust', str(generation_path), 'trust envelope target or adapter mismatch')
    integrity_digest = build.digest(build.read(generation_path / 'integrity.json', build.MAX_PACKAGE_INDEX_BYTES))
    _require_cpu(envelope.get('integrity_digest') == integrity_digest, 'Trust', str(generation_path),
                 'trust envelope integrity digest mismatch')
    envelope_project = envelope.get('project_id')
    if expected_project_id is not None or envelope_project is not None:
        _require_cpu(envelope_project == expected_project_id, 'Trust', str(generation_path),
                     f"project trust mismatch (package '{envelope_project}', expected '{expected_project_id}')")
    payload = _trust_signing_payload(
        key_id=key_id,
        generation=envelope['generation'],
        host_target=envelope['host_target'],
        adapter_version=envelope['adapter_version'],
        integrity_digest=envelope['integrity_digest'],
        project_id=envelope_project,
    )
    expected_signature = hmac.new(bytes(trusted_keys[key_id]), payload, hashlib.sha256).hexdigest()
    actual_signature = envelope.get('signature')
    _require_cpu(type(actual_signature) is str and hmac.compare_digest(actual_signature, expected_signature),
                 'Trust', str(generation_path), 'invalid trust envelope signature')
    return {'mode': mode, 'key_id': key_id, 'project_id': envelope_project, 'verified': True}


def admit_cpu_package(path, *, host, trust_policy=None, expected_plan_digest=None, expected_sources=None,
                      expected_settings_digest=None, expected_tools=None, expected_project_id=None, cancel=None,
                      allow_stage_package=False):
    """Admit a CPU artifact package for a single CPU host without loading native code.

    Verifies authentication, integrity, host compatibility, freshness, requirements and
    checked reflection for every reachable program and pass before returning an immutable
    admission descriptor.
    """
    build.checkpoint(cancel)
    generation_path = resolve_cpu_generation(path)
    policy = trust_policy if trust_policy is not None else {'mode': DEFAULT_TRUST_MODE}
    plan = verify_cpu_package(generation_path)
    _require_cpu(plan['target'] == CPU_TARGET or allow_stage_package, 'Configuration', str(generation_path),
                 'stage packages are for executor inspection. Build the whole configuration for a CPU run')
    authentication = _verify_trust(generation_path, plan, policy, expected_project_id=expected_project_id)
    build.checkpoint(cancel)

    _require_cpu(plan.get('adapter_version') == CPU_ADAPTER_VERSION, 'Incompatible', str(generation_path),
                 f"adapter version {plan.get('adapter_version')} != {CPU_ADAPTER_VERSION}")
    _require_cpu(plan.get('target_format') == host['target_format'], 'Incompatible', str(generation_path),
                 f"target format '{plan.get('target_format')}' != '{host['target_format']}'")
    _require_cpu(plan.get('host_target') == host_target_identity(host), 'Incompatible', str(generation_path),
                 f"host target mismatch (package {plan.get('host_target')}, host {host_target_identity(host)})")

    if expected_plan_digest is not None:
        actual_plan_digest = build.digest(build.read(generation_path / 'plan.json', MAX_CPU_ARTIFACT_BYTES))
        _require_cpu(actual_plan_digest == expected_plan_digest, 'Stale', str(generation_path),
                     'CPU plan digest does not match expected plan')
    if expected_sources is not None:
        for relative, expected_hash in expected_sources.items():
            _require_cpu(plan.get('provenance', {}).get(relative) == expected_hash, 'Stale', relative,
                         f"source '{relative}' is stale relative to expected digest")
    if expected_settings_digest is not None:
        _require_cpu(plan.get('settings_digest') == expected_settings_digest, 'Stale', str(generation_path),
                     'settings digest is stale relative to current settings')
    if expected_tools is not None:
        for key, expected_hash in expected_tools.items():
            _require_cpu(plan.get('tools', {}).get(key) == expected_hash, 'Stale', key,
                         f"tool '{key}' changed since CPU package was built")

    # Re-validate per-pass and per-program requirements against the target CPU host.
    configuration = plan['configuration']
    violations = []
    for item in plan.get('passes', []):
        reqs = item.get('requirements', {})
        if reqs.get('hardware_ray_pipeline') and not host['supported_features'].get('hardware_ray_pipeline', False):
            violations.append(_make_violation(
                configuration, item['node'], item['source'], 'hardware_ray_pipeline', True, False,
                'rebuild with Compute invocation and ComputeBvh/TriangleLoop traversal or select a capable GPU'))
        if reqs.get('hardware_ray_queries') and not host['supported_features'].get('hardware_ray_queries', False):
            violations.append(_make_violation(
                configuration, item['node'], item['source'], 'hardware_ray_queries', True, False,
                'rebuild with ComputeBvh or TriangleLoop traversal or select a capable GPU'))
    for program in plan.get('programs', []):
        reqs = program.get('requirements', {})
        for feature, repair in (
            ('float64', 'select a CPU with native binary64 support or author float32 arithmetic'),
            ('group_barriers', 'remove groupshared barriers or select a GPU target'),
            ('storage_atomics', 'remove the Interlocked update or select a device with storage atomics'),
            ('group_atomics', 'move the atomic from groupshared memory to a storage buffer or select a GPU target'),
            ('derivatives', 'remove fragment derivatives or select a GPU target'),
        ):
            if reqs.get(feature) and not host['supported_features'].get(feature, False):
                violations.append(_make_violation(
                    configuration, '<admit>', program['source_map']['source'], feature, True, False, repair,
                    program=program['id']))
    _raise_if_violations({'configuration': configuration, 'violations': violations})

    # Re-verify every stage descriptor, artifact size and host reflection layout.
    schemas = {schema['id']: schema for schema in plan.get('schemas', [])}
    admitted_programs = {}
    for program in plan.get('programs', []):
        build.checkpoint(cancel)
        key = program['key']
        stage_dir = generation_path / 'programs' / key
        descriptor = build.document(build.read(stage_dir / 'stage.json', MAX_CPU_ARTIFACT_BYTES), f'{key} stage')
        _require_cpu(descriptor.get('adapter_version') == CPU_ADAPTER_VERSION and
                     descriptor.get('target') == CPU_TARGET and
                     descriptor.get('target_format') == host['target_format'] and
                     descriptor.get('entry') == program['entry'] and
                     descriptor.get('workgroup_size') == program['workgroup_size'] and
                     descriptor.get('layout_digest') == program['layout_digest'],
                     'Incompatible', program['id'], 'stage descriptor does not match portable plan contract')
        artifact_path = stage_dir / descriptor['artifact']
        _require_cpu(artifact_path.is_file() and
                     artifact_path.stat().st_size <= host['max_artifact_bytes'] and
                     build.digest(build.read(artifact_path, host['max_artifact_bytes'])) == descriptor['artifact_sha256'],
                     'Incompatible', program['id'], 'stage artifact bytes or digest mismatch')
        raw_reflection = build.document(build.read(stage_dir / 'reflection.json', MAX_CPU_ARTIFACT_BYTES),
                                        f'{key} reflection')
        program_meta = {
            'id': program['id'],
            'stage': program['stage'],
            'input': program['source_map']['input_schema'],
            'output': program['source_map']['output_schema'],
            'bindings': program.get('bindings', []),
        }
        host_layout, layout_digest = verify_host_reflection(
            raw_reflection, entry=program['entry'], workgroup_size=program['workgroup_size'],
            schemas=schemas, program=program_meta, host=host)
        _require_cpu(layout_digest == program['layout_digest'], 'Incompatible', program['id'],
                     'reflected host layout digest mismatch')
        _require_cpu(build.read(stage_dir / LAYOUT_FILE_NAME, MAX_CPU_ARTIFACT_BYTES) ==
                     encode_cpu_layout(host_layout, layout_digest),
                     'Incompatible', program['id'], 'serialized host layout does not match the reflected layout')
        admitted_programs[key] = descriptor

    return {
        'generation': generation_path.name,
        'configuration': configuration,
        'host_target': host_target_identity(host),
        'authentication': authentication,
        'requirements': plan['requirements'],
        'passes': deepcopy(plan['passes']),
        'programs': admitted_programs,
    }


class CpuAdmissionState:
    """Retains the last-good admitted CPU plan descriptor across failed replacements."""

    def __init__(self):
        self._current = None

    @property
    def current(self):
        return deepcopy(self._current) if self._current is not None else None

    def admit_and_replace(self, path, **kwargs):
        """Admit candidate package; preserve the last-good descriptor on any error or cancellation."""
        candidate = admit_cpu_package(path, **kwargs)
        self._current = candidate
        return deepcopy(candidate)
