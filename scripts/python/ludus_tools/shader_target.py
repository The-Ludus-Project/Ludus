"""Generated target code for one shader program context and its source line map (code editor M7).

The program is compiled by render_graph_build.compile_program, the build's own stage compiler,
from the same immutable draft snapshot that shader assistance captures, so the text is the
artifact the build would produce for those inputs. The line map is read from that artifact's
own `#line` directives; nothing is inferred from symbol names.

Thanks to the Slang contributors for the line directives that Slang emits in textual targets
(slangc `-line-directive-mode`, Slang Command Line Options):
https://docs.shader-slang.org/en/stable/external/slang/docs/command-line-slangc-reference.html
"""
from pathlib import Path
import re
import shutil
import tempfile

from . import render_graph_build as build
from . import render_graph_language as language
from .shader_context import select_program_context

# Targets whose artifact is text with file-and-line `#line` directives. WGSL carries no line
# directives, SPIR-V and DXIL are binary, and GLSL names files by number.
TEXT_TARGETS = ('metal',)
MAX_TARGET_TEXT_BYTES = build.MAX_BYTES
TARGET_DIRECTORY_PREFIX = 'target-'
WRAPPER = 'wrapper.slang'
LINE_DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*line[ \t]+(\d+)(?:[ \t]+"((?:[^"\\]|\\.)*)")?[ \t]*$')
ESCAPE = re.compile(r'\\(.)')


def map_line_directives(text, source_root, editable):
    """Map each line of generated `text` to the source line its `#line` directives name.

    `editable` maps package-relative source paths to their line counts. Returns (files, lines).
    `lines` has one entry per generated line: None for a directive, a line before the first
    directive or a line counted past the end of its source, else [file index, 1-based source
    line]. `files` lists {'file', 'label'}: 'file' is the package-relative path when the named
    file is under `source_root` and in `editable`, else empty (the generated wrapper or an SDK
    include), and 'label' is the path as shown. A `#line N` without a name keeps the file.
    """
    roots = [Path(source_root)]
    if roots[0].resolve() != roots[0]:
        roots.append(roots[0].resolve())
    files = []
    indices = {}
    lines = []
    current = None
    number = 0

    def describe(name):
        path = Path(ESCAPE.sub(r'\1', name))
        relative = None
        if path.is_absolute() is False:
            relative = path.as_posix()
        else:
            for root in roots:
                if path.is_relative_to(root):
                    relative = path.relative_to(root).as_posix()
                    break
        if relative is not None and relative in editable:
            return {'file': relative, 'label': relative}
        if relative == WRAPPER:
            return {'file': '', 'label': 'generated wrapper'}
        return {'file': '', 'label': relative if relative is not None else path.name}

    for line in text.split('\n'):
        match = LINE_DIRECTIVE.match(line.rstrip('\r'))
        if match is not None:
            number = int(match[1])
            if match[2] is not None:
                entry = describe(match[2])
                key = (entry['file'], entry['label'])
                if key not in indices:
                    indices[key] = len(files)
                    files.append(entry)
                current = indices[key]
            lines.append(None)
            continue
        count = editable.get(files[current]['file'], 0) if current is not None else 0
        is_inside = current is not None and (files[current]['file'] == '' or number <= count)
        lines.append([current, number] if is_inside else None)
        number += 1
    return files, lines


def export_target(manifest, output, source, *, helper, compiler, context=None, root=None, target='metal', cancel=None):
    """Compile the program context that includes `source` to `target` text and map its lines.

    Inputs are an immutable draft snapshot (root) as for export_context; `output` is a
    separate owned temporary directory whose compile work directory is removed before
    returning. Only text targets with line directives are accepted, and ray programs, whose
    Metal is translated through SPIR-V or legalized after compilation, are refused.
    """
    build.require(target in TEXT_TARGETS, 'Source', target,
                  'the target code view shows Metal; other targets have no source line directives')
    build.require(not language.is_language_source(source), 'Source', source,
                  'the target code view maps Slang sources; LUSL sources are not mapped yet')
    snapshot, value, schemas, programs, _, _, closures, _, _, _, _ = build.prepare_sources(
        manifest, helper, root=root, compiler=compiler, cancel=cancel, allow_resource_upgrades=True)
    build.require(source in snapshot.files, 'Source', source, 'source is outside the selected build closure')
    candidates, selected = select_program_context(value, programs, closures, source, context)
    program = programs[selected]
    build.require(not (program.get('native_ray_pipeline') or program.get('native_ray_queries') or
                       program.get('software_ray_queries')), 'Source', selected,
                  'ray program target code is translated or legalized after compilation and has no source map')
    output = Path(output).resolve()
    build.require(not snapshot.root.is_relative_to(output) and not output.is_relative_to(snapshot.root),
                  'Source', str(output), 'target output must be separate from source snapshot')
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=TARGET_DIRECTORY_PREFIX, dir=output))
    try:
        tools = {'tool/slangc': Path(compiler).resolve()}
        artifact, result = build.compile_program(program, schemas, closures[selected], snapshot, work,
                                                 Path(helper).resolve(), tools, target, cancel)
        data = (artifact / result['artifact']).read_bytes()
        build.require(len(data) <= MAX_TARGET_TEXT_BYTES, 'Capacity', selected, 'generated target code exceeds limit')
        text = data.decode('utf-8')
        editable = {relative: len(snapshot.files[relative].decode('utf-8', errors='replace').splitlines())
                    for relative in closures[selected] if relative in snapshot.files}
        files, lines = map_line_directives(text, work / 'source', editable)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    snapshot.verify()
    return {'version': 1, 'contexts': candidates, 'context': selected, 'stage': program['stage'],
            'target': target, 'entry': result.get('entry', ''),
            'manifest': Path(manifest).resolve().relative_to(snapshot.root).as_posix(),
            'text': text, 'files': files, 'lines': lines}
