"""RG1 single-stage adapter at the existing pinned shader-helper boundary.

Thanks to the Slang authors, Using the Reflection API (User Guide),
https://shader-slang.org/slang/user-guide/reflection.html: validate each target's
layout independently. This bounded adapter supports float scalar/vector schemas;
matrices, arrays, textures, storage and ray stages require a separate profile.
"""
import hashlib
import json
from pathlib import Path
import re
import struct

from compile_raster import (DuplicateRasterBinding, glsl_interface, glsl_varyings, raster_interface,
                            share_glsl_fetch_samplers, uniform_shape, wgsl_contract)
from compile_shader import (compact_metal_indentation, dxil_shader_hash, entry, explain_unsupported_float64, reject_metal_float64,
                            reject_metal_raster_double_float, relative_line_directives, restore_metal_noinline, run)


def varying_interface(point, stage):
    """Extract typed stage links, excluding builtin position/depth semantics."""
    def fields(value):
        ty = value.get('type', {})
        if ty.get('kind') == 'struct':
            return [item for child in ty['fields'] for item in fields(child)]
        semantic = value.get('semanticName', '')
        if semantic.startswith('SV_'):
            return []
        binding = value.get('binding', {})
        shape = uniform_shape(ty)
        if binding.get('kind') not in ('varyingInput', 'varyingOutput') or shape not in ('Float32', 'Float2', 'Float3', 'Float4'):
            raise RuntimeError('RG1 stage links require reflected float scalar/vector locations')
        return [{'location': binding['index'], 'type': shape}]
    values = [point.get('result', {})] if stage == 'vertex' else point.get('parameters', [])
    result = [item for value in values if value.get('type', {}).get('kind') != 'void' for item in fields(value)]
    if len({x['location'] for x in result}) != len(result):
        raise RuntimeError('RG1 duplicate stage link location')
    return sorted(result, key=lambda x: x['location'])


def verify_glsl_links(reflected, emitted, stage):
    """Allow optimized-away fragment inputs, preserving typed vertex outputs."""
    provided = {value['location']: value['type'] for value in reflected}
    consumed = {value['location']: value['type'] for value in emitted}
    if (len(provided) != len(reflected) or len(consumed) != len(emitted)
            or any(provided.get(location) != kind for location, kind in consumed.items())
            or (stage == 'vertex' and provided != consumed)):
        raise RuntimeError('RG1 Slang and emitted GLSL stage links differ')
    return emitted


def metal_layouts(code, interface, document, allows_arrays=False):
    """Independently derive emitted scalar/vector Metal uniform struct layouts."""
    for entry_value in interface['entries']:
        if entry_value.get('kind', 'UniformBuffer') != 'UniformBuffer':
            continue
        resource = next(p for p in document['parameters'] if p['name'] == entry_value['name'])
        type_name = resource['type']['elementType'].get('name')
        if type_name is None:
            arguments = re.findall(r'\b(\w+)\s+constant\s*\*\s*\w+\s*\[\[buffer\(' + str(entry_value['binding']) + r'\)\]\]', code)
            if len(arguments) != 1:
                raise RuntimeError('RG1 emitted Metal cbuffer type is missing or ambiguous')
            type_name = arguments[0]
        bodies = re.findall(r'struct\s+' + re.escape(type_name) + r'(?:_\d+)?\s*\{([^}]+)\}', code)
        if len(bodies) != 1:
            raise RuntimeError('RG1 emitted Metal uniform struct is missing or ambiguous')
        offset, alignment, offsets = 0, 1, {}
        for declaration in bodies[0].split(';'):
            if not declaration.strip():
                continue
            field = re.fullmatch(r'\s*(float[234]?)\s+(\w+)\s*', declaration)
            count = 1
            if field is None and allows_arrays:
                array = re.fullmatch(r'\s*array<(float4),\s*int\(([0-9]+)\)>\s+(\w+)\s*', declaration)
                if array:
                    ty, count, emitted = array.groups()
                    count = int(count)
                    if not 0 < count <= 512:
                        raise RuntimeError('Forward Metal array exceeds bounded material ABI')
                else:
                    raise RuntimeError('Forward Metal uniforms require vectors or bounded float4 arrays')
            elif field is None:
                raise RuntimeError('RG1 Metal uniforms require scalar/vector fields')
            else:
                ty, emitted = field.groups()
            width = int(ty[-1]) if ty[-1].isdigit() else 1
            size = 16 if width == 3 else 4 * width
            align = size
            alignment = max(alignment, align)
            offset = (offset + align - 1) // align * align
            stem = re.sub(r'_\d+$', '', emitted)
            if stem in offsets:
                raise RuntimeError('RG1 Metal uniform field is duplicated')
            offsets[stem] = offset
            offset += size * count
        size = (offset + alignment - 1) // alignment * alignment
        if offsets != entry_value['offsets'] or size != entry_value['size']:
            raise RuntimeError('RG1 emitted Metal packing differs from target reflection')


