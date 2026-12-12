"""Version-2 pipeline node authoring and checked legacy raster conversion.

Pipeline records own interfaces, program references, state and invocation. This
module never creates device pipelines; the qualified RG1/RG2 profile must admit
all authored choices before execution. See the canonical render graph design.
"""
from __future__ import annotations

from copy import deepcopy

from . import render_graph_ray as ray
from . import render_graph_ray_invocation as ray_invocation

KINDS = ('GraphicsPipeline', 'ComputePipeline', 'RayTracingPipeline')
RESOURCE_TYPES = ('ColorTexture', 'DepthTexture', 'Buffer')
INPUT_TYPES = ('Scene', 'SceneGeometry', 'SceneMaterials', 'SceneLights', 'SceneBakedLighting', 'View', *RESOURCE_TYPES, 'AccelerationStructure',
               'Float32', 'Float2', 'Float3', 'Float4', 'UInt32')
MAX_PORTS = 8
MAX_SHADERS = 16
MAX_DIMENSION = 65535
STAGES = {
    'GraphicsPipeline': ('vertex', 'fragment', 'geometry', 'hull', 'domain'),
    'ComputePipeline': ('compute', 'ray_generation', 'miss', 'closest_hit'),
    'RayTracingPipeline': ('ray_generation', 'miss', 'closest_hit', 'any_hit', 'intersection', 'callable'),
}
GRAPHICS_STATE = {
    'topology': ('TriangleList', 'TriangleStrip', 'LineList', 'PointList'),
    'cull': ('None', 'Back', 'Front'),
    'front': ('Clockwise', 'CounterClockwise'),
    'depth_compare': ('Never', 'Less', 'LessEqual', 'Equal', 'Greater', 'GreaterEqual', 'Always'),
    'blend': ('Opaque', 'Alpha', 'Additive', 'Premultiplied'),
}


def new_node(kind, identity):
    """Return an independent empty-port draft. Callers validate kind and identity."""
    state = {'group_size': [1, 1, 1]}
    invocation = {'dimensions': [1, 1, 1]}
    if kind == 'GraphicsPipeline':
        state = {'topology': 'TriangleList', 'cull': 'None', 'front': 'CounterClockwise',
                 'depth_compare': 'Less', 'depth_write': True, 'blend': 'Opaque', 'samples': 1}
        invocation = {'mode': 'ColorAndDepth', 'vertex_layout': 'RendererStatic',
                      'material': 'DefaultOpaque', 'scene': 'scene', 'view': 'view'}
    elif kind == 'RayTracingPipeline':
        state = {}  # The selected ray profile supplies its limits unless explicitly overridden.
        invocation = {'dimensions': 'ColorTarget'}
    return {'id': identity, 'kind': kind, 'inputs': [], 'outputs': [], 'shaders': [],
            'state': state, 'invocation': invocation}


def is_scene_compute(node):
    """Return whether a ComputePipeline declares a Scene input and so is a scene compute pass."""
    return node['kind'] == 'ComputePipeline' and any(port['type'] == 'Scene' for port in node['inputs'])


def _check_field(check, value, field, where, graph, *arguments):
    """Retain diagnostic codes/node locations while identifying the exact editable field."""
    try:
        check(value, *arguments, where)
    except graph.ToolingError as error:
        detail = error.message.removeprefix(where + ': ')
        graph._fail(error.code.removeprefix('RenderGraph'), where,
                    f"{field} has invalid value {repr(value)[:160]}: {detail}. "
                    f"Fix {field} in Properties or the source JSON.")


# Thanks to Tim Cooper, “Scriptable Render Pipeline Overview”, Unity Blog (2018),
# “Filtering: Render Buckets and Layers” and “Draw Settings: How things should be drawn”.
# https://web.archive.org/web/20180202205816/https://blogs.unity3d.com/2018/01/31/srp-overview/
# Filter by the required coverage contract independently of visibility and shader compatibility.
DEFAULT_COVERAGE = ('Opaque', 'Masked')


