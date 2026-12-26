"""Private CPU compiler experiment. Only run checked-in, trusted test programs.

Thanks to the Slang contributors, Slang CPU Target Support (v2026.1.2), Host callable
and the compute invocation examples, https://github.com/shader-slang/slang/blob/v2026.1.2/docs/cpu-target.md
for the group-range and globals ABI. Verify each binding against independent native records.
This adapter exercises the ABI in the test process. Never load project artifacts here.
"""
import ctypes as native
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts/python'))
from ludus_tools import render_graph_build as build  # noqa: E402

GROUP_ID = native.c_uint32 * 3
SCALARS = {native.c_uint32: 'uint32', native.c_float: 'float32', native.c_double: 'float64'}


class GroupRange(native.Structure):
    _fields_ = [('start', GROUP_ID), ('end', GROUP_ID)]


class Buffer(native.Structure):
    _fields_ = [('data', native.c_void_p), ('count', native.c_size_t)]


def require(condition, where):
    if not condition:
        raise ValueError(f'{where}: CPU shader contract mismatch. Check the pinned tools and host layout.')


def check_type(reflected, expected, where):
    """Only scalars, vectors and plain records made from them are admitted here."""
    if expected in SCALARS:
        require(reflected == {'kind': 'scalar', 'scalarType': SCALARS[expected]}, where)
    elif issubclass(expected, native.Array):
        require(reflected['kind'] == 'vector' and reflected['elementCount'] == expected._length_, where)
        check_type(reflected['elementType'], expected._type_, where)
    else:
        require(reflected['kind'] == 'struct' and reflected['name'] == expected.__name__, where)
        fields = reflected['fields']
        require(len(fields) == len(expected._fields_), where)
        for field, (name, kind) in zip(fields, expected._fields_):
            check_layout(field, name, expected, kind)
            check_type(field['type'], kind, where + '.' + name)


def check_layout(field, name, record, kind):
    binding = field['binding']
    require(field['name'] == name and binding['kind'] == 'uniform' and
            binding['offset'] == getattr(record, name).offset and binding['size'] == native.sizeof(kind), name)


def bind(reflection, entry, width, resources):
    """Map name -> (ctypes storage, access). The caller retains the storage until dispatch completes."""
    require(native.sizeof(native.c_void_p) == 8, '64-bit host')
    points = reflection['entryPoints']
    require(len(points) == 1 and points[0]['name'] == entry and points[0]['stage'] == 'compute' and
            points[0]['threadGroupSize'] == [width, 1, 1], entry)
    point = points[0]
    require(all(p.get('semanticName') == 'SV_DISPATCHTHREADID' for p in point.get('parameters', [])), entry)
    parameters = reflection['parameters']
    names = [p['name'] for p in parameters]
    require(len(names) == len(resources) and set(names) == set(resources), entry)
    require(point['bindings'] == [{'name': p['name'], 'binding': p['binding']} for p in parameters], entry)
    fields = []
    arguments = []
    for parameter in parameters:
        name = parameter['name']
        storage, access = resources[name]
        kind = parameter['type']
        if access == 'constant':
            require(kind['kind'] == 'constantBuffer', name)
            check_type(kind['elementType'], type(storage), name)
            fields.append((name, native.c_void_p))
            arguments.append(native.addressof(storage))
        else:
            require(kind['kind'] == 'resource' and kind['baseShape'] == 'structuredBuffer' and
                    kind.get('access', 'read') == access, name)
            check_type(kind['resultType'], storage._type_, name)
            fields.append((name, Buffer))
            arguments.append(Buffer(native.addressof(storage), len(storage)))
    globals_type = type('Globals', (native.Structure,), {'_fields_': fields})
    for parameter, (name, kind) in zip(parameters, fields):
        check_layout(parameter, name, globals_type, kind)
    return globals_type(*arguments)


def invoke(compiler, source, entry, resources, *, width=1, ranges=((0, 1),), target='shader-sharedlib'):
    """Compile a trusted kernel in a fresh directory, check reflection, then execute X group ranges.

    `shader-sharedlib` always writes a library file. `host-callable` compiles in memory whenever
    slangc can load its bundled LLVM, and then has no file to write (error 98).
    """
    # These fixtures either address one record per lane or compact four candidates in one invocation.
    # Check the whole launch before the first write, including disjoint ranges with a nonzero base.
    capacity = min(len(storage) for storage, access in resources.values() if access != 'constant')
    require(width > 0 and all(0 <= start < end and end * width <= capacity for start, end in ranges), entry)
    suffix = '.dylib' if sys.platform == 'darwin' else '.so'
    binary = source.with_suffix('.' + target + suffix)
    reflection = binary.with_suffix('.json')
    subprocess.run([compiler, source, '-stage', 'compute', '-entry', entry, '-target', target,
                    '-fp-mode', 'precise', '-o', binary, '-reflection-json', reflection],
                   check=True, timeout=120)
    globals_record = bind(json.loads(reflection.read_text()), entry, width, resources)
    function = getattr(native.CDLL(str(binary)), entry)
    function.restype = None
    function.argtypes = (native.POINTER(GroupRange), native.c_void_p, native.c_void_p)
    for start, end in ranges:
        groups = GroupRange(GROUP_ID(start, 0, 0), GROUP_ID(end, 1, 1))
        function(native.byref(groups), None, native.byref(globals_record))
    return reflection


def stage_adapter(program, schemas):
    """Preserve the normal graph declarations, configuration and authored call through rgEntry."""
    stage = program['stage']
    require((stage == 'vertex' or (stage == 'fragment' and program['output'] == 'Color')) and
            'forward_wrapper' not in program and 'ray_wrapper' not in program, program['id'])
    result = program['output'] if stage == 'vertex' else 'float4'
    return build.shader_source(program, schemas) + f"""
StructuredBuffer<{program['input']}> inputValues;
RWStructuredBuffer<{result}> outputValues;
[numthreads(1, 1, 1)]
void EvaluateStage(uint3 index : SV_DispatchThreadID)
{{
    outputValues[index.x] = rgEntry(inputValues[index.x]);
}}
"""


def prepare_raster(manifest, helper, luslc, output):
    """Prepare exactly the color technique selected by the SDK fixture's default plan."""
    snapshot, _, schemas, programs, techniques, _, closures, plans, *_ = build.prepare_sources(
        manifest, helper, luslc=luslc)
    identity = 'DefaultStaticOpaque.ColorAndDepth'
    require(any(plan['configuration'] == 'Default' and identity in plan['techniques'] for plan in plans), identity)
    stages = {}
    for stage in ('vertex', 'fragment'):
        name = techniques[identity][stage]
        folder = output / stage
        build.stage_shader_sources(folder, closures[name], snapshot, {}, name)
        wrapper = folder / 'wrapper.slang'
        wrapper.write_text(stage_adapter(programs[name], schemas), encoding='utf-8')
        stages[stage] = wrapper
    return stages
