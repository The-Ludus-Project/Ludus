"""Generated target code for one shader program context and its source line map (code editor M7).

The program is compiled by render_graph_build.compile_program, the build's own stage compiler,
from the same immutable draft snapshot that shader assistance captures, so the text is the
artifact the build would produce for those inputs. Metal's line map is read from the
artifact's own `#line` directives. WGSL and SPIR-V carry none, so the stage helper compiles
them once more with line information and checks it against the artifact
(compile_graph_stage.write_line_map): WGSL keeps the artifact text and takes the map from a
directive copy, and SPIR-V is shown as assembly with its `OpLine` instructions. Nothing is
inferred from symbol names.

Thanks to the Slang contributors for the line directives and line information that Slang emits
(slangc `-line-directive-mode` and `-g`, Slang Command Line Options):
https://docs.shader-slang.org/en/stable/external/slang/docs/command-line-slangc-reference.html
and to the Khronos SPIR-V Specification, section 3.43.2 "Debug Instructions", for OpLine scope:
https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html
"""
from pathlib import Path
import re
import shutil
import tempfile

from . import render_graph_build as build
from . import render_graph_language as language
from .shader_context import select_program_context

# Targets with a line map: Metal from its `#line` directives, WGSL and SPIR-V from the stage
# helper's line information. DXIL is binary with no line information Slang can disassemble, and
# GLSL is translated from SPIR-V by SPIRV-Cross and names files by number.
MAPPED_TARGETS = ('metal', 'wgsl', 'spirv')
LINE_SOURCES = {'wgsl': 'artifact.lines.wgsl', 'spirv': 'artifact.lines.spvasm'}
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
        if index is None:
            return None
        name = self.files[index]['file']
        return [index, number] if name == '' or number <= self.editable.get(name, 0) else None


def map_line_directives(text, source_root, editable, keep_directives=True, *, skip_blank_lines=False):
    """Map each line of generated `text` to the source line its `#line` directives name.

    `editable` maps package-relative source paths to their line counts. Returns (files, lines).
    `lines` has one entry per generated line: None for a directive, a line before the first
    directive or a line counted past the end of its source, else [file index, 1-based source
    line]. `files` lists {'file', 'label'}: 'file' is the package-relative path when the named
    file is under `source_root` and in `editable`, else empty (the generated wrapper or an SDK
    include), and 'label' is the path as shown. A `#line N` without a name keeps the file.
    Without keep_directives, directive lines have no entry, so `lines` describes the text with
    its directives removed. With skip_blank_lines, blank lines still advance the source line
    counter but do not participate in navigation.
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
                  validator=None):
    """Compile the program context that includes `source` to `target` code and map its lines.

    Inputs are an immutable draft snapshot (root) as for export_context; `output` is a
    separate owned temporary directory whose compile work directory is removed before
    returning. `source` is a Slang or LUSL source; a LUSL program compiles its lowered module,
    whose line directives name the LUSL files. Metal, WGSL and SPIR-V are accepted, for a
    target the package builds. Ray
    programs, whose code is translated through SPIR-V or legalized after compilation, are
    refused, and so are SPIR-V programs with shader debug information. SPIR-V needs the pinned
    `validator`, as its builds do, and is returned as assembly.
    """
    build.require(target in MAPPED_TARGETS, 'Source', target,
                  'the target code view shows Metal, WGSL and SPIR-V; other targets have no source line map')
    snapshot, value, schemas, programs, _, _, closures, _, _, _, _ = build.prepare_sources(
        manifest, helper, root=root, compiler=compiler, cancel=cancel, allow_resource_upgrades=True)
    build.require(is_editable_source(snapshot, source), 'Source', source,
                  'choose an authored package shader source in the build closure')
    profiles = [profile for profile in MAPPED_TARGETS if profile in value['profiles']]
    build.require(target in value['profiles'], 'Source', target,
                  f'the package does not build {target}; choose {" or ".join(profiles) or "a target it builds"}, '
                  f'or add {target} to the build manifest profiles')
    closures = add_language_closures(snapshot, programs, dict(closures), Path(helper).resolve())
    candidates, selected = select_program_context(value, programs, closures, source, context)
    program = programs[selected]
    is_lusl = 'language_source' in program
    build.require(not (program.get('native_ray_pipeline') or program.get('native_ray_queries') or
                       program.get('software_ray_queries')), 'Source', selected,
                  'ray program target code is translated or legalized after compilation and has no source map')
    build.require(target != 'spirv' or not program.get('shader_debug'), 'Source', selected,
                  'SPIR-V with shader debug information has no line map; turn shader debug off to see its SPIR-V')
    build.require(target != 'spirv' or validator, 'Tools', 'validator',
                  'SPIR-V target code needs the pinned SPIR-V validator, as SPIR-V builds do; '
                  'select the project shader tools or supply --validator')
    output = Path(output).resolve()
    build.require(not snapshot.root.is_relative_to(output) and not output.is_relative_to(snapshot.root),
                  'Source', str(output), 'target output must be separate from source snapshot')
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=TARGET_DIRECTORY_PREFIX, dir=output))
    try:
        tools = {'tool/slangc': Path(compiler).resolve()}
        if validator:
            tools['tool/spirv-val'] = Path(validator).resolve()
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
        elif target == 'wgsl':
            text = read_text(result['artifact'])
            mapped = read_text(LINE_SOURCES[target])
            files, mapped_lines = map_line_directives(mapped, work / 'source', editable, keep_directives=False)
            visible = '\n'.join(line for line in mapped.split('\n') if LINE_DIRECTIVE.match(line.rstrip('\r')) is None)
            lines = align_visible_lines(text, visible, mapped_lines)
        else:
            text = read_text(result['artifact'])
            files, lines = map_line_directives(text, work / 'source', editable, skip_blank_lines=is_lusl)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    snapshot.verify()
    payload = {'version': 1, 'contexts': candidates, 'context': selected, 'stage': program['stage'],
               'target': target, 'profiles': profiles, 'entry': result.get('entry', ''),
               'manifest': Path(manifest).resolve().relative_to(snapshot.root).as_posix(),
               'text': text, 'files': files, 'lines': lines}
    if target == 'metal' and is_lusl and not program.get('shader_debug'):
        payload['line_mapping_note'] = LUSL_METAL_MAPPING_NOTE
    return payload
