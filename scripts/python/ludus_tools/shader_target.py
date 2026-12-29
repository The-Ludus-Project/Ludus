"""Generated target code for one shader program context and its source line map (code editor M7).

The program is compiled by render_graph_build.compile_program, the build's own stage compiler,
from the same immutable draft snapshot that shader assistance captures, so the text is the
artifact the build would produce for those inputs. Metal's line map is read from the
artifact's own directives. For the other targets the stage helper compiles
them once more with line information and checks it against the artifact
(compile_graph_stage.write_line_map): WGSL and GLSL ES keep the artifact text and take maps
from directive copies. SPIR-V and DXIL use checked assembly. Nothing is
inferred from symbol names.

Thanks to the Slang contributors for the line directives and line information that Slang emits
(slangc `-line-directive-mode` and `-g`, Slang Command Line Options):
https://docs.shader-slang.org/en/stable/external/slang/docs/command-line-slangc-reference.html
and to the Khronos SPIR-V Specification, section 3.43.2 "Debug Instructions", for OpLine scope:
https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html
"""
import json
from pathlib import Path
import re
import shutil
import tempfile

from . import render_graph_build as build
from . import render_graph_language as language
from .shader_context import select_program_context

MAPPED_TARGETS = ('metal', 'wgsl', 'spirv', 'glsl', 'dxil')
LINE_SOURCES = {'wgsl': 'artifact.lines.wgsl', 'spirv': 'artifact.lines.spvasm',
                'glsl': 'artifact.lines.essl', 'dxil': 'artifact.lines.dxil.json'}
MAX_TARGET_TEXT_BYTES = build.MAX_BYTES
TARGET_DIRECTORY_PREFIX = 'target-'
WRAPPER = 'wrapper.slang'
LUSL_METAL_MAPPING_NOTE = 'Build artifact with shader debug off. Optimization can combine or omit source statements.'
LINE_DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*line[ \t]+(\d+)(?:[ \t]+"((?:[^"\\]|\\.)*)")?[ \t]*$')
ESCAPE = re.compile(r'\\(.)')
SPIRV_STRING = re.compile(r'^[ \t]*(%[\w.]+)[ \t]*=[ \t]*OpString[ \t]+"((?:[^"\\]|\\.)*)"')
SPIRV_LINE = re.compile(r'^[ \t]*OpLine[ \t]+(%[\w.]+)[ \t]+(\d+)\b')
SPIRV_NO_LINE = re.compile(r'^[ \t]*OpNoLine\b')
# Block terminators end an OpLine's scope (SPIR-V 2.2.5 and 3.43.2).
SPIRV_TERMINATOR = re.compile(r'^[ \t]*(?:%[\w.]+[ \t]*=[ \t]*)?Op(?:Branch|BranchConditional|Switch|Return|ReturnValue|'
                              r'Kill|Unreachable|TerminateInvocation|IgnoreIntersectionKHR|TerminateRayKHR|'
                              r'EmitMeshTasksEXT|FunctionEnd)\b')


class SourceFiles:
    """The files that generated lines name, as RenderGraphTargetCode lists them.

    A name is a package-relative path when it is under `source_root` and in `editable`,
    which maps package-relative source paths to their line counts; otherwise it is the generated
    wrapper or an SDK include, shown by label and mapped nowhere.
    """

    def __init__(self, source_root, editable):
        self.roots = [Path(source_root)]
        if self.roots[0].resolve() != self.roots[0]:
            self.roots.append(self.roots[0].resolve())
        self.editable = editable
        self.files = []
        self.indices = {}

    def add(self, name):
        """The index of the file `name` (escapes decoded) names, adding it when it is new."""
        path = Path(ESCAPE.sub(r'\1', name))
        relative = None
        if path.is_absolute() is False:
            relative = path.as_posix()
        else:
            for root in self.roots:
                if path.is_relative_to(root):
                    relative = path.relative_to(root).as_posix()
                    break
        if relative is not None and relative in self.editable:
            entry = {'file': relative, 'label': relative}
        elif relative == WRAPPER:
            entry = {'file': '', 'label': 'generated wrapper'}
        else:
            entry = {'file': '', 'label': relative if relative is not None else path.name}
        key = (entry['file'], entry['label'])
        if key not in self.indices:
            self.indices[key] = len(self.files)
            self.files.append(entry)
        return self.indices[key]

    def entry(self, index, number):
        """The map entry of 1-based line `number` of file `index`, or None past its end."""
        if index is None or number < 1:
            return None
        name = self.files[index]['file']
        return [index, number] if name == '' or number <= self.editable.get(name, 0) else None


