"""Graph-owned structured storage and shader-derived persistent buffer sizes."""

import re

MAX_BUFFERS = 2
FIRST_SLOT = 6
NATIVE_RECORD_SLOT = MAX_BUFFERS - 1
# Mirrors the named texture binding range in render_graph_format/plan.h.
MAX_TEXTURES = 3
FIRST_TEXTURE_SLOT = 8
# Mirrors the scene sampled color slots in renderer_gpu_preview_layout.h.
SAMPLED_TEXTURE_SLOTS = (12, 16, 17)
# External World Data inputs. The slots mirror LUDUS_GRAPH_EXTERNAL_INPUT_BINDING in renderer_gpu_preview_layout.h and the
# publication header mirrors ExternalInputHeader in render_graph_format/external_input.h.
EXTERNAL_INPUT_VERSION = 1
EXTERNAL_INPUT_SLOTS = (18, 19)
MAX_PLAN_EXTERNAL_INPUTS = 8
EXTERNAL_HEADER_WORDS = 1
EXTERNAL_VIEW_PREFIX = 'GraphExternal'
# Every WebGPU adapter offers this many storage buffers per stage (maxStorageBuffersPerShaderStage); more is optional.
WEBGPU_STORAGE_BUFFERS = 8
READ_ONLY_TEXTURE_VIEW = 'GraphReadOnlyTextureView'
WRITABLE_TEXTURE_VIEW = 'GraphWritableTextureView'
MAX_STRIDE = 4096
MAX_ELEMENTS = 16 * 1024 * 1024
NATIVE_LAYOUT_ERROR = re.compile(r'^Ludus shader build: Native structured buffer binding ([0-9]+): (.+)$', re.M)
# Largest structured-buffer element per target, in bytes, with the macro that the target's stage compiler defines. DXIL limits a structured element to 2,048 bytes
# (DirectXShaderCompiler, include/dxc/DXIL/DxilConstants.h, kMaxStructBufferStride); a larger native record is lowered
# to byte-address storage on that target. Matches rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES in rhi/raster.h.
STRUCTURED_STRIDE_LIMITS = {'dxil': ('LUDUS_DXIL', 2048)}
# Defined in a linked ray kernel that reads and writes its native record through byte-address storage.
BYTE_ADDRESS_MACRO = 'LUDUS_GRAPH_BYTE_ADDRESS_RECORDS'
# Replaced by the byte-address record definitions once the record layouts are reflected.
RECORD_STORAGE_MARKER = '// LUDUS_GRAPH_RECORD_STORAGE\n'
RECORD_SCALARS = {'float32': ('float', 'asfloat'), 'int32': ('int', 'asint'), 'uint32': ('uint', '')}
WORD_BYTES = 4
VECTOR3_STRIDE = 16
LOAD_SUFFIXES = ('', '2', '3', '4')


def is_native_record(record):
    return record is not None and record.get('access') == 'Structured'


def is_external_input(record):
    """Whether a host publishes the record's storage instead of the graph allocating it."""
    return record is not None and 'external_input' in record


def validate_external_declaration(record, where, graph):
    declaration = record['external_input']
    graph._keys(declaration, ('version',), where + '/external_input')
    graph._require(type(declaration['version']) is int and declaration['version'] == EXTERNAL_INPUT_VERSION, 'Version',
                   where + '/external_input',
                   f"external input version {declaration['version']!r} is not supported. "
                   f'Use version {EXTERNAL_INPUT_VERSION} or update Ludus.')
    graph._require(record.get('world_data', False), 'Schema', where,
                   'An external input needs World Data. Turn on World Data for this Buffer, or remove external_input.')


def external_input_name(index):
    return f'LudusExternalInput{index}'


def plan_external_inputs(pipeline, inputs, resources, where, graph):
    """Split a pass's Buffer ports into host-published inputs and graph-owned storage.

    Each external port takes the next external slot in port order, so instances of one subgraph share a shader while
    every pass names its own publication.
    """
    ports = [port for port in pipeline['inputs'] if port['type'] == 'Buffer']
    external = [port for port in ports
                if is_external_input(resources[inputs['buffer:' + port['id']].resource].get('shader_struct'))]
    local = [port for port in ports if port not in external]
    graph._require(len(local) <= MAX_BUFFERS, 'Capacity', where, 'at most two Buffer inputs supported')
    graph._require(len(external) <= len(EXTERNAL_INPUT_SLOTS), 'Capacity', where,
                   f'at most {len(EXTERNAL_INPUT_SLOTS)} external inputs per pass; received {len(external)}',
                   port=external[-1]['id'] if external else None, direction='input',
                   repair='Read the remaining inputs in another pass.')
    uses = []
    for slot, port in enumerate(external):
        value = inputs['buffer:' + port['id']]
        output = next((row for row in pipeline['outputs'] if row['target'] == port['id']), None)
        graph._require(output is None, 'ReadOnlyInput', where,
                       f"'{port['id']}' reads an external input, which a graph cannot write",
                       port=port['id'], direction='input', expected='read-only Buffer', actual='writable Buffer',
                       repair='Remove its Writable Resource, or write to a graph-owned Buffer.')
        graph._require(pipeline.get('invocation', {}).get('type') != 'RayTracing', 'Capability', where,
                       'hardware ray pipelines cannot bind external inputs',
                       port=port['id'], direction='input', field='invocation.type',
                       repair='Select Compute pipeline in Invocation settings.')
        graph._require(value.resource not in {use['resource'] for use in uses}, 'MultipleWriters', where,
                       'one external input cannot occupy two ports of a pass',
                       port=port['id'], direction='input', repair='Remove the duplicate port.')
        uses.append({'port': port['id'], 'slot': slot, 'resource': value.resource})
    return uses, local


def get_plan_external_inputs(plan):
    """External resources that an ordered pass reads, in package order. An unconnected declaration binds nothing."""
    return sorted({use['resource'] for operation in plan['passes'] for use in operation.get('external_inputs', ())})


def get_external_input_count(operations):
    return max((len(operation.get('external_inputs', ())) for operation in operations), default=0)


def sampled_texture_name(index):
    """The first slot keeps the global name used by existing Slang shaders."""
    return 'GraphColorInput' if index == 0 else f'GraphSampledTexture{index}'


def get_sampled_textures(operation):
    """Read the pass's sampled inputs, including the older single-input plan shape."""
    if 'sampled_textures' in operation:
        return operation['sampled_textures']
    if 'source_color' in operation and operation['kind'] == 'RayTracing':
        return (operation['source_color'],)
    return ()


def _declared_record(node, port, nodes, origins):
    """Follow one Buffer connection inside a graph to its node's shared record declaration.

    Return None for a raw buffer, an unconnected port or a buffer that enters through the graph's own input.
    """
    visited = set()
    while (node['id'], port) not in visited:
        visited.add((node['id'], port))
        source, _, source_port = origins.get(f"{node['id']}.{port}", '').partition('.')
        node = nodes.get(source)
        if node is None:
            return None
        if node['kind'] == 'Buffer':
            return node.get('shader_struct')
        # A pass that writes a buffer in place passes on the record of its own input.
        port = next((output['target'] for output in node.get('outputs', ())
                     if output['id'] == source_port and output.get('type') == 'Buffer'), None)
        if port is None:
            return None
    return None


