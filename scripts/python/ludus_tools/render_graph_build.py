"""RG1 shared offline build service: schemas, explicit stages, recipes and packages.

Thanks to Rémi Arnaud, The Game Asset Pipeline, Game Engine Gems 1, chapter 2,
sections 2.2-2.3, and the Slang authors, Using the Reflection API (User Guide):
retain readable intermediates/provenance and independently verified target
packing. See docs/architecture/render-graph-authoring.md. No GPU work occurs here.
"""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, nullcontext
from copy import deepcopy

import hashlib
import json
import os
from pathlib import Path
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from .buildlock import BuildTreeLock
from .errors import ToolingError
from . import render_graph as graph
from . import render_graph_diagnostics as diagnostics
from . import render_graph_build_inventory
from . import render_graph_stage_cache
from . import render_graph_sampled_resources as sampled_resources
from . import render_graph_ray as ray
from . import render_graph_compute as compute
from . import render_graph_forward as forward
from . import render_graph_domains as domains
from . import render_graph_language as language
from . import render_graph_buffers as buffers
from . import render_graph_query_slots as query_slots
from . import render_graph_operations as operations
from . import render_graph_operation_plan as operation_plan
from . import render_graph_collections as collections

VERSION = 1
# DXIL (Direct3D 12) stages compile only on a Windows host with the pinned DXC (--dxc-path).
TARGETS = ('spirv', 'wgsl', 'metal', 'glsl', 'dxil')
SHAPES = {'Float32': ('float', 1), 'Float2': ('float2', 2), 'Float3': ('float3', 3), 'Float4': ('float4', 4)}
STORAGE_SHAPES = {**SHAPES, **{name + suffix: (spelling + (suffix if suffix != '32' else ''), int(suffix) if suffix != '32' else 1)
    for name, spelling in (('UInt', 'uint'), ('Int', 'int')) for suffix in ('32', '2', '3', '4')}}
RESERVED = {'class', 'struct', 'namespace', 'auto', 'const', 'float', 'int', 'void', 'return', 'for', 'while', 'if', 'else', 'static', 'inline', 'template', 'typename', 'private', 'public', 'protected', 'operator', 'true', 'false', 'nullptr', 'bool', 'break', 'continue', 'switch', 'case', 'default', 'delete', 'new', 'this', 'union', 'enum', 'do', 'sizeof', 'alignof', 'using', 'typedef', 'uniform', 'in', 'out', 'register', 'cbuffer', 'shader', 'rgEntry', 'value'}
RESERVED.update(('alignas alignof and and_eq asm atomic_cancel atomic_commit atomic_noexcept bitand bitor catch char char8_t char16_t char32_t compl consteval constexpr constinit const_cast co_await co_return co_yield decltype double dynamic_cast explicit export extern friend goto inline int long mutable noexcept not not_eq or or_eq reflexpr reinterpret_cast requires short signed static_assert static_cast template thread_local throw try typeid typename unsigned virtual volatile wchar_t xor xor_eq concept final override float2 float3 float4 uint uint2 uint3 uint4').split())
NAME = re.compile(r'[A-Za-z][A-Za-z0-9_]{0,62}\Z')
NATIVE_WORKER_HELPER = 'native_worker.py'
HELPERS = ('compile_shader.py', 'compile_raster.py', 'compile_graph_stage.py', 'compile_metal_ray.py', 'shader_toolchain.json', 'spirv_cross_toolchain.json')
# Program counts are governed by the authored budget, not a second fixed ceiling.
# Artifact, source-byte and package bounds independently constrain admitted work.
# The shipped catalog already declares 210 programs (1050 artifacts at five profiles).
# Keep room for several libraries without asking authors to delete built-in content.
LIMITS = {'configurations': 8, 'programs': None, 'artifacts': 1536, 'pipelines': 64, 'specializations': None}
# The author chooses these counts. Artifacts (programs x profiles) and pipelines
# (raster recipes x profiles) follow from the manifest, so they have no authored
# budget that could drift from it; only the engine ceilings above bound them.
AUTHORED_BUDGETS = ('configurations', 'programs')
DERIVED_BUDGETS = ('artifacts', 'pipelines')
# Optional authored budgets. budgets.specializations bounds the LUSL template specializations
# of the whole package; luslc owns its upper limit (MAX_SPECIALIZATIONS).
OPTIONAL_BUDGETS = ('specializations', sampled_resources.BUDGET, operation_plan.BUDGET)
# One authored source; the Editor mirrors it as MAX_BUILD_SOURCE_FILE_BYTES.
MAX_FILE = 128 * 1024
# One SDK helper staged from the engine (captured with `external`). The engine's shared
# shader libraries, such as scene_shader.slang, outgrow an authored file's budget; the
# package-wide MAX_BYTES still bounds them.
MAX_HELPER_FILE = 256 * 1024
MAX_BYTES = 4 * 1024 * 1024
# Slang modules that this build lowers from LUSL. Each program's module repeats the headers it
# includes, so the output grows with programs, not with authored text. It has its own bound:
# charging it to MAX_BYTES would count every LUSL source twice.
MAX_GENERATED_BYTES = 8 * 1024 * 1024
# A package combines independent stage closures, graph metadata and SDK helpers.
# Keep its aggregate bound separate from the native compiler's per-request bound.
MAX_FILES = 640
MAX_SHADER_INCLUDE_DEPTH = 16
MAX_PACKAGE_FILES = 8192
MAX_PACKAGE_INDEX_BYTES = 2 * 1024 * 1024
MAX_PACKAGE_BYTES = 64 * 1024 * 1024
# One stage artifact; mirrors MAX_ARTIFACT_BYTES in render_graph_format/runtime_package.h.
MAX_ARTIFACT_BYTES = 2 * 1024 * 1024
# Cache-missed stages compile in this many concurrent compiler processes at most (also
# bounded by half the host's CPU count). Each stage is one mostly single-threaded compiler.
MAX_PARALLEL_STAGES = 8
MAX_TRACED_STAGES = 64
SOURCE_LIMIT_REPAIR = ('Remove shader programs and sources that the package no longer uses (in the editor, '
                       'right-click the Subgraph node of a template you no longer need and choose Delete Subgraph '
                       'and Library, or right-click the canvas and choose Remove Unused Shaders) and build again.')


def fail(code, where, message, *, location=None):
    raise ToolingError('RenderGraphBuild' + code, (f'{where}: {message}')[:4096], location=location)


def require(condition, code, where, message):
    if not condition:
        fail(code, where, message)


def encoded(value):
    return (json.dumps(value, sort_keys=True, separators=(',', ':'), allow_nan=False) + '\n').encode()


def digest(value):
    return hashlib.sha256(value).hexdigest()


def identity(value):
    return digest(encoded(value))


def name(value, where):
    require(type(value) is str and NAME.fullmatch(value) and value not in RESERVED, 'Schema', where, 'ASCII identifier required')


def keys(value, required, where, optional=()):
    require(type(value) is dict and set(required) <= value.keys() and not value.keys() - set(required) - set(optional),
            'Schema', where, f'expected fields {required}; optional {optional}')


def integer(value, low, high, where):
    require(type(value) is int and low <= value <= high, 'Capacity', where, f'integer in [{low},{high}] required')


def enum(value, choices, where):
    require(type(value) is str and value in choices, 'Schema', where, f'expected {choices}')


def bounded_list(value, limit, where):
    require(type(value) is list and len(value) <= limit, 'Capacity', where, f'array bounded by {limit} required')


def read(path, limit=MAX_FILE):
    try:
        with Path(path).open('rb') as stream:
            data = stream.read(limit + 1)
        require(len(data) <= limit, 'Capacity', str(path), 'file byte limit exceeded')
        return data
    except OSError as error:
        fail('Source', str(path), str(error))


def document(data, where):
    def unique(pairs):
        result = {}
        for k, v in pairs:
            require(k not in result, 'Schema', where, 'duplicate JSON member: ' + k)
            result[k] = v
        return result
    def constant(value):
        fail('Schema', where, 'nonfinite constant ' + value)
    try:
        return json.loads(data.decode('utf-8'), object_pairs_hook=unique, parse_constant=constant)
    except (ValueError, UnicodeError, RecursionError) as error:
        fail('Schema', where, str(error))


# Capture is the shared boundary for direct sources, included files and editor drafts.
# Ignore quoted paths and comments, retaining byte offsets for the editor diagnostic.
_BUFFER_TOKEN = re.compile(rb'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\b((?:LudusPrivate)?GraphBuffer[01]|LudusExternalInput[01])\b',
                           re.S)


def validate_buffer_access(relative, data, ports):
    for match in _BUFFER_TOKEN.finditer(data):
        if not match[1]:
            continue
        name = match[1].decode()
        # External inputs number their own slots, so their ports are keyed by binding name.
        member = ports.get(name if name.startswith('LudusExternalInput') else int(name[-1]))
        target = f'resources.{member}' if member else 'the named Buffer field on the callback Resources parameter'
        line = data.count(b'\n', 0, match.start()) + 1
        column = match.start() - data.rfind(b'\n', 0, match.start())
        fail('ShaderInterface', relative,
             f'{line}:{column}: {name} is private to the renderer. Use {target} instead. '
             'Pass the named field to helpers. Use Shader API → Add Resource Access if the parameter is missing.',
             location={'source': relative, 'line': line, 'column': column})


class Snapshot:
    """Package-contained, bounded source closure captured once before compilation."""
    def __init__(self, root):
        self.buffer_ports = {}
        self.declared_resource_ports = {}
        self.word_callbacks = {}
        self.root = Path(root).resolve()
        self.files = {}
        self.external = {}
        # Slang modules lowered from LUSL during this build; they have no file to re-read.
        self.generated = set()
        self.language_tool = None
        # luslc's --argument-bindings while a migration reads sources from before its default; None for a build.
        self.argument_rule = None
        self.language_reports = {}
        self.language_configurations = {}
        self.language_resource_headers = {}
        # LUSL source -> native record types its callbacks address; lowered again for byte-address storage.
        self.language_native_records = {}
        self.buffer_record_layouts = {}
        self.buffer_layout_sources = {}
        self.buffer_layout_dependencies = {}
        self.inline_buffer_sources = set()
        self.named_resource_programs = {}
        self.pending_resource_programs = {}
        self.executable_language_programs = {}
        self.operation_bindings = []
        # Query provider bindings (render_graph_query_slots): records, generated module resources and reports.
        self.query_bindings = []
        self.query_resources = {}
        self.query_reports = {}
        # Authored sources and SDK helpers (MAX_BYTES), then lowered modules (MAX_GENERATED_BYTES).
        self.total = 0
        self.generated_total = 0

    def path(self, relative):
        require(type(relative) is str and relative and '\\' not in relative and ':' not in relative,
                'Source', str(relative), 'package-relative POSIX path required')
        p = Path(relative)
        require(not p.is_absolute() and '..' not in p.parts and p.as_posix() == relative,
                'Source', relative, 'noncanonical or escaping package path')
        resolved = (self.root / p).resolve()
        require(resolved.is_relative_to(self.root), 'Source', relative, 'symlink escapes package')
        return resolved

    def load(self, relative):
        if relative not in self.files:
            self.capture(relative, read(self.path(relative)))
        return self.files[relative]

    def capture(self, relative, data, *, external=None, generated=False):
        """Admit an authored source or SDK helper before mutating the bounded snapshot."""
        require(relative not in self.files, 'Source', relative, 'source already captured')
        if external is None:
            require(len(data) <= MAX_FILE, 'Capacity', relative,
                    f'source has {len(data)} bytes, more than the per-file limit ({MAX_FILE}). '
                    'Split the source into smaller files connected by literal quoted includes and build again.')
        else:
            require(len(data) <= MAX_HELPER_FILE, 'Capacity', relative,
                    f'SDK helper has {len(data)} bytes, more than the helper file limit ({MAX_HELPER_FILE}). '
                    'The selected SDK is damaged or unsupported; reinstall it.')
        require(len(self.files) < MAX_FILES, 'Capacity', relative,
                f'source file limit exceeded: the build already reads {len(self.files)} manifest and shader '
                f'files, the most one build snapshot holds ({MAX_FILES}). {SOURCE_LIMIT_REPAIR}')
        if generated:
            generated_total = self.generated_total + len(data)
            require(generated_total <= MAX_GENERATED_BYTES, 'Capacity', relative,
                    f'generated source byte limit exceeded: the LUSL programs lower to {generated_total} bytes of '
                    f'Slang, more than one build snapshot holds ({MAX_GENERATED_BYTES}). {SOURCE_LIMIT_REPAIR}')
        else:
            total = self.total + len(data)
            require(total <= MAX_BYTES, 'Capacity', relative,
                    f'source byte limit exceeded: the build reads {total} bytes of manifest and shader sources, '
                    f'more than one build snapshot holds ({MAX_BYTES}). {SOURCE_LIMIT_REPAIR}')
        if external is None and not generated and not relative.endswith('.json'):
            validate_buffer_access(relative, data, self.buffer_ports.get(relative, {}))
        self.files[relative] = data
        if external is not None:
            self.external[relative] = external
        if generated:
            self.generated_total = generated_total
            self.generated.add(relative)
        else:
            self.total = total

    def shader_closure(self, relative, active=(), visited=None):
        if visited is None:
            visited = set()
        if relative in active:
            cycle = (*active[active.index(relative):], relative)
            # This collector is not a preprocessor. Only an unconditional leading
            # pragma can prove that a cycle terminates, regardless of its entry root.
            guarded = any(re.match(r'\s*#[ \t]*pragma[ \t]+once[ \t]*\r?(?:\n|$)', re.sub(
                r'/\*.*?\*/|//[^\n]*', '', self.load(path).decode('utf-8'), flags=re.S)) for path in cycle)
            require(guarded, 'Source', relative, 'unguarded shader include cycle: ' + ' -> '.join(cycle))
            return [relative]
        if relative in visited:
            return [relative]
        require(len(active) < MAX_SHADER_INCLUDE_DEPTH, 'Source', relative,
                'shader include depth exceeds ' + str(MAX_SHADER_INCLUDE_DEPTH) + ': ' + ' -> '.join((*active, relative)))
        data = self.load(relative)
        try:
            text = data.decode('utf-8')
        except UnicodeError as error:
            fail('Source', relative, str(error))
        # Restrict source discovery to literal local includes. Conditional includes
        # are conservatively captured, so a disabled dependency still invalidates.
        text = re.sub(r'/\*.*?\*/|//[^\n]*', lambda comment: ' ' + '\n' * comment[0].count('\n'),
                      text, flags=re.S)
        # A module lowered from LUSL maps its lines back with #line and includes SDK files through
        # `..`; authored Slang keeps the stricter grammar.
        is_generated = relative in self.generated
        remapping = r'^\s*#\s*include_next\b' if is_generated else r'^\s*#\s*(?:line|include_next)\b'
        require(not re.search(r'\b(?:import|__include|__import)\b|' + remapping, text, re.M),
                'Source', relative, 'RG1 uses literal local includes; module imports and source remapping are unsupported')
        include_lines = re.finditer(r'^\s*#\s*include\b([^\n]*)', text, re.M)
        closure = {relative}
        for line in include_lines:
            match = re.fullmatch(r'\s*"([^"\n]+)"\s*', line[1])
            require(match is not None, 'Source', relative, 'only literal quoted includes are supported')
            child = (Path(relative).parent / match[1]).as_posix()
            if is_generated:
                child = posixpath.normpath(child)
                if child.startswith(language.SDK_DIRECTORY + '/'):
                    # An SDK helper: ray builds stage it with its own includes and key all helpers.
                    closure.add(child)
                    continue
            elif relative.endswith(language.LANGUAGE_FILES) and match[1] in language.PROVIDED_HEADERS:
                # An SDK or generated LUSL header: template/source closure checks skip it unless a
                # local file shadows it in the package.
                if child not in self.files and not (self.root / child).is_file():
                    continue
            if child not in self.files and not self.path(child).is_file():
                source_line = text.count('\n', 0, line.start(1)) + 1
                fail('Source', relative, f'cannot find shader include {child!r}; restore the file or repair the include',
                     location={'source': relative, 'line': source_line})
            closure.update(self.shader_closure(child, (*active, relative), visited))
        require(not re.search(r'#\s*include\s*\\', text), 'Source', relative, 'continued include directives unsupported')
        if relative.endswith(language.LANGUAGE_FILES):
            for name in language.EXTERN_SLANG_PATH.findall(text):
                for candidate in (posixpath.join(posixpath.dirname(relative), name), name):
                    child = posixpath.normpath(candidate)
                    if child == '..' or child.startswith('../'):
                        continue
                    if child in self.files or self.path(child).is_file():
                        closure.update(self.shader_closure(child, (*active, relative), visited))
                        break
        visited.add(relative)
        return sorted(closure)

    def verify(self):
        for relative, data in self.files.items():
            if relative in self.generated:
                continue
            if relative in self.external:
                current = read(self.external[relative], MAX_HELPER_FILE)
            else:
                current = read(self.path(relative))
            require(current == data, 'Stale', relative, 'source changed during build; prior package retained')