def map_line_directives(text, source_root, editable, keep_directives=True, *, skip_blank_lines=False, explicit_only=False):
    """Map each line of generated `text` to the source line its `#line` directives name.

    `editable` maps package-relative source paths to their line counts. Returns (files, lines).
    `lines` has one entry per generated line: None for a directive, a line before the first
    directive or a line counted past the end of its source, else [file index, 1-based source
    line]. `files` lists {'file', 'label'}: 'file' is the package-relative path when the named
    file is under `source_root` and in `editable`, else empty (the generated wrapper or an SDK
    include), and 'label' is the path as shown. A `#line N` without a name keeps the file.
    Without keep_directives, directive lines have no entry, so `lines` describes the text with
    its directives removed. With skip_blank_lines, blank lines still advance the source line
    counter but do not participate in navigation. For SPIRV-Cross, explicit_only maps only
    the line following a directive, never an inferred source line for a generated brace.
    """
    sources = SourceFiles(source_root, editable)
    lines = []
    current = None
    number = 0
    for line in text.split('\n'):
        match = LINE_DIRECTIVE.match(line.rstrip('\r'))
        if match is not None:
            number = int(match[1])
            if match[2] is not None:
                current = sources.add(match[2])
            if keep_directives is True:
                lines.append(None)
            continue
        lines.append(None if skip_blank_lines and not line.strip() else sources.entry(current, number))
        if explicit_only:
            current = None
        number += 1
    return sources.files, lines


def align_visible_lines(text, mapped_text, mapped_lines):
    """Carry `mapped_lines`, one entry per line of `mapped_text`, over to `text`.

    The two texts differ only in blank lines (the stage helper checks this), so the k-th
    non-blank line of each are the same code. Blank lines of `text` map nowhere.
    """
    visible = [entry for line, entry in zip(mapped_text.split('\n'), mapped_lines) if line.strip() != '']
    lines = []
    for line in text.split('\n'):
        if line.strip() == '':
            lines.append(None)
            continue
        build.require(len(visible) > 0, 'Source', 'target', 'generated code differs from its line information')
        lines.append(visible.pop(0))
    build.require(len(visible) == 0, 'Source', 'target', 'generated code differs from its line information')
    return lines


def map_spirv_lines(text, source_root, editable):
    """Map each line of SPIR-V assembly `text` to the source line of its `OpLine` scope.

    An OpLine applies to the instructions after it up to the next OpLine or OpNoLine or the end
    of the block, whose terminator it still covers. OpLine and OpNoLine themselves, declarations
    outside a scope, comments and blank lines map nowhere. Returns (files, lines) as
    map_line_directives does.
    """
    sources = SourceFiles(source_root, editable)
    strings = {}
    lines = []
    current = None
    for line in text.split('\n'):
        string = SPIRV_STRING.match(line)
        if string is not None:
            strings[string[1]] = string[2]
            lines.append(None)
            continue
        match = SPIRV_LINE.match(line)
        if match is not None:
            name = strings.get(match[1])
            current = None if name is None else (sources.add(name), int(match[2]))
            lines.append(None)
            continue
        if SPIRV_NO_LINE.match(line) is not None:
            current = None
            lines.append(None)
            continue
        code = line.split(';', 1)[0].strip()
        lines.append(sources.entry(*current) if current is not None and code != '' else None)
        if SPIRV_TERMINATOR.match(line) is not None:
            current = None
    return sources.files, lines


def decode_llvm_string(value):
    """LLVM assembly escapes bytes with two hex digits and backslashes with a pair."""
    return re.sub(rb'\\([0-9A-Fa-f]{2}|\\)', lambda match: b'\\' if match[1] == b'\\'
                  else bytes.fromhex(match[1].decode()), value.encode()).decode('utf-8', errors='replace')