def _declared_textures(node):
    """Named texture fields of a pass, classified by its port declarations as render_graph_ray.lower_ports does."""
    outputs = node.get('outputs', ())
    written = [port['target'] for port in outputs if port.get('access') == 'ShaderReadWrite']
    kinds = [port['type'] for port in node.get('inputs', ())]
    sampled = []
    if node['kind'] == 'ComputePipeline' and 'DepthTexture' not in kinds:
        targets = {port['target'] for port in outputs if port['type'] == 'ColorTexture'}
        sampled = [port['id'] for port in node.get('inputs', ())
                   if port['type'] == 'ColorTexture' and port['id'] not in targets]
    return [{'field': port[0].upper() + port[1:], 'slot': index, 'record': None, 'writable': is_writable,
             'texture': True, 'texture_view': True}
            for group, is_writable in ((written, True), (sampled, False)) for index, port in enumerate(group)]


def _merge_declarations(first, second):
    """Combine two uses of one program; a record that only one use can resolve types both. None means a conflict."""
    def interface(fields):
        return [(field['field'], field['writable'], field.get('texture', False)) for field in fields]

    if interface(first) != interface(second):
        return None
    merged = []
    for left, right in zip(first, second):
        records = [field['record'] for field in (left, right) if field['record'] is not None]
        if len({(record['source'], record['type'], record.get('access'), is_external_input(record))
                for record in records}) > 1:
            return None
        merged.append(left if left['record'] is not None else right)
    return merged


def declared_resource_ports(assets, typed_programs=frozenset(), program_sources=frozenset()):
    """Type-check inactive callbacks too, without binding or scheduling an inactive pass.

    A program in `typed_programs` receives its named textures, and each Buffer port has the record type of the Buffer
    node it connects to in its graph. Every other program receives raw word views of its Buffer ports only. A record
    declared in a program source (`program_sources`) is visible only there, so its port also keeps the word view.
    """
    declarations = {}
    for asset in assets:
        for configuration in asset['configurations']:
            nodes = {node['id']: node for node in configuration['nodes']}
            origins = {edge['to']: edge['from'] for edge in configuration.get('edges', ())}
            for node in configuration['nodes']:
                if not node.get('shaders'):
                    continue
                ports = [port['id'] for port in node.get('inputs', ()) if port['type'] == 'Buffer']
                outputs = {port['target'] for port in node.get('outputs', ()) if port['type'] == 'Buffer'}
                records = [_declared_record(node, port, nodes, origins) for port in ports]
                typed = [None if record is None or record['source'] in program_sources else record for record in records]
                external = [is_external_input(record) for record in records]
                slots = [sum(kind == external[index] for kind in external[:index]) for index in range(len(ports))]
                typed_fields, word_fields = (
                    [{'field': port[0].upper() + port[1:], 'slot': slot, 'record': record,
                      'writable': port in outputs, 'word_view': record is None}
                     for port, record, slot in zip(ports, choice, slots)]
                    for choice in (typed, [record if is_external else None
                                           for record, is_external in zip(typed, external)]))
                typed_fields += _declared_textures(node)
                for shader in node.get('shaders', ()):
                    if shader['stage'] in ('compute', 'ray_generation', 'miss', 'closest_hit'):
                        choices = [shader['program']]
                        for option in node.get('options', ()):
                            if option['target'] == f"shaders.{shader['id']}.program":
                                choices.extend(option['values'])
                        for identity in choices:
                            fields = typed_fields if identity in typed_programs else word_fields
                            if not fields:
                                continue
                            declarations[identity] = _merge_declarations(
                                declarations.get(identity, fields), fields) or []
    return declarations


def requests_named_resources(program, snapshot):
    """Recognize the authored Resources parameter; retain explicit legacy manifest choices."""
    if 'graph_resources' in program:
        return program['graph_resources']
    if not ((program['stage'] in ('compute', 'ray_generation') and program['output'] == 'Radiance') or
            (program['stage'] in ('miss', 'closest_hit') and program['output'] == 'ScenePayload')):
        return False
    source = program.get('language_source', program['source'])
    text = snapshot.load(source).decode('utf-8')
    text = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"', ' ', text, flags=re.S)
    function = re.escape(program['function'])
    return re.search(rf'\b{function}\s*\([^()]*\b{function}Resources\s+[A-Za-z_]\w*\s*\)', text) is not None


