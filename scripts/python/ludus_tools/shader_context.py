"""Compiler-owned LUSL and Slang editing contexts.

Thanks to the Slang contributors, The Slang Shading Language VSCode Extension,
Features and Additional Search Path, for the semantic-service integration model:
https://github.com/shader-slang/slang-vscode-extension. Generated source uses
render_graph_build.prepare_sources/shader_source, the compilation owners.
"""
from pathlib import Path
from contextlib import contextmanager
import base64
import binascii
import re
import shutil

from . import render_graph_build as build
from . import render_graph_buffers as buffers
from . import render_graph_language as language

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]+"([^"\n]+)"[^\n]*(?:\n|$)', re.M)
MAX_CONTEXT_BYTES = build.MAX_BYTES * 2
# Captured input has its own wire budget, separate from decoded source ownership.
MAX_DRAFT_INPUT_BYTES = build.MAX_BYTES * 2
CONTEXT_DIRECTORY_PREFIX = 'context-'
CONTEXT_OWNER_FILE = '.ludus-shader-context'
CONTEXT_OWNER = b'Ludus shader assistance context version 1\n'


@contextmanager
def capture_draft(stream, root):
    """Decode a bounded immutable editor capture into a new private stage.

    Validate all paths/bytes before writing, never replace an existing directory,
    and remove the stage on success/failure. Project Save is never involved.
    """
    data = stream.read(MAX_DRAFT_INPUT_BYTES + 1)
    build.require(len(data) <= MAX_DRAFT_INPUT_BYTES, 'Capacity', 'shader draft', 'captured input exceeds its wire budget')
    value = build.document(data, 'shader draft')
    build.keys(value, ('version', 'files'), 'shader draft')
    build.require(type(value['version']) is int and value['version'] == 1, 'Schema', 'shader draft', 'version 1 required')
    files = value['files']
    build.require(type(files) is dict and 0 < len(files) <= build.MAX_FILES, 'Capacity', 'shader draft', 'captured file count exceeds the package limit')
    directory = Path(root).resolve()
    build.require(not directory.exists(), 'Source', str(directory), 'draft staging directory must be new; existing files are retained')
    snapshot = build.Snapshot(directory)
    decoded = {}
    total = 0
    for relative, encoded in files.items():
        snapshot.path(relative)
        build.require(type(encoded) is str, 'Schema', relative, 'base64 source bytes required')
        try:
            source = base64.b64decode(encoded, validate=True)
        except (binascii.Error, ValueError) as error:
            build.fail('Source', relative, str(error))
        total += len(source)
        build.require(len(source) <= build.MAX_FILE and total <= build.MAX_BYTES, 'Capacity', relative, 'captured source bytes exceed the package limit')
        decoded[relative] = source
    directory.mkdir(parents=True, exist_ok=False)
    try:
        for relative, source in decoded.items():
            path = snapshot.path(relative)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(source)
        yield directory
    finally:
        shutil.rmtree(directory, ignore_errors=True)



def find_includes(text):
    """Literal include locations only; leave preprocessing/semantics to Slang."""
    masked = re.sub(r'/\*.*?\*/|//[^\n]*', lambda match: re.sub(r'[^\n]', ' ', match[0]), text, flags=re.S)
    return INCLUDE.finditer(masked)


def _own_directory(directory, output):
    """Create or reuse `directory` below `output` as a shader-assistance context, and remove the
    previous contexts this helper created. Never removes unrelated output or follows symlinks."""
    if directory.exists():
        build.require(not directory.is_symlink() and (directory / CONTEXT_OWNER_FILE).is_file() and
                      (directory / CONTEXT_OWNER_FILE).read_bytes() == CONTEXT_OWNER,
                      'Source', str(directory), 'context output directory is not owned by shader assistance')
    directory.mkdir(parents=True, exist_ok=True)
    (directory / CONTEXT_OWNER_FILE).write_bytes(CONTEXT_OWNER)
    for previous in output.iterdir():
        owner = previous / CONTEXT_OWNER_FILE
        if (previous != directory and not previous.is_symlink() and previous.is_dir() and
                previous.name.startswith(CONTEXT_DIRECTORY_PREFIX) and owner.is_file() and
                not owner.is_symlink() and owner.read_bytes() == CONTEXT_OWNER):
            shutil.rmtree(previous, ignore_errors=True)


def _stage(destination, files):
    """Write `files` below the context directory `destination`, leaving files that already hold their
    bytes alone: a running language server reads them, and rewriting would show it an empty file."""
    for relative, data in files.items():
        path = destination.path(relative)
        if path.is_file() and path.read_bytes() == data:
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)