def dxil_location(metadata, identity):
    """Resolve the innermost source scope. An inlinedAt call site does not own the instruction."""
    location = metadata.get(identity, '')
    if not location.startswith('!DILocation('):
        return None
    line = re.search(r'\bline: (\d+)', location)
    scope = re.search(r'\bscope: !(\d+)', location)
    visited = set()
    while line and scope and scope[1] not in visited:
        visited.add(scope[1])
        node = metadata.get(scope[1], '')
        file = re.search(r'\bfile: !(\d+)', node)
        if file:
            node = metadata.get(file[1], '')
        if node.startswith('!DIFile('):
            filename = re.search(r'filename: "((?:[^"\\]|\\.)*)"', node)
            if not filename:
                return None
            return filename[1], int(line[1])
        scope = re.search(r'\bscope: !(\d+)', node)
    return None


def map_dxil_lines(text, information, source_root, editable):
    """Attach explicit DXC locations to the corresponding rows of the plain disassembly.

    A location is a line of the HLSL embedded in the debug module; that text's `#line`
    directives name the package source.
    """
    source = information['source']
    files, generated = map_line_directives(decode_llvm_string(source['text']), source_root, editable)
    lines = [None] * len(text.split('\n'))
    for index, identity in information['locations'].items():
        location = dxil_location(information['metadata'], identity)
        if location and location[0] == source['name'] and 1 <= location[1] <= len(generated):
            lines[int(index)] = generated[location[1] - 1]
    build.require(any(lines), 'Source', 'dxil',
                  'DXC emitted no usable source locations. Choose another Target Code profile.')
    return files, lines


def target_profiles(value, target):
    """Reject unsupported profiles before requesting tools they would need."""
    profiles = [profile for profile in MAPPED_TARGETS if profile in value['profiles']]
    build.require(target in profiles, 'Source', target,
                  f'the package does not build {target}; choose {" or ".join(profiles) or "a target it builds"}, '
                  f'or add {target} to the build manifest profiles')
    return profiles


def is_editable_source(snapshot, relative):
    """Only authored package files can be selected or opened in the source editor."""
    return relative in snapshot.files and relative not in snapshot.external and relative not in snapshot.generated


def add_language_closures(snapshot, programs, closures, helper):
    """Add to each LUSL program's closure the package LUSL files its lowering read.

    prepare_sources points a LUSL program at its generated Slang module, so its closure names
    that module only. luslc writes package-relative `#line` directives for the `.lusl` and
    `.luslh` files it read, and Slang carries them into the target code, so those files are the
    program's editable sources. SDK headers and generated graph headers are not.
    """
    read = {}
    for identity, program in programs.items():
        authored = program.get('language_source')
        if authored is None:
            continue
        if authored not in read:
            files = language._collect(snapshot, helper, build, authored)
            read[authored] = [relative for relative in files if is_editable_source(snapshot, relative)]
        closures[identity] = sorted({*closures[identity], *read[authored]})
    return closures