def link_persistent_structs(plans, programs, snapshot, build, closures=None, *, pending_resources=None):
    """Resolve named shader arguments from pass-local port declarations."""
    variants, signatures, ambiguous_pending = {}, {}, set()
    for plan in plans:
        instances = {context['instance']: context for context in plan['activity']}
        for operation in plan['passes']:
            if operation['kind'] != 'RayTracing':
                continue
            resources = plan['resources']
            pipeline = operation['pipeline']
            variant = build.ray.get_callback_variant(pipeline)
            program_id = variant[0]
            program = programs.get(program_id, {})
            is_named = bool(program) and requests_named_resources(program, snapshot)
            external_uses = operation.get('external_inputs', ())
            external_ports = {use['port'] for use in external_uses}
            ports = [port for port in pipeline['inputs'] if port['type'] == 'Buffer' and
                     port['id'] not in external_ports]
            source_is_lusl = program.get('language_source', program.get('source', '')).endswith('.lusl')
            uses_legacy_word_binding = program.get('graph_resources', False) and not source_is_lusl
            fields = []
            for use in (*operation.get('persistent_buffers', ()), *external_uses):
                record = resources[use['resource']].get('shader_struct')
                is_writable = use.get('output_version') is not None
                if not (is_writable or is_named) and pending_resources is None:
                    function = program.get('function', 'ShaderMain')
                    raise build.ToolingError(
                        'RenderGraphBuildShaderInterface',
                        f"{operation['id']}: use Shader API → Add Resource Access for '{program_id}', or "
                        f'add a final {function}Resources resources parameter for the read-only Buffer port.',
                        location={'source': program.get('source', ''), 'program': program_id, 'line': 1,
                                  'column': 1, 'repair': 'add_buffer_access'})
                if record is not None and program:
                    source = record['source']
                    if is_native_record(record):
                        build.require(is_named or pending_resources is not None, 'ShaderInterface', operation['id'],
                                      'use Shader API → Add Resource Access for the native structured Buffer')
                        build.require(source not in snapshot.inline_buffer_sources, 'ShaderInterface', operation['id'],
                                      'select a shared .luslh or .slang declaration for a native structured Buffer')
                    if is_named and source_is_lusl and source in snapshot.inline_buffer_sources:
                        instance, node = use['resource'].rsplit('/', 1)
                        context = instances[instance]
                        raise build.ToolingError(
                            'RenderGraphBuildShaderInterface',
                            f"{use['resource']}: LUSL named Buffer fields need a shared .luslh or .slang declaration "
                            f"for '{record['type']}'. Select that declaration in Buffer sizing.",
                            location={'source': context['source'], 'configuration': context['configuration'],
                                      'node': node, 'field': 'shader_struct'})
                    if (closures is not None and pending_resources is None and not is_named and
                            source not in snapshot.inline_buffer_sources and
                            source not in snapshot.buffer_layout_sources and source not in closures[program_id]):
                        raise build.ToolingError(
                            'RenderGraphBuildShaderInterface',
                            f"{use['resource']}: in '{program_id}', use Source → Insert Shared Include or "
                            f"add a quoted #include for shared file '{source}' relative to the program source.",
                            location={'source': program['source'], 'program': program_id, 'line': 1, 'column': 1})
                    build.name(record['type'], 'buffer struct type')
                if is_named or (pending_resources is not None and program.get('output') == 'Radiance'):
                    port = use['port'] if 'port' in use else ports[use['slot']]['id']
                    field = port[0].upper() + port[1:]
                    build.name(field, f"shader member for Buffer port '{port}'")
                    build.require(all(previous['field'] != field for previous in fields),
                                  'ShaderInterface', operation['id'],
                                  f"Buffer ports map to the same shader member '{field}'. Rename one port.")
                    fields.append({'field': field, 'slot': use.get('binding_slot', use['slot']), 'record': record,
                                   'writable': is_writable,
                                   'word_view': record is None and (not is_writable or not uses_legacy_word_binding)})
            textures = operation.get('storage_textures', ())
            if textures and not is_named and pending_resources is None:
                function = program.get('function', 'ShaderMain')
                raise build.ToolingError(
                    'RenderGraphBuildShaderInterface',
                    f"{operation['id']}: add a final {function}Resources resources parameter to access named textures.",
                    location={'source': program.get('source', ''), 'program': program_id, 'line': 1,
                              'column': 1, 'repair': 'add_buffer_access'})
            sampled = operation.get('sampled_textures', ())
            if len(sampled) > 1 and not is_named and pending_resources is None:
                function = program.get('function', 'ShaderMain')
                raise build.ToolingError(
                    'RenderGraphBuildShaderInterface',
                    f"{operation['id']}: add a final {function}Resources resources parameter to read each sampled texture by port name.",
                    location={'source': program.get('source', ''), 'program': program_id, 'line': 1,
                              'column': 1, 'repair': 'add_buffer_access'})
            texture_groups = ((textures, True), (sampled if is_named or pending_resources is not None else (), False))
            for group, is_writable in texture_groups:
                for slot, use in enumerate(group):
                    port = use['port']
                    field = port[0].upper() + port[1:]
                    build.name(field, f"shader member for texture port '{port}'")
                    build.require(all(previous['field'] != field for previous in fields),
                                  'ShaderInterface', operation['id'],
                                  f"Resource ports map to the same shader member '{field}'. Rename one port.")
                    fields.append({'field': field, 'slot': slot, 'record': None, 'writable': is_writable,
                                   'texture': True, 'texture_view': source_is_lusl})
            ordered = sorted(fields, key=lambda field: field['field'])
            if not is_named:
                if pending_resources is not None and program_id not in ambiguous_pending:
                    previous = pending_resources.setdefault(program_id, ordered)
                    if previous != ordered:
                        ambiguous_pending.add(program_id)
                        del pending_resources[program_id]
                continue
            signature = [(field['field'], field['writable'], field.get('texture', False), field['record'] and
                          (field['record']['source'], field['record']['type'], field['record'].get('access'),
                           is_external_input(field['record']))) for field in ordered]
            key = (program['source'], program['function'])
            build.require(signatures.setdefault(key, signature) == signature,
                          'ShaderInterface', operation['id'],
                          'reused shader function has different named resource fields; use matching ports or another function')
            build.require(variants.setdefault(variant, ordered) == ordered, 'ShaderInterface', operation['id'],
                          'reused callback variant has different resource slots or capacities; use matching ports or another program')
    return variants


def record_view_name(field):
    if field.get('texture'):
        if field.get('texture_view'):
            return WRITABLE_TEXTURE_VIEW if field['writable'] else READ_ONLY_TEXTURE_VIEW
        return 'RWTexture2D<float4>' if field['writable'] else 'Texture2D<float4>'
    record = field['record']
    if record is None:
        if not field.get('word_view'):
            return 'RWStructuredBuffer<uint4>'
        return 'Graph' + ('Writable' if field['writable'] else 'ReadOnly') + 'BufferWordsView'
    if is_native_record(record):
        return f"{'RW' if field['writable'] else ''}StructuredBuffer<{record['type']}>"
    if is_external_input(record):
        return EXTERNAL_VIEW_PREFIX + record['type'] + 'View'
    return 'Graph' + ('Writable' if field['writable'] else 'ReadOnly') + record['type'] + 'View'


def emit_record_layout(shape, expression, address, loads, stores, depth, build, view):
    """Generate scalar accesses at the reflected offsets, including fixed arrays."""
    kind = shape['kind']
    if kind == 'struct':
        for field in shape['fields']:
            offset = field.get('binding', {}).get('offset')
            build.require(type(offset) is int and offset >= 0 and offset % 4 == 0, 'ShaderInterface', view,
                          'named Buffer fields need word-aligned storage offsets')
            emit_record_layout(field['type'], expression + '.' + field['name'], f'{address} + {offset // 4}u',
                               loads, stores, depth, build, view)
        return
    if kind == 'array':
        index = f'element{depth}'
        count = shape['elementCount']
        stride = shape.get('uniformStride')
        build.require(type(count) is int and count > 0 and type(stride) is int and stride > 0 and stride % 4 == 0,
                      'ShaderInterface', view,
                      'named Buffer arrays need fixed capacity and word-aligned elements')
        loop = f'for (uint {index} = 0; {index} < {count}u; ++{index}) {{'
        loads.append(loop)
        stores.append(loop)
        emit_record_layout(shape['elementType'], f'{expression}[{index}]', f'{address} + {index} * {stride // 4}u',
                           loads, stores, depth + 1, build, view)
        loads.append('}')
        stores.append('}')
        return
    scalar = (shape['elementType'] if kind == 'vector' else shape).get('scalarType')
    cast = {'float32': 'asfloat', 'int32': 'asint', 'uint32': 'asuint'}.get(scalar)
    build.require(kind in ('scalar', 'vector') and cast is not None, 'ShaderInterface', view,
                  'named Buffer record fields must use 32-bit float, int, uint, vectors, structs or fixed arrays')
    for component in range(shape['elementCount'] if kind == 'vector' else 1):
        field = f'{expression}[{component}]' if kind == 'vector' else expression
        word = f'({address} + {component}u)'
        bound = f'Words[{word} / 4u][{word} % 4u]'
        loads.append(f'{field} = {cast}({bound});')
        stores.append(f'{bound} = asuint({field});')


