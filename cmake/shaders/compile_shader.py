#!/usr/bin/env python3
"""Offline, pinned Slang CLI driver for installed Ludus consumers."""
import argparse
from collections import Counter
import hashlib
from itertools import groupby
import json
from pathlib import Path
import re
import struct
import subprocess
import sys


def run(command):
    print('+ ' + ' '.join(command), flush=True)
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(result.stdout)
    return result.stdout


SPIRV_HEADER_WORDS = 5
SPIRV_ID_BOUND = 3
SPIRV_OPCODE_MASK = 0xFFFF
SPIRV_WORD_COUNT_SHIFT = 16
SPIRV_WORD_BYTES = 4
SPIRV_OP_NEGATE = 127
SPIRV_OP_VERTICAL_DERIVATIVE = 208


def spirv_binary(module):
    """Yield the opcode and original words of each instruction in a bounded module."""
    if len(module) % SPIRV_WORD_BYTES != 0 or len(module) < SPIRV_HEADER_WORDS * SPIRV_WORD_BYTES:
        raise RuntimeError('SPIR-V module is truncated')
    words = struct.unpack('<%dI' % (len(module) // SPIRV_WORD_BYTES), module)
    index = SPIRV_HEADER_WORDS
    while index < len(words):
        length = words[index] >> SPIRV_WORD_COUNT_SHIFT
        if length == 0 or index + length > len(words):
            raise RuntimeError('SPIR-V instruction length is invalid')
        yield words[index] & SPIRV_OPCODE_MASK, words[index:index + length]
        index += length


def reverse_vertical_derivatives(module):
    """Give a GLSL ES module's `ddy` the direction it has on every other backend.

    WebGL renders bottom-up and the RHI flips the finished rows, so dFdy (Khronos, "The
    OpenGL ES Shading Language" 3.00.6, section 8.9) differences rows in the opposite order
    from WGSL, Metal, Vulkan and D3D12. The flip cannot correct a derivative stored in a texel,
    such as a shadow map's slope. Derivatives are linear, so negate the operand of each OpDPdy:
    the derivative keeps its result ID, from which SPIRV-Cross names temporaries.
    SPIRV-Cross rejects the fine and coarse variants in GLSL ES.
    """
    words = list(struct.unpack_from('<%dI' % SPIRV_HEADER_WORDS, module))
    for opcode, instruction in spirv_binary(module):
        if opcode == SPIRV_OP_VERTICAL_DERIVATIVE:
            header, result_type, result, operand = instruction
            negated = words[SPIRV_ID_BOUND]
            words[SPIRV_ID_BOUND] += 1
            words.extend((len(instruction) << SPIRV_WORD_COUNT_SHIFT | SPIRV_OP_NEGATE, result_type, negated, operand))
            instruction = (header, result_type, result, negated)
        words.extend(instruction)
    return struct.pack('<%dI' % len(words), *words)


def entry(path):
    data = path.read_bytes()
    words = struct.unpack('<' + 'I' * (len(data) // 4), data)
    index = 5
    names = []
    while index < len(words):
        count, op = words[index] >> 16, words[index] & 65535
        if count == 0 or index + count > len(words):
            raise RuntimeError('Malformed SPIR-V instruction')
        if op == 15:
            names.append(struct.pack('<' + 'I' * (count - 3), *words[index + 3:index + count]).split(b'\0')[0].decode())
        index += count
    if len(names) != 1:
        raise RuntimeError('Expected one entry per SPIR-V module')
    return names[0]


def uniform_size(path):
    parameters = json.loads(path.read_text())["parameters"]
    if not parameters:
        return 0
    if len(parameters) != 1:
        raise RuntimeError("Fullscreen API supports only one uniform resource")
    resource = parameters[0]
    binding = resource["binding"]
    if (binding["kind"] != "descriptorTableSlot" or binding["index"] != 0 or
            binding.get("space", 0) != 0 or resource["type"]["kind"] != "constantBuffer"):
        raise RuntimeError("Fullscreen API requires a constant buffer at set/group 0 binding 0")
    size = resource["type"]["elementVarLayout"]["binding"]["size"]
    if size < 1 or size > 16384:
        raise RuntimeError("Uniform exceeds fullscreen API bounds")
    return size


# Independent std140 derivation from the emitted GLSL ES block. Deliberately
# narrow for the fullscreen contract, not a general GLSL parser. Does not borrow
# SPIR-V/WGSL offsets; the backend re-checks against the real linked program.
GLSL_ES_KINDS = {'float': (4, 4), 'vec2': (8, 8), 'vec3': (12, 16), 'vec4': (16, 16), 'mat4': (64, 16)}


def glsl_es_layout(code):
    match = re.search(r'uniform\s+(\w+)\s*\{([^}]+)\}', code)
    if match is None:
        return {'block': None, 'offsets': {}, 'size': 0, 'alignment': 16, 'binding': 0}
    if re.search(r'layout\(std140\)\s+uniform\s+' + re.escape(match.group(1)), code) is None:
        raise RuntimeError('GLSL ES uniform block is not std140')
    # Slang can lower a fixed array to a one-field std140 wrapper struct.
    # Accept exactly that shape; arbitrary/nested structs remain unsupported.
    primitive = r'(?:highp\s+|mediump\s+|lowp\s+)?(vec[234]|mat4|float)\s+(\w+)\s*(?:\[\s*([0-9]+)\s*\])?'
    wrappers = {}
    for type_name, body in re.findall(r'struct\s+(\w+)\s*\{([^}]+)\}\s*;', code):
        field = re.fullmatch(r'\s*' + primitive + r'\s*;\s*', body)
        if field and field.group(2) == 'data' and field.group(3):
            if type_name in wrappers:
                raise RuntimeError('Duplicate GLSL ES array wrapper')
            wrappers[type_name] = (field.group(1), field.group(3))
    offset = 0
    alignment = 16
    offsets = {}
    for declaration in match.group(2).split(';'):
        if not declaration.strip():
            continue
        major = re.match(r'\s*layout\((row_major|column_major)\)\s*', declaration)
        if major:
            declaration = declaration[major.end():]
        field = re.fullmatch(r'\s*' + primitive + r'\s*', declaration)
        if field:
            kind, name, count = field.groups()
        else:
            wrapper = re.fullmatch(r'\s*(\w+)\s+(\w+)\s*', declaration)
            if wrapper is None or wrapper.group(1) not in wrappers:
                raise RuntimeError('GLSL ES layout contains unsupported field types; refusing an inferred layout')
            kind, count = wrappers[wrapper.group(1)]
            name = wrapper.group(2)
        if major and kind != 'mat4':
            raise RuntimeError('GLSL ES matrix order qualifier requires mat4 or its fixed array wrapper')
        if name in offsets:
            raise RuntimeError("Duplicate GLSL ES uniform member")
        size, align = GLSL_ES_KINDS[kind]
        if count:
            length = int(count)
            if length < 1 or length > 1024:
                raise RuntimeError("GLSL ES uniform array exceeds bounded layout support")
            align = 16
            size = (size + 15) // 16 * 16 * length
        alignment = max(alignment, align)
        offset = (offset + align - 1) // align * align
        offsets[name] = offset
        offset += size
    size = (offset + alignment - 1) // alignment * alignment
    if size > 16384:
        raise RuntimeError('GLSL ES uniform exceeds fullscreen bounds')
    return {'block': match.group(1), 'offsets': offsets, 'size': size, 'alignment': alignment, 'binding': 0}


def glsl_es_contract(code):
    # One std140 uniform block at binding 0, a `main` entry, no desktop-only
    # extensions or base-vertex/instance builtins unsupported by WebGL 2.
    for forbidden in ('GL_ARB_shader_draw_parameters', 'gl_BaseVertex', 'gl_BaseInstance'):
        if forbidden in code:
            raise RuntimeError('GLSL ES uses a feature outside the WebGL 2 contract: ' + forbidden)
    if not code.lstrip().startswith('#version 300 es'):
        raise RuntimeError('GLSL ES artifact is not version 300 es')
    if re.search(r'\bvoid\s+main\s*\(', code) is None:
        raise RuntimeError('GLSL ES entry point is not main')
    blocks = re.findall(r'uniform\s+\w+\s*\{', code)
    if len(blocks) > 1:
        raise RuntimeError('Emitted GLSL ES exceeds the single-block fullscreen contract')


def constant_buffer_uniform_size(path, api, slot):
    """Uniform size of a target whose reflection names constant buffer slots directly."""
    parameters = json.loads(path.read_text())["parameters"]
    if not parameters:
        return 0
    if len(parameters) != 1:
        raise RuntimeError(f"{api} fullscreen API supports only one uniform resource")
    resource = parameters[0]
    binding = resource["binding"]
    if (binding["kind"] != "constantBuffer" or binding["index"] != 0 or
            binding.get("space", 0) != 0 or resource["type"]["kind"] != "constantBuffer"):
        raise RuntimeError(f"{api} fullscreen API requires a constant buffer at {slot}")
    size = resource["type"]["elementVarLayout"]["binding"]["size"]
    if not 1 <= size <= 16384:
        raise RuntimeError(f"{api} uniform exceeds fullscreen API bounds")
    return size


def metal_uniform_size(path):
    return constant_buffer_uniform_size(path, "Metal", "buffer 0")


def compact_metal_indentation(code):
    """Remove generated indentation, preserving literals, comments, continuations and line numbers.

    SPIRV-Cross deeply indents its inlined compute control flow. Those spaces can
    exceed the artifact budget even when the actual program and constant payload
    fit. This lexical pass changes no tokens or package admission limits.
    """
    protected_or_indent = re.compile(
        r'R"([^ ()\\\t\r\n]{0,16})\(.*?\)\1"'
        r'|"(?:\\.|[^"\\])*"'
        r"|'(?:\\.|[^'\\])*'"
        r'|/\*.*?\*/|//[^\n]*|(?<!\\\n)(?<!\\\r\n)^[ \t]+', re.MULTILINE | re.DOTALL)
    return protected_or_indent.sub(
        lambda match: '' if match.group(0)[0] in ' \t' else match.group(0), code)


def relative_line_directives(code, roots):
    """Name the files in emitted ``#line`` directives relative to a captured root.

    Slang spells the compiled source and its includes by absolute path. Embedded
    in a generated header, that text differs per checkout, and a compiler cache
    shared between checkouts can then pair one checkout's literal with another's
    folded length: when ccache hashes preprocessed output it relativizes every
    line-start ``#line N "path"`` under its base_dir, and it cannot tell a raw
    string literal from a line marker. Keep the directives for Metal diagnostics,
    but name each file by its shortest path relative to the source or include
    directories, so every checkout emits identical bytes. An absolute path
    outside every root fails: pass its directory through INCLUDE.
    """
    bases = []
    for root in roots:
        spelled = Path(root)
        bases.append(spelled)
        resolved = spelled.resolve()
        if resolved != spelled:
            bases.append(resolved)

    def remap(match):
        filename = Path(match[2])
        if not filename.is_absolute():
            return match[0]
        candidates = []
        for spelling in (filename, filename.resolve()):
            for base in bases:
                try:
                    candidates.append(spelling.relative_to(base).as_posix())
                except ValueError:
                    continue
        if not candidates:
            raise RuntimeError(f'Emitted line directive names {filename} outside the captured source and include directories')
        return match[1] + min(candidates, key=len) + match[3]

    code = re.sub(r'(^[ \t]*#line\s+\d+\s+")([^"]+)(")', remap, code, flags=re.M)
    for base in bases:
        if str(base) in code:
            raise RuntimeError(f'Emitted shader text still names the checkout directory {base}')
    return code


# Metal Shading Language and WGSL have no 64-bit floating-point type. The pinned Slang (2026.1.2)
# does not diagnose a `double` (LUSL `float64`) that reaches its Metal or WGSL emitter: it aborts
# with an internal error naming only the type, after a note "near" the code it was emitting. Turn
# that crash into a Ludus error at the note's location that names the target and the repair. The
# SPIR-V -> SPIRV-Cross Metal path translates `double` without complaint, so check its output too.
SLANG_DOUBLE_EMITTED = "unexpected: 'double' type emitted"
SLANG_INTERNAL_NOTE = re.compile(
    r'^(?P<location>[^\s()][^()\n]*\(\d+(?:,\s*\d+)?\)): note \d+: '
    r'an internal error threw an exception while working on code near this location$', re.M)
SLANG_INTERNAL_ABORT = re.compile(
    r'^\(0\): error \d+: Slang compilation aborted due to an exception[^\n]*\n?'
    r'(?:For assistance, file an issue[^\n]*\n?)?', re.M)
FLOAT64_UNAVAILABLE = {
    'metal': 'float64 is not available on Metal: Metal Shading Language has no 64-bit floating-point type.',
    'wgsl': 'float64 is not available on WebGPU: WGSL has no 64-bit floating-point type.',
    None: 'float64 is not available on Metal or WebGPU: neither shading language has a 64-bit floating-point type.',
}
# DoubleFloat is offered for compute and ray passes only: reject_metal_raster_double_float refuses it in raster stages.
# The render-graph build keeps 512 characters of a diagnostic, so the whole message must fit.
FLOAT64_REPAIR = (' Use float32 and float32 constants (TAU, not TAU_F64) at or near this line. If a compute or ray pass'
                  ' needs more precision, use DoubleFloat (about 48 significant bits) from foundation_math.luslh, or'
                  ' double_float.slang in Slang, and convert the float32 inputs before the arithmetic, not its result.')
METAL_DOUBLE_TYPE = re.compile(r'\bdouble(?:[234](?:x[234])?)?\b')
LINE_MARKER = re.compile(r'^[ \t]*#line\s+(\d+)\s+"([^"]+)"')


def float64_unavailable_message(target=None):
    """The diagnostic text for a float64 value compiled for `target` ('metal', 'wgsl' or None for either)."""
    return FLOAT64_UNAVAILABLE.get(target, FLOAT64_UNAVAILABLE[None]) + FLOAT64_REPAIR


def explain_unsupported_float64(output, target=None):
    """Replace Slang's internal error for a `double` emitted to Metal or WGSL with a located Ludus error.

    The note's `file(line)` becomes `file(line): error: ...`, so the render-graph build maps it to the
    authored source; Slang's echoed source line and caret stay beneath it. Without a note the error is
    appended unlocated. Any other output is returned unchanged.
    """
    if SLANG_DOUBLE_EMITTED not in output:
        return output
    message = float64_unavailable_message(target)
    output = SLANG_INTERNAL_ABORT.sub('', output)
    note = SLANG_INTERNAL_NOTE.search(output)
    if note is None:
        return output.rstrip('\n') + ('\n' if output.strip() else '') + 'error: ' + message
    return output[:note.start()] + f"{note['location']}: error: {message}" + output[note.end():]


METAL_DOUBLE_FLOAT_TYPE = re.compile(r'\bDoubleFloat(?:_\d+)?\b')


def reject_metal_float64(code):
    """Fail when translated Metal source declares a `double` type, naming its `#line` location if any."""
    location = None
    for text in code.split('\n'):
        marker = LINE_MARKER.match(text)
        if marker is not None:
            location = [marker[2], int(marker[1])]
            continue
        if METAL_DOUBLE_TYPE.search(text.split('//', 1)[0]) is not None:
            prefix = f'{location[0]}({location[1]}): ' if location is not None else ''
            raise RuntimeError(f'{prefix}error: ' + float64_unavailable_message('metal'))
        if location is not None:
            location[1] += 1


def reject_metal_raster_double_float(code, stage):
    """Fail when a Metal vertex or fragment shader emits `DoubleFloat`.

    Metal raster stages compile with fast math enabled (MTLCompileOptions default),
    which can reassociate error-free transforms and break DoubleFloat's residual terms.
    Compute and ray passes compile with MTLMathModeSafe and preserve them.
    """
    if stage not in ('vertex', 'fragment'):
        return
    location = None
    for text in code.split('\n'):
        marker = LINE_MARKER.match(text)
        if marker is not None:
            location = [marker[2], int(marker[1])]
            continue
        if METAL_DOUBLE_FLOAT_TYPE.search(text.split('//', 1)[0]) is not None:
            prefix = f'{location[0]}({location[1]}): ' if location is not None else ''
            raise RuntimeError(
                f'{prefix}error: DoubleFloat is not allowed in Metal {stage} stages because raster libraries '
                'compile with fast math, which can break error-free transformations. Evaluate DoubleFloat in a '
                'compute or ray pass (compiled with safe math) instead.')
        if location is not None:
            location[1] += 1


# WGSL constant expressions hold only finite values, so Dawn rejects a constant bitcast to NaN or
# infinity when it creates the shader module ("value nan cannot be represented as 'f32'"). Desktop
# targets accept the same source, so check the emitted text before a browser first loads it.
WGSL_FLOAT_BITCAST = 'bitcast<f32>('
WGSL_INTEGER_LITERAL = re.compile(r'-?(?:0[xX][0-9a-fA-F]+|\d+)[ui]?')
WGSL_INTEGER_CONVERSION = re.compile(r'[ui]32\((.*)\)')
FLOAT32_EXPONENT_BITS = 0x7f800000
FLOAT32_BITS_MASK = 0xffffffff


def is_wrapped(text):
    """Whether one pair of parentheses encloses all of text."""
    if text.startswith('(') is False or text.endswith(')') is False:
        return False
    depth = 0
    for index, character in enumerate(text):
        depth += 1 if character == '(' else -1 if character == ')' else 0
        if depth == 0 and index != len(text) - 1:
            return False
    return depth == 0


def wgsl_literal_bits(argument):
    """Return the bits of a bitcast argument that is one integer literal, else None."""
    text = re.sub(r'\s+', '', argument)
    while True:
        conversion = WGSL_INTEGER_CONVERSION.fullmatch(text)
        if is_wrapped(text) is True:
            text = text[1:-1]
        elif conversion is not None and is_wrapped(text[len('u32'):]) is True:
            text = conversion[1]
        else:
            break
    if WGSL_INTEGER_LITERAL.fullmatch(text) is None:
        return None
    return int(text.rstrip('ui'), 0) & FLOAT32_BITS_MASK


def verify_wgsl_finite_constants(code):
    """Reject a scalar bitcast of one integer literal whose bits are a non-finite binary32 value."""
    start = code.find(WGSL_FLOAT_BITCAST)
    while start != -1:
        depth, end = 1, start + len(WGSL_FLOAT_BITCAST)
        while end < len(code) and depth != 0:
            depth += 1 if code[end] == '(' else -1 if code[end] == ')' else 0
            end += 1
        bits = wgsl_literal_bits(code[start + len(WGSL_FLOAT_BITCAST):end - 1])
        if bits is not None and bits & FLOAT32_EXPONENT_BITS == FLOAT32_EXPONENT_BITS:
            raise RuntimeError(f'WGSL emitted a constant non-finite float bitcast ({code[start:end]}), which '
                               'WebGPU rejects at shader creation. Derive NaN or infinity bits from a runtime value.')
        start = code.find(WGSL_FLOAT_BITCAST, end)
    return code


METAL_NOINLINE = '__attribute__((noinline)) '
METAL_LINE_DIRECTIVE = re.compile(r'^[ \t]*#line\s+(\d+)(?:\s+"([^"]+)")?\s*$')
METAL_FUNCTION_DEFINITION = re.compile(r'^(?!struct\b|return\b|typedef\b|\[\[)[A-Za-z_][\w:<>, ]*?[\s*&]([A-Za-z_]\w*)\s*\(')


def restore_metal_noinline(code, roots):
    """Mark the emitted Metal definitions of Slang ``[noinline]`` functions noinline.

    Slang 2026.1.2's Metal backend drops ``[noinline]``. The Metal compiler then
    inlines every helper into the kernel, and the GPU backend of a large kernel
    can take tens of seconds: the reference path tracer's resampled light
    sampling took 54 s to build its pipeline on an Apple M5, and failed with a
    bare "Compilation failed" on the macOS 15.7 CI runner. Metal honours clang's
    ``__attribute__((noinline))``. Slang's ``#line`` directives give each
    emitted definition its source line, so a definition is marked when that
    line or its preceding attribute applies ``[noinline]`` to the same name. Specialised copies (``Name_0``, ``Name_1``) share the source line and
    are all marked. Call this before ``relative_line_directives``, or with the
    roots that resolve its relative names.
    """
    sources = {}

    def source_lines(name):
        if name not in sources:
            sources[name] = None
            candidates = [Path(name)] if Path(name).is_absolute() else [Path(root) / name for root in roots]
            for candidate in candidates:
                if candidate.is_file():
                    sources[name] = candidate.read_text(errors='replace').splitlines()
                    break
        return sources[name]

    lines = code.split('\n')
    current_file = None
    number = None
    for index, line in enumerate(lines):
        # Preprocessor numbering: a directive names the next line, and Slang
        # omits a directive where counting already gives the right number.
        directive = METAL_LINE_DIRECTIVE.match(line)
        if directive is not None:
            number = int(directive[1])
            if directive[2] is not None:
                current_file = directive[2]
            continue
        line_number = number
        number = None if number is None else number + 1
        if current_file is None or line_number is None or index + 1 >= len(lines) or lines[index + 1].strip() != '{':
            continue
        definition = METAL_FUNCTION_DEFINITION.match(line)
        source = source_lines(current_file)
        if definition is None or source is None or not 1 <= line_number <= len(source):
            continue
        base = re.sub(r'_\d+$', '', definition[1])
        # The shared LUSL libraries guard the attribute for DXIL, leaving an #endif before the
        # declaration. The Slang and LUSL reference macros both expand to [noinline] on Metal.
        previous = line_number - 2
        if previous > 0 and source[previous].strip() == '#endif':
            previous -= 1
        declaration = '\n'.join(source[max(previous, 0):line_number])
        declaration = re.sub(r'\b(?:LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED|REFERENCE_NOINLINE)\b',
                             '[noinline]', declaration)
        if re.search(r'\[noinline\][^;{}()]*\b' + re.escape(base) + r'\s*\(', declaration):
            lines[index] = METAL_NOINLINE + line
    return '\n'.join(lines)


def compile_metal(args, lock):
    # Thanks to the Slang team, "Metal-Specific Functionalities", User Guide:
    # https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/a2-02-metal-target-specific.html
    # ConstantBuffer maps to constant pointers / buffer indices, and vertex ID
    # and position semantics map to Metal attributes. Reflect this target's
    # layout independently; float3 occupies 16 bytes in the Metal fixture.
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    extra = [part for path in args.include for part in ('-I', path)] + ['-D' + value for value in args.define]
    roots = [Path(args.source).parent, *args.include]
    commands, dependencies, entries, sizes, sources = [], [], {}, {}, {}
    for stage, source_entry in (('vertex', args.vertex), ('fragment', args.fragment)):
        artifact = output / f'{args.name}.{stage}.metal'
        reflection = output / f'{stage}.reflection.json'
        depfile = output / f'{stage}.d'
        command = [args.compiler, args.source, '-target', 'metal', '-profile', 'sm_6_0',
                   '-entry', source_entry, '-stage', stage, '-o', str(artifact),
                   '-reflection-json', str(reflection), '-depfile', str(depfile), *extra]
        commands.append(command)
        run(command)
        dependencies.append(depfile.read_text().split(':', 1)[1].strip())
        reflected = json.loads(reflection.read_text())['entryPoints']
        code = relative_line_directives(restore_metal_noinline(artifact.read_text(), roots), roots)
        artifact.write_text(code)
        emitted = re.findall(r'\[\[' + stage + r'\]\]\s+\w+\s+(\w+)\s*\(', code)
        if len(reflected) != 1 or reflected[0]['stage'] != stage or len(emitted) != 1:
            raise RuntimeError('Expected one Metal entry with the requested stage')
        name = emitted[0]
        if not re.fullmatch(r'[A-Za-z_][A-Za-z_0-9]{0,62}', name):
            raise RuntimeError('Metal entry exceeds the fullscreen entry contract')
        if any(index != '0' for index in re.findall(r'\[\[buffer\((\d+)\)\]\]', code)):
            raise RuntimeError('Metal resource outside buffer 0')
        sizes[stage] = metal_uniform_size(reflection)
        entries[stage] = name
        sources[stage] = code
    header = '#pragma once\n#include <ludus/graphics/rhi/render.h>\n'
    header += f'namespace ludus::shaders::{args.name} {{\n'
    for stage in ('vertex', 'fragment'):
        delimiter = 'LUDUS_MSLV' if stage == 'vertex' else 'LUDUS_MSLF'
        code = sources[stage]
        if f'){delimiter}"' in code:
            raise RuntimeError('Metal source conflicts with header delimiter')
        header += f'inline constexpr char {stage.upper()}_MSL[] = R"{delimiter}(' + code + f'){delimiter}";\n'
        header += f'inline graphics::rhi::ShaderDescription {stage.title()}() noexcept {{\n'
        header += f' graphics::rhi::ShaderDescription result; result.Stage = graphics::rhi::ShaderStage::{stage.title()};\n'
        header += f' result.UniformSize = {sizes[stage]}; result.Msl = {stage.upper()}_MSL; result.MslEntry = "{entries[stage]}";\n return result;\n}}\n'
    header += '}\n'
    manifest = {'compiler': lock['slang'], 'commands': commands, 'uniform_sizes': sizes,
                'metal_entries': entries, 'profiles': {'metal': 'sm_6_0'},
                'sha256': {f'{args.name}.{stage}.metal': hashlib.sha256(sources[stage].encode()).hexdigest()
                           for stage in ('vertex', 'fragment')},
                'layout': 'See separate Metal reflection JSON; never assume packing equality.'}
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    target = output / f'{args.name}.h'
    escaped_target = str(target).replace(' ', '\\ ').replace('#', '\\#')
    (output / 'shader.d').write_text(escaped_target + ': ' + ' '.join(dependencies) + '\n')
    # Header last: compilation/reflection failures cannot complete the command.
    target.write_text(header)


# DXBC container header: code, 16-byte hash, version, total size and part count.
DXIL_CONTAINER_HEADER_BYTES = 32
DXIL_HASH = slice(4, 20)
DXIL_SIZE_OFFSET = 24


def dxil_container(path):
    """Read a DXC container and require the DXIL validator's signature."""
    data = path.read_bytes()
    if len(data) < DXIL_CONTAINER_HEADER_BYTES or data[:4] != b'DXBC':
        raise RuntimeError(f'{path.name} is not a DXIL container')
    if struct.unpack_from('<I', data, DXIL_SIZE_OFFSET)[0] != len(data):
        raise RuntimeError(f'{path.name} container size differs from its file size')
    digest = data[DXIL_HASH]
    # Unsigned output carries a zero or a constant "bypass" hash, which retail
    # Direct3D 12 runtimes reject. dxil.dll must sign every artifact.
    if len(set(digest)) == 1:
        raise RuntimeError(f'{path.name} is not signed; dxil.dll must sit beside dxcompiler.dll')
    return data


# Thanks to Microsoft, DirectXShaderCompiler, DxilContainerAssembler and dxcdisassembler:
# match the HASH part's digest to the shader hash in the listing, not the container signature.
# https://github.com/microsoft/DirectXShaderCompiler/blob/v1.9.2609/lib/DxilContainer/DxilContainerAssembler.cpp
# https://github.com/microsoft/DirectXShaderCompiler/blob/v1.9.2609/tools/clang/tools/dxcompiler/dxcdisassembler.cpp
DXIL_WORD = struct.Struct('<I')
DXIL_PART = struct.Struct('<4sI')
DXIL_SHADER_HASH = struct.Struct('<I16s')  # flags, digest


def dxil_shader_hash(container):
    """Read the shader digest of a container already checked by dxil_container."""
    count, = DXIL_WORD.unpack_from(container, DXIL_CONTAINER_HEADER_BYTES - DXIL_WORD.size)
    end = DXIL_CONTAINER_HEADER_BYTES + count * DXIL_WORD.size
    if end <= len(container):
        for offset, in DXIL_WORD.iter_unpack(container[DXIL_CONTAINER_HEADER_BYTES:end]):
            if offset < end or offset + DXIL_PART.size > len(container):
                break
            kind, size = DXIL_PART.unpack_from(container, offset)
            start = offset + DXIL_PART.size
            if kind == b'HASH' and size == DXIL_SHADER_HASH.size and start + size <= len(container):
                return DXIL_SHADER_HASH.unpack_from(container, start)[1]
    raise RuntimeError('DXIL has no valid shader hash. Check the pinned Windows DXC tools.')


def depfile_dependencies(path):
    """Dependencies of a one-target depfile; Windows drive colons are not separators."""
    parts = re.split(r':\s', path.read_text(), maxsplit=1)
    if len(parts) != 2:
        raise RuntimeError(f'{path.name} is not a one-target depfile')
    return parts[1].strip()


def require_pinned_dxc(dxc_path, lock):
    """Require the pinned dxcompiler.dll and the dxil.dll that signs its output."""
    if not dxc_path:
        raise RuntimeError('DXIL builds require --dxc-path')
    pin = lock['dxc']
    for library, key in (('dxcompiler.dll', 'dxcompiler_sha256'), ('dxil.dll', 'dxil_sha256')):
        if hashlib.sha256((Path(dxc_path) / library).read_bytes()).hexdigest() != pin[key]:
            raise RuntimeError(f'{library} differs from SDK pin')


# Only the simple top-level signatures emitted by the pinned compiler. Skip arrays,
# entry points with semantics, generic declarations and functions with attributes.
DXIL_FUNCTION = re.compile(r'^(\w+) (\w+)\(([\w ,]*)\)\n(\{\n.*?^\})', re.MULTILINE | re.DOTALL)
DXIL_PARAMETER = re.compile(r'(?:(in|out|inout) )?(\w+) (\w+)')
DXIL_CALL_PREFIX = 'LudusDxilCall_'
# Measure expanded source before DXC inlining. Ignore line directives, whose
# absolute paths depend on the build host.
DXIL_INLINE_CHARACTERS = 20000
DXIL_DUPLICATE_CHARACTERS = 8000


def _dxil_layouts(source):
    """Scalar order for HLSL aggregate casts. Leave helpers with unknown field types inline."""
    layouts = {kind: [kind] for kind in ('int', 'uint', 'bool', 'float')}
    for kind in list(layouts):
        for size in (2, 3, 4):
            layouts[kind + str(size)] = [kind] * size
    for name, body in re.findall(r'^struct (\w+)\n\{(.*?)^\};', source, re.MULTILINE | re.DOTALL):
        fields = []
        for line in body.strip().splitlines():
            field = re.fullmatch(r'\s*(\w+)\s+\w+(?:\[int\((\d+)\)\])?;', line)
            if not field or field[1] not in layouts:
                break
            fields.extend(layouts[field[1]] * int(field[2] or 1))
        else:
            layouts[name] = fields
    return layouts


def _marshal_dxil_call(match, layouts):
    # SM 6.0 rejects vectors and structs at a non-inlined call. Group adjacent
    # scalars of the same type into arrays. A local aggregate cast on each side
    # preserves field order without reinterpreting floats, bools or packed words.
    result, name, parameters, body = match.groups()
    prefix = DXIL_CALL_PREFIX + name
    items = parameters.split(', ')
    if result != 'void':
        items.append(f'out {result} result')
    declarations, signature, actual, arguments = [], [], [], []
    before, unpack, pack, after = [], [], [], []
    for index, item in enumerate(items):
        parsed = DXIL_PARAMETER.fullmatch(item)
        if not parsed or parsed[2] not in layouts:
            return match.group()
        direction, kind, argument = parsed.groups()
        direction = direction or 'in'
        flat = f'{prefix}_type{index}'
        slot = f'{prefix}_slot{index}'
        value = f'value{index}'
        fields = []
        unpack.append(f'    {flat} {slot};')
        if direction != 'in':
            pack.append(f'    {slot} = ({flat}){value};')
        for number, (scalar, group) in enumerate(groupby(layouts[kind])):
            length = len(list(group))
            suffix = f'[{length}]' if length > 1 else ''
            field = f'field{number}'
            parameter = f'part{index}_{number}'
            fields.append(f'{scalar} {field}{suffix};')
            signature.append(f'{direction} {scalar} {parameter}{suffix}')
            actual.append(f'{slot}.{field}')
            if direction != 'out':
                unpack.append(f'    {slot}.{field} = {parameter};')
            if direction != 'in':
                pack.append(f'    {parameter} = {slot}.{field};')
        declarations.append(f'struct {flat} {{ {" ".join(fields)} }};')
        read = f' = ({flat}){argument}' if direction != 'out' else ''
        convert = f' = ({kind}){slot}' if direction != 'out' else ''
        before.append(f'    {flat} {slot}{read};')
        unpack.append(f'    {kind} {value}{convert};')
        if direction != 'in':
            destination = 'return' if result != 'void' and index == len(items) - 1 else f'{argument} ='
            after.append(f'    {destination} ({kind}){slot};')
        arguments.append(value)
    assign = '' if result == 'void' else arguments.pop() + ' = '
    invoke = f'{assign}{prefix}_body({", ".join(arguments)});'
    return '\n'.join([f'{result} {prefix}_body({parameters})', body, *declarations,
                      f'[noinline] void {prefix}({", ".join(signature)})', '{', *unpack, f'    {invoke}', *pack, '}',
                      f'{result} {name}({parameters})', '{', *before, f'    {prefix}({", ".join(actual)});', *after, '}'])


def compact_dxil_trace(source):
    """Retain the original signature at callers and use scalar and array arguments at the DXIL boundary."""
    if DXIL_CALL_PREFIX in source:
        raise RuntimeError('Reserved DXIL call prefix already used in the shader')
    layouts = _dxil_layouts(source)
    functions = DXIL_FUNCTION.finditer(source)
    # Count includes one definition. The first call needs a body even if it stays out of line.
    uses = Counter(re.findall(r'\b(\w+)\(', source))
    costs = {}
    pieces = []
    cursor = 0
    # Slang emits callees before callers. Include a callee's expanded size unless we
    # already moved it out of line. Charge the wrapper for declarations, input and output copies.
    for function in functions:
        _, name, parameters, body = function.groups()
        simple = re.sub(r'^#line[^\n]*|\s+', '', body, flags=re.MULTILINE)
        cost = len(simple) + sum(costs.get(call, 0) for call in re.findall(r'\b(\w+)\(', body))
        costs[name] = cost
        if not parameters or (cost <= DXIL_INLINE_CHARACTERS and (uses[name] - 2) * cost <= DXIL_DUPLICATE_CHARACTERS):
            continue
        if source[max(0, function.start() - 128):function.start()].rstrip().endswith(']'):
            continue
        rendered = _marshal_dxil_call(function, layouts)
        if rendered != function.group():
            pieces += [source[cursor:function.start()], rendered]
            cursor = function.end()
            costs[name] = 3 * len(parameters)
    if not cursor:
        raise RuntimeError('No large DXIL functions found. Check the pinned Slang HLSL format.')
    return ''.join([*pieces, source[cursor:]])


def compile_dxil(args, lock):
    # Thanks to the Slang team, "Supported Compilation Targets" (DXIL through DXC),
    # User Guide: https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/09-targets.html
    # Slang emits HLSL and has the pinned DXC compile and sign it. Reflect this
    # target independently: register b0, space 0 is the root constant buffer view.
    require_pinned_dxc(args.dxc_path, lock)
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    extra = [part for path in args.include for part in ('-I', path)] + ['-D' + value for value in args.define]
    commands, dependencies, entries, sizes, containers, interfaces = [], [], {}, {}, {}, {}
    stages = {'compute': args.compute} if args.compute else {'vertex': args.vertex, 'fragment': args.fragment}
    has_reflected_interface = args.raster or args.compute is not None
    for stage, source_entry in stages.items():
        artifact = output / f'{args.name}.{stage}.dxil'
        reflection = output / f'{stage}.reflection.json'
        depfile = output / f'{stage}.d'
        out_of_line = stage == 'compute' and getattr(args, 'dxil_out_of_line', False)
        hlsl = output / f'{args.name}.{stage}.hlsl'
        profile = ['-profile', 'sm_6_0', '-entry', source_entry, '-stage', stage]
        command = [args.compiler, args.source, '-target', 'hlsl' if out_of_line else 'dxil', *profile,
                   '-D', 'LUDUS_DXIL=1', '-o', str(hlsl if out_of_line else artifact),
                   '-reflection-json', str(reflection), '-depfile', str(depfile),
                   '-dxc-path', args.dxc_path, *extra]
        commands.append(command)
        if out_of_line:
            # Keep Slang's target reflection and dependencies. Only internal functions change.
            run(command)
            hlsl.write_text(compact_dxil_trace(hlsl.read_text(encoding='utf-8')), encoding='utf-8')
            command = [args.compiler, str(hlsl), '-target', 'dxil', *profile, '-pass-through', 'dxc',
                       '-dxc-path', args.dxc_path, '-o', str(artifact)]
            commands.append(command)
        if '52001' in run(command):
            raise RuntimeError('Slang could not load dxil.dll to sign the DXIL output')
        dependencies.append(depfile_dependencies(depfile))
        reflected = json.loads(reflection.read_text())['entryPoints']
        if len(reflected) != 1 or reflected[0]['stage'] != stage or reflected[0]['name'] != source_entry:
            raise RuntimeError('Expected one DXIL entry with the requested stage')
        if has_reflected_interface:
            from compile_raster import raster_interface
            interfaces[stage] = raster_interface(json.loads(reflection.read_text()), stage, dxil=True,
                                                 raster_storage=getattr(args, 'raster_storage', False))
        else:
            sizes[stage] = constant_buffer_uniform_size(reflection, 'DXIL', 'register b0, space 0')
        entries[stage] = source_entry
        containers[stage] = dxil_container(artifact)
    header = '#pragma once\n#include <ludus/foundation/base/types.h>\n#include <ludus/graphics/rhi/' + ('raster.h' if has_reflected_interface else 'render.h') + '>\n'
    header += f'namespace ludus::shaders::{args.name} {{\n'
    for stage in stages:
        data = containers[stage]
        header += f'alignas(4) inline constexpr foundation::uint8 {stage.upper()}_DXIL[] = {{\n'
        header += ',\n'.join('    ' + ', '.join(f'0x{x:02x}U' for x in data[i:i + 16]) for i in range(0, len(data), 16))
        header += '\n};\n'
        if has_reflected_interface:
            interface = interfaces[stage]
            label = stage.upper() + '_DXIL'
            if interface['entries']:
                header += f'inline constexpr graphics::rhi::RasterBinding {label}_BINDINGS[] = {{\n'
                for binding in interface['entries']:
                    storage_format = (f',.StorageFormat=graphics::rhi::RasterFormat::{binding["storage_format"]}'
                                      if 'storage_format' in binding else '')
                    header += '{' + f'.Binding={binding["binding"]},.Kind=graphics::rhi::RasterBindingKind::{binding["kind"]},.Visibility=graphics::rhi::RasterVisibility::{stage.title()},.MinSize={binding["size"]}{storage_format}' + '},\n'
                header += '};\n'
            if interface['inputs']:
                header += f'inline constexpr graphics::rhi::RasterShaderInput {label}_INPUTS[] = {{\n'
                for value in interface['inputs']:
                    header += '{' + f'{value["location"]},graphics::rhi::RasterVertexFormat::{value["format"]}' + '},\n'
                header += '};\n'
            members = [(binding['binding'], name, offset, binding['shapes'][name]) for binding in interface['entries']
                       for name, offset in binding.get('offsets', {}).items()]
            if len(members) > 64:
                raise RuntimeError('Uniform schema exceeds 64 top-level members')
            if members:
                header += f'inline constexpr graphics::rhi::RasterUniformMember {label}_MEMBERS[] = {{\n'
                for binding, member, offset, shape in members:
                    if re.fullmatch(r'[A-Za-z_]\w{0,62}', member) is None:
                        raise RuntimeError('Uniform member name exceeds the schema profile')
                    header += '{' + f'{binding},"{member}",{offset},graphics::rhi::RasterUniformShape::{shape}' + '},\n'
                header += '};\n'
            header += f'inline graphics::rhi::RasterShaderDescription {stage.title()}() noexcept {{\n graphics::rhi::RasterShaderDescription result;\n'
            header += f' result.Artifact.Stage = graphics::rhi::ShaderStage::{stage.title()}; result.Artifact.Dxil = {label}; result.Artifact.DxilEntry = "{entries[stage]}";\n'
            header += f' result.Artifact.DebugName = {{"{args.name}", {len(args.name)}}};\n'
            if interface['entries']:
                header += f' result.Bindings = {label}_BINDINGS;\n'
            if interface['inputs']:
                header += f' result.Inputs = {label}_INPUTS;\n'
            for axis, size in enumerate(interface.get('workgroup', [])):
                header += f' result.WorkgroupSize[{axis}] = {size};\n'
            if members:
                header += f' result.UniformMembers = {label}_MEMBERS;\n'
            header += ' return result;\n}\n'
        else:
            header += f'inline graphics::rhi::ShaderDescription {stage.title()}() noexcept {{\n'
            header += f' graphics::rhi::ShaderDescription result; result.Stage = graphics::rhi::ShaderStage::{stage.title()};\n'
            header += f' result.UniformSize = {sizes[stage]}; result.Dxil = {stage.upper()}_DXIL; result.DxilEntry = "{entries[stage]}";\n return result;\n}}\n'
    header += '}\n'
    pin = lock['dxc']
    manifest = {'compiler': lock['slang'], 'dxc': {'version': pin['version'], 'sha256': pin['sha256']},
                'commands': commands, 'uniform_sizes': sizes, 'interfaces': interfaces, 'dxil_entries': entries, 'profiles': {'dxil': 'sm_6_0'},
                'sha256': {f'{args.name}.{stage}.dxil': hashlib.sha256(containers[stage]).hexdigest()
                           for stage in stages},
                'layout': 'See separate DXIL reflection JSON; never assume packing equality.'}
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    target = output / f'{args.name}.h'
    escaped_target = str(target).replace(' ', '\\ ').replace('#', '\\#')
    (output / 'shader.d').write_text(escaped_target + ': ' + ' '.join(dependencies) + '\n')
    # Header last: compilation/reflection failures cannot complete the command.
    target.write_text(header)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('source', 'output', 'name', 'compiler', 'lock'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--vertex')
    parser.add_argument('--fragment')
    parser.add_argument('--compute')
    parser.add_argument('--validator')
    parser.add_argument('--worker-socket')
    parser.add_argument('--worker-identity')
    parser.add_argument('--metal', action='store_true')
    # Windows hosts: compile and sign DXIL with the pinned DXC libraries in this directory.
    parser.add_argument('--dxil', action='store_true')
    parser.add_argument('--dxil-out-of-line', action='store_true')
    parser.add_argument('--dxc-path')
    parser.add_argument('--raster', action='store_true')
    parser.add_argument('--fragment-storage', action='store_true')
    # R12b: vertex storage reads, fragment storage writes and fragment storage textures.
    # Implies --fragment-storage: no GLSL ES (WebGL 2) artifact is produced.
    parser.add_argument('--raster-storage', action='store_true')
    parser.add_argument('--native-ray-queries', action='store_true')
    parser.add_argument('--native-ray-pipeline', action='store_true')
    parser.add_argument('--native-ray-storage', default='{}')
    parser.add_argument('--graph-software-rays', action='store_true')
    # Graph stage only: {binding: reflected std430 record} of each native record that the stage may hold in
    # byte-address storage (DXIL records over 2,048 bytes; ludus_tools/render_graph_buffers.py).
    parser.add_argument('--graph-native-records', default='{}')
    parser.add_argument('--graph-storage-texture', action='store_true')
    parser.add_argument('--native-binding-arrays', action='store_true')
    parser.add_argument('--runtime-binding-arrays', action='store_true')
    parser.add_argument('--include', action='append', default=[])
    parser.add_argument('--define', action='append', default=[])
    # Optional build-time SPIR-V -> GLSL ES 3.00 translator for the WebGL 2
    # browser backend artifact. When absent, SPIR-V/WGSL builds are unchanged.
    parser.add_argument('--spirv-cross')
    parser.add_argument('--spirv-cross-lock')
    parser.add_argument("--graph-forward-material", action="store_true", help="Admit the verified renderer forward material resource interface")
    parser.add_argument("--graph-stage", choices=("vertex", "fragment", "compute"))
    parser.add_argument("--graph-target", choices=("spirv", "wgsl", "metal", "glsl", "dxil"))
    parser.add_argument("--shader-debug", action="store_true", help="request standard debug information for a graph stage")
    parser.add_argument("--line-map", action="store_true",
                        help="also write the graph stage's checked source line information (editor Target Code)")
    parser.add_argument('--native-float64', action='store_true',
                        help='Build a native SPIR-V or DXIL stage without portable browser artifacts')
    args = parser.parse_args()
    if args.native_float64 and (args.metal or args.graph_stage or not (args.raster or args.compute) or args.spirv_cross):
        parser.error('--native-float64 requires Vulkan or D3D12 raster or compute. Use float32/Complex32 on other targets.')
    if args.shader_debug and not args.graph_stage:
        parser.error('--shader-debug requires --graph-stage')
    if args.line_map and not args.graph_stage:
        parser.error('--line-map requires --graph-stage')
    if args.raster_storage:
        if not args.raster or args.compute or args.graph_stage:
            raise RuntimeError('Raster storage requires raster vertex/fragment stages')
        args.fragment_storage = True
    if args.graph_forward_material and args.graph_stage not in ('vertex', 'fragment'):
        raise RuntimeError('Forward material resources require a closed generated raster graph stage')
    lock = json.loads(Path(args.lock).read_text())
    uses_native_worker = args.worker_socket and not args.native_ray_pipeline and (not args.native_ray_queries or args.graph_stage)
    if not uses_native_worker and run([args.compiler, '-version']).strip() != lock['slang']['version']:
        raise RuntimeError('Slang version differs from SDK pin')
    if not re.fullmatch(r'[A-Za-z_][A-Za-z_0-9]*', args.name):
        raise RuntimeError('Invalid shader name')
    if args.fragment_storage and not ((args.raster and not args.compute) or args.graph_stage == 'fragment'):
        raise RuntimeError('Fragment storage requires raster stages')
    if args.runtime_binding_arrays and (not args.native_binding_arrays or not args.raster or args.metal):
        raise RuntimeError("Runtime binding arrays require native Vulkan raster stages")
    if args.graph_stage or args.graph_target:
        if not args.graph_stage or not args.graph_target or args.compute or args.vertex or args.fragment or args.raster or args.metal or args.include or args.define or args.native_binding_arrays or args.runtime_binding_arrays:
            raise RuntimeError("Graph stages require a closed generated source and exactly one target/stage")
        from compile_graph_stage import compile_graph_stage
        compile_graph_stage(args, lock)
        return
    if args.worker_socket and not (args.raster or args.compute):
        raise RuntimeError('Native worker requires graph, raster or compute stages; fullscreen compatibility stays offline')
    if args.native_binding_arrays and not (args.raster or args.compute):
        raise RuntimeError("Native binding arrays require raster or compute stages")
    if args.compute and (args.vertex or args.fragment or args.raster):
        raise RuntimeError("Compute is mutually exclusive with raster/fullscreen stages")
    if not args.compute and (not args.vertex or not args.fragment):
        raise RuntimeError("Raster/fullscreen compilation requires vertex and fragment entries")
    if args.dxil:
        if (args.metal or args.spirv_cross or args.validator or args.worker_socket or args.native_binding_arrays or
                args.native_ray_queries or args.native_ray_pipeline or args.graph_software_rays):
            raise RuntimeError('DXIL builds support scalar fullscreen, raster and compute stages without ray queries')
        compile_dxil(args, lock)
        return
    if args.raster or args.compute:
        from compile_raster import compile_raster
        compile_raster(args, lock)
        return
    if args.metal:
        compile_metal(args, lock)
        return
    if not args.validator:
        raise RuntimeError('SPIR-V/WGSL builds require --validator')
    if hashlib.sha256(Path(args.validator).read_bytes()).hexdigest() != lock['spirv_tools']['val_sha256']:
        raise RuntimeError('SPIR-V validator differs from SDK pin')
    if not re.fullmatch(r'[A-Za-z_][A-Za-z_0-9]*', args.name):
        raise RuntimeError('Invalid shader name')
    cross_lock = None
    if args.spirv_cross:
        if not args.spirv_cross_lock:
            raise RuntimeError('GLSL ES build requires --spirv-cross-lock to pin the translator')
        cross_lock = json.loads(Path(args.spirv_cross_lock).read_text())['spirv_cross']
        tool = Path(args.spirv_cross).resolve()
        build = json.loads(Path(str(tool) + '.build.json').read_text())
        for key in ('tag', 'commit', 'source_sha256'):
            if build.get(key) != cross_lock[key]:
                raise RuntimeError('SPIRV-Cross source identity differs from SDK pin')
        if build.get('binary_sha256') != hashlib.sha256(tool.read_bytes()).hexdigest():
            raise RuntimeError('SPIRV-Cross binary differs from verified build')
    output = Path(args.output); output.mkdir(parents=True, exist_ok=True)
    extra = [part for path in args.include for part in ('-I', path)] + ['-D' + value for value in args.define]
    commands = []; dependencies = []
    entries = {}
    for stage, source_entry in (('vertex', args.vertex), ('fragment', args.fragment)):
        binary = output / f'{args.name}.{stage}.spv'
        depfile = output / f'{stage}.d'
        command = [args.compiler, args.source, '-target', 'spirv', '-profile', 'spirv_1_3', '-entry', source_entry,
                   '-stage', stage, '-o', str(binary), '-reflection-json', str(output / f'{stage}.reflection.json'), '-depfile', str(depfile), *extra]
        commands.append(command); run(command)
        run([args.validator, '--target-env', 'vulkan1.1', str(binary)])
        dependencies.append(depfile.read_text().split(':', 1)[1].strip())
        entries[stage] = entry(binary)
    wgsl = output / f'{args.name}.wgsl'; depfile = output / 'wgsl.d'
    command = [args.compiler, args.source, '-target', 'wgsl', '-profile', 'sm_6_0', '-entry', args.vertex,
               '-entry', args.fragment, '-o', str(wgsl), '-reflection-json', str(output / 'wgsl.reflection.json'), '-depfile', str(depfile), *extra]
    commands.append(command); run(command); dependencies.append(depfile.read_text().split(':', 1)[1].strip())
    sizes = {stage: uniform_size(output / f'{stage}.reflection.json') for stage in ('vertex', 'fragment', 'wgsl')}
    code = verify_wgsl_finite_constants(wgsl.read_text())
    bindings = re.findall(r'@binding\((\d+)\)\s+@group\((\d+)\)\s+var<(\w+)>', code)
    if any(binding != ('0', '0', 'uniform') for binding in bindings) or len(bindings) > 1:
        raise RuntimeError('Emitted WGSL resources do not fit the fullscreen binding contract')
    wgsl_entries = dict(re.findall(r'@(vertex|fragment)\s+fn\s+(\w+)', code))
    if set(wgsl_entries) != {'vertex', 'fragment'}:
        raise RuntimeError('Expected one vertex and one fragment WGSL entry')

    # Optional GLSL ES 3.00 artifacts (WebGL 2). Each stage is translated from the
    # GLSL-specific validated SPIR-V by the pinned translator. LUDUS_GLSL_ES
    # permits the authored source to normalize fragment coordinates without
    # patching generated text. Its depfiles also participate in rebuilds.
    glsl_es = {}
    glsl_es_entries = {}
    glsl_es_layout_data = None
    if args.spirv_cross:
        for stage in ('vertex', 'fragment'):
            essl = output / f'{args.name}.{stage}.essl'
            binary = output / f'{args.name}.{stage}.glsl-es.spv'
            depfile = output / f'{stage}.glsl-es.d'
            command = [args.compiler, args.source, '-target', 'spirv', '-profile', 'spirv_1_3',
                       '-entry', args.vertex if stage == 'vertex' else args.fragment, '-stage', stage,
                       '-D', 'LUDUS_GLSL_ES=1', '-o', str(binary), '-reflection-json',
                       str(output / f'{stage}.glsl-es.reflection.json'), '-depfile', str(depfile), *extra]
            commands.append(command); run(command)
            binary.write_bytes(reverse_vertical_derivatives(binary.read_bytes()))
            run([args.validator, '--target-env', 'vulkan1.1', str(binary)])
            dependencies.append(depfile.read_text().split(':', 1)[1].strip())
            command = [args.spirv_cross, '--version', '300', '--es', '--fixup-clipspace', '--output', str(essl), str(binary)]
            commands.append(command); run(command)
            text = essl.read_text()
            glsl_es_contract(text)
            glsl_es[stage] = text
            # Generated GLSL ES always links through main.
            glsl_es_entries[stage] = 'main'
        glsl_es_layout_data = glsl_es_layout(glsl_es['fragment'])
        if glsl_es_layout_data['size'] != sizes['fragment']:
            raise RuntimeError('GLSL ES std140 block size differs from the reflected uniform size')
        if glsl_es_layout_data['binding'] != 0:
            raise RuntimeError('GLSL ES uniform block is not at binding 0')
        sizes['glsl_es'] = glsl_es_layout_data['size']
        if sizes['glsl_es'] != sizes['wgsl']:
            raise RuntimeError('GLSL ES and WGSL uniform upload sizes differ')
        for target in ('vertex', 'fragment', 'wgsl'):
            reflected = json.loads((output / f'{target}.reflection.json').read_text())
            if reflected.get('parameters'):
                fields = reflected['parameters'][0]['type']['elementType']['fields']
                offsets = {field['name']: field['binding']['offset'] for field in fields}
                if offsets != glsl_es_layout_data['offsets']:
                    raise RuntimeError('Per-target uniform member offsets differ from GLSL ES std140')
        vertex_layout = glsl_es_layout(glsl_es['vertex'])
        if vertex_layout['size'] and vertex_layout != glsl_es_layout_data:
            raise RuntimeError('GLSL ES stage uniform layouts differ')

    header = '#pragma once\n#include <ludus/foundation/base/config.h>\n#include <ludus/graphics/rhi/render.h>\n'
    header += f'namespace ludus::shaders::{args.name} {{\n#if !defined(LUDUS_PLATFORM_WEB)\n'
    for stage in ('vertex', 'fragment'):
        data = (output / f'{args.name}.{stage}.spv').read_bytes()
        words = struct.unpack('<' + 'I' * (len(data) // 4), data)
        header += f'inline constexpr foundation::uint32 {stage.upper()}_SPIRV[] = {{\n'
        header += ',\n'.join('    ' + ', '.join(f'0x{x:08x}U' for x in words[i:i+8]) for i in range(0, len(words), 8)) + '\n};\n'
    if ')LUDUS_WGSL"' in code:
        raise RuntimeError('WGSL conflicts with header delimiter')
    header += '#else\ninline constexpr char WGSL[] = R"LUDUS_WGSL(' + code + ')LUDUS_WGSL";\n'
    if args.spirv_cross:
        # C++ raw-string delimiters are limited to 16 characters; keep them short.
        delimiters = {'vertex': 'LUDUS_ESV', 'fragment': 'LUDUS_ESF'}
        for stage in ('vertex', 'fragment'):
            text = glsl_es[stage]
            delimiter = delimiters[stage]
            if f'){delimiter}"' in text:
                raise RuntimeError('GLSL ES conflicts with header delimiter')
            header += f'inline constexpr char {stage.upper()}_GLSL_ES[] = R"{delimiter}(' + text + f'){delimiter}";\n'
    header += '#endif\n'
    for stage in ('vertex', 'fragment'):
        header += f'inline graphics::rhi::ShaderDescription {stage.title()}() noexcept {{\n graphics::rhi::ShaderDescription result; result.Stage = graphics::rhi::ShaderStage::{stage.title()};\n'
        header += '#if defined(LUDUS_PLATFORM_WEB)\n'
        header += f' result.UniformSize = {sizes["wgsl"]}; result.Wgsl = WGSL; result.WgslEntry = "{wgsl_entries[stage]}";\n'
        if args.spirv_cross:
            header += f' result.GlslEs = {stage.upper()}_GLSL_ES; result.GlslEsEntry = "{glsl_es_entries[stage]}";\n'
        header += f'#else\n result.UniformSize = {sizes[stage]}; result.Spirv = {stage.upper()}_SPIRV; result.SpirvEntry = "{entries[stage]}";\n#endif\n return result;\n}}\n'
    header += '}\n'
    target = output / f'{args.name}.h'
    # Header last: failed compiler/validator never presents a completed build output.
    target.write_text(header)
    escaped_target = str(target).replace(' ', '\\ ').replace('#', '\\#')
    (output / 'shader.d').write_text(escaped_target + ': ' + ' '.join(dependencies) + '\n')
    manifest = {'compiler': lock['slang'], 'commands': commands,
        'uniform_sizes': sizes, 'spirv_entries': entries, 'wgsl_entries': wgsl_entries, 'profiles': {'spirv': 'spirv_1_3', 'wgsl': 'sm_6_0'},
        'sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir() if p.suffix in ('.spv', '.wgsl', '.essl')},
        'layout': 'See separate per-target reflection JSON; never assume packing equality.'}
    if args.spirv_cross:
        manifest['profiles']['glsl_es'] = '300 es'
        manifest['glsl_es_entries'] = glsl_es_entries
        manifest['glsl_es_translator'] = {'tag': cross_lock.get('tag'), 'commit': cross_lock.get('commit'),
                                          'source_sha256': cross_lock.get('source_sha256')}
        manifest['glsl_es_layout'] = glsl_es_layout_data
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')

if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ValueError, KeyError) as error:
        print('Ludus shader build: ' + explain_unsupported_float64(str(error)), file=sys.stderr)
        sys.exit(1)