def validate_draw_selection(node, where, graph):
    invocation = node['invocation']
    coverage = invocation.get('coverage', list(DEFAULT_COVERAGE))
    order = invocation.get('order', 'State')
    state = node['state']
    graph._require(type(coverage) is list and 0 < len(coverage) <= len(DEFAULT_COVERAGE) and
                   all(item in (*DEFAULT_COVERAGE, 'Transparent') for item in coverage) and
                   len(set(coverage)) == len(coverage), 'Schema', where,
                   'Invocation → coverage needs Opaque, Masked, both once each, or Transparent alone.')
    if 'Transparent' in coverage:
        graph._require(coverage == ['Transparent'] and order == 'BackToFront' and
                       invocation['mode'] == 'ColorAndDepth' and invocation['material'] == 'DefaultOpaque' and
                       state['blend'] == 'Premultiplied' and not state['depth_write'] and
                       state['depth_compare'] == 'Less' and all(port.get('load') == 'Load' for port in node['outputs']),
                       'Configuration', where, 'Select Transparent alone with BackToFront, DefaultOpaque '
                       'ColorAndDepth, Premultiplied blend, Less, depth writes off and Load on both outputs.')
    else:
        required = 'Masked' if invocation['material'] == 'DefaultMasked' else 'Opaque'
        graph._require(required in coverage and order == 'State' and state['blend'] != 'Premultiplied',
                       'Configuration', where, f'Include {required} for this material and use State order '
                       'with opaque blending, or select the Transparent preset.')