def _resource_api(snapshot, value, source):
    """Describe active bindings and compatible connections awaiting a source upgrade."""
    result = []
    for program in value['programs']:
        identity = program['id']
        if program['source'] != source:
            continue
        fields = snapshot.named_resource_programs.get(identity)
        entry = {'program': identity, 'function': program['function']}
        if fields is None:
            fields = snapshot.pending_resource_programs.get(identity)
            if not fields:
                continue
            entry['needs_upgrade'] = True
        entry['fields'] = [
            ({'name': field['field'], 'type': buffers.record_view_name(field), 'writable': field['writable'], 'texture': True}
             if field.get('texture') else
             {'name': field['field'],
              'type': buffers.record_view_name(field) if buffers.is_native_record(field['record'])
              else field['record']['type'] if field['record'] else 'uint4',
              'writable': field['writable'],
              **({'native_structured': True} if buffers.is_native_record(field['record'])
                 else {'byte_access': True} if field['record'] else {}),
              **({'external': True} if buffers.is_external_input(field['record']) else {}),
              **({'legacy_raw': True} if not field['record'] and not field['word_view'] else {})})
            for field in fields]
        if language.is_language_source(source):
            for field, description in zip(fields, entry['fields']):
                record = field['record']
                if record is None or buffers.is_native_record(record):
                    continue
                layout = snapshot.buffer_record_layouts.get((record['source'], record['type']))
                if layout is None:
                    continue
                arrays = buffers.record_array_fields(layout[1])
                if arrays:
                    description['record_arrays'] = [
                        {'name': member['name'], 'element_type': member['type']['elementType']['name'],
                         'capacity': member['type']['elementCount']}
                        for member in arrays]
        result.append(entry)
    return result


def _header_owners(snapshot, programs, source, helper):
    """Walk authored includes once, backwards from the header to executable modules.

    Lowering stages every possible search path, even for commented directives. For ownership
    use the first package match (beside the including file, then the root). SDK and generated
    headers cannot include project files. Leave conditional preprocessing to luslc.
    """
    parents = {}
    pending = [program['source'] for program in programs.values()]
    visited = set()
    while pending:
        path = pending.pop()
        if path in visited:
            continue
        visited.add(path)
        data = language._load(snapshot, helper, build, path)
        if data is None or path in snapshot.external or path in snapshot.generated:
            continue
        for match in find_includes(data.decode('utf-8-sig', 'replace')):
            name = match[1]
            if not name.endswith(language.HEADER_SUFFIX):
                continue
            for child in ((Path(path).parent / name).as_posix(), name):
                if language._load(snapshot, helper, build, child) is not None:
                    if child not in snapshot.external and child not in snapshot.generated:
                        parents.setdefault(child, set()).add(path)
                        pending.append(child)
                    break
    owners = {source}
    pending = [source]
    while pending:
        for parent in parents.get(pending.pop(), ()):
            if parent not in owners:
                owners.add(parent)
                pending.append(parent)
    return owners


def export_language_context(manifest, output, source, *, helper, context=None, root=None, compiler=None):
    """Stage the files a LUSL program source reads, for `luslc lsp`.

    LUSL has no generated wrapper around the editable text: the language server checks the
    including module with its headers, SDK inputs and generated graph declarations. The URI
    always points to the edited file, even when it is a header shared by several modules.
    """
    snapshot, value, schemas, programs, techniques, _, plans, *_ = build.capture_graph_shader_inputs(
        manifest, helper=helper, root=root, compiler=compiler, allow_resource_upgrades=True)
    _, selected_programs = build.select_graph_programs(plans, techniques)
    executable = {identity: program for identity, program in programs.items()
                  if identity in selected_programs and language.is_language_source(program['source'])}
    helper = Path(helper).resolve()
    snapshot.path(source)
    output = Path(output).resolve()
    build.require(not snapshot.root.is_relative_to(output) and not output.is_relative_to(snapshot.root),
                  'Source', str(output), 'language output must be separate from source snapshot')
    owners = (_header_owners(snapshot, executable, source, helper)
              if source.endswith(language.HEADER_SUFFIX) else {source})
    matches = {identity: program for identity, program in executable.items() if program['source'] in owners}
    candidates, selected = _select_owner(value, matches, source, context)
    module = programs[selected]['source']
    files = language._collect(snapshot, helper, build, module)
    include_directories = [language.SDK_DIRECTORY]
    language.stage_generated_headers(snapshot, files, include_directories, module,
                                     {p['id']: p for p in value['programs']}, schemas, build,
                                     techniques=techniques, settings=value.get('settings', []))
    build.require(sum(len(data) for data in files.values()) <= MAX_CONTEXT_BYTES, 'Capacity', source,
                  'language translation unit exceeds limit')
    snapshot.verify()
    configuration = language.configuration_values(programs[selected], build)
    directory = output / (CONTEXT_DIRECTORY_PREFIX + build.identity({'program': programs[selected],
                                                                     'configuration': configuration,
                                                                     'files': {p: build.digest(d) for p, d in files.items() if p != source}}))
    _own_directory(directory, output)
    destination = build.Snapshot(directory)
    _stage(destination, files)
    arguments = ['lsp', '--root', str(directory),
                 *language.configuration_arguments(configuration)]
    if source != module:
        arguments += ['--translation-unit', module]
    for include in include_directories:
        arguments += ['--include-directory', include]
    return {'version': 1, 'language': 'lusl', 'contexts': candidates, 'context': selected,
            'profiles': value['profiles'], 'manifest': Path(manifest).resolve().relative_to(snapshot.root).as_posix(),
            'resources': _resource_api(snapshot, value, module), 'uri': destination.path(source).as_uri(),
            'prefix': '', 'suffix': '', 'server_arguments': arguments,
            'navigation_sources': [{'uri': destination.path(relative).as_uri(),
                                    'file': relative if snapshot.files.get(relative) == data else '',
                                    'sha256': build.digest(data)}
                                   for relative, data in sorted(files.items())]}