def record_view_argument(field):
    if field.get('texture'):
        slot = field['slot']
        handle = f'GraphWritableTexture{slot}' if field['writable'] else sampled_texture_name(slot)
        return f'{record_view_name(field)}({handle})' if field.get('texture_view') else handle
    handle = (external_input_name(field['slot']) if is_external_input(field['record']) else
              f'LudusPrivateGraphBuffer{field["slot"]}')
    if is_native_record(field['record']):
        return handle
    if field['record']:
        return f'{record_view_name(field)}({handle}, {field["record"]["count"]}u)'
    return f'{record_view_name(field)}({handle})' if field.get('word_view') else handle


def collect_record_views(contracts, build):
    views = {}
    for fields in contracts:
        for field in fields:
            record = field['record']
            if record is None or is_native_record(record):
                continue
            view = record_view_name(field)
            key = (record['source'], record['type'], field['writable'])
            build.require(views.setdefault(view, key) == key, 'ShaderInterface', view,
                          'use one shared declaration per Buffer record type')
    return views


def collect_native_records(contracts, build):
    """One native declaration per physical slot in a linked shader artifact."""
    records = {}
    for fields in contracts:
        for field in fields:
            record = field['record']
            if is_native_record(record):
                key = (record['source'], record['type'], field['writable'])
                build.require(records.setdefault(field['slot'], key) == key, 'ShaderInterface', record['type'],
                              'passes sharing an artifact must agree on the native Buffer type and direction')
    return records


def byte_address_condition(stride, target):
    """Guard byte-address storage only for a stage whose target cannot hold the structured element."""
    if target not in STRUCTURED_STRIDE_LIMITS:
        return None
    macro, limit = STRUCTURED_STRIDE_LIMITS[target]
    return f'defined({macro})' if stride > limit else None


def native_record_declaration(type_name, is_writable, name, suffix=''):
    """A native record buffer: structured, or byte-address storage where BYTE_ADDRESS_MACRO is defined."""
    access = 'RW' if is_writable else ''
    return (f'#if defined({BYTE_ADDRESS_MACRO})\n{access}ByteAddressBuffer {name}{suffix};\n'
            f'#else\n{access}StructuredBuffer<{type_name}> {name}{suffix};\n#endif\n')


def _record_value_type(shape):
    kind = shape.get('kind')
    if kind == 'struct':
        return shape['name']
    if kind == 'array':
        return f"Array<{_record_value_type(shape['elementType'])}, {shape['elementCount']}>"
    scalar = RECORD_SCALARS[(shape['elementType'] if kind == 'vector' else shape)['scalarType']][0]
    return scalar if kind == 'scalar' else f"{scalar}{shape['elementCount']}"


def _record_value_stride(shape, structs):
    kind = shape.get('kind')
    if kind == 'struct':
        return structs[shape['name']][0]
    if kind == 'array':
        return shape['elementCount'] * _record_value_stride(shape['elementType'], structs)
    width = shape['elementCount'] if kind == 'vector' else 1
    return VECTOR3_STRIDE if width == 3 else WORD_BYTES * width


def _collect_record_structs(shape, stride, structs, build, where):
    """Map each struct name in `shape` to (stride, shape), checking each fixed array's element stride."""
    kind = shape.get('kind')
    if kind == 'struct':
        name = shape.get('name')
        build.require(type(name) is str and re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', name) is not None and
                      structs.setdefault(name, (stride, shape))[0] == stride, 'ShaderInterface', where,
                      'byte-address record structs need one global name and one size; '
                      'declare each nested struct once at file scope')
        for field in shape['fields']:
            size = field.get('binding', {}).get('size')
            offset = field.get('binding', {}).get('offset')
            build.require(type(offset) is int and offset % WORD_BYTES == 0 and
                          re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', field.get('name', '')) is not None,
                          'ShaderInterface', where, 'byte-address record fields need word-aligned offsets')
            _collect_record_structs(field['type'], size, structs, build, where)
        return
    if kind == 'array':
        element = shape.get('elementType', {})
        element_stride = shape.get('uniformStride')
        _collect_record_structs(element, element_stride, structs, build, where)
        build.require(type(shape.get('elementCount')) is int and shape['elementCount'] > 0 and
                      element_stride == _record_value_stride(element, structs), 'ShaderInterface', where,
                      f'a fixed array of {_record_value_type(element)} has a {element_stride}-byte element stride; '
                      'byte-address records need the element size rounded to its alignment')
        return
    scalar = (shape.get('elementType', {}) if kind == 'vector' else shape).get('scalarType')
    build.require(kind in ('scalar', 'vector') and scalar in RECORD_SCALARS and
                  (kind == 'scalar' or shape.get('elementCount') in (2, 3, 4)), 'ShaderInterface', where,
                  'byte-address record fields must use 32-bit float, int, uint, vectors, structs or fixed arrays')


def _record_value_extension(type_name, stride, loads, store):
    return (f'extension {type_name} : _luslIRecordValue\n{{\n'
            f'    static const uint _luslStride = {stride};\n' + loads +
            f'    static void _luslStore(RWByteAddressBuffer bytes, uint address, {type_name} value) {{ {store} }}\n'
            '}\n')