def validate(node, where, graph):
    """Check bounded source shape, allowing incomplete saved drafts, without mutation."""
    graph._keys(node, ('id', 'kind', 'inputs', 'outputs', 'shaders', 'state', 'invocation'), where, ('options', 'overrides'))
    _check_field(graph._identifier, node['id'], 'Node ID', where, graph)
    graph._require(node['id'] != 'input', 'Schema', where, 'input is reserved')
    graph._enum(node['kind'], KINDS, where)
    ports = {}
    targets = {}
    for direction in ('inputs', 'outputs'):
        _check_field(graph._list, node[direction], direction, where, graph, MAX_PORTS)
        identities = set()
        for port in node[direction]:
            fields = ('id', 'type', 'required') if direction == 'inputs' else (
                'id', 'type', 'target', 'format', 'load', 'store')
            optional = ('access',) if direction == 'outputs' else ()
            _check_field(lambda value, location: graph._keys(value, fields, location, optional),
                         port, f'{direction} port record', where, graph)
            _check_field(graph._identifier, port['id'], f'{direction} port ID', where, graph)
            graph._require(port['id'] not in identities, 'DuplicateIdentity', where,
                           f"{direction} port '{port['id']}' is declared more than once. "
                           'Rename or remove the duplicate port in Properties.')
            identities.add(port['id'])
            _check_field(graph._enum, port['type'], f"{direction} port '{port['id']}' Type",
                         where, graph, INPUT_TYPES if direction == 'inputs' else RESOURCE_TYPES)
            if direction == 'inputs':
                _check_field(graph._boolean, port['required'], f"Input '{port['id']}' Required", where, graph)
                ports[port['id']] = port['type']
            else:
                _check_field(graph._identifier, port['target'], f"Output '{port['id']}' paired input ID", where, graph)
                target_type = ports.get(port['target'])
                compatible = [identity for identity, kind in ports.items() if kind == port['type']]
                if target_type != port['type']:
                    problem = (f"input '{port['target']}' does not exist" if target_type is None else
                               f"input '{port['target']}' has type {target_type}")
                    suggestion = (f"Pair it with a {port['type']} input: {', '.join(compatible)}."
                                  if compatible else
                                  f"Add a writable {port['type']} resource in Properties and connect its input.")
                    graph._fail('TypeMismatch', where,
                                f"Output '{port['id']}' ({port['type']}) cannot update its resource: "
                                f"{problem}. {suggestion} In JSON, set this output's target to the paired input ID.")
                graph._require(port['target'] not in targets, 'MultipleWriters', where,
                               f"Outputs '{targets.get(port['target'])}' and '{port['id']}' both update input '{port['target']}'. "
                               'Give each writable resource a separate input, or remove the duplicate output. '
                               'Use separate pipeline nodes for sequential writes.')
                targets[port['target']] = port['id']
                if 'access' in port:
                    _check_field(graph._enum, port['access'], f"Output '{port['id']}' Access", where, graph,
                                 ('ShaderReadWrite',))
                    graph._require(port['type'] == 'ColorTexture' and
                                   (node['kind'] == 'RayTracingPipeline' or is_scene_compute(node)),
                                   'Capability', where, 'shader read/write requires a ray or scene compute ColorTexture',
                                   port=port['id'], direction='output',
                                   repair='Use an automatic output or choose a ray or scene compute pass.')
                formats = {'ColorTexture': graph.FORMATS['ColorTexture'], 'DepthTexture': ('Depth32Float',), 'Buffer': ('Bytes',)}
                graph._require(port['format'] in formats[port['type']], 'Schema', where,
                               f"Output '{port['id']}' ({port['type']}) has format '{port['format']}'. "
                               f"Set Format to {', '.join(formats[port['type']])} in Writable Resources.")
                graph._require(port['load'] in ('Clear', 'Load', 'Discard'), 'Schema', where,
                               f"Output '{port['id']}' has unknown Load operation '{port['load']}'. "
                               'Choose Clear, Load or Discard in Writable Resources.')
                graph._require(port['store'] in ('Store', 'Discard'), 'Schema', where,
                               f"Output '{port['id']}' has unknown Store operation '{port['store']}'. "
                               'Choose Store or Discard in Writable Resources.')
    for identity, kind in ports.items():
        if kind == 'Scene':
            for part in graph.scene_bundle.PARTS:
                graph._require(identity + '_' + part not in ports, 'DuplicateIdentity', where,
                               f"Scene member ID {identity}_{part} is reserved by its bundle.")
    _check_field(graph._list, node['shaders'], 'Shaders', where, graph, MAX_SHADERS)
    identities = set()
    stages = set()
    for shader in node['shaders']:
        _check_field(graph._keys, shader, 'Shader record', where, graph, ('id', 'stage', 'program'))
        _check_field(graph._identifier, shader['id'], 'Shader ID', where, graph)
        _check_field(graph._identifier, shader['program'], f"Shader '{shader['id']}' Program ID", where, graph)
        _check_field(graph._enum, shader['stage'], f"Shader '{shader['id']}' Stage", where, graph, STAGES[node['kind']])
        graph._require(shader['id'] not in identities, 'DuplicateIdentity', where,
                       f"Shader ID '{shader['id']}' is declared twice. Rename or remove the duplicate row in Shaders.")
        graph._require(node['kind'] == 'RayTracingPipeline' or shader['stage'] not in stages,
                       'ShaderInterface', where,
                       f"Shader stage '{shader['stage']}' is assigned more than once. Remove the duplicate stage row in Shaders.")
        identities.add(shader['id'])
        stages.add(shader['stage'])
    state, invocation = node['state'], node['invocation']
    if node['kind'] == 'GraphicsPipeline':
        _check_field(graph._keys, state, 'Pipeline State', where, graph, (*GRAPHICS_STATE, 'depth_write', 'samples'))
        for field, choices in GRAPHICS_STATE.items():
            _check_field(graph._enum, state[field], f'Pipeline State → {field}', where, graph, choices)
        _check_field(graph._boolean, state['depth_write'], 'Pipeline State → depth_write', where, graph)
        _check_field(graph._integer, state['samples'], 'Pipeline State → samples', where, graph, 1, 64)
        graph._keys(invocation, ('mode', 'vertex_layout', 'material', 'scene', 'view'), where, ('coverage', 'order'))
        _check_field(graph._enum, invocation['mode'], 'Invocation → mode', where, graph, graph.MODES)
        graph._identifier(invocation['vertex_layout'], where)
        graph._identifier(invocation['material'], where)
        validate_draw_selection(node, where, graph)
        for name in ('scene', 'view'):
            _check_field(graph._identifier, invocation[name], f'Invocation → {name}', where, graph)
    elif is_scene_compute(node):
        # Scene compute passes use the ray wrapper's automatic workgroup and the ray launch
        # size. Lowering admits the supported ray workgroup shapes and offers automatic inheritance.
        graph._keys(state, (), where, ('group_size',))
        if 'group_size' in state:
            _dimensions(state['group_size'], where, graph, 'Pipeline State → group_size')
        if 'work_items' in invocation:
            graph._keys(invocation, ('work_items',), where, ('type', 'traversal', 'traversal_source'))
            _check_field(graph._integer, invocation['work_items'], 'Invocation → work_items', where, graph, 1,
                         ray.MAX_SCENE_WORK_ITEMS)
        else:
            graph._keys(invocation, ('dimensions',), where, ('type', 'traversal', 'traversal_source', 'storage_texture'))
            if invocation['dimensions'] != 'ColorTarget':
                _dimensions(invocation['dimensions'], where, graph, 'Invocation → dimensions')
    elif node['kind'] == 'ComputePipeline':
        _check_field(graph._keys, state, 'Pipeline State', where, graph, ('group_size',))
        _dimensions(state['group_size'], where, graph, 'Pipeline State → group_size')
        _check_field(graph._keys, invocation, 'Invocation', where, graph, ('dimensions',))
        _dimensions(invocation['dimensions'], where, graph, 'Invocation → dimensions')
    else:
        graph._keys(state, (), where, ('max_recursion', 'payload_bytes', 'attribute_bytes'))
        if 'max_recursion' in state:
            _check_field(graph._integer, state['max_recursion'], 'Pipeline State → max_recursion', where, graph, 1, 31)
        for field in ('payload_bytes', 'attribute_bytes'):
            if field in state:
                _check_field(graph._integer, state[field], f'Pipeline State → {field} (bytes)', where, graph, 0, 4096)
        graph._keys(invocation, ('dimensions',), where, ('type', 'traversal', 'traversal_source', 'storage_texture'))
        if invocation['dimensions'] != 'ColorTarget':
            _dimensions(invocation['dimensions'], where, graph, 'Invocation → dimensions')

    if 'storage_texture' in invocation:
        graph._boolean(invocation['storage_texture'], where)
    if node['kind'] == 'RayTracingPipeline' or is_scene_compute(node):
        dimensions = invocation.get('dimensions', 'ColorTarget')
        if dimensions != 'ColorTarget':
            graph._require(dimensions[2] == 1 and dimensions[0] * dimensions[1] <= ray.MAX_SCENE_WORK_ITEMS,
                           'Capability', where, 'a 2D ray launch requires [width, height, 1] within the dispatch limit',
                           field='invocation.dimensions', actual=dimensions,
                           repair=f'Use depth 1 and a width × height of at most {ray.MAX_SCENE_WORK_ITEMS} invocations.')

    if any(field in invocation for field in ('type', 'traversal', 'traversal_source')):
        graph._require(node['kind'] == 'RayTracingPipeline' or is_scene_compute(node),
                       'Capability', where, 'ray invocation requires a ray pipeline or scene compute pass')
        ray_invocation.validate(node, where + '/Invocation → traversal', graph)

    graph.options.validate_pipeline(node, where, graph)