def export_target(manifest, output, source, *, helper, compiler, context=None, root=None, target='metal', cancel=None,
                  validator=None, spirv_cross=None, dxc=None):
    """Compile the program context that includes `source` to `target` code and map its lines.

    Inputs are an immutable draft snapshot (root) as for export_context; `output` is a
    separate owned temporary directory whose compile work directory is removed before
    returning. `source` is a Slang or LUSL source; a LUSL program compiles its lowered module,
    whose line directives name the LUSL files.
    Only profiles in the manifest are available. SPIR-V and GLSL need the validator,
    GLSL also needs SPIRV-Cross, and DXIL needs the pinned Windows DXC libraries.
    """
    snapshot, value, schemas, programs, _, _, closures, _, _, _, _ = build.prepare_sources(
        manifest, helper, root=root, compiler=compiler, cancel=cancel, allow_resource_upgrades=True)
    build.require(is_editable_source(snapshot, source), 'Source', source,
                  'choose an authored package shader source in the build closure')
    profiles = target_profiles(value, target)
    closures = add_language_closures(snapshot, programs, dict(closures), Path(helper).resolve())
    candidates, selected = select_program_context(value, programs, closures, source, context)
    program = programs[selected]
    is_lusl = 'language_source' in program
    build.require(not (program.get('native_ray_pipeline') or program.get('native_ray_queries') or
                       program.get('software_ray_queries')), 'Source', selected,
                  'ray program target code is translated or legalized after compilation and has no source map')
    build.require(target not in LINE_SOURCES or not program.get('shader_debug'), 'Source', selected,
                  f'Turn shader debug off to map {target} target code.')
    build.require(target not in ('spirv', 'glsl') or validator, 'Tools', 'validator',
                  'Select project shader tools or supply the pinned SPIR-V validator with --validator.')
    build.require(target != 'glsl' or spirv_cross, 'Tools', 'spirv-cross',
                  'Select project shader tools or supply the pinned translator with --spirv-cross.')
    if target == 'dxil':
        from .shader_tools import REPAIR_MESSAGE
        build.require(dxc and all((Path(dxc) / name).is_file() for name in ('dxcompiler.dll', 'dxil.dll')),
                      'Tools', 'dxil', 'DXIL requires the pinned Windows DXC libraries. Supply --dxc-path or use '
                      'project shader tools. ' + REPAIR_MESSAGE)
    output = Path(output).resolve()
    build.require(not snapshot.root.is_relative_to(output) and not output.is_relative_to(snapshot.root),
                  'Source', str(output), 'target output must be separate from source snapshot')
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=TARGET_DIRECTORY_PREFIX, dir=output))
    try:
        tools = {'tool/slangc': Path(compiler).resolve()}
        if validator:
            tools['tool/spirv-val'] = Path(validator).resolve()
        if spirv_cross:
            tools['tool/spirv-cross'] = Path(spirv_cross).resolve()
        if dxc:
            tools['tool/dxcompiler.dll'] = (Path(dxc) / 'dxcompiler.dll').resolve()
        artifact, result = build.compile_program(program, schemas, closures[selected], snapshot, work,
                                                 Path(helper).resolve(), tools, target, cancel,
                                                 line_map=target in LINE_SOURCES)
        editable = {relative: len(snapshot.files[relative].decode('utf-8', errors='replace').splitlines())
                    for relative in closures[selected] if is_editable_source(snapshot, relative)}

        def read_text(name):
            data = (artifact / name).read_bytes()
            build.require(len(data) <= MAX_TARGET_TEXT_BYTES, 'Capacity', selected, 'generated target code exceeds limit')
            return data.decode('utf-8')

        if target == 'spirv':
            text = read_text(LINE_SOURCES[target])
            files, lines = map_spirv_lines(text, work / 'source', editable)
        elif target == 'dxil':
            text = read_text('artifact.dxilasm')
            files, lines = map_dxil_lines(text, json.loads(read_text(LINE_SOURCES[target])), work / 'source', editable)
        elif target in ('wgsl', 'glsl'):
            text = read_text(result['artifact'])
            mapped = read_text(LINE_SOURCES[target])
            files, mapped_lines = map_line_directives(mapped, work / 'source', editable, keep_directives=False,
                                                       explicit_only=target == 'glsl')
            if target == 'glsl':
                # The stage checked every line, including blanks, against the artifact.
                lines = mapped_lines
            else:
                visible = '\n'.join(line for line in mapped.split('\n') if LINE_DIRECTIVE.match(line.rstrip('\r')) is None)
                lines = align_visible_lines(text, visible, mapped_lines)
        else:
            text = read_text(result['artifact'])
            files, lines = map_line_directives(text, work / 'source', editable, skip_blank_lines=is_lusl)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    snapshot.verify()
    # Thanks to Tim Jones, "Introducing Shader Playground", Permalinks
    # https://timjones.io/blog/archive/2018/05/19/introducing-shader-playground#permalinks
    # Preserve the selection and settings locally. A header can disappear from the
    # line map, and the displayed assembly is separate from the binary being identified.
    payload = {'version': 1, 'contexts': candidates, 'context': selected, 'stage': program['stage'],
               'target': target, 'profiles': profiles, 'entry': result.get('entry', ''),
               'manifest': Path(manifest).resolve().relative_to(snapshot.root).as_posix(),
               'source': source, 'source_sha256': build.digest(snapshot.files[source]),
               'artifact_sha256': result['sha256'], 'compiler_options': result.get('compiler_options'),
               'text': text, 'files': files, 'lines': lines}
    if target == 'metal' and is_lusl and not program.get('shader_debug'):
        payload['line_mapping_note'] = LUSL_METAL_MAPPING_NOTE
    return payload