# Renderer-owned World-feature tables of scene_shader.slang, bound at fixed slots.
WORLD_TABLE_NAMES = ('LudusAtmosphereSky', 'LudusAerialPerspective')


def verify_ray_compute_metal(code, interface, requires_native_queries=True):
    """Verify translated compute bindings and the selected native/software traversal profile."""
    scenes = [entry for entry in interface['entries'] if entry['kind'] == 'RayScene']
    if requires_native_queries and (len(scenes) != 1 or 'intersection_query<' not in code):
        raise RuntimeError('Native ray Metal artifact lacks a single TLAS/query interface')
    if not requires_native_queries and (scenes or 'intersection_query<' in code or 'metal_raytracing' in code):
        raise RuntimeError('Software ray Metal artifact must not require native ray traversal')
    for binding in interface['entries']:
        resource = 'texture' if binding['kind'] in ('Texture2D', 'TextureDepth2D', 'StorageTexture2DReadWrite') else 'buffer'
        # Slang reflects a World-feature table (renderer_gpu_preview_layout.h) from the call graph, which records
        # the graph's support; SPIRV-Cross may still drop a read its optimizer proved unreachable. The renderer
        # binding a buffer at an index the kernel never declares is harmless, so only a moved slot fails.
        name = binding.get('name', '')
        if '[[' + resource + '(' + str(binding['binding']) + ')]]' not in code and (
                name not in WORLD_TABLE_NAMES or name in code):
            raise RuntimeError('Ray compute Metal binding differs from target reflection')
    names = re.findall(r'kernel\s+void\s+(\w+)\s*\(', code)
    if len(names) != 1:
        raise RuntimeError('Ray compute Metal artifact requires one compute entry')
    return names[0]


# SPIRV-Cross 1.4.313 emits every helper function behind this line, dropping Slang's [noinline].
METAL_FORCE_INLINE = 'static inline __attribute__((always_inline))'
METAL_NOINLINE = '__attribute__((noinline))'
METAL_RAY_QUERY = 'raytracing::intersection_query<'


def isolate_metal_ray_queries(code):
    """Emit every translated function that declares a Metal intersection query out of line.

    Inlined into a large merged kernel, native ray queries corrupted live state on an Apple M5:
    paths with several surface and visibility queries per invocation returned infinite radiance
    and failure flags without a reason, in pixels that varied between identical runs. The same
    MSL with the query in a noinline function is clean. The renderer's TraceNative and
    TraceNativeVisibility are Slang [noinline] and own each query, so SPIRV-Cross keeps them as
    functions; this restores their noinline. A query declared in the kernel body itself, or in a
    function this cannot recognize, is rejected rather than left inline.
    """
    lines = code.split('\n')
    isolated = 0
    index = 0
    while index < len(lines):
        header = lines[index]
        if header not in (METAL_FORCE_INLINE, METAL_NOINLINE) and not header.startswith('kernel '):
            if METAL_RAY_QUERY in header:
                raise RuntimeError('Native ray query outside a translated function body')
            index += 1
            continue
        # SPIRV-Cross opens and closes each function body with a brace in the first column.
        opening = next((line for line in range(index + 1, len(lines)) if lines[line] == '{'), None)
        closing = next((line for line in range(opening + 1, len(lines)) if lines[line] == '}'), None) if opening else None
        if closing is None:
            raise RuntimeError('Translated Metal function body is not delimited')
        if any(METAL_RAY_QUERY in line for line in lines[opening + 1:closing]):
            if header not in (METAL_FORCE_INLINE, METAL_NOINLINE):
                raise RuntimeError('Native ray query inlined into the Metal kernel; keep TraceNative out of line')
            lines[index] = METAL_NOINLINE
            isolated += 1
        index = closing + 1
    if METAL_RAY_QUERY in code and isolated == 0:
        raise RuntimeError('Native ray Metal artifact has no out-of-line ray query function')
    return '\n'.join(lines)