def _dimensions(values, where, graph, field):
    graph._require(type(values) is list and len(values) == 3, 'Schema', where,
                   f'{field} must contain exactly three dimensions [x, y, z]. Set all three values in Properties.')
    for axis, value in zip(('x', 'y', 'z'), values):
        _check_field(graph._integer, value, f'{field}.{axis}', where, graph, 1, MAX_DIMENSION)


def migrate_raster(node, technique):
    """Copy a legacy node using its explicit manifest technique and unique recipe.

    Callers must reject missing or ambiguous mappings. No source is changed; IDs,
    attachment endpoints and legacy load/store operations are preserved.
    """
    result = new_node('GraphicsPipeline', node['id'])
    result['invocation'].update({key: node[key] for key in ('mode', 'vertex_layout', 'material')})
    result['inputs'] = [{'id': 'scene', 'type': 'Scene', 'required': True},
                        {'id': 'view', 'type': 'View', 'required': True}]
    for aspect in ('depth', 'color') if node['mode'] == 'ColorAndDepth' else ('depth',):
        kind = 'ColorTexture' if aspect == 'color' else 'DepthTexture'
        result['inputs'].append({'id': aspect, 'type': kind, 'required': True})
        result['outputs'].append({'id': aspect, 'type': kind, 'target': aspect,
                                  'format': 'RGBA8Unorm' if aspect == 'color' else 'Depth32Float',
                                  'load': node[aspect + '_load'], 'store': node[aspect + '_store']})
    result['shaders'] = [{'id': stage, 'stage': stage, 'program': technique[stage]} for stage in ('vertex', 'fragment')]
    recipe = technique['recipes'][0]
    result['state'] = {key: deepcopy(recipe[key]) for key in result['state']}
    return result