def validate_manifest(value, *, check_ray_targets=True):
    return _validate_manifest(value, check_ray_targets)[:4]


def _validate_manifest(value, check_ray_targets, *, operation_program=None):
    keys(value, ('version', 'id', 'profiles', 'schemas', 'programs', 'techniques', 'budgets'), 'build manifest',
         ('settings', query_slots.FIELD, operations.FIELD))
    from . import render_graph_settings
    render_graph_settings.validate(value.get('settings', []), sys.modules[__name__])
    version = value['version']
    require(type(version) is int and version in (VERSION, operations.MANIFEST_VERSION), 'Schema', 'manifest',
            'use shader manifest version 1 or 2, or install a compatible SDK')
    require((operations.FIELD in value) == (version == operations.MANIFEST_VERSION), 'Schema', 'manifest',
            'use version 2 with operations or version 1 without operations')
    name(value['id'], 'manifest id')
    bounded_list(value['profiles'], len(TARGETS), 'profiles')
    for target in value['profiles']:
        enum(target, TARGETS, 'profile')
    require(value['profiles'] and len(set(value['profiles'])) == len(value['profiles']), 'Schema', 'profiles', 'nonempty unique targets required')
    query_slots.validate(value, sys.modules[__name__])
    # Manifests written before the derived counts accepted their own budgets; those
    # legacy values are validated for type and otherwise ignored.
    keys(value['budgets'], AUTHORED_BUDGETS, 'budgets', DERIVED_BUDGETS + OPTIONAL_BUDGETS)
    if operation_plan.BUDGET in value['budgets']:
        integer(value['budgets'][operation_plan.BUDGET], 1, operation_plan.MAX_SPECIALIZATIONS, operation_plan.BUDGET)
    sampled_limits = value['budgets'].get(sampled_resources.BUDGET, {})
    require(type(sampled_limits) is dict, 'Schema', f'budgets.{sampled_resources.BUDGET}',
            'expected an object mapping selected target profiles to nonnegative integer counts')
    for target, limit in sampled_limits.items():
        require(target in value['profiles'] and type(limit) is int and limit >= 0,
                'Schema', f'budgets.{sampled_resources.BUDGET}.{target}',
                'select a manifest target and specify a nonnegative integer count')
    for key, maximum in LIMITS.items():
        if key not in value['budgets']:
            continue
        if maximum is None:
            require(type(value['budgets'][key]) is int and value['budgets'][key] >= 1,
                    'Capacity', 'budget ' + key, 'positive integer required')
        else:
            integer(value['budgets'][key], 1, maximum, 'budget ' + key)
    schemas, programs = {}, {}
    bounded_list(value['schemas'], 16, 'schemas')
    for schema in value['schemas']:
        keys(schema, ('id', 'role', 'fields'), 'schema')
        name(schema['id'], 'schema id')
        require(schema['id'] not in schemas, 'Schema', schema['id'], 'duplicate schema')
        enum(schema['role'], ('Uniform', 'Storage', 'Vertex', 'Varying'), 'schema role')
        bounded_list(schema['fields'], 16, 'schema fields')
        require(schema['fields'], 'Schema', schema['id'], 'empty schema')
        seen, locations = set(), set()
        for field in schema['fields']:
            keys(field, ('id', 'type') if schema['role'] in ('Uniform', 'Storage') else ('id', 'type', 'semantic', 'location'), 'field', optional=('interpolation',) if schema['role'] == 'Varying' else ())
            if 'interpolation' in field:
                enum(field['interpolation'], ('Flat',), 'interpolation')
            name(field['id'], 'field id')
            require(field['id'] not in seen, 'Schema', schema['id'], 'duplicate field identity')
            seen.add(field['id'])
            enum(field['type'], STORAGE_SHAPES if schema['role'] == 'Storage' else SHAPES, 'field type')
            if schema['role'] not in ('Uniform', 'Storage'):
                require(type(field['semantic']) is str and re.fullmatch(r'(?:POSITION|NORMAL|TEXCOORD[0-9]|COLOR[0-9]|SV_Position)', field['semantic']),
                        'Schema', field['id'], 'bounded semantic required')
                integer(field['location'], 0, 15, 'field location')
                if field['semantic'] != 'SV_Position':
                    require(field['location'] not in locations, 'Schema', field['id'], 'duplicate location')
                    locations.add(field['location'])
                if schema['role'] == 'Vertex':
                    enum(field['type'], ('Float2', 'Float3', 'Float4'), 'vertex field')
                    require(field['semantic'] != 'SV_Position', 'Schema', field['id'], 'vertex inputs cannot use SV_Position')
                elif field['semantic'] == 'SV_Position':
                    require(field['type'] == 'Float4', 'Schema', field['id'], 'position requires Float4')
        schemas[schema['id']] = schema
    require(type(value['programs']) is list, 'Schema', 'programs', 'array required')
    program_count = len(value['programs'])
    require(program_count <= value['budgets']['programs'], 'Capacity', 'programs',
            f'{program_count} exceeds authored budget {value["budgets"]["programs"]}; '
            f'increase budgets.programs to at least {program_count} or reuse existing programs')
    for program in value['programs']:
        keys(program, ('id', 'stage', 'source', 'function', 'input', 'output', 'bindings'), 'program',
             ('capture_warmup_setting', 'light_transformer', 'configuration_values', 'graph_resources',
              operations.BINDING))
        if operations.BINDING in program:
            require(program['stage'] == ray.COMPUTE_STAGE, 'Schema', program['id'],
                    f"{program['source']} requires a scene compute program for a direction proposal")
        if 'capture_warmup_setting' in program:
            setting = next((item for item in value.get('settings', [])
                            if item['id'] == program['capture_warmup_setting']), None)
            require(program['stage'] == ray.COMPUTE_STAGE and setting is not None and setting['type'] == 'UInt32',
                    'Schema', 'capture_warmup_setting', 'name an existing UInt32 graph setting on a scene compute program')
        if 'graph_resources' in program:
            require(type(program['graph_resources']) is bool and
                    (program['graph_resources'] is False or
                     (program['stage'] in (ray.COMPUTE_STAGE, 'ray_generation') and program['output'] == 'Radiance' and
                      type(program['source']) is str and
                      (program['source'].endswith(('.lusl', '.slang')) or operations.BINDING in program))),
                    'Schema', program['id'], 'graph_resources requires a scene compute or radiance ray-generation program')
        if 'light_transformer' in program:
            require(type(program['light_transformer']) is bool and
                    (program['light_transformer'] is False or program['stage'] == ray.COMPUTE_STAGE),
                    'Schema', program['id'], 'light_transformer is a Boolean supported only by scene compute programs')
        name(program['id'], 'program id')
        name(program['function'], 'source function')
        require(program['source'] != 'wrapper.slang', 'Source', program['id'], 'wrapper.slang is reserved')
        require(program['function'] != 'rgEntry', 'Schema', program['id'], 'rgEntry is generated')
        require(program['id'] not in programs, 'Schema', program['id'], 'duplicate program identity')
        enum(program['stage'], ('vertex', 'fragment', *ray.STAGES, ray.COMPUTE_STAGE), 'stage')
        if program['stage'] == ray.COMPUTE_STAGE:
            compute.validate_program(program, sys.modules[__name__])
            programs[program['id']] = program
            continue
        if program['stage'] in ray.STAGES:
            ray.validate_program(program, sys.modules[__name__])
            buffers.validate_bindings(program, schemas, sys.modules[__name__])
            programs[program['id']] = program
            continue
        require(type(program['input']) is str and program['input'] in schemas, 'Schema', program['id'], 'unknown input schema')
        expected = 'Vertex' if program['stage'] == 'vertex' else 'Varying'
        require(schemas[program['input']]['role'] == expected, 'Schema', program['id'], 'wrong input schema role')
        if program['stage'] == 'vertex':
            require(type(program['output']) is str and program['output'] in schemas and schemas[program['output']]['role'] == 'Varying', 'Schema', program['id'], 'vertex output must be Varying')
            positions = [f for f in schemas[program['output']]['fields'] if f['semantic'] == 'SV_Position']
            require(len(positions) == 1, 'Schema', program['id'], 'vertex output needs exactly one position')
        else:
            enum(program['output'], ('Color', 'Depth'), 'fragment output')
        bounded_list(program['bindings'], 8, 'bindings')
        used, slots = set(), set()
        for binding in program['bindings']:
            keys(binding, ('id', 'schema', 'slot'), 'binding')
            name(binding['id'], 'binding id')
            integer(binding['slot'], 0, 7, 'binding slot')
            require(binding['id'] not in used and binding['slot'] not in slots, 'Schema', program['id'], 'duplicate binding')
            require(binding['id'] not in schemas, 'Schema', program['id'], 'binding identity collides with a schema type')
            used.add(binding['id']); slots.add(binding['slot'])
            require(type(binding['schema']) is str and binding['schema'] in schemas and schemas[binding['schema']]['role'] == 'Uniform', 'Schema', program['id'], 'binding requires uniform schema')
        programs[program['id']] = program
    # The library inspects one candidate binding at a time. Builds always validate every program.
    targets = programs if operation_program is None else {operation_program: programs[operation_program]}
    bindings, collection_declarations = operations.validate(value, targets, sys.modules[__name__])
    techniques = {}
    bounded_list(value['techniques'], 8, 'techniques')
    for technique in value['techniques']:
        if technique.get('id') == ray.TECHNIQUE:
            # Default callbacks are optional as a group: a package whose ray sequences are all
            # node-owned (for example only scene compute passes) need not name unused programs.
            keys(technique, ('id', 'configuration', 'recipes'), 'ray technique', (*ray.STAGES, 'scene_interface'))
            declared_stages = [stage for stage in ray.STAGES if stage in technique]
            require(len(declared_stages) in (0, len(ray.STAGES)), 'Schema', ray.TECHNIQUE,
                    'declare all three default ray callbacks, or omit all of them for node-owned ray sequences')
            scene_interface = technique.get('scene_interface')
            if scene_interface is not None:
                keys(scene_interface, ('version', 'surface_queries', 'visibility_queries'), 'scene interface',
                     ('payload', 'local_payload_bytes', 'visibility_buffer', 'line_queries', 'line_traversal',
                      'polygonal_light_sampling', 'capture_visibility_queries', 'kernel_linking',
                      'scene_query_providers', collections.FIELD, 'requires_voxel_light_proposal'))
                if 'visibility_buffer' in scene_interface:
                    require(type(scene_interface['visibility_buffer']) is bool, 'Schema', 'visibility_buffer', 'Boolean required')
                # Optional and additive: stages the projected-solid-angle, LTC, reservoir and LTC-table helpers.
                if 'polygonal_light_sampling' in scene_interface:
                    require(type(scene_interface['polygonal_light_sampling']) is bool, 'Schema',
                            'polygonal_light_sampling', 'Boolean required')
                if 'local_payload_bytes' in scene_interface:
                    integer(scene_interface['local_payload_bytes'], ray.PAYLOAD_FIELD_ALIGNMENT_BYTES,
                            ray.MAX_LOCAL_PAYLOAD_BYTES, 'shader-local payload budget')
                integer(scene_interface['version'], 1, 1, 'scene interface version')
                integer(scene_interface['surface_queries'], ray.SCENE_QUERY_LIMITS['MIN_SURFACE_QUERIES'],
                        ray.SCENE_QUERY_LIMITS['MAX_SURFACE_QUERIES'], 'surface query budget')
                integer(scene_interface['visibility_queries'], ray.SCENE_QUERY_LIMITS['MIN_VISIBILITY_QUERIES'],
                        ray.SCENE_QUERY_LIMITS['MAX_VISIBILITY_QUERIES'], 'visibility query budget')
                # Optional: a frame capture's budget, never below the interactive one. Only a capture profile
                # build (build_package(capture_profile=True)) links it; interactive kernels keep visibility_queries.
                if 'capture_visibility_queries' in scene_interface:
                    integer(scene_interface['capture_visibility_queries'], scene_interface['visibility_queries'],
                            ray.SCENE_QUERY_LIMITS['MAX_CAPTURE_VISIBILITY_QUERIES'], 'capture visibility query budget')
                # Optional and additive: an absent line budget means 0 (no FindVisibleLineIntervals calls).
                if 'line_queries' in scene_interface:
                    integer(scene_interface['line_queries'], ray.SCENE_QUERY_LIMITS['MIN_LINE_QUERIES'],
                            ray.SCENE_QUERY_LIMITS['MAX_LINE_QUERIES'], 'line query budget')
                # Optional: an absent line traversal means the packed BVH walk.
                if 'line_traversal' in scene_interface:
                    enum(scene_interface['line_traversal'], ray.LINE_TRAVERSALS, 'line_traversal')
                # Optional: an absent kernel linking means one merged kernel per ray profile.
                if 'kernel_linking' in scene_interface:
                    enum(scene_interface['kernel_linking'], ray.KERNEL_LINKINGS, 'kernel_linking')
                # Optional: absent providers mean the packed triangle BVH alone.
                if 'scene_query_providers' in scene_interface:
                    ray.validate_query_providers(scene_interface['scene_query_providers'], sys.modules[__name__])
                if 'requires_voxel_light_proposal' in scene_interface:
                    require(type(scene_interface['requires_voxel_light_proposal']) is bool,
                            'Schema', 'requires_voxel_light_proposal', 'Boolean required')
                    require(not scene_interface['requires_voxel_light_proposal'], 'Capability',
                            'requires_voxel_light_proposal',
                            'Voxel offers no light proposal. Use BSDF continuation for emissive cells.')
                if 'payload' in scene_interface:
                    require(type(scene_interface['payload']) is str and
                            scene_interface['payload'].endswith(('.slang', '.lusl')),
                            'Schema', 'payload', 'package-local Slang or LUSL payload source required')
            bounded_list(technique['recipes'], 1, 'ray recipes')
            require(len(technique['recipes']) == 1, 'Capability', ray.TECHNIQUE, 'one triangle ray recipe required')
            recipe = technique['recipes'][0]
            keys(recipe, ('id',), 'triangle ray recipe', tuple(ray.STATE))
            overrides = {key: value for key, value in recipe.items() if key != 'id'}
            require(technique['configuration'] == 'RayTracing' and recipe['id'] == 'Triangles' and
                    all(type(value) is int for value in overrides.values()) and ray.resolve_state(overrides) == ray.STATE,
                    'Capability', ray.TECHNIQUE, 'use automatic triangle ray state or matching explicit profile limits')
            for stage in declared_stages:
                require(technique[stage] in programs and programs[technique[stage]]['stage'] == stage,
                        'ShaderInterface', ray.TECHNIQUE, 'unknown or wrong ray stage program')
            is_scene = scene_interface is not None
            require(is_scene or (declared_stages and
                                 tuple(programs[technique[stage]]['output'] for stage in ray.STAGES) == ('Ray', 'Color', 'Color')),
                    'ShaderInterface', ray.TECHNIQUE, 'callback signatures must match the selected scene/legacy profile')
            ray_profiles = ('metal', 'spirv', 'wgsl', 'dxil') if is_scene else ('metal', 'spirv')
            require(ray.TECHNIQUE not in techniques and (not check_ray_targets or
                    any(target in ray_profiles for target in value['profiles'])),
                    'Capability', ray.TECHNIQUE,
                    'Hardware raytracing requires native Metal or Vulkan; unsupported APIs need an authored raster configuration')
            techniques[ray.TECHNIQUE] = technique
            continue
        keys(technique, ('id', 'configuration', 'vertex', 'fragment', 'recipes'), 'technique', ('scene_interface',))
        if 'scene_interface' in technique:
            require(forward.is_forward(technique), 'ShaderInterface', technique['id'], 'unknown raster scene interface')
        require(type(technique['configuration']) is str and
                any((technique['id'] == family + '.' + technique['configuration'] or
                    (type(technique['id']) is str and technique['id'].startswith(family + '.' + technique['configuration'] + '.') and
                     len(technique['id'].split('.')) == 4 and all(re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', part) for part in technique['id'].split('.')[2:])))
                    for family in graph.MATERIALS.values()),
                'Schema', 'technique', 'material/mode identity with optional explicit vertex.fragment program suffix required')
        enum(technique['configuration'], graph.MODES, 'configuration')
        require(technique['id'] not in techniques, 'Schema', technique['id'], 'duplicate configuration')
        for stage in ('vertex', 'fragment'):
            require(type(technique[stage]) is str and technique[stage] in programs and programs[technique[stage]]['stage'] == stage, 'Schema', technique['id'], 'unknown or wrong stage program')
        fragment = programs[technique['fragment']]
        require(fragment['output'] == ('Color' if technique['configuration'] == 'ColorAndDepth' else 'Depth'),
                'Schema', technique['id'], 'fragment output must match explicit technique')
        require(programs[technique['vertex']]['input'] == 'RendererStatic', 'Schema', technique['id'], 'RG0 requires RendererStatic schema')
        bounded_list(technique['recipes'], 16, 'recipes')
        require(technique['recipes'], 'Schema', technique['id'], 'at least one recipe required')
        require(not forward.is_forward(technique) or len(technique['recipes']) == 1,
                'Capability', technique['id'], 'the first forward profile requires one pipeline recipe')
        seen = set()
        for recipe in technique['recipes']:
            keys(recipe, ('id', 'color', 'depth', 'samples', 'topology', 'cull', 'front', 'depth_compare', 'depth_write', 'blend'), 'recipe')
            name(recipe['id'], 'recipe id')
            require(recipe['id'] not in seen, 'Schema', recipe['id'], 'duplicate recipe id')
            seen.add(recipe['id'])
            enum(recipe['color'], graph.FORMATS['ColorTexture'] if technique['configuration'] == 'ColorAndDepth' else ('None',), 'color format')
            enum(recipe['depth'], ('Depth32Float',), 'depth format')
            integer(recipe['samples'], 1, 1, 'samples')
            enum(recipe['topology'], ('TriangleList',), 'topology')
            enum(recipe['cull'], ('None', 'Back', 'Front'), 'cull')
            enum(recipe['front'], ('Clockwise', 'CounterClockwise'), 'front')
            enum(recipe['depth_compare'], ('Less', 'LessEqual', 'Equal', 'Always'), 'depth compare')
            require(type(recipe['depth_write']) is bool, 'Schema', recipe['id'], 'depth_write must be Boolean')
            enum(recipe['blend'], ('Opaque', 'Premultiplied'), 'blend')
            if recipe['blend'] == 'Premultiplied':
                require(technique['id'].startswith('DefaultStaticOpaque.ColorAndDepth') and
                        not forward.is_forward(technique) and not recipe['depth_write'] and
                        recipe['depth_compare'] == 'Less', 'Configuration', recipe['id'],
                        'Use a flat ColorAndDepth recipe with Less and depth writes off for Premultiplied.')
        techniques[technique['id']] = technique
    require(techniques, 'Schema', 'techniques', 'nonempty authored techniques required')
    # A masked depth-only technique must name its own authored coverage function;
    # the opaque void depth program never stands in for masked coverage.
    opaque_depth = techniques.get('DefaultStaticOpaque.DepthOnly')
    masked_depth = techniques.get('DefaultStaticMasked.DepthOnly')
    require(opaque_depth is None or masked_depth is None or opaque_depth['fragment'] != masked_depth['fragment'],
            'Schema', 'DefaultStaticMasked.DepthOnly', 'masked coverage requires a separately authored depth function')
    profile_count = len(value['profiles'])
    recipe_count = sum(len(t['recipes']) for t in techniques.values())
    counts = {'configurations': len(techniques), 'programs': len(programs),
              'artifacts': len(programs) * profile_count, 'pipelines': recipe_count * profile_count}
    for key in AUTHORED_BUDGETS:
        require(counts[key] <= value['budgets'][key], 'Capacity', key,
                f'{counts[key]} exceeds authored budget {value["budgets"][key]}; increase budgets.{key} to at least {counts[key]}')
    require(counts['artifacts'] <= LIMITS['artifacts'], 'Capacity', 'artifacts',
            f'{len(programs)} programs across {profile_count} target profiles make {counts["artifacts"]} artifacts, '
            f'over the supported {LIMITS["artifacts"]}; reuse compatible programs, remove unused shaders or reduce target profiles')
    require(counts['pipelines'] <= LIMITS['pipelines'], 'Capacity', 'pipelines',
            f'{recipe_count} raster recipes across {profile_count} target profiles make {counts["pipelines"]} pipelines, '
            f'over the supported {LIMITS["pipelines"]}; reuse recipes or reduce target profiles')
    collections.bind(techniques, collection_declarations, value['profiles'], sys.modules[__name__])
    return schemas, programs, techniques, counts, bindings


def shader_source(program, schemas):
    """Generate declarations/bindings and entry wrapper; user source owns functions."""
    if 'forward_wrapper' in program:
        return program.get('settings_source', '') + program['forward_wrapper']
    if 'ray_wrapper' in program:
        return program.get('settings_source', '') + program['ray_wrapper']
    used = {program['input'], *(b['schema'] for b in program['bindings'])}
    if program['stage'] == 'vertex':
        used.add(program['output'])
    lines = ['// Generated RG1 declarations; edit the schema/build source.']
    if len(schemas.get('RendererStatic', {}).get('fields', [])) == 8:
        lines.append('#include "_ludus_visibility/visibility_buffer.slang"')
    for sid in sorted(used):
        schema = schemas[sid]
        lines += ['struct ' + sid, '{']
        for field in schema['fields']:
            prefix, suffix = '', ''
            if schema['role'] not in ('Uniform', 'Storage'):
                if field['semantic'] != 'SV_Position':
                    prefix = '[[vk::location(' + str(field['location']) + ')]] '
                suffix = ' : ' + field['semantic']
                if field.get('interpolation') == 'Flat':
                    prefix += 'nointerpolation '
            lines.append('    ' + prefix + SHAPES[field['type']][0] + ' ' + field['id'] + suffix + ';')
        lines += ['};']
    for binding in program['bindings']:
        lines.append(f'[[vk::binding({binding["slot"]}, 0)]] ConstantBuffer<{binding["schema"]}> {binding["id"]};')
    if program['stage'] == 'fragment' and program['output'] == 'Depth':
        lines.append('void ' + program['function'] + '(' + program['input'] + ' value);')
    lines += ['#include "' + program['source'] + '"', '[shader("' + program['stage'] + '")]']
    if program['stage'] == 'vertex':
        result, suffix = program['output'], ''
    else:
        result, suffix = ('float4', ' : SV_Target0') if program['output'] == 'Color' else ('void', '')
    lines += [result + ' rgEntry(' + program['input'] + ' value)' + suffix, '{',
              ('    return ' if result != 'void' else '    ') + program['function'] + '(value);', '}']
    return program.get('settings_source', '') + '\n'.join(lines) + '\n'


def check_layout(program, schemas, result, raw):
    """Verify field identity/type/offset and declared read-only binding use."""
    if 'ray_wrapper' in program:
        ray.check_interface(program, result, sys.modules[__name__], raw)
        return []
    if 'forward_wrapper' in program:
        return forward.check_interface(program, result, sys.modules[__name__])
    declared = {b['id']: b for b in program['bindings']}
    parameters = raw.get('parameters', [])
    require(all(p.get('name') in declared for p in parameters), 'Layout', program['id'], 'source declares a resource outside generated bindings')
    layouts = []
    for entry in result['interface']['entries']:
        binding = declared.get(entry['name'])
        require(binding is not None and entry['binding'] == binding['slot'] and entry['kind'] == 'UniformBuffer',
                'Layout', program['id'], 'undeclared resource use/binding')
        schema = schemas[binding['schema']]
        expected = {f['id']: f['type'] for f in schema['fields']}
        require(entry.get('shapes') == expected and set(entry.get('offsets', {})) == expected.keys(),
                'Layout', program['id'], 'field identities/types differ from generated schema')
        occupied = []
        for field in schema['fields']:
            offset = entry['offsets'][field['id']]
            size = SHAPES[field['type']][1] * 4
            require(type(offset) is int and offset >= 0 and offset % 4 == 0 and offset + size <= entry['size'],
                    'Layout', program['id'], 'invalid reflected field extent/alignment')
            require(all(offset + size <= start or offset >= end for start, end in occupied), 'Layout', program['id'], 'overlapping fields')
            occupied.append((offset, offset + size))
        layouts.append({'binding': binding['id'], 'slot': binding['slot'], 'schema': schema['id'],
                        'size': entry['size'], 'fields': [{'id': f['id'], 'type': f['type'],
                                                        'offset': entry['offsets'][f['id']]} for f in schema['fields']]})
    expected_inputs = [{ 'location': f['location'], 'format': f['type'], 'name': f['id']} for f in schemas[program['input']]['fields']] if program['stage'] == 'vertex' else []
    require(sorted(result['interface']['inputs'], key=lambda x: x['location']) == sorted(expected_inputs, key=lambda x: x['location']), 'Layout', program['id'], 'vertex inputs differ from schema')
    return layouts


def cpp_header(schemas, compiled):
    """Generate logical CPU values and independent, output-preserving target packers."""
    lines = ['#pragma once', '#include <ludus/foundation/base/types.h>', '', 'namespace ludus::render_graph_generated', '{']
    for sid, schema in sorted(schemas.items()):
        lines += ['/// Logical schema values; target upload bytes must use the generated packer.', 'struct ' + sid, '{']
        for field in schema['fields']:
            width = (STORAGE_SHAPES if schema['role'] == 'Storage' else SHAPES)[field['type']][1]
            scalar = 'uint32' if field['type'].startswith('UInt') else 'int32' if field['type'].startswith('Int') else 'float32'
            lines += ['    /// Schema field ' + field['id'] + '; native scalar values.',
                      '    foundation::' + scalar + ' ' + field['id'] + (f'[{width}]' if width > 1 else '') + '{};']
        lines += ['};']
    layouts = {}
    for (pid, target), result in compiled.items():
        for layout in result['layouts']:
            label = pid + '_' + target + '_' + layout['binding']
            require(label not in layouts, 'Schema', label, 'generated packer name collision; rename the program or binding')
            layouts[label] = layout
    for label, layout in sorted(layouts.items()):
        lines += ['/// Pack native-endian target uniform bytes. Caller owns output; any thread.',
                  '/// Returns false on null/short output and preserves all bytes on failure.',
                  '/// Input/output storage must not overlap. Padding is zeroed; no allocation.',
                  f'inline bool Pack_{label}(const {layout["schema"]}& value, foundation::uint8* output, foundation::usize capacity) noexcept', '{',
                  f'    if (output == nullptr || capacity < {layout["size"]})', '    {', '        return false;', '    }',
                  f'    for (foundation::usize i = 0; i < {layout["size"]}; ++i)', '    {', '        output[i] = 0;', '    }']
        for field in layout['fields']:
            size = SHAPES[field['type']][1] * 4
            lines += ['    {', f'        const auto* bytes = reinterpret_cast<const foundation::uint8*>(&value.{field["id"]});',
                      f'        for (foundation::usize i = 0; i < {size}; ++i)', '        {', f'            output[{field["offset"]} + i] = bytes[i];', '        }', '    }']
        lines += ['    return true;', '}']
    lines += ['}']
    return '\n'.join(lines) + '\n'


def file_hash(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


class ToolFileHashes:
    """Job-local hashes, reused only while the opened file's identity is unchanged.

    Every check opens the current pathname and checks device/inode, size, mtime
    and ctime. Replacements, edits (including restored mtime) and symlink retargets
    therefore rehash. No stamps or trusted hashes persist between build jobs.
    """
    def __init__(self):
        self.values = {}

    def __call__(self, path):
        with Path(path).open('rb') as stream:
            before = os.fstat(stream.fileno())
            stamp = (before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns, before.st_ctime_ns)
            if stamp in self.values:
                return self.values[stamp]
            h = hashlib.sha256()
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                h.update(chunk)
            after = os.fstat(stream.fileno())
            require(stamp == (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns, after.st_ctime_ns),
                    'Stale', str(path), 'toolchain changed while hashing')
            result = h.hexdigest()
            self.values[stamp] = result
            return result


def tool_identity(helper, compiler, validator, cross, *, worker_socket=None, hash_file=file_hash, luslc=None, dxc=None):
    """Hash required helpers/tools; the native client belongs only to worker builds."""
    paths = {f'helper/{p}': helper / p for p in HELPERS}
    if worker_socket:
        client = helper / NATIVE_WORKER_HELPER
        require(client.is_file(), 'Tools', 'native worker',
                'selected SDK has no native_worker.py; native worker compilation requires an SDK with that helper')
        paths['helper/' + NATIVE_WORKER_HELPER] = client
    paths['generator/render_graph_build.py'] = Path(__file__)
    paths['generator/render_graph.py'] = Path(graph.__file__)
    paths['generator/render_graph_diagnostics.py'] = Path(diagnostics.__file__)
    paths['generator/render_graph_endpoints.py'] = Path(graph.endpoints.__file__)
    paths['generator/render_graph_pipeline.py'] = Path(graph.pipeline.__file__)
    paths['generator/render_graph_options.py'] = Path(graph.options.__file__)
    paths['generator/render_graph_upscale.py'] = Path(graph.upscale.__file__)
    paths['generator/render_graph_sizes.py'] = Path(graph.sizes.__file__)
    paths['generator/render_graph_ray.py'] = Path(ray.__file__)
    paths['generator/render_graph_metal_ray.py'] = Path(ray.metal_ray.__file__)
    paths['generator/render_graph_ray_invocation.py'] = Path(ray.invocation.__file__)
    paths['generator/render_graph_compute.py'] = Path(compute.__file__)
    paths['generator/render_graph_buffers.py'] = Path(buffers.__file__)
    paths['generator/render_graph_forward.py'] = Path(forward.__file__)
    paths['generator/render_graph_domains.py'] = Path(domains.__file__)
    paths['generator/render_graph_collections.py'] = Path(collections.__file__)
    paths['tool/slangc'] = Path(compiler).resolve()
    if luslc:
        # LUSL programs and buffer layouts record the compiler that lowered them.
        paths['generator/render_graph_language.py'] = Path(language.__file__)
        paths['generator/render_graph_operations.py'] = Path(operations.__file__)
        paths['generator/render_graph_operation_plan.py'] = Path(operation_plan.__file__)
        paths['tool/luslc'] = Path(luslc).resolve()
    if validator:
        paths['tool/spirv-val'] = Path(validator).resolve()
    if dxc:
        # DXIL stage identities include the compiler and the validator that signs its output.
        for library in ('dxcompiler.dll', 'dxil.dll'):
            paths['tool/' + library] = (Path(dxc) / library).resolve()
    if cross:
        paths['tool/spirv-cross'] = Path(cross).resolve()
        paths['tool/spirv-cross.build.json'] = Path(str(Path(cross).resolve()) + '.build.json')
    # The pinned archive carries frontend/backend shared libraries beside bin or
    # in lib. Hash them too: executable version alone cannot establish freshness.
    binary = paths['tool/slangc']
    for folder in (binary.parent, binary.parent.parent / 'lib'):
        if folder.is_dir():
            for p in sorted(folder.iterdir()):
                if p.is_file() and ('.dylib' in p.name or '.so' in p.name or p.suffix == '.dll'):
                    paths['slang/' + folder.name + '/' + p.name] = p
    require(len(paths) <= 64, 'Capacity', 'toolchain', 'unexpected tool file count')
    try:
        return {key: hash_file(p) for key, p in paths.items()}, paths
    except OSError as error:
        fail('Tools', 'toolchain', str(error))


# compile_shader.py reports its failure on stderr as `Ludus shader build: <compiler
# output>`, so the first compiler line carries that prefix; later lines do not.
SHADER_HELPER_PREFIX = 'Ludus shader build: '
SHADER_DIAGNOSTIC = re.compile(
    r'^(?:' + re.escape(SHADER_HELPER_PREFIX) + r')?'
    r'(?P<file>[^\s()+][^()\n]*?)\((?P<line>\d+)(?:,\s*(?P<column>\d+))?\):\s*'
    r'(?P<severity>error|warning)\b[^:\n]*:\s*(?P<message>[^\n]*)$', re.M)
SHADER_CARET = re.compile(r' *\^~*')
SLANG_TAB_COLUMNS = 4
MAX_SHADER_DIAGNOSTICS = 32


def caret_range(text, line, excerpt, caret):
    """One-based scalar column and scalar length marked by a Slang caret, or None.

    Slang echoes the source line with tabs expanded to four-column stops and puts
    `^~~~` under the token, counting one column per UTF-8 byte. Rebuild that
    rendering from the captured line and map the caret back to Unicode scalars.
    A missing caret or a different echo (Slang truncates long lines) keeps the
    location line-only rather than guessing.
    """
    lines = text.split(b'\n')
    if SHADER_CARET.fullmatch(caret) is None or line < 1 or line > len(lines):
        return None
    try:
        scalars = lines[line - 1].removesuffix(b'\r').decode('utf-8')
    except UnicodeDecodeError:
        return None
    rendered = []
    starts = []
    column = 0
    for scalar in scalars:
        starts.append(column)
        width = SLANG_TAB_COLUMNS - column % SLANG_TAB_COLUMNS if scalar == '\t' else len(scalar.encode('utf-8'))
        rendered.append(' ' * width if scalar == '\t' else scalar)
        column += width
    starts.append(column)
    start = caret.index('^')
    if ''.join(rendered) != excerpt or start not in starts:
        return None
    first = starts.index(start)
    last = first + 1
    while last < len(scalars) and starts[last] < start + len(caret.strip()):
        last += 1
    return first + 1, min(last, len(scalars)) - first


def map_shader_diagnostics(output, program, target, closure, sources=None):
    """Map compiler file(line) messages to captured authored sources (RG3).

    Captured function/include files map to their package-relative source and
    line. Generated wrapper lines map to the owning program record, because the
    wrapper is a read-only build product regenerated from the manifest. Unknown
    files keep only their message. Bounded to 32 records; no absolute paths.
    `sources` maps captured files to the exact bytes compiled; with it, a caret
    under a captured line adds `column` and `length` (Unicode scalars, column
    one-based). A caret at the end of the line has length 0.
    """
    diagnostics = []
    for match in SHADER_DIAGNOSTIC.finditer(output):
        if len(diagnostics) == MAX_SHADER_DIAGNOSTICS:
            break
        record = {'severity': match['severity'], 'message': match['message'][:512],
                  'program': program['id'], 'target': target}
        line = int(match['line'])
        if match['file'] in closure:
            record['location'] = {'source': match['file'], 'line': line}
        elif match['file'] == 'wrapper.slang':
            record['location'] = {'generated': 'wrapper.slang', 'program': program['id'], 'line': line}
        if 'location' in record and match['column'] is not None:
            record['location']['column'] = int(match['column'])
        following = [part.removesuffix('\r') for part in output[match.end():].split('\n', 3)[1:3]]
        if 'source' in record.get('location', {}) and sources and match['file'] in sources and len(following) == 2:
            marked = caret_range(sources[match['file']], line, *following)
            if marked is not None:
                record['location']['column'], record['location']['length'] = marked
        diagnostics.append(record)
    return diagnostics


# Snapshot paths of engine helper files staged beside the authored sources (render_graph_ray.py).
STAGED_HELPER_PREFIX = '_ludus'
REASONLESS_FAILURE = re.compile(r'\bHasFailed\s*=(?!=)\s*true\b')
SHADER_COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)
REASONLESS_FAILURE_MESSAGE = (
    'sets queries.HasFailed without a reason, so a failed pixel can only be reported as unspecified. '
    'Call FailSceneQuery(queries, reason) with a LUDUS_SCENE_FAILURE_* code, or an authored code from '
    'LUDUS_SCENE_FAILURE_AUTHORED_FIRST, to name the failing check.')


def reasonless_failure_diagnostics(closures, snapshot):
    """Warn at each authored `HasFailed = true`, located in its captured source.

    Such a write latches the failure colour without a reason (scene_shader.slang,
    FailSceneQuery), so the viewport can say only that the reason is unspecified.
    Engine helpers staged into the snapshot (`_ludus_ray/...`, `_ludus_visibility/...`)
    are not authored and are skipped; FailSceneQuery itself sets the flag.
    The scan is lexical over comment-free captured sources: macros or aliases that
    hide the write are not found. closures maps every captured program, authored ray
    callbacks included, to its sources; linked ray kernels replace the callbacks in the
    build's program set, so the scan reads closures rather than that set. Each line is
    reported once, for the first program (by id) whose closure reaches it. Bounded to
    MAX_SHADER_DIAGNOSTICS records; past that, the last record counts the lines it omits.
    """
    owners = {}
    for pid in sorted(closures):
        for relative in closures[pid]:
            if relative in snapshot.files and not relative.split('/', 1)[0].startswith(STAGED_HELPER_PREFIX):
                owners.setdefault(relative, pid)
    diagnostics = []
    for relative in sorted(owners):
        try:
            text = snapshot.files[relative].decode('utf-8')
        except UnicodeDecodeError:
            continue
        code = SHADER_COMMENT.sub(lambda match: re.sub(r'[^\n]', ' ', match[0]), text)
        for match in REASONLESS_FAILURE.finditer(code):
            line_start = code.rfind('\n', 0, match.start()) + 1
            diagnostics.append({
                'severity': 'warning', 'code': 'RenderGraphBuildReasonlessFailure',
                'message': REASONLESS_FAILURE_MESSAGE, 'program': owners[relative],
                'location': {'source': relative, 'line': code.count('\n', 0, match.start()) + 1,
                             'column': match.start() - line_start + 1, 'length': match.end() - match.start()}})
    if len(diagnostics) > MAX_SHADER_DIAGNOSTICS:
        omitted = len(diagnostics) - (MAX_SHADER_DIAGNOSTICS - 1)
        diagnostics = diagnostics[:MAX_SHADER_DIAGNOSTICS - 1] + [{
            'severity': 'warning', 'code': 'RenderGraphBuildReasonlessFailure',
            'message': f'{omitted} more lines set queries.HasFailed without a reason; fix the lines above and '
                       'build again to list them.'}]
    return diagnostics


def checked_cache(path, expected):
    """A cache hit compares full identity and hashes every retained artifact.

    Identities compare in their encoded JSON form: the stored identity was read back from JSON, so integer keys
    became strings and tuples became lists, while the expected identity is the in-memory value that was encoded.
    """
    try:
        meta = document(read(path / 'cache.json'), str(path))
        if type(meta) is not dict or encoded(meta.get('identity')) != encoded(expected) or type(meta.get('files')) is not dict or not meta['files'] or len(meta['files']) > 12:
            return None
        for relative, hash_value in meta['files'].items():
            if type(relative) is not str or type(hash_value) is not str or re.fullmatch(r'[a-f0-9]{64}', hash_value) is None:
                return None
            if relative in ('.', '..') or Path(relative).name != relative or (path / relative).is_symlink() or digest(read(path / relative, 2 * 1024 * 1024)) != hash_value:
                return None
        result = document(read(path / 'stage.json'), 'cached stage')
        if result != meta['result'] or not {'stage.json', 'reflection.json', 'wrapper.slang', result['artifact']} <= meta['files'].keys():
            return None
        return result
    except (ToolingError, KeyError, TypeError, OSError):
        return None


# Windows refuses to replace a file while another program briefly has it open. The Editor's own file
# watcher does this; measured refusals cleared within 0.4 seconds.
REPLACE_RETRY_SECONDS = 2.0 if os.name == 'nt' else 0.0
REPLACE_RETRY_INTERVAL_SECONDS = 0.01


def _replace(source, destination):
    """Replace a file, waiting out a short sharing refusal on Windows; a lasting refusal is raised."""
    deadline = time.monotonic() + REPLACE_RETRY_SECONDS
    while True:
        try:
            os.replace(source, destination)
            return
        except PermissionError:
            if time.monotonic() >= deadline:
                raise
        time.sleep(REPLACE_RETRY_INTERVAL_SECONDS)


def atomic(path, data):
    """Same-directory replacement; publication pointer is written last."""
    descriptor, temp = tempfile.mkstemp(prefix='.rg1-', dir=path.parent)
    try:
        with os.fdopen(descriptor, 'wb') as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        _replace(temp, path)
    finally:
        Path(temp).unlink(missing_ok=True)


@contextmanager
def cache_writes(tool_paths, tool_hashes, hash_file=file_hash):
    """Discard this job's cache writes if its compiler/helper snapshot changed.

    A stale/cancelled job must not leave artifacts under a tool identity that did
    not actually produce them. Source snapshots are compiled from private copies;
    external tools are verified at publication and again during failure cleanup.
    """
    written = []
    try:
        yield written
    finally:
        try:
            changed = any(hash_file(path) != tool_hashes[key] for key, path in tool_paths.items())
        except (OSError, ToolingError):
            changed = True
        if changed:
            for path in written:
                shutil.rmtree(path, ignore_errors=True)


def checkpoint(cancel):
    require(not (cancel and cancel()), 'Cancelled', 'build', 'cancelled; prior package retained')


def portable_stage_output(output, command):
    """Helper/compiler report of one stage without machine paths (RG3).

    compile_shader.py echoes each command it runs as `+ <tool> <arguments>`, with
    absolute tool and temporary paths. Those lines are dropped: the stage descriptor
    and build manifest already identify the tools and inputs, and the echoes would
    consume the bounded error message before the compiler's diagnostics. Remaining
    references name captured sources package-relative, stage outputs as `artifact/`,
    helper files as `helper/` and the compiler by its file name.
    """
    def argument(name):
        return Path(command[command.index(name) + 1])
    text = ''.join(line for line in output.splitlines(keepends=True) if not line.startswith('+ '))
    compiler = argument('--compiler')
    roots = ((argument('--source').parent, ''), (argument('--output'), 'artifact/'), (Path(command[1]).parent, 'helper/'))
    for path in (compiler, compiler.resolve()):
        text = text.replace(str(path), compiler.name)
    for root, label in roots:
        for path in (root, root.resolve()):
            text = text.replace(str(path) + '/', label)
    return text


def run_stage(command, cancel, *, describe_output=None, where='shader helper'):
    """Poll cancellation; terminate/reap compiler process on cancellation/failure."""
    import signal
    with tempfile.TemporaryFile() as log:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            while process.poll() is None:
                checkpoint(cancel)
                time.sleep(0.05)
            log.seek(0)
            output = log.read(64 * 1024).decode('utf-8', errors='replace')
            if process.returncode != 0:
                fail('Shader', where, describe_output(output) if describe_output else portable_stage_output(output, command))
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGTERM)
                try:
                    process.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()


# Windows file APIs refuse paths of MAX_PATH (260) characters or more unless the process opts
# in to long paths, which the pinned Slang and DXC do not. slangc then reports a staged include
# as missing. Name the path and the repair instead of leaving that message to the compiler.
WINDOWS_MAX_PATH = 260


def require_paths_within_windows_limit(where, paths, limit=WINDOWS_MAX_PATH):
    """Fail when any staged path reaches the Windows path limit; callers pass every staged file."""
    longest = max((str(path) for path in paths), key=len, default='')
    require(len(longest) < limit, 'Source', where,
            f'staged shader path has {len(longest)} characters and Windows file APIs accept fewer than {limit}: '
            f'{longest}. Build into a shorter directory or shorten the graph target and NAME.')


def stage_directory_name(index, target):
    """Name one stage's work directory from its build-order job index and target.

    The name is unique within one build's temporary stage and independent of the
    program ID's length, so long authored IDs never lengthen staged include paths.
    """
    return f'{index}-{target}'


def verify_shader_dependencies(depfile, closure, source, wrapper, where):
    # Escape-aware depfile parsing supports spaces in package/build directories.
    text = depfile.read_text().replace('\\\n', ' ')
    dependencies = re.findall(r'(?:\\.|[^\s])+', text.split(': ', 1)[-1])
    allowed = {(source / p).resolve() for p in closure} | {wrapper.resolve()}
    for item in dependencies:
        path = Path(re.sub(r'\\(.)', r'\1', item)).resolve()
        require(path in allowed, 'Source', where, 'compiler read an uncaptured dependency')


def stage_shader_sources(source, closure, snapshot, overrides, where):
    if os.name == 'nt':
        require_paths_within_windows_limit(where, [source / relative for relative in closure])
    source.mkdir(parents=True)
    compiled = {}
    for relative in closure:
        path = source / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        override = overrides.get(relative)
        compiled[relative] = override.encode('utf-8') if override is not None else snapshot.files[relative]
        path.write_bytes(compiled[relative])
    return compiled


# Staged sources described after a compiler failure; the first few named in its output are enough to
# tell which copy of a file the compiler read.
MAX_STAGED_SOURCE_REPORTS = 4
# Hexadecimal digits of each SHA-256 shown in a staged source report.
STAGED_SOURCE_HASH_DIGITS = 16


def describe_staged_sources(output, compiled, source, snapshot):
    """Describe the staged sources a failed compiler output names, for diagnosing nondeterministic failures.

    Each line compares three copies of one file by size and SHA-256 prefix: the bytes this build captured
    in its snapshot, the staged copy the compiler was given (read back after the failure) and the file
    the snapshot was captured from (an engine helper or an authored source). A copy that differs from the
    snapshot shows where the compiler's input diverged from the sources (issue 3548). Lines carry only
    package-relative paths. Reading a copy never raises; an unreadable copy is reported as such.
    """
    def summary(data):
        return f'{len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()[:STAGED_SOURCE_HASH_DIGITS]}'

    def compare(read_copy, expected):
        try:
            data = read_copy()
        except (OSError, ToolingError):
            return 'unreadable'
        return 'same' if data == expected else 'differs: ' + summary(data)

    named = sorted((output.find(relative), relative) for relative in compiled if relative in output)
    lines = []
    for _, relative in named[:MAX_STAGED_SOURCE_REPORTS]:
        expected = compiled[relative]
        if relative in snapshot.generated:
            origin = 'generated'
        elif relative in snapshot.external:
            origin = compare(snapshot.external[relative].read_bytes, expected)
        else:
            origin = compare(lambda: snapshot.path(relative).read_bytes(), expected)
        lines.append(f'staged {relative}: snapshot {summary(expected)}; '
                     f'compiler copy {compare((source / relative).read_bytes, expected)}; origin {origin}')
    return lines


def compile_program(program, schemas, closure, snapshot, work, helper, tools, target, cancel, worker_socket=None, worker_identity=None,
                    line_map=False):
    """Compile only captured sources; reject any untracked compiler dependency.

    line_map also writes checked source line information beside the artifact
    (compile_graph_stage.write_line_map) for the editor's Target Code view.
    """
    source = work / 'source'
    compiled = stage_shader_sources(source, closure, snapshot, program.get('source_overrides', {}), program['id'])
    wrapper = shader_source(program, schemas)
    (source / 'wrapper.slang').write_text(wrapper)
    output = work / 'artifact'
    command = [sys.executable, str(helper / 'compile_shader.py'), '--source', str(source / 'wrapper.slang'),
               '--output', str(output), '--name', 'rgEntry', '--compiler', str(tools['tool/slangc']),
               '--lock', str(helper / 'shader_toolchain.json'), '--graph-stage', program['stage'], '--graph-target', target]
    if program.get('shader_debug'):
        command += ['--shader-debug']
    if line_map:
        command += ['--line-map']
    if program.get('forward_wrapper'):
        command += ['--graph-forward-material']
    if program.get('native_ray_pipeline'):
        command += ['--native-ray-pipeline', '--native-ray-storage', json.dumps({binding['id']: binding['slot'] for binding in program.get('storage_bindings', [])})]
    if program.get('native_ray_queries'):
        command += ['--native-ray-queries']
    if program.get('software_ray_queries'):
        command += ['--graph-software-rays']
    if program.get('native_graph_layouts'):
        command += ['--graph-native-records', json.dumps({str(binding): shape for binding, ((_, shape), _)
                                                          in program['native_graph_layouts'].items()})]
    if program.get('fragment_storage'):
        command += ['--fragment-storage']
    if program.get('storage_texture') or program.get('named_texture_count'):
        command += ['--graph-storage-texture']
    if worker_socket:
        command += ['--worker-socket', worker_socket, '--worker-identity', worker_identity]
    if 'tool/spirv-val' in tools:
        command += ['--validator', str(tools['tool/spirv-val'])]
    if target == 'dxil':
        command += ['--dxc-path', str(tools['tool/dxcompiler.dll'].parent)]
    if target == 'glsl' or (target == 'metal' and (program.get('native_ray_queries') or program.get('software_ray_queries'))):
        command += ['--spirv-cross', str(tools['tool/spirv-cross']), '--spirv-cross-lock', str(helper / 'spirv_cross_toolchain.json')]
    try:
        run_stage(command, cancel)
    except ToolingError as error:
        if error.code == 'RenderGraphBuildShader':
            output = error.message.removeprefix('shader helper: ')
            error.diagnostics = map_shader_diagnostics(output, program, target, closure, compiled)
            error.staged_sources = describe_staged_sources(output, compiled, source, snapshot)
            reflection = work / 'artifact' / 'reflection.json'
            duplicate = sampled_resources.DUPLICATE_BINDING.search(output)
            if (duplicate is not None and target == 'spirv' and program.get('sampled_texture_count') and
                    reflection.is_file()):
                error.binding_conflict = sampled_resources.find_conflict(
                    document(read(reflection), 'target reflection'), int(duplicate[1]), program, error.diagnostics, compiled)
            native_layout = buffers.map_native_layout_error(output, program, target, snapshot)
            if native_layout is not None:
                error.message = native_layout['message']
                error.location = native_layout['location']
                error.diagnostics = [native_layout, *error.diagnostics[:MAX_SHADER_DIAGNOSTICS - 1]]
            else:
                located = [d['location'] for d in error.diagnostics if 'location' in d]
                error.location = located[0] if located else {'program': program['id']}
        raise
    result = document(read(output / 'stage.json'), 'stage result')
    raw = document(read(output / 'reflection.json'), 'target reflection')
    result['layouts'] = check_layout(program, schemas, result, raw)
    verify_shader_dependencies(output / 'stage.d', closure, source, source / 'wrapper.slang', program['id'])
    # Readable provenance is separate from shader identities. No temporary or
    # machine paths enter immutable stage outputs/cache/package descriptors.
    (output / 'wrapper.slang').write_text(wrapper)
    if program.get('source_overrides'):
        (output / 'compatibility-sources.json').write_bytes(encoded(program['source_overrides']))
    result['source_map'] = {'wrapper': 'wrapper.slang', 'function': program['source'], 'schema_owner': 'build manifest'}
    (output / 'stage.json').write_bytes(encoded(result))
    (output / 'stage.d').unlink()
    if (output / 'intermediate.spv').exists():
        (output / 'intermediate.spv').unlink()
    return output, result


def trace_ticks():
    """Host monotonic nanoseconds matching the editor steady clock on supported hosts."""
    if sys.platform == 'darwin':
        return time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW)
    return time.monotonic_ns()


def compile_stages(jobs, stage, schemas, snapshot, helper, tools, cancel, worker_socket=None, worker_identity=None,
                   worker_lanes=1, lanes=None, stage_timings=None):
    """Compile cache-missed stages concurrently; return one outcome per job, in job order.

    jobs holds (program, closure, target) in build order. Each stage writes only its own
    work directory below stage, so stages are independent. An outcome is either
    (artifacts, result, file digests, compile seconds) or the exception that stopped that
    stage; the caller publishes outcomes in job order and raises the first exception.
    Compile seconds exclude any wait for a worker lane. A failure
    stops only the stages after it, while earlier stages finish, so the first exception
    is the first failing stage in build order, exactly as for a serial build. Stages
    sent to the native worker never exceed its advertised lanes, so a queued request
    never waits behind more compiles than the worker serves at once.
    """
    if not jobs:
        return []
    # Half the logical CPUs: hosts with efficiency cores, or an editor and GPU driver
    # sharing the machine, gain little from more compilers and lose memory headroom.
    lanes = lanes or min(len(jobs), max(1, (os.cpu_count() or 1) // 2), MAX_PARALLEL_STAGES)
    worker = threading.BoundedSemaphore(max(1, worker_lanes)) if worker_socket else None
    first_failure = [len(jobs)]
    failure_lock = threading.Lock()
    queued_at = trace_ticks() if stage_timings is not None else 0

    def compile_one(index):
        program, closure, target = jobs[index]
        def stopped():
            return index > first_failure[0] or bool(cancel and cancel())
        try:
            checkpoint(stopped)
            # Native Metal ray pipelines always use their own compiler process.
            with worker if worker and not program.get('native_ray_pipeline') else nullcontext():
                checkpoint(stopped)
                # The job index, not the program ID, names the stage: authored IDs such as
                # DeferredSurfaceChartGBufferFragment otherwise push deep Windows build trees
                # past the path limit. Diagnostics name the program, never this directory.
                work = stage / stage_directory_name(index, target)
                work.mkdir()
                should_trace = stage_timings is not None and index < len(stage_timings)
                helper_started = trace_ticks() if should_trace else 0
                compile_started = time.monotonic()
                artifacts, result = compile_program(program, schemas, closure, snapshot, work, helper, tools, target,
                                                    stopped, worker_socket, worker_identity)
                seconds = time.monotonic() - compile_started
                if should_trace:
                    stage_timings[index] = (queued_at, helper_started, trace_ticks())
            if 'ray_wrapper' in program:
                # Name the linked ray kernel and the setting that splits it, not the scratch file.
                for path in artifacts.iterdir():
                    size = path.stat().st_size if path.is_file() else 0
                    require(size <= MAX_ARTIFACT_BYTES, 'Capacity', program['id'],
                            f'the {target} ray kernel is {size} bytes, over the {MAX_ARTIFACT_BYTES}-byte artifact '
                            'limit. Set scene_interface.kernel_linking to "PerProgram" in the shader manifest to '
                            'cook one kernel per ray program, or move work from this program into another pass.')
            files = {p.name: digest(read(p, MAX_ARTIFACT_BYTES)) for p in artifacts.iterdir() if p.is_file()}
            return artifacts, result, files, seconds
        except BaseException:
            with failure_lock:
                first_failure[0] = min(first_failure[0], index)
            raise

    if lanes <= 1:
        outcomes = []
        for index in range(len(jobs)):
            try:
                outcomes.append(compile_one(index))
            except BaseException as error:  # Reported by the caller after earlier stages publish.
                outcomes.append(error)
                break
        return outcomes
    with ThreadPoolExecutor(max_workers=lanes, thread_name_prefix='rg-stage') as pool:
        futures = [pool.submit(compile_one, index) for index in range(len(jobs))]
        return [future.exception() or future.result() for future in futures]


def capture_graph_shader_inputs(manifest, *, helper, root=None, compiler=None, cancel=None, luslc=None,
                                lusl_style='strict', check_ray_targets=True, allow_resource_upgrades=False,
                                saved_buffer_layouts=(), argument_rule=None):
    """Capture graph connections and their shader interfaces before checking the editable sources."""
    manifest = Path(manifest).resolve()
    snapshot = Snapshot(root if root is not None else manifest.parent)
    snapshot.argument_rule = argument_rule
    require(manifest.is_relative_to(snapshot.root), 'Source', str(manifest), 'manifest outside root')
    manifest_label = manifest.relative_to(snapshot.root).as_posix()
    value = document(snapshot.load(manifest_label), manifest_label)
    try:
        schemas, programs, techniques, counts, bindings = _validate_manifest(value, check_ray_targets)
    except ToolingError as error:
        if type(value) is dict and operations.FIELD in value and error.location is None:
            error.location = {'source': manifest_label}
        raise
    # Build plans for every declared closed root configuration and preserve graph
    # imports in the same source snapshot used by shaders.
    graph_path = manifest.with_suffix('').with_suffix('.lurender.json')
    # The sibling graph is the explicit owner of this build manifest.
    require(graph_path.is_file(), 'Source', str(graph_path), 'expected sibling .lurender.json graph')
    library, graph_path = graph._library(graph_path, snapshot.root)
    for p, data in library.bytes.items():
        label = library.label(p)
        require(snapshot.load(label) == data, 'Stale', label, 'graph changed while capturing sources')
    plans = [graph.compile_graph(graph_path, root=snapshot.root, configuration=c['id'])
             for c in library.assets[graph_path]['configurations']]
    # Provider passes become Custom traversals of generated, lowered entries before any variant is formed.
    snapshot.query_bindings = query_slots.resolve(plans, value, snapshot, Path(helper).resolve(), sys.modules[__name__],
                                                  package=library.assets[graph_path]['id'], luslc=luslc, style=lusl_style)
    snapshot.operation_bindings = operations.resolve(
        bindings, programs, library.assets[graph_path]['id'], snapshot, Path(helper).resolve(),
        sys.modules[__name__], plans=plans, budgets=value['budgets'], profiles=value['profiles'],
        luslc=luslc, style=lusl_style)
    interface = techniques.get(ray.TECHNIQUE, {}).get('scene_interface', {})
    if collections.FIELD in interface:
        collections.check_budget(interface['scene_query_providers'], len(snapshot.operation_specializations),
                                 value['budgets'], sys.modules[__name__])
    # Lowering checks every LUSL program, including one whose pass no selected route schedules.
    language_programs = {identity for identity, program in programs.items()
                         if language.is_language_source(program['source'])}
    declared = buffers.declared_resource_ports(library.assets.values(), language_programs,
                                             {program['source'] for program in programs.values()})
    snapshot.declared_resource_ports = declared
    for identity, fields in declared.items():
        if identity in programs:
            ports = snapshot.buffer_ports.setdefault(programs[identity]['source'], {})
            for field in fields:
                key = (buffers.external_input_name(field['slot']) if buffers.is_external_input(field['record'])
                       else field['slot'])
                if ports.setdefault(key, field['field']) != field['field']:
                    ports[key] = None
    layout_sources = {resource['shader_struct']['source'] for plan in plans for resource in plan['resources'].values()
                      if 'shader_struct' in resource}
    layout_sources |= {field['record']['source'] for fields in declared.values() for field in fields
                       if field['record'] is not None}
    snapshot.inline_buffer_sources = layout_sources & {program['source'] for program in programs.values()}
    snapshot.language_tool = language.lower_buffer_headers(
        snapshot, layout_sources, Path(helper).resolve(), sys.modules[__name__],
        luslc=luslc, style=lusl_style, cancel=cancel, saved_buffer_layouts=saved_buffer_layouts)
    pending = snapshot.pending_resource_programs if allow_resource_upgrades else None
    named_resources = buffers.link_persistent_structs(plans, programs, snapshot, sys.modules[__name__],
                                                     pending_resources=pending)
    # A ray node's hit and miss callbacks see the same ports as its generator.
    contexts = dict(named_resources)
    for variant, fields in named_resources.items():
        for identity in ray.callback_programs(variant)[1:]:
            if identity in programs and buffers.requests_named_resources(programs[identity], snapshot):
                require(contexts.setdefault((identity,), fields) == fields, 'ShaderInterface', identity,
                        'use matching resource ports for a shared ray callback or select a different callback')
    language.prepare_resource_headers(snapshot, programs, contexts, compiler, cancel, sys.modules[__name__])
    snapshot.named_resource_programs = {variant[0]: fields for variant, fields in contexts.items()}
    return snapshot, value, schemas, programs, techniques, counts, plans, library, graph_path, named_resources


def inspect_buffer_layout(manifest, source, type_name, *, root, helper, compiler, cancel=None):
    """Reflect one candidate record from a captured draft, without building or publishing the graph.

    Returns its stride. A shared .luslh declaration also returns 'world_data': the fields and per-target keys of an
    external World Data input, or the reason why the struct cannot be one.
    """
    snapshot = Snapshot(root)
    require(type(type_name) is str and NAME.fullmatch(type_name), 'Schema', 'Buffer struct type',
            'Select a shader struct identifier.')
    require(type(source) is str and source.endswith(('.slang', language.HEADER_SUFFIX)) and
            not any(character in source for character in ('"', '\0', '\n', '\r')),
            'Source', source, 'Select a package-relative .luslh or .slang declaration.')
    snapshot.load(source)
    manifest = Path(manifest).resolve()
    require(manifest.is_relative_to(snapshot.root), 'Source', str(manifest), 'manifest outside root')
    manifest_label = manifest.relative_to(snapshot.root).as_posix()
    manifest_value = document(snapshot.load(manifest_label), manifest_label) if manifest.is_file() else {}
    require(type(manifest_value) is dict, 'Schema', manifest_label, 'expected a shader build manifest object')
    programs = manifest_value.get('programs', [])
    is_inline = source.endswith('.slang') and isinstance(programs, list) and any(
        isinstance(program, dict) and program.get('source') == source for program in programs)
    helper = Path(helper).resolve()
    compiler = Path(compiler).resolve()
    with tempfile.TemporaryDirectory(prefix='ludus-buffer-layout-') as directory:
        stage = Path(directory)
        if is_inline:
            snapshot, _, schemas, programs, _, _, closures, _, _, _, _ = prepare_sources(
                manifest, helper, root=root, compiler=compiler, cancel=cancel, allow_resource_upgrades=True,
                inline_layout_source=source)
            stride, shape = buffers.reflect_inline_record(
                source, type_name, snapshot, stage, compiler, cancel, sys.modules[__name__],
                programs, closures, schemas)
        else:
            language.lower_buffer_headers(snapshot, {source}, helper, sys.modules[__name__], cancel=cancel)
            stride, shape = buffers.reflect_record(source, type_name, snapshot, stage, compiler, cancel,
                                                   sys.modules[__name__])
        snapshot.verify()
        checkpoint(cancel)
    layout = {'stride': stride}
    if source.endswith(language.HEADER_SUFFIX):
        layout['world_data'] = describe_world_record(shape, stride, f'{source}::{type_name}', type_name)
    return layout


def describe_world_record(shape, stride, where, type_name):
    """Describe a reflected struct as an external World Data input, with the digests that its producer publishes."""
    from .render_graph_execution import TARGET_CODES
    this = sys.modules[__name__]
    try:
        fields = buffers.world_record_fields(shape, stride, this, where)
    except ToolingError as error:
        return {'problem': error.message}
    declaration = {'version': buffers.EXTERNAL_INPUT_VERSION}
    return {'fields': fields, 'keys': {target: buffers.external_record_key(declaration, type_name, stride, fields,
                                                                           target, this) for target in TARGET_CODES}}


def inspect_buffer_stride(manifest, source, type_name, **options):
    """Return only the stride of inspect_buffer_layout."""
    return inspect_buffer_layout(manifest, source, type_name, **options)['stride']


def select_graph_programs(plans, techniques, *, reachable_only=False):
    """Return the callback variants and program IDs needed by the plans and manifest techniques."""
    variants = sorted({ray.program_tuple(operation['pipeline']) for plan in plans
                       for operation in plan['passes'] if operation['kind'] == 'RayTracing'})
    if reachable_only:
        active_techniques = {operation['technique'] for plan in plans
                             for operation in plan['passes'] if 'technique' in operation}
        selected_techniques = {identity: techniques[identity] for identity in active_techniques
                               if identity in techniques}
    else:
        selected_techniques = techniques
    selected_programs = {technique[stage] for technique in selected_techniques.values()
                         for stage in (ray.STAGES if technique['id'] == ray.TECHNIQUE else ('vertex', 'fragment'))
                         if stage in technique}
    selected_programs.update(identity for variant in variants for identity in ray.callback_programs(variant))
    if any(forward.is_deferred(technique) for technique in selected_techniques.values()):
        selected_programs.add('DeferredLighting')
    return variants, selected_programs


def prepare_sources(manifest, helper, *, root=None, ray_path_capture=False, capture_profile=False, luslc=None,
                    lusl_style='strict', bounds_checks=False, compiler=None, cancel=None, allow_resource_upgrades=False,
                    inline_layout_source=None, saved_buffer_layouts=(), check_gpu_profiles=True, configuration=None):
    """Capture and lower the same immutable shader contexts for compilation and editing.

    Reflects any LUSL-facing Buffer layouts but does not publish outputs. Returns package metadata, exact
    generated wrappers, their captured include closures and the grouped ray profiles
    (empty without a ray technique) that select linked ray kernels. All normal graph,
    schema and capacity validation remains authoritative here.
    When check_gpu_profiles is False (for offline CPU artifact builds), GPU-only profile
    checks are skipped so portable sources can be lowered and admitted without a GPU target.
    When configuration is set, only that root configuration plan is checked and linked.
    """
    helper = Path(helper).resolve()
    snapshot, value, schemas, programs, techniques, counts, plans, library, graph_path, named_resources = (
        capture_graph_shader_inputs(manifest, helper=helper, root=root, compiler=compiler, cancel=cancel,
                                    luslc=luslc, lusl_style=lusl_style, check_ray_targets=False,
                                    allow_resource_upgrades=allow_resource_upgrades,
                                    saved_buffer_layouts=saved_buffer_layouts))
    if configuration is not None:
        selected_plans = [plan for plan in plans if plan['configuration'] == configuration]
        require(len(selected_plans) == 1, 'Configuration', str(configuration),
                f"unknown root configuration '{configuration}'")
        plans = selected_plans
    if inline_layout_source is not None:
        # Keep the namespace for a selected declaration even before a Buffer adopts it.
        snapshot.inline_buffer_sources.add(inline_layout_source)
    if check_gpu_profiles and ray.TECHNIQUE in techniques:
        # A build can report an unsupported invocation at its graph node rather than its manifest.
        ray.validate_native_invocations(plans, value['profiles'], techniques[ray.TECHNIQUE], sys.modules[__name__])
        require(any(target in ('metal', 'spirv', 'wgsl', 'dxil') for target in value['profiles']), 'Capability', 'profiles',
                'Scene compute requires Metal, Vulkan, WebGPU or Direct3D 12; '
                'select an authored raster configuration on unsupported APIs')
    manifest_label = Path(manifest).resolve().relative_to(snapshot.root).as_posix()
    # LUSL payload and programs name their generated Slang modules from here on.
    payload_language_tool = language.lower_payload(
        snapshot, techniques, helper, sys.modules[__name__], luslc=luslc, style=lusl_style)
    program_language_tool, snapshot.language_reports = language.lower_sources(
        snapshot, programs, helper, sys.modules[__name__], luslc=luslc, style=lusl_style,
        specialization_budget=value['budgets'].get('specializations'), schemas=schemas, bounds_checks=bounds_checks,
        techniques=techniques, settings=value.get('settings', []))
    snapshot.language_tool = program_language_tool or payload_language_tool or snapshot.language_tool
    query_slots.check_specialization_total(snapshot, value['budgets'].get('specializations'), sys.modules[__name__])
    # Registered programs include authoring drafts. Only explicit techniques select
    # executable stages; unused callbacks must never be compiled as entry points.
    closures = {pid: snapshot.shader_closure(p['source']) for pid, p in programs.items()}
    if len(schemas.get('RendererStatic', {}).get('fields', [])) == 8:
        # Raster-only exports have no ray wrapper to stage the shared scene layout for them.
        visibility_sources = set()
        for name in ('visibility_buffer.slang', 'scene_shader_layout.h'):
            source = helper / name
            require(source.is_file(), 'Tools', 'visibility', f'SDK helper {name} is missing. Reinstall the SDK.')
            relative = '_ludus_visibility/' + name
            snapshot.capture(relative, read(source, MAX_HELPER_FILE), external=source)
            visibility_sources.add(relative)
        closures = {pid: sorted(set(closure) | visibility_sources) for pid, closure in closures.items()}
    buffers.link_persistent_structs(plans, programs, snapshot, sys.modules[__name__], closures,
                                    pending_resources={} if allow_resource_upgrades else None)
    for plan in plans:
        require(all(digest(snapshot.files[d['source']]) == d['sha256'] for d in plan['dependencies']),
                'Stale', plan['configuration'], 'graph changed during plan compilation')
        # Pipeline stage IDs select a pair within the coverage family. Legacy Raster
        # operations keep selecting the unsuffixed family technique.
        for operation in plan['passes']:
            node = operation.get('pipeline', {})
            if node.get('kind') != 'GraphicsPipeline':
                continue
            assigned = {shader['stage']: shader['program'] for shader in node['shaders']}
            base = operation['technique']
            candidates = [identity for identity, technique in techniques.items()
                          if (identity == base or identity.startswith(base + '.')) and
                          all(technique[stage] == assigned[stage] for stage in ('vertex', 'fragment')) and
                          any(all(recipe[key] == value for key, value in node['state'].items())
                              for recipe in technique['recipes'])]
            if candidates:
                operation['technique'] = min(candidates, key=lambda identity: (identity != base, identity))
        plan['techniques'] = sorted({operation['technique'] for operation in plan['passes'] if 'technique' in operation})
        for missing in sorted(set(plan['techniques']) - techniques.keys()):
            operation = next(item for item in plan['passes'] if item.get('technique') == missing)
            fail('Configuration', operation['source'] + '#' + operation['id'],
                 f"graph selects an undeclared technique '{missing}' in configuration '{plan['configuration']}'. "
                 f"Declare it in {manifest_label}, with this pipeline's shader programs and recipe; "
                 'the editor registers complete pipelines when editing or explicitly building the graph')
        for operation in plan['passes']:
            if 'pipeline' not in operation:
                continue
            node = operation['pipeline']
            technique = techniques[operation['technique']]
            require(not operation.get('baked_lighting', False) or
                    technique.get('scene_interface') in (forward.PROFILE, forward.DEFERRED_PROFILE),
                    'Capability', operation['id'],
                    'Baked Lighting requires the ForwardLit or ClusteredDeferred scene profile. Disconnect the bake input '
                    'or use a Forward lit or default raster graph.')
            if node['kind'] == 'ComputePipeline':
                continue  # A scene compute kernel selects no recipe; lowering admitted its fixed state.
            assigned = {shader['stage']: shader['program'] for shader in node['shaders']}
            stage_names = ray.STAGES if node['kind'] == 'RayTracingPipeline' else ('vertex', 'fragment')
            require(node['kind'] == 'RayTracingPipeline' or assigned == {stage: technique[stage] for stage in stage_names},
                    'ShaderInterface', operation['id'], 'node shader assignments differ from the authored technique')
            state = ray.resolve_state(node['state']) if node['kind'] == 'RayTracingPipeline' else node['state']
            require(any(all((ray.resolve_state(recipe) if node['kind'] == 'RayTracingPipeline' else recipe)[key] == value
                            for key, value in state.items()) for recipe in technique['recipes']), 'Capability', operation['id'],
                    'no authored recipe matches the complete node-owned pipeline state')
    for plan in plans:
        for operation in plan['passes']:
            if 'scene' in operation:
                technique = techniques[operation['technique']]
                operation['scene_service'] = domains.derive_service(operation, technique)
                if technique['id'] == ray.TECHNIQUE and collections.FIELD in technique.get('scene_interface', {}):
                    collections.check_pass(plan, operation, technique['scene_interface'], sys.modules[__name__])
        domains.check(plan, sys.modules[__name__])
    variants, selected_programs = select_graph_programs(plans, techniques, reachable_only=configuration is not None)
    require(len(variants) <= ray.MAX_RAY_PROGRAMS, 'Capacity', 'ray programs',
            f'{len(variants)} distinct ray callback sets exceed the package limit {ray.MAX_RAY_PROGRAMS}; '
            'reuse existing callback sets or move configurations into another graph package')
    for variant in variants:
        if ray.is_compute_variant(variant):
            require(variant[0] in programs and programs[variant[0]]['stage'] == ray.COMPUTE_STAGE, 'ShaderInterface', variant[0],
                    'unknown scene compute program, or a program whose manifest stage is not compute')
            require('scene_interface' in techniques.get(ray.TECHNIQUE, {}), 'Configuration', variant[0],
                    f'scene compute passes require scene_interface in the {ray.TECHNIQUE} technique')
            continue
        for stage, program_identity in zip(ray.STAGES, variant):
            require(program_identity in programs and programs[program_identity]['stage'] == stage, 'ShaderInterface', program_identity,
                    'unknown or wrong node-owned ray stage program')
    # One module may also define callbacks selected only by other graph configurations.
    snapshot.word_callbacks = {identity: program for identity, program in programs.items()
                               if identity in snapshot.declared_resource_ports and
                               buffers.requests_named_resources(program, snapshot)}
    programs = {identity: program for identity, program in programs.items() if identity in selected_programs}
    # The Editor selects authored LUSL programs. Linking replaces ray callbacks with compute kernels.
    snapshot.executable_language_programs = {identity: program for identity, program in programs.items()
                                             if 'language_source' in program}
    require(not ray_path_capture or ray.TECHNIQUE in techniques, 'Capability', 'ray path capture',
            'ray path capture requires a RayTracingPipeline or scene ComputePipeline node')
    require(not capture_profile or ray.TECHNIQUE in techniques, 'Capability', 'capture profile',
            'a capture profile requires a RayTracingPipeline or scene ComputePipeline node')
    require(not (capture_profile and ray_path_capture), 'Capability', 'capture profile',
            'a capture profile and a ray path capture are separate builds')
    ray_profiles = []
    has_ray_pass = any(operation['kind'] == 'RayTracing' for plan in plans for operation in plan['passes'])
    if ray.TECHNIQUE in techniques and (configuration is None or has_ray_pass):
        ray_profiles = ray.group_profiles(plans, techniques[ray.TECHNIQUE], sys.modules[__name__])
        authored_programs = programs
        linked_programs = {}
        for profile in ray_profiles:
            profile['light_transformer_programs'] = [index for index, variant in enumerate(profile['variants'])
                if any(authored_programs[identity].get('light_transformer', False)
                       for identity in ray.callback_programs(variant))]
            technique = deepcopy(techniques[ray.TECHNIQUE])
            if 'scene_interface' in technique:
                technique['scene_interface']['visibility_buffer'] = profile['visibility_buffer']
                if profile['color_input']:
                    technique['scene_interface']['color_input'] = True
                    technique['scene_interface']['sampled_texture_count'] = profile['sampled_texture_count']
                if profile['storage_texture']:
                    require(not ray_path_capture, 'Capability', 'RayTracing',
                            'storage texture dispatch does not support ray path capture; select an image-only configuration')
                    technique['scene_interface']['storage_texture'] = True
                if profile['named_texture_count']:
                    require(not ray_path_capture, 'Capability', 'RayTracing',
                            'named texture dispatch does not support ray path capture')
                    technique['scene_interface']['named_texture_count'] = profile['named_texture_count']
                if profile['external_input_count']:
                    technique['scene_interface']['external_input_count'] = profile['external_input_count']
                # The capture profile links the larger capture budget into every wrapper of this build.
                if capture_profile:
                    interface = technique['scene_interface']
                    interface['visibility_queries'] = interface.get('capture_visibility_queries',
                                                                    interface['visibility_queries'])
            compute_variants = profile['variants']
            record_readers = profile['record_readers']
            dispatch_slots = None
            if profile['native_graph_records']:
                compute_variants = [variant for variant in profile['variants']
                                    if variant not in profile['native_slots'] and variant not in profile['record_readers']]
                require(compute_variants, 'Capability', profile['compute'],
                        'connect a scene compute producer to the native structured Buffer')
                dispatch_slots = {variant: index for index, variant in enumerate(profile['variants'])}
            # scene_interface.kernel_linking "PerProgram": the writer and reader kernels keep their first program,
            # and every other program gets its own kernel. Each kernel dispatches by the global Pass::RayProgram.
            program_variants = {}
            if profile['per_program']:
                dispatch_slots = {variant: index for index, variant in enumerate(profile['variants'])}
                program_variants = {dispatch_slots[variant]: variant
                                    for variant in (*compute_variants[1:], *record_readers[1:])}
                compute_variants = compute_variants[:1]
                record_readers = record_readers[:1]
            expanded = ray.expand_programs(authored_programs, technique, snapshot, helper, sys.modules[__name__],
                                          compute_variants, profile['persistent'], schemas, profile['compute'],
                                          profile['native_ray_queries'], ray_path_capture, workgroup=profile['workgroup'],
                                          scene_dispatch=profile['scene_dispatch'], named_resources=named_resources,
                                          dispatch_slots=dispatch_slots, luslc=luslc,
                                          lusl_style=lusl_style)
            linked_programs.update(expanded)
            if record_readers:
                profile['record_read_compute'] = profile['compute'] + 'RecordRead'
                linked_programs.update(ray.expand_programs(authored_programs, technique, snapshot, helper,
                    sys.modules[__name__], record_readers, profile['persistent'], schemas,
                    profile['record_read_compute'], profile['native_ray_queries'], ray_path_capture,
                    workgroup=profile['workgroup'], scene_dispatch=profile['scene_dispatch'],
                    named_resources=named_resources, dispatch_slots=dispatch_slots, luslc=luslc, lusl_style=lusl_style))
            profile['program_computes'] = {}
            for index, variant in sorted(program_variants.items()):
                identity = profile['compute'] + ray.PROGRAM_COMPUTE_SUFFIX + str(index)
                profile['program_computes'][index] = identity
                linked_programs.update(ray.expand_programs(authored_programs, technique, snapshot, helper,
                    sys.modules[__name__], [variant], profile['persistent'], schemas, identity,
                    profile['native_ray_queries'], ray_path_capture, workgroup=profile['workgroup'],
                    scene_dispatch=profile['scene_dispatch'], named_resources=named_resources,
                    dispatch_slots=dispatch_slots, luslc=luslc, lusl_style=lusl_style))
            if profile['native_slots']:
                ray.validate_native_buffer_layouts(profile['native_operations'], authored_programs,
                                                   named_resources, snapshot, sys.modules[__name__])
                profile['native_compute'] = profile['compute'] + 'NativeStages'
                linked_programs.update(ray.expand_programs(authored_programs, technique, snapshot, helper, sys.modules[__name__],
                    list(profile['native_slots']), profile['persistent'], schemas, profile['native_compute'],
                    True, ray_path_capture, native_slots=profile['native_slots'], workgroup=profile['workgroup'],
                    named_resources=named_resources, luslc=luslc, lusl_style=lusl_style))
        if check_gpu_profiles:
            repairs = []
            if 'dxil' in value['profiles']:
                repairs.append('Direct3D 12 needs ComputeBvh or TriangleLoop on every scene pass and no named '
                               'shader textures or storage textures. NativeQuery requires inline ray queries.')
            if 'wgsl' in value['profiles']:
                repairs.append('WebGPU requires an ordered native structured Buffer or an external input '
                               'with software traversal.')
            require(any(ray.supports_records(target, profile) for target in value['profiles'] for profile in ray_profiles),
                    'Capability', 'profiles',
                    ' '.join([*repairs, 'Choose a supported traversal or a raster configuration.']))
        programs = linked_programs
        for program_identity in programs:
            if 'ray_wrapper' in programs[program_identity]:
                closures[program_identity] = ray.capture_program_closure(programs[program_identity], snapshot,
                                                                        sys.modules[__name__])
    has_surface_charts = any(operation.get('baked_lighting', False) for plan in plans for operation in plan['passes'])
    programs = forward.expand(programs, techniques, snapshot, helper, sys.modules[__name__], has_surface_charts,
                              luslc=luslc, lusl_style=lusl_style)
    for program_identity, program in programs.items():
        if 'forward_wrapper' in program:
            closures[program_identity] = forward.capture_closure(program, snapshot)
    from . import render_graph_settings
    for program in programs.values():
        program['settings_source'] = render_graph_settings.shader_source(value.get('settings', []))
    counts['root_configurations'] = len(plans)
    # Reported only. Subgraph nodes inline into the root plans, whose costs keep their
    # own bounds: techniques, programs, ray variants, expanded nodes, passes, files and
    # depth. Imported configurations spend none of the technique budget by themselves.
    reachable = library.reachable(graph_path)
    counts['graph_configurations'] = sum(len(identities) for identities in reachable.values())
    require(len(plans) <= value['budgets']['configurations'], 'Capacity', 'root configurations',
            f'{len(plans)} root configurations exceed budgets.configurations {value["budgets"]["configurations"]}')
    return snapshot, value, schemas, programs, techniques, counts, closures, plans, library, graph_path, ray_profiles


def _program_source_map(program, authored):
    """Keep the compiled source and a verified path back through LUSL lowering and renderer wrappers."""
    result = {'source': program['source'], 'function': program['function'],
              'input_schema': program['input'], 'output_schema': program['output']}
    if authored and authored['source'] == program['source']:
        path = authored.get('language_source', authored['source'])
        if path != program['source'] or authored['function'] != program['function']:
            result['authored'] = {'source': path, 'function': authored['function']}
    return result


def build_package(manifest, output, *, helper, compiler, validator=None, spirv_cross=None, root=None, cancel=None, worker_socket=None,
                  ray_path_capture=False, capture_profile=False, luslc=None, lusl_style=None, dxc=None,
                  trace_shader_stages=False, bounds_checks=False, saved_buffer_layouts=(), shader_debug=False,
                  shared_stages=None):
    """Build every authored technique/profile and atomically publish current.json.

    Sources/tools must remain identical to their captured snapshot at publication.
    Bounded errors, cancellation, corrupt caches, and concurrent writer rejection
    preserve the prior package pointer. No download, device pipeline creation or
    GPU execution. Return an immutable package path and separate hit/miss counts.
    helper names the installed SDK shaders directory (or checkout cmake/shaders).
    Runs on macOS, Linux and Windows, with one nonblocking writer per output tree.
    ray_path_capture links every ray kernel as the diagnostic LUDUS_RAY_PATH_CAPTURE
    variant from the same snapshot. Its stages have their own cache identities, and the
    result is never cooked into a runtime package.
    capture_profile links every ray kernel with scene_interface.capture_visibility_queries
    in place of visibility_queries, for a frame capture's private graph; cook it with
    cook_capture_profile, never cook_runtime.
    luslc lowers `.lusl` program sources (default: $LUDUS_LUSLC, then the SDK's bin/luslc), and
    lusl_style is their style setting, strict unless $LUDUS_LUSL_STYLE says otherwise.
    bounds_checks enables ray invocation diagnostics for checked LUSL indices.
    shader_debug requests standard target debug information at default optimization.
    A debug request changes the artifact identity even when a target emits identical bytes.
    saved_buffer_layouts identifies LUSL Buffer headers lowered in the verified source generation.
    dxc names the directory holding the pinned dxcompiler.dll and dxil.dll; a dxil profile
    requires it and a Windows host.
    shared_stages names a directory of compiled stages to read and extend together with other
    output trees (render_graph_stage_cache.py). It never changes the generation, and an unusable
    directory or entry only means compiling.
    """
    started = time.monotonic()
    manifest = Path(manifest).resolve()
    helper = Path(helper).resolve()
    lusl_style = lusl_style or os.environ.get('LUDUS_LUSL_STYLE') or 'strict'
    snapshot, value, schemas, programs, techniques, counts, closures, plans, library, graph_path, ray_profiles = prepare_sources(
        manifest, helper, root=root, ray_path_capture=ray_path_capture, capture_profile=capture_profile, luslc=luslc,
        lusl_style=lusl_style, bounds_checks=bounds_checks, compiler=compiler, cancel=cancel,
        saved_buffer_layouts=saved_buffer_layouts)
    authored_programs_by_identity = {program['id']: program for program in value['programs']}
    manifest_label = manifest.relative_to(snapshot.root).as_posix()
    worker_socket = worker_socket or os.environ.get('LUDUS_SHADER_WORKER_SOCKET')
    hash_file = ToolFileHashes()
    require('dxil' not in value['profiles'] or dxc, 'Tools', 'profiles', 'dxil requires --dxc-path')
    tool_hashes, tool_paths = tool_identity(helper, compiler, validator, spirv_cross,
                                           worker_socket=worker_socket, hash_file=hash_file,
                                           luslc=snapshot.language_tool,
                                           dxc=dxc if 'dxil' in value['profiles'] else None)
    worker_identity = None
    worker_lanes = 1
    if worker_socket:
        import importlib.util
        spec = importlib.util.spec_from_file_location('_ludus_native_worker', helper / NATIVE_WORKER_HELPER)
        native = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(native)
        try:
            descriptor = native.exchange(worker_socket, {'version': 1, 'identity': 0})
        except (OSError, RuntimeError, ValueError, KeyError, TypeError) as error:
            fail('Tools', 'native worker', str(error))
        require(descriptor.get('compiler') == document(read(helper / 'shader_toolchain.json'), 'lock')['slang']['version'],
                'Tools', 'native worker', 'compiler version differs from SDK pin')
        require(descriptor.get('library_sha256') in tool_hashes.values(), 'Tools', 'native worker', 'loaded API library differs from the selected toolchain')
        inventory = ''.join(key.removeprefix('slang/') + ':' + value + '\n'
                            for key, value in sorted(tool_hashes.items()) if key.startswith('slang/'))
        if os.name == 'nt':
            # The Windows worker inventories DXC after its Slang libraries, even for non-DXIL requests.
            dxc_root = Path(dxc) if dxc else Path(compiler).resolve().parent.parent.parent / 'dxc'
            for library_name in ('dxcompiler.dll', 'dxil.dll'):
                path = dxc_root / library_name
                require(path.is_file(), 'Tools', 'native worker', f'cannot verify worker DXC library {path}; set --dxc-path')
                inventory += f'dxc/{library_name}:{hash_file(path)}\n'
        require(descriptor.get('library_inventory_sha256') == digest(inventory.encode()),
                'Tools', 'native worker', 'loaded compiler/backend libraries differ from the selected toolchain')
        worker_identity = descriptor.get('implementation')
        require(isinstance(worker_identity, str) and len(worker_identity) == 64, 'Tools', 'native worker', 'missing implementation identity')
        # Workers that predate concurrent connections omit the field and serve one at a time.
        worker_lanes = descriptor.get('concurrency', 1)
        require(type(worker_lanes) is int and worker_lanes >= 1, 'Tools', 'native worker', 'invalid concurrency')
        # Native compilation is a distinct implementation and owns separate artifact keys.
        tool_hashes['native/implementation'] = worker_identity
    if any(t in value['profiles'] for t in ('spirv', 'glsl')):
        require(validator, 'Tools', 'profiles', 'SPIR-V/glsl requires --validator')
    if 'glsl' in value['profiles']:
        require(spirv_cross, 'Tools', 'profiles', 'glsl requires --spirv-cross')
    if ray.TECHNIQUE in techniques:
        require('metal' not in value['profiles'] or spirv_cross, 'Tools', 'profiles',
                'Metal hardware raytracing requires the pinned --spirv-cross translator')
    output = Path(output).resolve()
    require(not snapshot.root.is_relative_to(output), 'Source', str(output), 'output must not contain source root')
    output.mkdir(parents=True, exist_ok=True)
    shared = render_graph_stage_cache.SharedStages(shared_stages, sys.modules[__name__]) if shared_stages else None
    with BuildTreeLock(output), cache_writes(tool_paths, tool_hashes, hash_file) as written_cache:
        checkpoint(cancel)
        cache = output / 'cache'
        generations = output / 'generations'
        cache.mkdir(exist_ok=True); generations.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='.rg1-', dir=output) as stage:
            stage = Path(stage)
            shader_buffer_layouts, record_layouts = buffers.resolve_record_layouts(
                plans, snapshot, stage, tool_paths['tool/slangc'], cancel, sys.modules[__name__],
                programs, closures, schemas)
            compiled, entries, hits, misses = {}, {}, 0, 0
            pending, pending_keys = [], set()
            # Report-only attribution: miss, local cache hit, or reuse of a key this build already resolved.
            requests, loaded_keys, compile_seconds = {}, set(), {}
            metal_record_programs = {profile[field] for profile in ray_profiles
                                     if profile['native_graph_records'] and profile['native_slots']
                                     for field in ('compute', 'record_read_compute') if field in profile}
            # Software-traversal targets cook the ordered record kernels of the profiles they support.
            target_record_programs = {target: {profile[field] for profile in ray_profiles if supports(profile)
                                               for field in ('compute', 'record_read_compute') if field in profile}
                                      for target, supports in ray.RECORD_TARGETS.items()}
            # A per-program kernel is cooked for exactly the targets of its profile's first kernel.
            for profile in ray_profiles:
                for program_set in (metal_record_programs, *target_record_programs.values()):
                    if profile['compute'] in program_set:
                        program_set.update(profile.get('program_computes', {}).values())
            for program_set in target_record_programs.values():
                if program_set:
                    program_set.update((ray.IMAGE_VERTEX_ID, ray.IMAGE_FRAGMENT_ID))
            for pid, linked_program in sorted(programs.items()):
                if shader_debug:
                    # The program descriptor contributes to every stage cache key.
                    linked_program = {**linked_program, 'shader_debug': True}
                closure = closures[pid]
                configuration_reads = language.configuration_reads(snapshot, closure)
                for target in sorted(value['profiles']):
                    program = linked_program
                    if (program.get('native_ray_pipeline') or pid in metal_record_programs) and target != 'metal':
                        continue
                    if program.get('native_ray_profile') and target not in ('metal', 'spirv') and (
                            pid not in target_record_programs.get(target, ())):
                        continue
                    checkpoint(cancel)
                    # Only a stage actually cooked for this target needs its record restrictions. Keep the
                    # linked wrapper intact for other targets and the stage jobs queued below.
                    if program.get('native_graph_records'):
                        wrapper = buffers.define_record_storage(program, record_layouts, sys.modules[__name__], target)
                        program = {**program, 'ray_wrapper': wrapper}
                    used = {program['input'], *(b['schema'] for b in program['bindings'])}
                    if program['stage'] == 'vertex':
                        used.add(program['output'])
                    key_data = {'version': VERSION, 'program': {k: v for k, v in program.items() if k != 'id'},
                                'schemas': [schemas[s] for s in sorted(used) if s in schemas], 'target': target,
                                'sources': {p: digest(snapshot.files[p]) for p in closure}, 'wrapper': shader_source(program, schemas),
                                'tools': {k: h for k, h in tool_hashes.items()
                                          if k not in ('generator/render_graph.py', 'generator/render_graph_options.py', 'generator/render_graph_pipeline.py', 'generator/render_graph_compute.py', 'generator/render_graph_diagnostics.py', 'generator/render_graph_endpoints.py', 'generator/render_graph_upscale.py', 'generator/render_graph_sizes.py', 'generator/render_graph_domains.py')
                                          and not (target in ('metal', 'wgsl', 'dxil') and k == 'tool/spirv-val')
                                          and not (target != 'dxil' and k in ('tool/dxcompiler.dll', 'tool/dxil.dll'))
                                          and not (target != 'glsl' and not (program.get('native_ray_queries') or program.get('software_ray_queries')) and ('spirv-cross' in k or k.endswith('spirv_cross_toolchain.json')))}}
                    if configuration_reads:
                        key_data['lusl_configuration_reads'] = configuration_reads
                    key = identity(key_data)
                    entries[(pid, target)] = key
                    if key in pending_keys:
                        # An identical stage earlier in this build compiles once; later uses hit it.
                        hits += 1
                        requests[(pid, target)] = 'reuse'
                        continue
                    result = checked_cache(cache / key, key_data)
                    if result is None and shared is not None:
                        result = shared.load(key_data, cache / key)
                    if result is None:
                        pending_keys.add(key)
                        pending.append((program, closures[pid], target, key, key_data))
                        requests[(pid, target)] = 'miss'
                        continue
                    hits += 1
                    requests[(pid, target)] = 'reuse' if key in loaded_keys else 'hit'
                    loaded_keys.add(key)
                    require(result['target'] == target and result['stage'] == program['stage'], 'Cache', key, 'cached stage identity mismatch')
                    compiled[(pid, target)] = result
            # Cache misses compile concurrently, then publish in build order like a serial build.
            stage_timings = [None] * min(len(pending), MAX_TRACED_STAGES) if trace_shader_stages else None
            outcomes = compile_stages([job[:3] for job in pending], stage, schemas, snapshot, helper, tool_paths, cancel,
                                      worker_socket, worker_identity, worker_lanes, stage_timings=stage_timings)
            built = {}
            for (program, _, target, key, key_data), outcome in zip(pending, outcomes):
                if isinstance(outcome, BaseException):
                    conflict = getattr(outcome, 'binding_conflict', None)
                    if conflict is not None:
                        diagnosed = sampled_resources.diagnose_conflict(
                            conflict, plans, ray_profiles, program['id'], authored_programs_by_identity, snapshot.files)
                        if diagnosed is not None:
                            raise diagnosed from outcome
                    raise outcome
                artifacts, result, files, seconds = outcome
                compile_seconds[key] = seconds
                (artifacts / 'cache.json').write_bytes(encoded({'identity': key_data, 'files': files, 'result': result}))
                checkpoint(cancel)
                saved = cache / key
                if saved.exists():
                    shutil.rmtree(saved)
                os.replace(artifacts, saved)
                written_cache.append(saved)
                if shared is not None:
                    published = shared.store(saved, key_data)
                    if published is not None:
                        written_cache.append(published)
                misses += 1
                built[key] = result
            for (pid, target), key in entries.items():
                if (pid, target) not in compiled:
                    result = built[key]
                    require(result['target'] == target and result['stage'] == programs[pid]['stage'], 'Cache', key, 'cached stage identity mismatch')
                    compiled[(pid, target)] = result
            recipes, routes = [], []
            for tid, technique in sorted(techniques.items()):
                for target in sorted(value['profiles']):
                    if tid == ray.TECHNIQUE:
                        if target not in ('metal', 'spirv', *ray.RECORD_TARGETS):
                            continue
                        for profile in ray_profiles:
                            if not ray.supports_records(target, profile):
                                continue
                            if profile['native_graph_records'] and profile['native_slots'] and target != 'metal':
                                continue
                            record = {'technique': tid, 'profile': target, 'state': ray.resolve_state(technique['recipes'][0]),
                                'compute': entries[(profile['compute'], target)], 'vertex': entries[(ray.IMAGE_VERTEX_ID, target)],
                                'fragment': entries[(ray.IMAGE_FRAGMENT_ID, target)], 'bindings': {'vertex': [], 'fragment': []}}
                            record['ray_programs'] = [list(variant) for variant in profile['variants']]
                            if profile['configurations']:
                                record['configurations'] = profile['configurations']
                            record['persistent_buffers'] = profile['persistent']
                            record['native_ray_queries'] = profile['native_ray_queries']
                            if profile.get('record_read_compute'):
                                record['record_read_compute'] = entries[(profile['record_read_compute'], target)]
                                record['record_reader_mask'] = sum(1 << profile['variants'].index(variant)
                                                                   for variant in profile['record_readers'])
                            if profile.get('native_compute') and target == 'metal':
                                record['native_pipeline'] = entries[(profile['native_compute'], target)]
                            if profile.get('program_computes'):
                                # [Pass::RayProgram, stage key] of each program linked apart from the first kernels.
                                record['program_computes'] = [[index, entries[(identity, target)]] for index, identity
                                                              in sorted(profile['program_computes'].items())]
                            if profile['light_transformer_programs']:
                                record['light_transformer_programs'] = profile['light_transformer_programs']
                            if ray.has_analytic_queries(technique.get('scene_interface', {})):
                                record['analytic_queries'] = True
                            if ray.has_voxel_queries(technique.get('scene_interface', {})):
                                record['voxel_queries'] = True
                            if ray.has_field_queries(technique.get('scene_interface', {})):
                                record['field_queries'] = True
                            record['scene_interface_version'] = technique.get('scene_interface', {}).get('version', 0)
                            from . import render_graph_settings
                            record['capture_warmup_samples'] = [
                                max(render_graph_settings.capture_warmup_samples(authored_programs_by_identity[identity],
                                    value.get('settings', []), snapshot.files)
                                    for identity in ray.callback_programs(variant))
                                for variant in profile['variants']]
                            record['visibility_buffer'] = profile['visibility_buffer']
                            if profile['color_input']:
                                record['color_input'] = True
                                record['sampled_texture_count'] = profile['sampled_texture_count']
                            if profile['storage_texture']:
                                record['storage_texture'] = True
                            if profile['named_texture_count']:
                                record['named_texture_count'] = profile['named_texture_count']
                            if profile['external_input_count']:
                                record['external_input_count'] = profile['external_input_count']
                            if ray_path_capture:
                                record['ray_path_capture'] = True
                            if capture_profile:
                                record['capture_profile'] = True
                            record['canonical'] = deepcopy(record)
                            record['key'] = identity(record['canonical'])
                            recipes.append(record)
                        continue
                    is_clustered_depth = tid == 'DefaultStaticOpaque.DepthOnly' and any(forward.is_clustered(item) for item in techniques.values())
                    if forward.is_forward(technique) or is_clustered_depth:
                        record = {'technique': tid, 'profile': target, 'state': technique['recipes'][0],
                                  'vertex': entries[('ForwardSetupVertex', target)],
                                  'fragment': entries[(technique['fragment'] if is_clustered_depth else 'ForwardSetupFragment', target)],
                                  'vertex_schema': schemas['RendererStatic'], 'bindings': {'vertex': [], 'fragment': []},
                                  'clustered_deferred': any(forward.is_deferred(item) for item in techniques.values()),
                                  'clustered_forward': is_clustered_depth or forward.is_clustered(technique),
                                  'forward_stages': {group + ':' + stage: entries[(forward.support_program(techniques, group, stage), target)]
                                                     for group, (_, stages) in forward.SUPPORT.items() for stage in stages
                                                     if (not group.startswith('Deferred') or any(forward.is_deferred(item) for item in techniques.values())) and
                                                     (group != 'ForwardDepth' or is_clustered_depth or forward.is_clustered(technique)) and
                                                     (group not in forward.BAKED_LIGHTING_GROUPS or (forward.support_program(techniques, group, stage), target) in entries)}}
                        if record['clustered_deferred']:
                            # Preserve the resolve's layout contract if this generation is packaged by newer tools.
                            record['point_shadow_face_refinement'] = True
                        # The authored lit stages of this generation sample layered terrain materials.
                        record['terrain_layers'] = True
                        record['canonical'] = deepcopy(record)
                        record['key'] = identity(record['canonical'])
                        recipes.append(record)
                        continue
                    vertex, fragment = (compiled[(technique[s], target)] for s in ('vertex', 'fragment'))
                    provided = {x['location']: x['type'] for x in vertex['links']}
                    require(all(provided.get(x['location']) == x['type'] for x in fragment['links']), 'Layout', tid, 'vertex/fragment stage links mismatch')
                    for recipe in technique['recipes']:
                        record = {'technique': tid, 'profile': target, 'state': recipe,
                                  'vertex': entries[(technique['vertex'], target)], 'fragment': entries[(technique['fragment'], target)],
                                  'vertex_schema': schemas[programs[technique['vertex']]['input']],
                                  'bindings': {'vertex': vertex['layouts'], 'fragment': fragment['layouts']}}
                        record['canonical'] = {**{k: v for k, v in record.items() if k not in ('technique', 'state')},
                                               'state': {k: v for k, v in recipe.items() if k != 'id'}}
                        record['key'] = identity(record['canonical'])
                        recipes.append(record)
            for plan in plans:
                for operation in plan['passes']:
                    if operation['kind'] != 'Raster':
                        continue
                    technique = techniques[operation['technique']]
                    matches = [r for r in technique['recipes'] if
                               ('pipeline' not in operation or all(r[key] == value for key, value in operation['pipeline']['state'].items())) and r['samples'] == 1 and r['depth'] == 'Depth32Float' and
                               r['color'] == (plan['resources'][operation['attachments']['color']['resource']]['format']
                                              if 'color' in operation['attachments'] else 'None')]
                    require(matches, 'Configuration', operation['id'], 'no admitted attachment recipe')
                    routes.append({'configuration': plan['configuration'], 'node': operation['id'], 'technique': operation['technique'],
                                   'recipe_ids': sorted(r['id'] for r in matches)})
            counts['unique_stage_programs'] = len(set(entries.values()))
            counts['unique_pipeline_recipes'] = len({r['key'] for r in recipes})
            sampled_report = sampled_resources.admit(value['budgets'].get(sampled_resources.BUDGET), plans,
                                                      recipes, entries, compiled)
            package = stage / 'package'
            package.mkdir()
            (package / 'schemas.h').write_text(cpp_header(schemas, compiled))
            (package / 'schemas.json').write_bytes(encoded(value['schemas']))
            for relative, data in snapshot.files.items():
                saved_source = package / 'sources' / relative
                saved_source.parent.mkdir(parents=True, exist_ok=True)
                saved_source.write_bytes(data)
            for key in sorted(set(entries.values())):
                shutil.copytree(cache / key, package / 'programs' / key, ignore=shutil.ignore_patterns('cache.json'))
            build_inventory = render_graph_build_inventory.describe(
                plans=plans, routes=routes, techniques=techniques, recipes=recipes, entries=entries, requests=requests,
                compile_seconds=compile_seconds, compiled=compiled,
                program_ids={program['id'] for program in value['programs']} | set(programs),
                artifact_directory=lambda key: package / 'programs' / key)
            normalized_plans = [{**{k: v for k, v in p.items() if k != 'dependencies'},
                                 'checks_pending': [c for c in p['checks_pending'] if c != 'ShaderBuild']} for p in plans]
            payload = {'version': VERSION, 'stage': 'RG1', 'execution': 'OfflinePackage', 'id': value['id'], 'plans': normalized_plans,
                       'counts': counts, 'budgets': value['budgets'], 'profiles': sorted(value['profiles']),
                       'programs': [{'id': pid, 'profile': target, 'key': key, 'descriptor': compiled[(pid, target)]}
                                    for (pid, target), key in sorted(entries.items())], 'recipes': recipes, 'routes': routes,
                       'schemas': value['schemas'], 'checks_pending': ['DeviceCapabilities', 'SceneCoverage', 'GpuExecution', 'PipelineReadiness']}
            if ray.TECHNIQUE in techniques:
                payload['capability_profiles'] = {'ray_tracing': sorted(
                    {recipe['profile'] for recipe in recipes if recipe['technique'] == ray.TECHNIQUE})}
            # Manifest/graph source hashes are provenance, separate from semantic
            # generation identity so moving graph nodes does not rebuild shaders.
            payload['provenance'] = {p: digest(data) for p, data in sorted(snapshot.files.items())}
            payload['tools'] = tool_hashes
            payload['source_map'] = {'build_manifest': manifest_label, 'root_graph': library.label(graph_path),
                                     'programs': {pid: _program_source_map(p, authored_programs_by_identity.get(pid))
                                                  for pid, p in sorted(programs.items())}}
            interface = techniques.get(ray.TECHNIQUE, {}).get('scene_interface', {})
            if collections.FIELD in interface:
                payload[collections.FIELD] = collections.inventory(payload, interface[collections.FIELD])
                collections.verify(payload, sys.modules[__name__])
            if snapshot.operation_specializations:
                payload['operation_inventory'] = operation_plan.inventory(snapshot, payload)
                operation_plan.verify(payload, sys.modules[__name__])
            (package / 'package.json').write_bytes(encoded(payload))
            integrity = {p.relative_to(package).as_posix(): digest(read(p, 2 * 1024 * 1024))
                         for p in sorted(package.rglob('*')) if p.is_file()}
            require(len(integrity) <= MAX_PACKAGE_FILES and sum(p.stat().st_size for p in package.rglob('*') if p.is_file()) <= MAX_PACKAGE_BYTES,
                    'Capacity', 'package', 'package inventory/byte budget exceeded')
            generation_key = identity(integrity)
            (package / 'integrity.json').write_bytes(encoded(integrity))
            checkpoint(cancel)
            snapshot.verify()
            require(all(hash_file(p) == tool_hashes[k] for k, p in tool_paths.items()), 'Stale', 'toolchain', 'toolchain changed during build')
            generation = generations / generation_key
            if generation.exists():
                verify_package(generation)
            else:
                os.replace(package, generation)
            checkpoint(cancel)
            report = {'package': str(generation), 'generation': generation_key, 'cache_hits': hits, 'cache_misses': misses,
                      'elapsed_seconds': time.monotonic() - started, 'counts': counts, 'inventory': build_inventory}
            if shared is not None:
                report['shared_cache_hits'] = shared.hits
            if sampled_report:
                report['sampled_resources'] = sampled_report
            if shader_buffer_layouts:
                report['shader_buffer_layouts'] = shader_buffer_layouts
            # Warnings that do not reject the build; recomputed from sources, so cache hits report them too.
            warnings = reasonless_failure_diagnostics(closures, snapshot)
            if warnings:
                report['diagnostics'] = warnings
            # LUSL specializations and groupshared clears, recomputed by every build.
            if snapshot.language_reports:
                report['lusl'] = snapshot.language_reports
            # Resolved query slot bindings, their generated entries and the passes that use them.
            if collections.FIELD in payload:
                report[collections.FIELD] = payload[collections.FIELD]
            if 'operation_inventory' in payload:
                report['operation_inventory'] = payload['operation_inventory']
            if snapshot.operation_bindings:
                report['operation_bindings'] = snapshot.operation_bindings
            if snapshot.query_bindings:
                report['query_bindings'] = snapshot.query_bindings
            atomic(output / 'build-report.json', encoded(report))
            # The activation pointer is the sole last write. Failure to write
            # diagnostics cannot publish a partially successful build.
            checkpoint(cancel)
            snapshot.verify()
            require(all(hash_file(p) == tool_hashes[k] for k, p in tool_paths.items()), 'Stale', 'toolchain', 'toolchain changed before publication')
            atomic(output / 'current.json', encoded({'version': VERSION, 'generation': generation_key}))
            if stage_timings is not None:
                report['shader_stage_timing'] = {'stages': stage_timings,
                                                 'omitted': len(pending) - len(stage_timings)}
            return report


def verify_package(path):
    """Verify a cooked generation's entire bounded file inventory, without tools."""
    path = Path(path).resolve()
    inventory = document(read(path / 'integrity.json', MAX_PACKAGE_INDEX_BYTES), 'package integrity')
    require(type(inventory) is dict and len(inventory) <= MAX_PACKAGE_FILES, 'Package', str(path), 'bounded inventory required')
    actual, total, visited = set(), 0, 0
    for artifact in path.rglob('*'):
        visited += 1
        require(visited <= MAX_PACKAGE_FILES * 2, 'Capacity', str(path), 'directory inventory budget exceeded')
        require(not artifact.is_symlink(), 'Package', str(artifact), 'symlink artifact is unsupported')
        if artifact.is_file():
            actual.add(artifact.relative_to(path).as_posix())
            total += artifact.stat().st_size
            require(len(actual) <= MAX_PACKAGE_FILES + 1 and total <= MAX_PACKAGE_BYTES + MAX_PACKAGE_INDEX_BYTES,
                    'Capacity', str(path), 'package inventory/byte budget exceeded')
    require(actual == set(inventory) | {'integrity.json'}, 'Package', str(path), 'package inventory mismatch')
    for relative, hash_value in inventory.items():
        p = Path(relative)
        require(not p.is_absolute() and '..' not in p.parts and not (path / p).is_symlink() and (path / p).resolve().is_relative_to(path), 'Package', relative, 'invalid artifact path')
        require(digest(read(path / p, 2 * 1024 * 1024)) == hash_value, 'Package', relative, 'artifact digest mismatch')
    require(identity(inventory) == path.name, 'Package', str(path), 'generation identity mismatch')
    payload = document(read(path / 'package.json', 2 * 1024 * 1024), 'package descriptor')
    operation_plan.verify(payload, sys.modules[__name__])
    collections.verify(payload, sys.modules[__name__])
    return payload


def new_build_sources(path, *, profiles=('metal',), root=None, renderer_static=False):
    """Save an explicit build manifest and shader functions next to an RG0 root.

    Refuses any existing destination. This is a source template, not GPU execution
    or game/SDK setup. It declares both techniques even when the root selects one.
    Generated schemas and bindings are owned by the manifest, not handwritten
    shader structs. Returns the sibling .lushader.json path.
    """
    path = Path(path).resolve()
    source_root = Path(root).resolve() if root is not None else path.parent
    graph.compile_graph(path, root=source_root)
    require(path.is_relative_to(source_root), 'Source', str(path), 'graph is outside its package')
    require(path.name.endswith('.lurender.json'), 'Source', str(path), 'expected .lurender.json root')
    manifest = path.with_name(path.name.removesuffix('.lurender.json') + '.lushader.json')
    source_dir = path.name.removesuffix('.lurender.json') + '_shaders'
    source_label = (path.parent / source_dir).relative_to(source_root).as_posix()
    field = lambda fid, ty: {'id': fid, 'type': ty}
    vertex = {'id': 'RendererStatic', 'role': 'Vertex', 'fields': [
        {**field('position', 'Float3'), 'semantic': 'POSITION', 'location': 0}]}
    varying = {'id': 'RasterVarying', 'role': 'Varying', 'fields': [
        {**field('position', 'Float4'), 'semantic': 'SV_Position', 'location': 0}]}
    material = {'id': 'Material', 'role': 'Uniform', 'fields': [field('tint', 'Float3'), field('gain', 'Float32')]}
    programs = [
        {'id': 'Geometry', 'stage': 'vertex', 'source': source_label + '/geometry.slang', 'function': 'VSMain',
         'input': 'RendererStatic', 'output': 'RasterVarying', 'bindings': []},
        {'id': 'Color', 'stage': 'fragment', 'source': source_label + '/color.slang', 'function': 'PSMain',
         'input': 'RasterVarying', 'output': 'Color', 'bindings': [{'id': 'material', 'schema': 'Material', 'slot': 0}]},
        {'id': 'Depth', 'stage': 'fragment', 'source': source_label + '/depth.slang', 'function': 'DepthMain',
         'input': 'RasterVarying', 'output': 'Depth', 'bindings': []}]
    techniques = []
    for mode in graph.MODES:
        techniques.append({'id': 'DefaultStaticOpaque.' + mode, 'configuration': mode,
                           'vertex': 'Geometry', 'fragment': 'Color' if mode == 'ColorAndDepth' else 'Depth',
                           'recipes': [{'id': 'Default', 'color': 'RGBA8Unorm' if mode == 'ColorAndDepth' else 'None',
                                        'depth': 'Depth32Float', 'samples': 1, 'topology': 'TriangleList',
                                        'cull': 'Back', 'front': 'CounterClockwise', 'depth_compare': 'Less',
                                        'depth_write': True, 'blend': 'Opaque'}]})
    value = {'version': VERSION, 'id': 'DefaultRasterBuild', 'profiles': list(profiles),
             'schemas': [vertex, varying, material], 'programs': programs, 'techniques': techniques,
             'budgets': {'configurations': 8, 'programs': 8}}
    validate_manifest(value)
    sources = {'geometry.slang': 'RasterVarying VSMain(RendererStatic value)\n{\n    RasterVarying result;\n    result.position = float4(value.position, 1);\n    return result;\n}\n',
               'color.slang': 'float4 PSMain(RasterVarying value)\n{\n    return float4(material.tint * material.gain, 1);\n}\n',
               'depth.slang': 'void DepthMain(RasterVarying value)\n{\n    // Authored opaque coverage: no alpha discard or custom depth.\n}\n'}
    if renderer_static:
        fields = [{'id': 'PositionMesh', 'type': 'Float3', 'semantic': 'POSITION', 'location': 0}]
        fields += [{'id': 'MeshToClipRow' + str(i), 'type': 'Float4', 'semantic': 'TEXCOORD' + str(i), 'location': i + 1} for i in range(4)]
        fields.append({'id': 'Color', 'type': 'Float4', 'semantic': 'COLOR0', 'location': 5})
        vertex['fields'] = fields
        varying['fields'] = [{'id': 'PositionClip', 'type': 'Float4', 'semantic': 'SV_Position', 'location': 0},
                             {'id': 'Color', 'type': 'Float4', 'semantic': 'COLOR0', 'location': 0}]
        value['schemas'] = [vertex, varying]
        value['programs'][1]['bindings'] = []
        value['id'] = 'RendererStaticBuild'
        for technique in value['techniques']:
            technique['recipes'][0]['cull'] = 'None'
        sources['geometry.slang'] = ('RasterVarying VSMain(RendererStatic value)\n{\n'
            '    RasterVarying result;\n    float4 positionMesh = float4(value.PositionMesh, 1);\n'
            '    result.PositionClip = float4(dot(value.MeshToClipRow0, positionMesh), dot(value.MeshToClipRow1, positionMesh), '
            'dot(value.MeshToClipRow2, positionMesh), dot(value.MeshToClipRow3, positionMesh));\n'
            '    result.Color = value.Color;\n    return result;\n}\n')
        sources['color.slang'] = 'float4 PSMain(RasterVarying value)\n{\n    return value.Color;\n}\n'
        validate_manifest(value)
    require(not manifest.exists() and not (path.parent / source_dir).exists(), 'Source', str(manifest), 'build sources already exist')
    # Keep creation transactional: publish the owning manifest last.
    with tempfile.TemporaryDirectory(prefix='.rg1-source-', dir=path.parent) as temp:
        staged = Path(temp) / source_dir
        staged.mkdir()
        for name_value, text in sources.items():
            (staged / name_value).write_text(text)
        destination = path.parent / source_dir
        destination.mkdir()
        try:
            for source in staged.iterdir():
                with (destination / source.name).open('xb') as stream:
                    stream.write(source.read_bytes())
            with manifest.open('xb') as stream:
                stream.write(json.dumps(value, indent=2).encode() + b'\n')
        except BaseException:
            shutil.rmtree(destination)
            raise
    return manifest