def byte_address_record_definitions(type_name, stride, shape, build):
    """Slang definitions behind the `_lusl` record references that luslc's byte-address lowering emits.

    The offsets and strides come from the authoritative (SPIR-V std430) record layout, so a record written
    through byte-address storage on one target holds the same bytes as the structured record on another.
    Scalars and vectors load and store whole 32-bit words (`Load` to `Load4`), which every DXIL shader
    model accepts. See "Byte-address records" in docs/modules/tooling/shader-language.md.
    """
    structs = {}
    _collect_record_structs(shape, stride, structs, build, type_name)
    build.require(shape.get('name') == type_name, 'ShaderInterface', type_name,
                  'the reflected native record differs from the selected Buffer type')
    text = ('interface _luslIRecordValue\n{\n    static const uint _luslStride;\n'
            '    static This _luslLoad(ByteAddressBuffer bytes, uint address);\n'
            '    static This _luslLoad(RWByteAddressBuffer bytes, uint address);\n'
            '    static void _luslStore(RWByteAddressBuffer bytes, uint address, This value);\n}\n')
    for scalar, cast in RECORD_SCALARS.values():
        for width, suffix in enumerate(LOAD_SUFFIXES, 1):
            value = scalar if width == 1 else f'{scalar}{width}'
            loads = ''.join(f'    static {value} _luslLoad({access}ByteAddressBuffer bytes, uint address) '
                            f'{{ return {cast}(bytes.Load{suffix}(address)); }}\n' for access in ('', 'RW'))
            text += _record_value_extension(value, VECTOR3_STRIDE if width == 3 else WORD_BYTES * width, loads,
                                            f'bytes.Store{suffix}(address, asuint(value));')
    text += ('extension<T : _luslIRecordValue, let N : int> Array<T, N> : _luslIRecordValue\n{\n'
             '    static const uint _luslStride = uint(N) * T._luslStride;\n')
    for access in ('', 'RW'):
        text += (f'    static Array<T, N> _luslLoad({access}ByteAddressBuffer bytes, uint address)\n    {{\n'
                 '        T values[N];\n'
                 '        for (int i = 0; i < N; ++i) { values[i] = T._luslLoad(bytes, address + uint(i) * T._luslStride); }\n'
                 '        return values;\n    }\n')
    text += ('    static void _luslStore(RWByteAddressBuffer bytes, uint address, Array<T, N> value)\n    {\n'
             '        for (int i = 0; i < N; ++i) { T._luslStore(bytes, address + uint(i) * T._luslStride, value[i]); }\n'
             '    }\n}\n')
    # Nested structs first: an extension names the extensions of its field types.
    for name, (struct_stride, struct_shape) in reversed(list(structs.items())):
        fields = [(field['name'], field['binding']['offset'], _record_value_type(field['type']))
                  for field in struct_shape['fields']]
        constants = ''.join(f'    static const uint _luslOffset_{field} = {offset};\n' for field, offset, _ in fields)
        if name == type_name:
            # An index past the largest allocation clamps to it before multiplying, so the address cannot wrap.
            constants += f'    static const uint _luslRecordLimit = {build.ray.MAX_BUFFER_BYTES // struct_stride};\n'
        loads = constants + ''.join(
            f'    static {name} _luslLoad({access}ByteAddressBuffer bytes, uint address)\n    {{\n'
            f'        {name} value;\n' +
            ''.join(f'        value.{field} = {value}._luslLoad(bytes, address + {offset});\n'
                    for field, offset, value in fields) +
            '        return value;\n    }\n' for access in ('', 'RW'))
        store = ' '.join(f'{value}._luslStore(bytes, address + {offset}, value.{field});'
                         for field, offset, value in fields)
        text += _record_value_extension(name, struct_stride, loads, store)
    for access, setter in (('RW', '        [nonmutating] set { T._luslStore(Bytes, Address, newValue); }\n'),
                           ('', '')):
        reference = '_luslRecordReference' if access else '_luslReadOnlyRecordReference'
        text += (f'struct {reference}<T : _luslIRecordValue>\n{{\n    {access}ByteAddressBuffer Bytes;\n'
                 '    uint Address;\n'
                 f'    __init({access}ByteAddressBuffer bytes, uint address) {{ Bytes = bytes; Address = address; }}\n'
                 '    property T Value\n    {\n        get { return T._luslLoad(Bytes, Address); }\n' + setter +
                 '    }\n}\n')
    return text


def define_record_storage(program, layouts, build, target):
    """Select byte-address storage for each native record that a target cannot hold as a structured element."""
    wrapper = program['ray_wrapper']
    build.require(wrapper.count(RECORD_STORAGE_MARKER) == 1, 'ShaderInterface', program['id'],
                  'linked shader is missing its native record storage declarations')
    block = ''
    records = {}
    for (source, type_name, _) in program['native_graph_records'].values():
        records[type_name] = layouts[(source, type_name)]
    conditions = {byte_address_condition(stride, target) for stride, _ in records.values()} - {None}
    if conditions:
        build.require(len(records) == 1 and len(conditions) == 1, 'Capability', program['id'],
                      'byte-address storage holds one native record type per linked shader')
        slang_sources = program.get('native_record_slang_sources', [])
        build.require(not slang_sources, 'Capability', slang_sources[0] if slang_sources else program['id'],
                      'Direct3D 12 holds a native record larger than 2,048 bytes in byte-address storage, '
                      'which only LUSL callbacks can address. Write the callbacks that use it in LUSL, or set the '
                      "Buffer's access to Packed words.")
        (type_name, (stride, shape)), = records.items()
        block = (f'#if {conditions.pop()}\n#define {BYTE_ADDRESS_MACRO} 1\n#endif\n'
                 f'#if defined({BYTE_ADDRESS_MACRO})\n' +
                 byte_address_record_definitions(type_name, stride, shape, build) + '#endif\n')
    return wrapper.replace(RECORD_STORAGE_MARKER, block, 1)


def map_native_layout_error(output, program, target, snapshot):
    """Resolve the rejected shader binding to its authored Buffer declaration."""
    match = NATIVE_LAYOUT_ERROR.search(output)
    if match is None:
        return None
    binding = int(match[1])
    record = program.get('native_graph_records', {}).get(binding - FIRST_SLOT)
    if record is None:
        return None
    source, type_name, _ = record
    text = snapshot.files[source].decode('utf-8', errors='replace')
    code = re.sub(r'/\*.*?\*/|//[^\n]*', lambda comment: ' ' + '\n' * comment[0].count('\n'), text, flags=re.S)
    declarations = list(re.finditer(rf'\bstruct\s+{re.escape(type_name)}\s*\{{', code))
    line = code.count('\n', 0, declarations[0].start()) + 1 if len(declarations) == 1 else 1
    target_name = {'metal': 'Metal', 'spirv': 'Vulkan', 'wgsl': 'WebGPU', 'dxil': 'Direct3D 12'}.get(target, target)
    return {'severity': 'error', 'message': f'{target_name} native structured buffer. {match[2]}',
            'program': program['id'], 'target': target, 'location': {'source': source, 'line': line}}


def qualify_record_type(source, type_name, namespaces):
    namespace = namespaces.get(source)
    return f'{namespace}::{type_name}' if namespace is not None else type_name


def record_array_fields(shape):
    """Select direct fixed arrays whose elements can be passed as records."""
    return [field for field in shape['fields']
            if field['type']['kind'] == 'array' and field['type']['elementType']['kind'] == 'struct']


def record_array_methods(shape, stride, is_writable, build, view, *, is_external=False):
    """Use the reflected array offset and stride to access one element."""
    methods = []
    for field in record_array_fields(shape):
        array = field['type']
        element = array['elementType']
        type_name = element['name']
        name = field['name']
        offset = field['binding']['offset']
        element_stride = array['uniformStride']
        header = f' + {EXTERNAL_HEADER_WORDS * 4}u' if is_external else ''
        address = f'(recordIndex * {stride // 4}u + {offset // 4}u + elementIndex * {element_stride // 4}u{header})'
        loads, stores = [], []
        emit_record_layout(element, 'element', address, loads, stores, 0, build, view)
        parameters = 'uint recordIndex, uint elementIndex'
        body = f'{type_name} element; {" ".join(loads)} return element;'
        if is_external:
            body = (f'{type_name} element = ({type_name})0; if (recordIndex < GetActiveCount() && '
                    f'elementIndex < {array["elementCount"]}u) {{ {" ".join(loads)} }} return element;')
        methods.append(f'{type_name} Load{name}({parameters}) {{ {body} }}')
        if is_writable:
            methods.append(f'void Store{name}({parameters}, {type_name} element) {{ {" ".join(stores)} }}')
    return '\n    '.join(methods)


def is_external_view(view):
    return view.startswith(EXTERNAL_VIEW_PREFIX)