def lower_graphics(node, where, graph):
    """Admit the existing raster execution contract without dropping authored settings.

    Returns a legacy-shaped lowering record and port mappings. Shader and recipe
    equality with the actual build manifest is checked independently by RG1.
    """
    invocation = node['invocation']
    graph._require(invocation['material'] in graph.MATERIALS and invocation['vertex_layout'] == 'RendererStatic',
                   'Capability', where, 'graphics invocation is outside the RendererStatic profile')
    stages = {shader['stage'] for shader in node['shaders']}
    graph._require({'vertex', 'fragment'} <= stages, 'IncompletePipeline', where,
                   f"GraphicsPipeline is missing shader stages: {', '.join(sorted({'vertex', 'fragment'} - stages))}. "
                   'Add these stages in Shaders and assign each a build-manifest program ID.',
                   field='shaders', expected='vertex, fragment', actual=', '.join(sorted(stages)) or 'no stages',
                   repair='Add the missing stages in Shaders and assign each a build-manifest program ID.')
    graph._require(stages <= {'vertex', 'fragment'}, 'Capability', where,
                   'optional graphics stages are not admitted by the current graph build profile')
    input_types = {port['id']: port['type'] for port in node['inputs']}
    mappings = {'scene': invocation['scene'], 'view': invocation['view']}
    for key, kind in (('scene', 'Scene'), ('view', 'View')):
        graph._require(input_types.get(mappings[key]) == kind, 'IncompletePipeline', where,
                       f"Invocation '{key}' names '{mappings[key]}', which is not a declared {kind} input. "
                       f"Add a {kind} Read Input and select its ID in Invocation → {key}.",
                       field='invocation.' + key, expected=kind, actual=input_types.get(mappings[key], 'undeclared input'),
                       repair=f'Add a {kind} Read Input and select its ID in Invocation → {key}.')
    record = {'id': node['id'], 'kind': 'Raster', **{key: invocation[key] for key in ('mode', 'vertex_layout', 'material')}}
    outputs = {}
    for aspect in ('depth', 'color') if invocation['mode'] == 'ColorAndDepth' else ('depth',):
        kind = 'ColorTexture' if aspect == 'color' else 'DepthTexture'
        choices = [port for port in node['outputs'] if port['type'] == kind]
        graph._require(len(choices) == 1, 'Capability', where,
                       f'current graphics profile requires exactly one {kind} output')
        port = choices[0]
        mappings[aspect] = port['target']
        outputs[aspect] = port['id']
        record[aspect + '_load'] = port['load']
        record[aspect + '_store'] = port['store']
    baked_inputs = [port for port in node['inputs'] if port['type'] == graph.scene_bundle.BAKED_LIGHTING]
    graph._require(len(baked_inputs) <= 1 and all(not port['required'] for port in baked_inputs),
                   'Capability', where, 'Declare at most one optional SceneBakedLighting input for realtime fallback.')
    if baked_inputs:
        mappings['baked_lighting'] = baked_inputs[0]['id']
    graph._require(len(outputs) == len(node['outputs']) and set(mappings.values()) == set(input_types),
                   'Capability', where, 'additional resources require a separately qualified execution profile')
    return record, mappings, outputs


def migrate_document(document, manifest):
    """Return a version-2 copy with every legacy Raster explicitly converted.

    The supplied build manifest is fully validated. Multiple recipes require an
    author choice and reject without modifying either input. Imports remain
    unchanged; convert each referenced asset explicitly. This function does not
    write sources or synthesize shader programs.
    """
    from . import render_graph as graph
    from . import render_graph_build as build
    graph.canonical_asset(document)
    _, _, techniques, _ = build.validate_manifest(manifest)
    candidate = deepcopy(document)
    for configuration in candidate['configurations']:
        for index, node in enumerate(configuration['nodes']):
            if node['kind'] != 'Raster':
                continue
            identity = graph.MATERIALS[node['material']] + '.' + node['mode']
            technique = techniques.get(identity)
            graph._require(technique is not None and len(technique['recipes']) == 1,
                           'Migration', configuration['id'] + '/' + node['id'],
                           'conversion requires one explicitly declared technique with one recipe')
            configuration['nodes'][index] = migrate_raster(node, technique)
    candidate['version'] = 2
    graph.canonical_asset(candidate)
    return candidate