def name_spirv_dontinline_functions(module):
    """Give every SPIR-V DontInline function a unique name before SPIRV-Cross translates it.

    Slang emits some isolated routines more than once under one name (EvaluateSuffixBsdf,
    StoreFgPhoton) and qualifies merged sources with their module (GraphSource0.TryLoadShadingPoint).
    SPIRV-Cross 1.4.313 then spells copies with matching parameters as Name and Name_1, and keeps
    one shared name for copies that differ, so a translated name cannot identify its function.
    Renaming only the OpName debug strings to LudusNoinline<id>_<name> leaves the module's
    semantics unchanged and lets restore_spirv_metal_noinline locate each function exactly once.
    Returns the renamed module and the new names.
    """
    if len(module) % 4 != 0 or len(module) < 20:
        raise RuntimeError('Malformed SPIR-V function controls')
    words = struct.unpack('<' + 'I' * (len(module) // 4), module)
    instructions, isolated = [], set()
    offset = 5
    while offset < len(words):
        count, opcode = words[offset] >> 16, words[offset] & 65535
        if count == 0 or offset + count > len(words):
            raise RuntimeError('Malformed SPIR-V function controls')
        instructions.append(words[offset:offset + count])
        if opcode == 54 and count == 5 and words[offset + 3] & 2:  # OpFunction / DontInline
            isolated.add(words[offset + 2])
        offset += count
    renamed, names = list(words[:5]), {}
    for instruction in instructions:
        if instruction[0] & 65535 == 5 and len(instruction) >= 3 and instruction[1] in isolated:  # OpName
            identity = instruction[1]
            if identity in names:
                raise RuntimeError('SPIR-V DontInline function has several names')
            name = struct.pack('<' + 'I' * (len(instruction) - 2), *instruction[2:]).split(b'\0')[0].decode()
            # A valid identifier with no reserved double underscore, gl_/spv prefix or keyword spelling.
            spelled = '_'.join(re.findall(r'[A-Za-z0-9]+', name))
            names[identity] = f'LudusNoinline{identity}_{spelled}' if spelled else f'LudusNoinline{identity}'
            encoded = names[identity].encode() + b'\0'
            encoded += b'\0' * ((-len(encoded)) % 4)
            operands = struct.unpack('<' + 'I' * (len(encoded) // 4), encoded)
            instruction = ((2 + len(operands)) << 16 | 5, identity, *operands)
        renamed.extend(instruction)
    if len(names) != len(isolated):
        raise RuntimeError('SPIR-V DontInline function has no name')
    return struct.pack('<' + 'I' * len(renamed), *renamed), sorted(names.values())


def restore_spirv_metal_noinline(code, names):
    """Preserve SPIR-V DontInline through SPIRV-Cross's always_inline helper spelling.

    Large optical kernels retain FFT arrays, BVH stacks and surface-path state. Letting Metal
    inline their explicitly isolated routines can corrupt live state on Apple GPUs, just as
    inline native queries do above. The names come from name_spirv_dontinline_functions, which
    reads the function control from the emitted module rather than guessing from function names;
    unrelated helpers keep their original annotation. Every isolated function must be found once.
    """
    for name in names:
        pattern = re.compile(re.escape(METAL_FORCE_INLINE) + r'\n([^\n]*\b' + re.escape(name) + r'\s*\()')
        code, count = pattern.subn(METAL_NOINLINE + r'\n\1', code)
        if count != 1:
            raise RuntimeError(f'SPIR-V DontInline function {name} is missing or ambiguous in Metal')
    return code


def verify_native_ray_metal(code, interface):
    return verify_ray_compute_metal(code, interface)


# Line maps for the editor's Target Code view (code editor M7). The build omits line information
# for these targets. --line-map compiles the stage again with line
# information and checks that it describes the artifact. Thanks to the Slang contributors for
# `-line-directive-mode standard` and `-g1` (Slang Command Line Options,
# https://docs.shader-slang.org/en/stable/external/slang/docs/command-line-slangc-reference.html),
# and to the Khronos SPIR-V Specification, section 3.43.2 "Debug Instructions" (OpLine scope),
# https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html.
LINE_MAP_TARGETS = ('wgsl', 'spirv', 'glsl', 'dxil')
LINE_DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*line\b')
# SPIR-V debug instructions that line information adds or renumbers: OpSourceContinued (2),
# OpSource (3), OpSourceExtension (4), OpString (7), OpLine (8), OpNoLine (317) and
# OpModuleProcessed (330). OpName and OpMemberName stay; -g1 emits the same names.
SPIRV_LINE_OPCODES = {'OpSourceContinued': 2, 'OpSource': 3, 'OpSourceExtension': 4, 'OpString': 7, 'OpLine': 8,
                      'OpNoLine': 317, 'OpModuleProcessed': 330}
SPIRV_INSTRUCTION = re.compile(r'^(?:%[\w.]+\s*=\s*)?(Op\w+)\b')
SPIRV_NUMBERED_ID = re.compile(r'%\d+\b')
# A `;` comment outside string literals, which may contain `;` and escaped quotes.
SPIRV_COMMENT = re.compile(r'^((?:[^";]|"(?:[^"\\]|\\.)*")*);.*$')
SPIRV_HEADER_WORDS = 5
SPIRV_ID_BOUND = 3
SPIRV_OPCODE_MASK = 0xFFFF
SPIRV_WORD_COUNT_SHIFT = 16
SPIRV_WORD_BYTES = 4


def spirv_instructions(text):
    """The instructions of SPIR-V assembly `text` without comments or line information.

    Canonicalize numbered IDs in first-use order so a debug compile may renumber them
    but cannot change which earlier definition an instruction reads.
    """
    numbers = {}

    def canonical_id(match):
        return numbers.setdefault(match[0], f'%{len(numbers)}')

    result = []
    for line in text.split('\n'):
        code = SPIRV_COMMENT.sub(r'\1', line).strip()
        match = SPIRV_INSTRUCTION.match(code)
        if match is None or match[1] in SPIRV_LINE_OPCODES:
            continue
        result.append(SPIRV_NUMBERED_ID.sub(canonical_id, ' '.join(code.split())))
    return result


def spirv_binary(module):
    """Yield the opcode and original words of each instruction in a bounded module."""
    if len(module) % SPIRV_WORD_BYTES != 0 or len(module) < SPIRV_HEADER_WORDS * SPIRV_WORD_BYTES:
        raise RuntimeError('RG1 SPIR-V module is truncated')
    words = struct.unpack('<%dI' % (len(module) // SPIRV_WORD_BYTES), module)
    index = SPIRV_HEADER_WORDS
    while index < len(words):
        length = words[index] >> SPIRV_WORD_COUNT_SHIFT
        if length == 0 or index + length > len(words):
            raise RuntimeError('RG1 SPIR-V instruction length is invalid')
        yield words[index] & SPIRV_OPCODE_MASK, words[index:index + length]
        index += length


def count_spirv_instructions(module):
    """The instructions of binary SPIR-V that are not line information."""
    skipped = set(SPIRV_LINE_OPCODES.values())
    return sum(opcode not in skipped for opcode, _ in spirv_binary(module))


def write_spirv_lines(compile_variant, artifact, output):
    """Check Slang's two disassemblies against the build module before using OpLine."""
    plain, lines = output / 'line-map-plain.spvasm', output / 'artifact.lines.spvasm'
    compile_variant('spirv-asm', plain, [], None)
    compile_variant('spirv-asm', lines, [], '-g1')
    instructions = spirv_instructions(plain.read_text())
    plain.unlink()
    if spirv_instructions(lines.read_text()) != instructions or \
            count_spirv_instructions(artifact.read_bytes()) != len(instructions):
        raise RuntimeError('RG1 SPIR-V line information changed the instructions; no line map')
    return lines


def with_spirv_lines(module, assembly):
    """Insert the verified assembly's debug records without changing the build's result IDs.

    SPIRV-Cross uses result IDs in temporary names. Translating the -g1 binary directly
    would rename them. Allocate fresh IDs only for filenames, above every build ID.
    """
    words_out = list(struct.unpack_from('<%dI' % SPIRV_HEADER_WORDS, module))
    files = {}
    records = {}
    position = 0
    for line in assembly.splitlines():
        line = SPIRV_COMMENT.sub(r'\1', line).strip()
        match = SPIRV_INSTRUCTION.match(line)
        if not match:
            continue
        name = match[1]
        if name not in SPIRV_LINE_OPCODES:
            position += 1
            continue
        if name == 'OpString':
            identity, _, _, literal = line.split(maxsplit=3)
            files[identity] = words_out[SPIRV_ID_BOUND]
            words_out[SPIRV_ID_BOUND] += 1
            data = json.loads(literal).encode('utf-8') + b'\0'
            data += b'\0' * (-len(data) % SPIRV_WORD_BYTES)
            operands = (files[identity], *struct.unpack('<%dI' % (len(data) // SPIRV_WORD_BYTES), data))
        elif name == 'OpLine':
            _, identity, number, column = line.split()
            operands = (files[identity], int(number), int(column))
        elif name == 'OpNoLine':
            operands = ()
        else:
            continue
        instruction = ((1 + len(operands)) << SPIRV_WORD_COUNT_SHIFT) | SPIRV_LINE_OPCODES[name]
        records.setdefault(position, []).extend((instruction, *operands))
    position = 0
    for opcode, words in spirv_binary(module):
        if opcode not in SPIRV_LINE_OPCODES.values():
            words_out.extend(records.pop(position, ()))
            position += 1
        words_out.extend(words)
    if records:
        raise RuntimeError('RG1 SPIR-V line records exceed the module. Choose another Target Code profile.')
    return struct.pack('<%dI' % len(words_out), *words_out)


GLSL_LINE_EXTENSION = '#extension GL_GOOGLE_cpp_style_line_directive : require'


def translate_glsl(translator, module, destination, stage, *, with_lines=False):
    """Use the build's ES translation and interface rewrites for both copies."""
    options = ['--emit-line-directives'] if with_lines else []
    run([translator, str(module), '--version', '300', '--es', '--fixup-clipspace', *options,
         '--output', str(destination)])
    cross = json.loads(run([translator, str(module), '--reflect']))
    code, varyings = glsl_varyings(destination.read_text(), cross, stage)
    return share_glsl_fetch_samplers(code, cross), cross, varyings


def write_glsl_lines(compile_variant, artifact, output, stage, translator):
    """SPIRV-Cross emits quoted filenames from OpLine and adds one extension for them."""
    module = output / 'line-map.spv'
    lines = output / 'artifact.lines.essl'
    original = output / 'intermediate.spv'
    assembly = write_spirv_lines(compile_variant, original, output)
    module.write_bytes(with_spirv_lines(original.read_bytes(), assembly.read_text()))
    code, _, _ = translate_glsl(translator, module, lines, stage, with_lines=True)
    mapped = '\n'.join(line for line in code.split('\n') if line != GLSL_LINE_EXTENSION)
    stripped = '\n'.join(line for line in mapped.split('\n') if not LINE_DIRECTIVE.match(line))
    if stripped != artifact.read_text() or mapped == stripped:
        raise RuntimeError('RG1 GLSL ES has no matching source directives. Choose another Target Code profile.')
    lines.write_text(mapped)
    return lines


# Thanks to the Slang contributors, DXCDownstreamCompiler::convert, for the pinned DXC
# disassembly path (https://github.com/shader-slang/slang/blob/v2026.1.2/source/compiler-core/slang-dxc-compiler.cpp).
# DXC embeds the debug module for -Zi with -Qembed_debug. Thanks to Microsoft, DxcCompilerAdapter,
# https://github.com/microsoft/DirectXShaderCompiler/blob/v1.9.2609/tools/clang/tools/dxcompiler/dxcompilerobj.cpp.
DXIL_DEBUG_ATTACHMENT = re.compile(r',? !dbg !(\d+)\b')
# DXC keeps type-based alias hints only in the debug module. They don't change the instruction.
DXIL_ALIAS_ATTACHMENT = re.compile(r', !tbaa !\d+\b')
DXIL_NAME = r'(?:"[^"]*"|[-\w$.]+)'
DXIL_LOCAL = re.compile('%' + DXIL_NAME)
DXIL_RESULT = re.compile(f'(%{DXIL_NAME}) = ')
DXIL_LABEL = re.compile(f'({DXIL_NAME}):$')
DXIL_UNNAMED_LABEL = re.compile(r'; <label>:(\d+)\b')
DXIL_NAMED_PARAMETER = re.compile(rf'\s(%{DXIL_NAME})$')


def dxil_function_rows(lines):
    """Number a function's parameters, blocks and results in definition order.

    DXC strips value names from the shipped module and keeps them in the debug module, so
    `%7 = fmul fast float %6, %3` and `%.i0 = fmul fast float %5, %2` can be one instruction.
    An unnamed entry block or parameter takes the next LLVM number without printing it.
    """
    index, signature, _ = lines[0]
    head, _, rest = signature.partition('(')
    parameters, _, tail = rest.rpartition(')')
    names, unnamed, types = {}, 0, []
    for parameter in parameters.split(', ') if parameters else []:
        named = DXIL_NAMED_PARAMETER.search(parameter)
        name = named[1] if named else f'%{unnamed}'
        unnamed += named is None
        names[name] = f'%#{len(names)}'
        types.append(parameter[:named.start()] if named else parameter)
    rows = [(index, f'{head}({", ".join(types)}){tail}', None)]
    if len(lines) < 2 or lines[1][1] is not None:
        names[f'%{unnamed}'] = f'%#{len(names)}'
    for index, code, detail in lines[1:]:
        name = detail if code is None else (DXIL_RESULT.match(code) or [None, None])[1]
        if name is not None:
            names[name] = f'%#{len(names)}'
        # Only the debug module can name the entry block, so its label is not a row.
        if code is not None or len(rows) > 1:
            rows.append((index, code, detail))
    for index, code, detail in rows:
        if code is None:
            yield names[detail] + ':', index, None
        else:
            yield DXIL_LOCAL.sub(lambda match: names.get(match[0], match[0]), code), index, detail


def dxil_instructions(text):
    """Retain function boundaries, blocks, instructions and operands, whatever their values are named.

    Skip only debug intrinsics, source attachments, alias hints and DXC comments. A changed
    instruction, type, constant or operand makes this mapping unsafe.
    """
    function = []
    for index, line in enumerate(text.split('\n')):
        code = line.partition(';')[0].strip()
        if not function and not code.startswith('define '):
            continue
        label = DXIL_LABEL.match(code) or DXIL_UNNAMED_LABEL.match(line)
        if label:
            function.append((index, None, '%' + label[1]))
            continue
        if not code or code.startswith('call void @llvm.dbg.'):
            continue
        match = DXIL_DEBUG_ATTACHMENT.search(code) if function else None
        code = DXIL_ALIAS_ATTACHMENT.sub('', DXIL_DEBUG_ATTACHMENT.sub('', code))
        function.append((index, code, match[1] if match else None))
        if code == '}':
            yield from dxil_function_rows(function)
            function = []


def write_dxil_lines(compile_variant, artifact, output):
    """Bind the plain listing to the signed container and transfer only checked instruction locations."""
    plain = output / 'artifact.dxilasm'
    debug = output / 'line-map.dxilasm'
    compile_variant('dxil-asm', plain, [], None)
    # -Zi goes to DXC alone: Slang's -g1 also changes the HLSL it emits, and DXC then optimizes
    # large shaders differently.
    compile_variant('dxil-asm', debug, ['-Xdxc', '-Zi', '-Xdxc', '-Qembed_debug'], None)
    text = plain.read_text(encoding='utf-8').rstrip('\0')
    annotated = debug.read_text(encoding='utf-8').rstrip('\0')
    shader_hash = re.search(r'^;\s*shader hash:\s*([0-9a-fA-F]{32})\b', text, re.M)
    if not shader_hash or bytes.fromhex(shader_hash[1]) != dxil_shader_hash(artifact.read_bytes()):
        raise RuntimeError('RG1 DXIL assembly does not identify the build artifact. Check the pinned Windows DXC tools.')
    original = list(dxil_instructions(text))
    located = list(dxil_instructions(annotated))
    if not original or [row[0] for row in original] != [row[0] for row in located]:
        raise RuntimeError('RG1 DXIL debug instructions differ from the build. Choose another Target Code profile.')
    locations = {index: location for (_, index, _), (_, _, location) in zip(original, located) if location}
    if not locations:
        raise RuntimeError('RG1 DXC emitted no instruction locations. Choose another Target Code profile.')
    plain.write_text(text, encoding='utf-8')
    lines = output / 'artifact.lines.dxil.json'
    metadata = dict(re.findall(r'^!(\d+) = (?:distinct )?(!DI(?:File|Location|Subprogram|LexicalBlock(?:File)?)\(.*\))$',
                               annotated, re.M))
    # DXC locations count physical lines of the HLSL Slang gave it, whatever its `#line` directives say.
    # The debug module embeds that HLSL as !dx.source.contents = !{!N}, with !N = !{!"name", !"text"}.
    contents = re.search(r'^!dx\.source\.contents = !\{!(\d+)\}$', annotated, re.M)
    source = contents and re.search(rf'^!{contents[1]} = !\{{!"([^"]*)", !"([^"]*)"\}}$', annotated, re.M)
    if not source:
        raise RuntimeError('RG1 DXC embedded no HLSL source. Choose another Target Code profile.')
    lines.write_text(json.dumps({'locations': locations, 'metadata': metadata,
                                 'source': {'name': source[1], 'text': source[2]}}))
    return lines


def write_line_map(target, compile_variant, artifact, output, interface, stage, *, translator=None):
    """Write checked line information beside the artifact for the editor.

    compile_variant(slang_target, path, extra_options, debug_level) runs the stage's own slangc
    command with another target, output and options. WGSL is compiled again with `#line`
    directives; after removing them and applying the same contract, its non-blank lines must equal
    the artifact's. SPIR-V is disassembled twice, without and with `-g1` line information; both
    must hold the same instructions, as many as the binary artifact.
    """
    if target == 'glsl':
        return write_glsl_lines(compile_variant, artifact, output, stage, translator)
    if target == 'dxil':
        return write_dxil_lines(compile_variant, artifact, output)
    if target == 'wgsl':
        lines = output / 'artifact.lines.wgsl'
        compile_variant('wgsl', lines, ['-line-directive-mode', 'standard'], None)
        text = lines.read_text()
        stripped = wgsl_contract('\n'.join(line for line in text.split('\n') if LINE_DIRECTIVE.match(line) is None),
                                 interface, stage)
        def visible(code):
            return [line.rstrip() for line in code.split('\n') if line.strip() != '']
        if visible(stripped) != visible(artifact.read_text()):
            raise RuntimeError('RG1 WGSL with line directives differs from the artifact; no line map')
        return lines
    return write_spirv_lines(compile_variant, artifact, output)


def compile_graph_stage(args, lock):
    target, stage = args.graph_target, args.graph_stage
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    native_pipeline = getattr(args, 'native_ray_pipeline', False)
    native_rays = getattr(args, 'native_ray_queries', False) and not native_pipeline
    if native_pipeline and (target != 'metal' or stage != 'compute'):
        raise RuntimeError('Native ray stages require the Metal ray pipeline backend')
    software_rays = getattr(args, 'graph_software_rays', False)
    # WGSL and DXIL compile software traversal directly; Metal goes through SPIR-V and SPIRV-Cross.
    translated_compute = native_rays or (software_rays and target not in ('wgsl', 'dxil'))
    if software_rays and (native_rays or stage != 'compute' or target not in ('spirv', 'metal', 'wgsl', 'dxil')):
        raise RuntimeError('Software ray traversal requires a Metal, Vulkan, WebGPU or Direct3D 12 compute target')
    if native_rays and (stage != 'compute' or target not in ('spirv', 'metal')):
        raise RuntimeError('Hardware ray queries require a native Metal or Vulkan compute target')
    metal = target == 'metal'
    dxil = target == 'dxil'
    if dxil:
        # Direct3D 12 graph stages are ordinary raster/compute programs. Scene compute traverses
        # in software; native ray queries need a ray backend the D3D12 RHI does not provide.
        if native_rays or native_pipeline:
            raise RuntimeError('DXIL graph stages exclude hardware ray traversal')
        from compile_shader import require_pinned_dxc
        require_pinned_dxc(getattr(args, 'dxc_path', None), lock)
    slang_target = 'spirv' if target == 'glsl' or translated_compute else target
    if target in ('spirv', 'glsl') or (native_rays and args.validator):
        if not args.validator or hashlib.sha256(Path(args.validator).read_bytes()).hexdigest() != lock['spirv_tools']['val_sha256']:
            raise RuntimeError('RG1 SPIR-V validator differs from SDK pin')
    if target == 'glsl' or (translated_compute and metal):
        if not args.spirv_cross or not args.spirv_cross_lock:
            raise RuntimeError('RG1 GLSL requires the pinned SPIRV-Cross translator')
        pin = json.loads(Path(args.spirv_cross_lock).read_text())['spirv_cross']
        tool = Path(args.spirv_cross).resolve()
        build = json.loads(Path(str(tool) + '.build.json').read_text())
        if any(build.get(k) != pin[k] for k in ('tag', 'commit', 'source_sha256')) or build.get('binary_sha256') != hashlib.sha256(tool.read_bytes()).hexdigest():
            raise RuntimeError('RG1 SPIRV-Cross identity differs from SDK pin')
    artifact = output / ('artifact.' + {'spirv': 'spv', 'wgsl': 'wgsl', 'metal': 'metal', 'glsl': 'essl', 'dxil': 'dxil'}[target])
    intermediate = output / 'intermediate.spv' if target == 'glsl' or (translated_compute and metal) else artifact
    reflection, depfile = output / 'reflection.json', output / 'stage.d'
    profile = ('spirv_1_5' if native_rays else 'spirv_1_3') if slang_target == 'spirv' else 'sm_6_0'
    command = [args.compiler, args.source, '-target', slang_target, '-profile', profile,
               '-entry', args.name, '-stage', stage, '-o', str(intermediate),
               '-reflection-json', str(reflection), '-depfile', str(depfile)]
    # Slang Command Line Options, -O and -g: keep optimization fixed when comparing
    # debug artifacts. The native worker makes the same selection in Compiler::State.
    # https://docs.shader-slang.org/en/stable/external/slang/docs/command-line-slangc-reference.html
    should_emit_debug = getattr(args, 'shader_debug', False)
    debug_level = '-g2' if should_emit_debug else '-g0'
    options = ['-O1', debug_level]
    if native_rays:
        options += ['-capability', 'spvRayQueryKHR']
    if dxil:
        # As ludus_compile_shader's DXIL stages: LUDUS_DXIL selects D3D12 spellings, and
        # dxil.dll beside the pinned dxcompiler.dll signs the container.
        options += ['-D', 'LUDUS_DXIL=1', '-dxc-path', args.dxc_path]
    command += options
    should_map_lines = getattr(args, 'line_map', False)
    if should_map_lines and (target not in LINE_MAP_TARGETS or translated_compute or native_pipeline or
                             should_emit_debug or getattr(args, 'worker_socket', None)):
        raise RuntimeError('RG1 line maps require offline WGSL, SPIR-V, GLSL or DXIL stages without ray translation or shader debug')

    def compile_variant(variant_target, path, extra, variant_debug):
        variant_options = [variant_debug if option == debug_level and variant_debug else option for option in options]
        run([args.compiler, args.source, '-target', variant_target, '-profile', profile, '-entry', args.name,
             '-stage', stage, '-o', str(path), *extra, *variant_options])
    compiler_diagnostics = ''
    try:
        if getattr(args, 'worker_socket', None) and not native_pipeline:
            from native_worker import compile_stage
            compile_stage(args.worker_socket, args, lock, intermediate, reflection, depfile)
        else:
            compiler_diagnostics = run(command)
    except RuntimeError as error:
        # Slang aborts on a float64 value for Metal and WGSL; name the target and the repair instead.
        raise RuntimeError(explain_unsupported_float64(str(error), slang_target)) from error
    document = json.loads(reflection.read_text())
    points = document.get('entryPoints', [])
    if len(points) != 1 or points[0].get('stage') != stage or points[0].get('name') != args.name:
        raise RuntimeError('RG1 requested entry/stage differs from target reflection')
    if native_pipeline:
        from compile_metal_ray import legalize
        code, document = legalize(artifact.read_text(), document, Path(args.source).parent / '_ludus_ray/metal_ray_pipeline_layout.h', json.loads(args.native_ray_storage))
        artifact.write_text(code)
        reflection.write_text(json.dumps(document))
    try:
        records = {int(binding): shape for binding, shape in json.loads(getattr(args, 'graph_native_records', '{}')).items()}
        interface = raster_interface(document, stage, metal and not translated_compute and not native_pipeline,
                                     structured_records=software_rays or native_rays or native_pipeline, dxil=dxil,
                                     graph_storage_texture=getattr(args, 'graph_storage_texture', False),
                                     byte_address_records=records)
    except DuplicateRasterBinding as error:
        # Slang can emit a usable reflection record and a source caret for an overlapping binding.
        # Preserve that evidence on failure so the graph build can name the authored declaration.
        raise RuntimeError(f'Raster binding {error.binding} is duplicated\n' + compiler_diagnostics) from error
    if translated_compute:
        from compile_raster import verify_storage_record_strides
        verify_storage_record_strides(intermediate.read_bytes(), interface)
    allowed = ('UniformBuffer', 'StorageRead') if stage == 'fragment' and getattr(args, 'fragment_storage', False) else ('UniformBuffer',)
    if getattr(args, 'graph_forward_material', False) and stage == 'fragment':
        allowed = ('UniformBuffer', 'Texture2D', 'TextureDepth2D', 'Sampler') + (('StorageRead',) if getattr(args, 'fragment_storage', False) else ())
    if stage != 'compute' and any(x['kind'] not in allowed for x in interface['entries']):
        raise RuntimeError('RG1 initial schema profile permits uniform buffers only')
    links = [] if stage == 'compute' else varying_interface(points[0], stage)
    if slang_target == 'spirv' and (not metal or args.validator):
        run([args.validator, '--target-env', 'vulkan1.2' if native_rays else 'vulkan1.1', str(intermediate)])
    if target == 'spirv':
        emitted = entry(artifact)
    elif dxil:
        # Reject an unsigned or truncated container; Direct3D 12 checks the PSV0 entry name.
        from compile_shader import dxil_container
        dxil_container(artifact)
        emitted = args.name
    elif target == 'wgsl':
        code = wgsl_contract(artifact.read_text(), interface, stage)
        if software_rays:
            from compile_raster import verify_wgsl_compute_storage
            verify_wgsl_compute_storage(code, interface)
        names = re.findall(r'@' + stage + r'\s+(?:@workgroup_size\([^)]*\)\s+)?fn\s+(\w+)', code)
        if len(names) != 1:
            raise RuntimeError('RG1 requires exactly one emitted WGSL stage entry')
        artifact.write_text(code)
        emitted = names[0]
    elif metal and translated_compute:
        module, isolated = name_spirv_dontinline_functions(intermediate.read_bytes())
        intermediate.write_bytes(module)
        run([args.spirv_cross, str(intermediate), '--msl', '--msl-version', '20400', '--msl-decoration-binding', '--output', str(artifact)])
        code = relative_line_directives(artifact.read_text(), [Path(args.source).parent])
        # SPIR-V carries float64, and SPIRV-Cross spells it `double`, which Metal rejects at load.
        reject_metal_float64(code)
        code = restore_spirv_metal_noinline(code, isolated)
        if native_rays:
            code = isolate_metal_ray_queries(code)
        emitted = verify_ray_compute_metal(code, interface, native_rays)
        artifact.write_text(compact_metal_indentation(code))
    elif metal:
        native_stage = 'kernel' if stage == 'compute' else stage
        names = re.findall(r'\[\[' + native_stage + r'\]\]\s+\w+\s+(\w+)\s*\(', artifact.read_text())
        if len(names) != 1:
            raise RuntimeError('RG1 requires exactly one emitted Metal stage entry')
        code = restore_metal_noinline(artifact.read_text(), [Path(args.source).parent])
        if stage in ('compute', 'fragment'):
            from compile_raster import normalize_metal_storage
            code = normalize_metal_storage(code, interface)
        if stage != 'compute':
            reject_metal_raster_double_float(code, stage)
            metal_layouts(code, interface, document, getattr(args, 'graph_forward_material', False))
        code = relative_line_directives(code, [Path(args.source).parent])
        artifact.write_text(compact_metal_indentation(code))
        emitted = names[0]
    else:
        code, cross, varyings = translate_glsl(args.spirv_cross, intermediate, artifact, stage)
        interface['blocks'], interface['textures'] = glsl_interface(code, interface, cross)
        link_types = {'float': 'Float32', 'vec2': 'Float2', 'vec3': 'Float3', 'vec4': 'Float4'}
        if any(ty not in link_types for _, ty in varyings):
            raise RuntimeError('Render-graph stage varyings must be float scalars or vectors')
        cross_links = [{'location': loc, 'type': link_types[ty]} for loc, ty in varyings]
        links = verify_glsl_links(links, cross_links, stage)
        artifact.write_text(code)
        emitted = 'main'
    if should_map_lines:
        write_line_map(target, compile_variant, artifact, output, interface, stage,
                       translator=getattr(args, "spirv_cross", None))
    # Result contains no machine-specific commands or temporary paths. Raw
    # reflection is used by the shared schema validator before publication.
    result = {'version': 1, 'target': target, 'stage': stage, 'source_entry': args.name,
              'entry': emitted, 'artifact': artifact.name, 'interface': interface,
              'compiler_options': {'optimization': 'default', 'debug_information': 'standard' if should_emit_debug else 'none'},
              'links': links, 'sha256': hashlib.sha256(artifact.read_bytes()).hexdigest()}
    (output / 'stage.json').write_text(json.dumps(result, sort_keys=True, indent=2) + '\n')