def external_view_definition(view, type_name, *, stride=0, loads=None, array_methods=''):
    """A read-only view over one publication: a uint4 header with the active count, then the packed records.

    Every load compares its index with the active count, so stale records behind it stay unreachable and a load beyond
    it returns a zero record. The count clamps to the declared capacity before use.
    """
    load = ' '.join(loads) if loads is not None else ''
    array_access = f'\n    {array_methods}' if array_methods else ''
    return f"""
struct {view}
{{
    private StructuredBuffer<uint4> Words;
    private uint Count;
    __init(StructuredBuffer<uint4> words, uint count) {{ Words = words; Count = count; }}
    uint GetCount() {{ return Count; }}
    bool HasProvider() {{ return (Words[0].z | Words[0].w) != 0u; }}
    uint GetActiveCount() {{ return min(Words[0].x, Count); }}
    uint GetByteSize() {{ return Count * {stride}u; }}
    uint LoadWord(uint byteOffset)
    {{
        if (byteOffset >= GetActiveCount() * {stride}u) return 0u;
        return Words[byteOffset / 16u + {EXTERNAL_HEADER_WORDS}u][byteOffset % 16u / 4u];
    }}
    {type_name} Load(uint index)
    {{
        {type_name} record = ({type_name})0;
        if (index < GetActiveCount()) {{ {load} }}
        return record;
    }}{array_access}
    __subscript(uint index) -> {type_name}
    {{
        get {{ return Load(index); }}
    }}
}};
"""


def record_view_definition(view, type_name, is_writable, *, stride=0, loads=None, stores=None, array_methods=''):
    """Describe the view for source assistance, or define it for an executable build."""
    if is_external_view(view):
        return external_view_definition(view, type_name, stride=stride, loads=loads, array_methods=array_methods)
    getter = f'{type_name} record; {" ".join(loads)} return record;' if loads is not None else f'return ({type_name})0;'
    store = f'void Store(uint index, {type_name} record) {{ {" ".join(stores or [])} }}' if is_writable else ''
    setter = 'set { Store(index, newValue); }' if is_writable else ''
    assistance = ('// Layout-dependent accessors are placeholders in this editor context.\n'
                  '// Builds generate them from reflection.\n') if loads is None else ''
    word_address = 'Words[byteOffset / sizeof(uint4)][byteOffset % sizeof(uint4) / sizeof(uint)]'
    store_word = f'void StoreWord(uint byteOffset, uint word) {{ {word_address} = word; }}' if is_writable else ''
    array_access = f'\n    {array_methods}' if array_methods else ''
    return f"""
{assistance}struct {view}
{{
    private RWStructuredBuffer<uint4> Words;
    private uint Count;
    __init(RWStructuredBuffer<uint4> words, uint count) {{ Words = words; Count = count; }}
    uint GetCount() {{ return Count; }}
    uint GetByteSize() {{ return Count * {stride}u; }}
    uint LoadWord(uint byteOffset) {{ return {word_address}; }}
    {store_word}
    {type_name} Load(uint index) {{ {getter} }}
    {store}{array_access}
    __subscript(uint index) -> {type_name}
    {{
        get {{ return Load(index); }}
        {setter}
    }}
}};
"""


def texture_view_definition(is_writable):
    """Keep texture storage behind an extern Slang type in LuSL resource structs."""
    view = WRITABLE_TEXTURE_VIEW if is_writable else READ_ONLY_TEXTURE_VIEW
    texture = 'RWTexture2D<float4>' if is_writable else 'Texture2D<float4>'
    load = 'Texture[positionPixel]' if is_writable else 'Texture.Load(int3(positionPixel, 0))'
    store = '    void Store(uint2 positionPixel, float4 value) { Texture[positionPixel] = value; }\n' if is_writable else ''
    return f"""
struct {view}
{{
    private {texture} Texture;
    __init({texture} texture) {{ Texture = texture; }}
    uint2 GetDimensions() {{ uint width; uint height; Texture.GetDimensions(width, height); return uint2(width, height); }}
    float4 Load(uint2 positionPixel) {{ return {load}; }}
{store}}};
"""


def word_view_definitions(contracts):
    """Raw Buffer views take their capacity from the bound allocation at runtime."""
    variants = {field['writable']: record_view_name(field) for fields in contracts for field in fields
                if field.get('word_view')}
    return ''.join(f"""
struct {view}
{{
    {'' if writable else 'private '}RWStructuredBuffer<uint4> Words;
    __init(RWStructuredBuffer<uint4> words) {{ Words = words; }}
    uint GetCount() {{ uint count; uint stride; Words.GetDimensions(count, stride); return count; }}
    uint4 Load(uint index) {{ return Words[index]; }}
    {'void Store(uint index, uint4 record) { Words[index] = record; }' if writable else ''}
    __subscript(uint index) -> uint4
    {{
        get {{ return Load(index); }}
        {'set { Store(index, newValue); }' if writable else ''}
    }}
}};
""" for writable, view in sorted(variants.items()))


def define_record_views(program, layouts, build, *, lusl_record_layouts):
    wrapper = program['ray_wrapper']
    for view, (source, type_name, is_writable) in program['named_record_views'].items():
        key = (source, type_name)
        stride, shape = layouts[key]
        is_external = is_external_view(view)
        type_name = qualify_record_type(source, type_name, program.get('buffer_layout_namespaces', {}))
        build.require(stride % 4 == 0, 'ShaderInterface', view, 'named Buffer record stride must be word-aligned')
        header = f' + {EXTERNAL_HEADER_WORDS * 4}u' if is_external else ''
        address = f'(index * {stride // 4}u{header})'
        loads, stores = [], []
        emit_record_layout(shape, 'record', address, loads, stores, 0, build, view)
        # The LUSL interface has already validated the shared element names.
        array_methods = (record_array_methods(shape, stride, is_writable, build, view, is_external=is_external)
                         if key in lusl_record_layouts else '')
        # A reflected scalar is accessed as one scalar on both native targets, even
        # when adjacent records share one uint4. Padding remains untouched.
        declaration = record_view_definition(view, type_name, is_writable)
        build.require(wrapper.count(declaration) == 1, 'ShaderInterface', view,
                      'linked shader is missing its generated Buffer view declaration')
        wrapper = wrapper.replace(declaration,
                                  record_view_definition(view, type_name, is_writable, stride=stride,
                                                         loads=loads, stores=stores, array_methods=array_methods), 1)
    return wrapper


def world_record_fields(shape, stride, build, where):
    """Project the very same storage probe used by define_record_views, never a host struct."""
    fields = []
    for member in shape.get('fields', ()):
        kind = member['type']
        scalar = kind.get('elementType', {}) if kind['kind'] == 'vector' else kind
        fields.append({'name': member['name'], 'offset': member.get('binding', {}).get('offset'),
                       'scalar': scalar.get('scalarType') if scalar.get('kind') == 'scalar' else None,
                       'lanes': kind['elementCount'] if kind['kind'] == 'vector' else 1})
    validate_world_fields(fields, stride, build, where)
    return fields