def select_program_context(value, programs, closures, source, context=None):
    """List the linked program contexts whose include closure holds `source`, and select one.

    Returns (candidates, selected): each candidate names its linked identity, stage and the
    authored programs registered with this source. `context` must be one of them; without it
    the first in identity order is selected. Shader assistance and the target code view share
    this selection, so both describe the same compiler unit.
    """
    matches = {identity: program for identity, program in programs.items() if source in closures[identity]}
    return _select_owner(value, matches, source, context)


def _select_owner(value, matches, source, context):
    is_header = source.endswith(language.HEADER_SUFFIX)
    build.require(matches, 'Source', source,
                  'no executable program includes this header. Include it from a .lusl graph program.'
                  if is_header else 'no executable program context includes this source; assign it to a graph pipeline')
    candidates = []
    for identity, program in sorted(matches.items()):
        authored = program.get('language_source', program['source']) if is_header else source
        candidates.append({'id': identity, 'stage': program['stage'],
                           'programs': [p['id'] for p in value['programs']
                                        if p.get('language_source', p['source']) == authored]})
    selected = context or candidates[0]['id']
    build.require(selected in matches, 'Source', selected,
                  'context no longer includes this source. Choose another program or retry assistance.')
    return candidates, selected


def list_context_operands(programs, candidates):
    """The operands each context's generated surroundings declare beside the source, by context ID.

    Only a Raster wrapper (render_graph_build.shader_source) declares its bindings as global names:
    `ConstantBuffer<Schema> id`, read-only, passed to a `Schema` parameter by implicit dereference.
    Forward and ray wrappers reach resources through context structures, so their contexts are left
    out: an absent context declares unknown names, an empty list declares none. The editor ranks
    completion at a call argument by these types and marks names that not every context declares,
    after Perelman, Gulwani, Ball and Grossman, "Type-Directed Completion of Partial Expressions",
    PLDI 2012, pp. 275-286, introduction and §2 (code editor M7, #3039).
    """
    result = {}
    for candidate in candidates:
        program = programs[candidate['id']]
        if 'forward_wrapper' in program or 'ray_wrapper' in program:
            continue
        result[candidate['id']] = [{'name': binding['id'], 'type': 'ConstantBuffer<' + binding['schema'] + '>',
                                    'value_type': binding['schema'], 'writable': False}
                                   for binding in program['bindings']]
    return result