def validate_world_fields(fields, stride, build, where):
    """Check reflected input and saved metadata before publishing a package or generating C++."""
    limit = build.graph.endpoints.MAX_FIELDS
    build.require(type(fields) is list and 0 < len(fields) <= limit and type(stride) is int and stride > 0,
                  'ShaderInterface', where, f'Select a sized World Data struct with 1 to {limit} fields.')
    end, names = 0, set()
    for field in fields:
        name, offset, lanes = field['name'], field['offset'], field['lanes']
        build.require(type(name) is str and build.NAME.fullmatch(name) and name not in names,
                      'ShaderInterface', where, 'Give each World Data field a unique identifier.')
        names.add(name)
        build.require(field['scalar'] in RECORD_SCALARS and type(lanes) is int and 1 <= lanes <= 4,
                      'ShaderInterface', where, f'{name}: select a float32, int32 or uint32 scalar or vector.')
        alignment = VECTOR3_STRIDE if lanes == 3 else lanes * WORD_BYTES
        build.require(type(offset) is int and end <= offset and offset % alignment == stride % alignment == 0
                      and offset + lanes * WORD_BYTES <= stride, 'ShaderInterface', where,
                      f'{name}: rebuild the shared header. Expected aligned, disjoint fields inside the stride.')
        end = offset + lanes * WORD_BYTES


def external_record_key(declaration, type_name, stride, fields, target, build):
    """Return the layout digest that a published snapshot and a graph compare for one shader target.

    A publication serves every graph that reads the record, so the key names neither the graph's resource nor the
    package path of the declaration. The host compares capacity separately.
    """
    return build.identity({'target': target, 'external_input': declaration, 'type': type_name, 'stride': stride,
                           'fields': fields})


def size_persistent_structs(plans, snapshot, stage, compiler, cancel, build, programs, closures, schemas):
    """Use the same SPIR-V storage layout that the ordered Metal/Vulkan shaders use."""
    records, layouts = dict(snapshot.buffer_record_layouts), []
    for plan in plans:
        instances = {context['instance']: context for context in plan['activity']}
        for identity, resource in plan['resources'].items():
            record = resource.get('shader_struct')
            if record is None:
                continue
            source, type_name = record['source'], record['type']
            key = (source, type_name)
            if key not in records:
                directory = stage / ('buffer-layout-' + str(len(records)))
                if source in snapshot.inline_buffer_sources:
                    records[key] = reflect_inline_record(
                        source, type_name, snapshot, directory, compiler, cancel, build, programs, closures, schemas)
                else:
                    records[key] = reflect_record(source, type_name, snapshot, directory, compiler, cancel, build)
            stride, shape = records[key]
            bytes_total = stride * record['count']
            word_bytes = build.ray.BUFFER_WORD_BYTES
            capacity = ((bytes_total + word_bytes - 1) // word_bytes) * word_bytes
            header_bytes = EXTERNAL_HEADER_WORDS * word_bytes if is_external_input(record) else 0
            build.require(0 < capacity <= build.ray.MAX_BUFFER_BYTES - header_bytes, 'Capacity', identity,
                          f'{record["count"]} × {stride} bytes exceeds the persistent buffer limit. '
                          'Reduce the element capacity or the shader struct size.')
            resource['extent'][0] = capacity
            resource['shader_struct'] = {**record, 'stride': stride}
            if record.get('world_data'):
                resource['world_fields'] = world_record_fields(shape, stride, build, identity)
            prefix, node = identity.rsplit('/', 1)
            context = instances[prefix]
            layouts.append({'node': node, 'graph': context['source'], 'configuration': context['configuration'],
                            'stride': stride, 'bytes': capacity})
    return layouts, records


def resolve_record_layouts(plans, snapshot, stage, compiler, cancel, build, programs, closures, schemas):
    """Reflect every Buffer record of the plans and complete the linked programs that use them.

    Linked wrappers hold placeholder record accessors that load zeros and store nothing until this step. Every
    builder, GPU or CPU, must run it before it compiles a stage. Both then address the same packed record bytes.
    """
    layouts, records = size_persistent_structs(plans, snapshot, stage, compiler, cancel, build, programs, closures,
                                               schemas)
    for program in programs.values():
        if program.get('named_record_views'):
            program['ray_wrapper'] = define_record_views(
                program, records, build, lusl_record_layouts=snapshot.buffer_record_layouts)
        if program.get('native_graph_records'):
            program['native_graph_layouts'] = {
                FIRST_SLOT + slot: (records[(source, kind)], is_writable)
                for slot, (source, kind, is_writable) in program['native_graph_records'].items()}
    return layouts, records


def reflect_inline_record(source, type_name, snapshot, directory, compiler, cancel, build, programs, closures, schemas):
    """Probe positional records in the same namespaces and shader context as the linked passes."""
    contexts = [(identity, program, program['buffer_layout_namespaces'][source])
                for identity, program in programs.items()
                if source in program.get('buffer_layout_namespaces', {}) and not program.get('native_ray_pipeline')]
    build.require(contexts, 'ShaderInterface', f'{source}::{type_name}',
                  'select a record in an ordered shader used by this graph or use a shared .luslh or .slang declaration')
    layout = None
    for index, (identity, program, namespace) in enumerate(contexts):
        work = directory / str(index)
        authored = work / 'source'
        closure = closures[identity]
        compiled = build.stage_shader_sources(authored, closure, snapshot, program.get('source_overrides', {}), identity)
        wrapper = authored / 'wrapper.slang'
        wrapper.write_text(build.shader_source(program, schemas) + layout_probe(f'{namespace}::{type_name}'),
                           encoding='utf-8')
        candidate = reflect_probe(source, type_name, closure, authored, wrapper, work, compiler, cancel, build,
                                  program=program, compiled=compiled)
        build.require(layout is None or layout == candidate, 'ShaderInterface', f'{source}::{type_name}',
                      'the record layout differs across ordered shader contexts; use one shared declaration')
        layout = candidate
    return layout


def layout_probe(type_name):
    # Thanks to the Slang team, Using the Reflection API (Types and Layouts),
    # https://shader-slang.org/slang/user-guide/reflection.html.
    # The fixed array captures the storage stride, including tail alignment.
    return (
        f'\nstruct LudusLayoutProbe {{ {type_name} Elements[2]; }};\n'
        'RWStructuredBuffer<LudusLayoutProbe> LudusLayoutRecords;\n'
        'RWStructuredBuffer<uint2> LudusLayoutResult;\n'
        '[numthreads(1, 1, 1)]\n'
        'void LudusLayoutMain()\n'
        '{ uint count; uint stride; LudusLayoutRecords.GetDimensions(count, stride);\n'
        '  LudusLayoutResult[0] = uint2(count, stride); }\n')


def storage_shape(shape):
    """Compare target storage recursively without reflection-only IDs and annotations."""
    kind = shape.get('kind')
    if kind == 'struct':
        return kind, [(field['name'], field.get('binding', {}).get('offset'), storage_shape(field['type']))
                      for field in shape['fields']]
    if kind in ('array', 'vector'):
        return (kind, shape.get('elementCount'), shape.get('uniformStride'),
                storage_shape(shape.get('elementType', {})))
    return kind, shape.get('scalarType')


def reflect_record(source, type_name, snapshot, directory, compiler, cancel, build):
    layout_source = snapshot.buffer_layout_sources.get(source, source)
    closure = snapshot.buffer_layout_dependencies.get(source)
    if closure is None:
        closure = snapshot.shader_closure(layout_source)
    authored = directory / 'source'
    build.stage_shader_sources(authored, closure, snapshot, {}, source)
    wrapper = directory / 'layout_probe.slang'
    wrapper.write_text(f'#include "source/{layout_source}"\n' + layout_probe(type_name), encoding='utf-8')
    return reflect_probe(source, type_name, closure, authored, wrapper, directory, compiler, cancel, build)


def reflect_probe(source, type_name, closure, authored, wrapper, directory, compiler, cancel, build,
                  *, program=None, compiled=None):
    reflection = directory / 'reflection.json'
    depfile = directory / 'layout.d'
    command = [str(compiler), str(wrapper), '-target', 'spirv', '-profile', 'spirv_1_3',
               '-entry', 'LudusLayoutMain', '-stage', 'compute', '-o', str(directory / 'layout.spv'),
               '-reflection-json', str(reflection), '-depfile', str(depfile)]
    where = f'{source}::{type_name}'

    def describe_output(message):
        for path in (authored, authored.resolve(), directory, directory.resolve()):
            message = message.replace(str(path) + '/', '')
        return message

    try:
        build.run_stage(command, cancel, describe_output=describe_output, where=where)
    except build.ToolingError as error:
        if error.code == 'RenderGraphBuildShader':
            error.location = {'source': source, 'line': 1, 'column': 1}
            if program is not None:
                output = error.message.removeprefix(where + ': ')
                error.diagnostics = build.map_shader_diagnostics(output, program, 'spirv', closure, compiled)
                error.location = next((item['location'] for item in error.diagnostics
                                       if item['severity'] == 'error' and 'source' in item.get('location', {})),
                                      error.location)
        raise
    build.verify_shader_dependencies(depfile, closure, authored, wrapper, f'{source}::{type_name}')
    data = build.document(build.read(reflection), source)
    parameters = data.get('parameters', [])
    probe = next((parameter['type'] for parameter in parameters if parameter['name'] == 'LudusLayoutRecords'), {})
    fields = probe.get('resultType', {}).get('fields', [])
    array = fields[0]['type'] if fields and fields[0]['name'] == 'Elements' else {}
    element = array.get('elementType', {})
    stride = array.get('uniformStride')
    build.require(element.get('kind') == 'struct' and type(stride) is int and
                  0 < stride <= build.ray.MAX_BUFFER_BYTES,
                  'ShaderInterface', f'{source}::{type_name}',
                  'expected a sized storage struct. Select a struct with value fields that fits the buffer limit.')
    return stride, element


def validate_node(node, where, graph):
    graph._keys(node, ('id', 'kind', 'stride', 'count'), where)
    graph._identifier(node['id'], where)
    graph._require(node['id'] != 'input', 'Schema', where, 'input is reserved')
    graph._integer(node['stride'], 4, MAX_STRIDE, where)
    graph._require(node['stride'] % 4 == 0, 'Schema', where, 'structured stride must be a multiple of four bytes')
    if node['count'] != 'ColorTarget':
        graph._integer(node['count'], 1, MAX_ELEMENTS, where)


def validate_bindings(program, schemas, build):
    build.bounded_list(program['bindings'], MAX_BUFFERS, 'ray storage bindings')
    names, slots = set(), set()
    for binding in program['bindings']:
        build.keys(binding, ('id', 'schema', 'slot', 'access'), 'storage binding')
        build.name(binding['id'], 'storage binding name')
        build.integer(binding['slot'], FIRST_SLOT, FIRST_SLOT + MAX_BUFFERS - 1, 'storage slot')
        build.enum(binding['access'], ('Read', 'ReadWrite'), 'storage access')
        build.require(binding['id'] not in names and binding['slot'] not in slots and binding['id'] not in schemas,
                      'Schema', program['id'], 'duplicate or colliding storage binding')
        build.require(type(binding['schema']) is str and binding['schema'] in schemas and
                      schemas[binding['schema']]['role'] == 'Storage', 'Schema', program['id'],
                      'ray bindings require a Storage schema')
        names.add(binding['id']); slots.add(binding['slot'])


def merge_bindings(selected, build):
    merged = {}
    slots = {}
    for program in selected.values():
        for binding in program['bindings']:
            name, slot = binding['id'], binding['slot']
            build.require(merged.get(name, binding) == binding and slots.get(slot, name) == name,
                          'ShaderInterface', name, 'linked ray functions disagree on storage schema, slot or access')
            merged[name] = binding
            slots[slot] = name
    build.require(len(merged) <= MAX_BUFFERS, 'Capacity', 'ray storage', 'at most two structured buffers are supported')
    return sorted(merged.values(), key=lambda value: value['slot'])


def declarations(bindings, schemas, build):
    lines = []
    for name in sorted({binding['schema'] for binding in bindings}):
        lines += ['struct ' + name, '{']
        lines += ['    ' + build.STORAGE_SHAPES[field['type']][0] + ' ' + field['id'] + ';'
                  for field in schemas[name]['fields']]
        lines += ['};']
    for binding in bindings:
        kind = 'StructuredBuffer' if binding['access'] == 'Read' else 'RWStructuredBuffer'
        lines.append(f'[[vk::binding({binding["slot"]}, 0)]] {kind}<{binding["schema"]}> {binding["id"]};')
    return '\n'.join(lines) + '\n'


def lower_bindings(plan, stages, build):
    operations = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
    uses = operations[0].get('buffers', {}) if operations else {}
    reflected = [program['descriptor']['interface']['entries'] for (role, stage, _), program in stages.items()
                 if role == 'RayTracing' and stage == 'compute']
    if any(entry['name'] == 'LudusPrivateGraphBuffer0' for target in reflected for entry in target):
        build.require(not uses, 'Capability', 'ray storage', 'ordered Buffer storage cannot share the structured job profile')
        return []
    records = []
    for name, use in sorted(uses.items(), key=lambda item: item[0]):
        resource = plan['resources'][use['resource']]
        entries = [next((entry for entry in target if entry['name'] == name), None) for target in reflected]
        expected = 'StorageRead' if use['access'] == 'Read' else 'StorageReadWrite'
        build.require(entries and all(entry and entry['kind'] == expected and entry['size'] == resource['stride']
                                      and FIRST_SLOT <= entry['binding'] < FIRST_SLOT + MAX_BUFFERS for entry in entries),
                      'ShaderInterface', name, 'buffer port name, access or stride differs from shader reflection')
        build.require(len({entry['binding'] for entry in entries}) == 1,
                      'ShaderInterface', name, 'storage slot differs across targets')
        records.append({'Slot': entries[0]['binding'], 'Stride': resource['stride'],
                        'Count': 0 if resource['count'] == 'ColorTarget' else resource['count'],
                        'IsReadOnly': int(use['access'] == 'Read')})
    for target in reflected:
        build.require({entry['name'] for entry in target if FIRST_SLOT <= entry['binding'] < FIRST_SLOT + MAX_BUFFERS} == set(uses),
                      'ShaderInterface', 'ray storage', 'shader storage bindings must match connected Buffer ports exactly')
    return sorted(records, key=lambda value: value['Slot'])