def export_context(manifest, output, source, *, helper, context=None, root=None, compiler=None):
    """Stage one exact compiler context and expose a single editable source span.

    Inputs must be an immutable draft snapshot, output a separate owned temporary
    directory. All dependencies are captured before any output write. The selected
    UTF-8 source is verbatim, including BOM/CRLF; surrounding includes become
    absolute paths inside this snapshot. Project files are only read.
    Unmappable compatibility rewrites/repeated source occurrences fail explicitly.
    """
    if source.endswith(language.LANGUAGE_FILES):
        return export_language_context(manifest, output, source, helper=helper, context=context, root=root, compiler=compiler)
    snapshot, value, schemas, programs, _, _, closures, _, _, _, _ = build.prepare_sources(manifest, helper, root=root, compiler=compiler, allow_resource_upgrades=True)
    snapshot.path(source)
    build.require(source in snapshot.files, 'Source', source, 'source is outside the selected build closure')
    output = Path(output).resolve()
    build.require(not snapshot.root.is_relative_to(output) and not output.is_relative_to(snapshot.root),
                  'Source', str(output), 'language output must be separate from source snapshot')
    candidates, selected = select_program_context(value, programs, closures, source, context)
    program = programs[selected]
    overrides = program.get('source_overrides', {})
    build.require(source not in overrides or overrides[source].encode() == snapshot.files[source],
                  'Source', source, 'legacy compatibility rewrites cannot map semantic edits; migrate this shader first')
    directory = output / (CONTEXT_DIRECTORY_PREFIX + build.identity({'program': program, 'files': {p: build.digest(snapshot.files[p]) for p in closures[selected] if p != source}}))
    compiled = {p: overrides[p].encode() if p in overrides else snapshot.files[p] for p in closures[selected]}
    source_text = snapshot.files[source].decode('utf-8')
    occurrences = []

    # A bounded reverse include graph finds ancestors without recursively scanning
    # the SDK for every include. This is source-location plumbing, never semantics.
    ancestors = {source}
    dependencies = {relative: {(Path(relative).parent / match[1]).as_posix()
                              for match in find_includes(data.decode())} for relative, data in compiled.items()}
    for _ in range(len(compiled)):
        additions = {relative for relative, children in dependencies.items() if children & ancestors}
        if additions <= ancestors:
            break
        ancestors.update(additions)

    def expand(text, relative, active=()):
        build.require(len(active) <= build.MAX_SHADER_INCLUDE_DEPTH, 'Source', relative, 'language include nesting exceeds limit')
        parts = []
        cursor = 0
        for match in find_includes(text):
            parts.append(text[cursor:match.start()])
            child = (Path(relative).parent / match[1]).as_posix()
            build.require(child in compiled, 'Source', child, 'generated include is not in the compiler closure')
            if child == source:
                occurrences.append(True)
                parts.append(None)  # exact authored span; resolved below, never rewritten
            elif child in ancestors:
                build.require(child not in active, 'Source', source, 'cannot map an editable source through an include cycle')
                # Only ancestors of the editable file are inlined. Everything else
                # retains its own file/pragma/include semantics in the snapshot.
                parts.extend(expand(compiled[child].decode(), child, (*active, child)))
            else:
                parts.append('#include "' + (directory / child).as_posix() + '"\n')
            cursor = match.end()
        parts.append(text[cursor:])
        return parts

    parts = expand(build.shader_source(program, schemas), 'wrapper.slang')
    build.require(len(occurrences) == 1, 'Source', source,
                  'this linked context includes the source more than once; choose a single-source program context')
    split = parts.index(None)
    prefix = ''.join(parts[:split])
    suffix = ''.join(parts[split + 1:])
    unit = prefix + source_text + '\n' + suffix
    build.require(len(unit.encode()) <= MAX_CONTEXT_BYTES, 'Capacity', source, 'language translation unit exceeds limit')
    unit_relative = (Path(source).parent / '__ludus_editor_context.slang').as_posix()
    build.require(unit_relative not in compiled, 'Source', source, 'reserved language context filename')
    snapshot.verify()
    if directory.exists():
        build.require(not directory.is_symlink() and (directory / CONTEXT_OWNER_FILE).is_file() and
                      (directory / CONTEXT_OWNER_FILE).read_bytes() == CONTEXT_OWNER,
                      'Source', str(directory), 'context output directory is not owned by shader assistance')
    directory.mkdir(parents=True, exist_ok=True)
    (directory / CONTEXT_OWNER_FILE).write_bytes(CONTEXT_OWNER)
    destination = build.Snapshot(directory)
    _stage(destination, compiled)
    unit_path = destination.path(unit_relative)
    _stage(destination, {unit_relative: unit.encode('utf-8')})
    # Cleanup belongs to the background owner too. Never remove unrelated output
    # directories or follow symlinks; only marked contexts created by this helper.
    for previous in output.iterdir():
        owner = previous / CONTEXT_OWNER_FILE
        if (previous != directory and not previous.is_symlink() and previous.is_dir() and
                previous.name.startswith(CONTEXT_DIRECTORY_PREFIX) and owner.is_file() and
                not owner.is_symlink() and owner.read_bytes() == CONTEXT_OWNER):
            shutil.rmtree(previous, ignore_errors=True)
    return {'version': 1, 'contexts': candidates, 'context': selected, 'profiles': value['profiles'],
            'manifest': Path(manifest).resolve().relative_to(snapshot.root).as_posix(),
            'uri': unit_path.as_uri(), 'prefix': prefix, 'suffix': '\n' + suffix,
            'resources': _resource_api(snapshot, value, source),
            'operands': list_context_operands(programs, candidates),
            # Exact compiler snapshot locations, never symbol parsing or path guessing.
            # Rewritten compatibility sources can be inspected but never map to editable bytes.
            'navigation_sources': [{'uri': (directory / relative).as_uri(),
                                    'file': relative if data == snapshot.files[relative] else '',
                                    'sha256': build.digest(data)}
                                   for relative, data in sorted(compiled.items())]}
