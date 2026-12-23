"""Directional argument migration of a render graph package's LUSL sources.

`luslc migrate` owns the rewrite (docs/modules/tooling/shader-language.md#argument-migration). This
module gives it every program of the package with the SDK and generated headers its build uses, and
publishes the edited sources only when the project still holds the captured bytes.
"""
import difflib
import os
from pathlib import Path
import posixpath
import re
import subprocess
import tempfile

from . import render_graph_build as build
from . import render_graph_language as language

EXIT_CODE_USAGE = 2
# The last line luslc writes when it read every program and wrote every edited file.
SUMMARY = re.compile(r'luslc: \d+ calls and \d+ parameter names in \d+ files changed')


def _package_sources(root):
    """LUSL files below `root`, without build output and hidden directories."""
    for directory, names, files in os.walk(root):
        names[:] = sorted(name for name in names if name != 'out' and not name.startswith('.'))
        for name in sorted(files):
            if name.endswith(language.LANGUAGE_FILES):
                yield (Path(directory) / name).relative_to(root).as_posix()


def _unchecked_users(snapshot, manifest, modules):
    """Files whose calls this migration cannot check, so header parameters must keep their names."""
    manifests = [path.relative_to(snapshot.root).as_posix() for path in snapshot.root.rglob('*.lushader.json')
                 if path != manifest and 'out' not in path.relative_to(snapshot.root).parts]
    return sorted(manifests) + [path for path in _package_sources(snapshot.root)
                                if path.endswith(language.LANGUAGE_SUFFIX) and path not in modules]


def _publish(snapshot, changes):
    """Replace every file of `changes`, or restore the ones already replaced and fail."""
    published = []
    try:
        for relative, data in changes.items():
            path = snapshot.path(relative)
            build.require(build.read(path) == snapshot.files[relative], 'Stale', relative,
                          'the file changed during the migration; nothing was written. Migrate again')
            descriptor, temporary = tempfile.mkstemp(prefix='.argument-migration-', dir=path.parent)
            try:
                with os.fdopen(descriptor, 'wb') as stream:
                    stream.write(data)
                os.chmod(temporary, path.stat().st_mode)
                os.replace(temporary, path)
            finally:
                Path(temporary).unlink(missing_ok=True)
            published.append(relative)
    except (OSError, build.ToolingError) as error:
        for relative in published:
            snapshot.path(relative).write_bytes(snapshot.files[relative])
        if isinstance(error, build.ToolingError):
            raise
        build.fail('Source', str(error.filename or ''), f'{error}; the package keeps its previous sources')


def migrate_arguments(manifest, *, helper, root=None, compiler=None, luslc=None, should_rename=True,
                      should_write=False):
    """Preview, or with `should_write` publish, the directional arguments of a package's LUSL programs.

    Reads calls in any older form, including labels whose SDK parameters lost their `out` or `inout`
    prefix since the package was copied. `should_rename` also drops the prefixes of the package's own
    parameters, which the strict style reports.

    Returns {'files', 'diff', 'notes', 'unchecked', 'written'}: the edited package paths, their unified
    diff, luslc's explanations of what stays unchanged, the files whose calls it did not check, and
    whether the package was changed.
    """
    manifest = Path(manifest).resolve()
    helper = Path(helper).resolve()
    tool = language.find_luslc(helper, luslc)
    build.require(tool is not None, 'Tools', str(manifest),
                  'the argument migration needs luslc: use an SDK that installs bin/luslc, or set LUDUS_LUSLC to its path')
    snapshot, value, schemas, programs, techniques, *_ = build.capture_graph_shader_inputs(
        manifest, helper=helper, root=root, compiler=compiler, luslc=luslc, lusl_style='off',
        allow_resource_upgrades=True, argument_rule='compatible')
    authored = {program['id']: program for program in value['programs']}
    units = {}
    for program in programs.values():
        source = program.get('language_source', program['source'])
        if language.is_language_source(source) and source not in snapshot.generated:
            configuration = language.configuration_values(program, build)
            units[(source, tuple(configuration.items()))] = configuration
    # The scene interface names its payload module itself; it reads no graph headers.
    payloads = {interface['payload'] for interface in (technique.get('scene_interface') for technique in techniques.values())
                if isinstance(interface, dict) and language.is_language_source(interface.get('payload') or '')}
    units.update({(source, ()): {} for source in payloads})
    # Query providers and record headers reach the build through modules that it generates.
    layouts = {header + language.LANGUAGE_SUFFIX: header for header in snapshot.buffer_layout_sources}
    without_graph_headers = payloads | {record['entry'] for record in snapshot.query_bindings} | set(layouts)
    units.update({(source, ()): {} for source in without_graph_headers})
    build.require(units, 'Source', str(manifest), 'the package has no LUSL program to migrate')
    unchecked = _unchecked_users(snapshot, manifest, {source for source, _ in units})
    staged = {}
    directories = {}
    arguments = []
    for (source, _), configuration in sorted(units.items()):
        staged.update(language._collect(snapshot, helper, build, layouts.get(source, source)))
        if source in layouts:
            staged[source] = f'// Generated to migrate the record header below.\n#include "{layouts[source]}"\n'.encode()
        generated, include_directories = {}, [language.SDK_DIRECTORY]
        if source not in without_graph_headers:
            language.stage_generated_headers(snapshot, generated, include_directories, source, authored, schemas, build,
                                             techniques=techniques, settings=value.get('settings', []))
        # Modules read different generated headers by the same name, so each distinct header has its own
        # directory. Equal headers share one, which keeps a large package within luslc's snapshot limits.
        graph_directories = []
        for path, data in sorted(generated.items()):
            directory = directories.setdefault((path, data), f'{language.GRAPH_DIRECTORY}/{len(directories)}')
            staged[f'{directory}/{posixpath.basename(path)}'] = data
            graph_directories.append(directory)
        arguments += (['--group'] if arguments else []) + language.configuration_arguments(configuration)
        for include in include_directories:
            for directory in graph_directories if include == language.GRAPH_DIRECTORY else [include]:
                arguments += ['--include-directory', directory]
        arguments.append(source)
    command = [str(tool), 'migrate', '--write']
    if not should_rename:
        command += ['--argument-bindings', 'compatible']
    if not unchecked:
        command.append('--all-callers')
    with tempfile.TemporaryDirectory(prefix='ludus-argument-migration-') as temporary:
        stage = build.Snapshot(temporary)
        for relative, data in staged.items():
            path = stage.path(relative)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        try:
            result = subprocess.run([*command, '--root', temporary, *arguments], capture_output=True, text=True,
                                    timeout=language.TIMEOUT_SECONDS, check=False)
        except (OSError, subprocess.TimeoutExpired) as error:
            build.fail('Tools', str(manifest), f'luslc could not run: {error}')
        build.require(result.returncode != EXIT_CODE_USAGE and result.returncode >= 0, 'Tools', str(tool),
                      'this luslc has no argument migration; select the SDK that matches these tools')
        # luslc also exits with 1 for notes about programs with errors, which the author reads below.
        problems = [line for line in result.stderr.splitlines() if ': note ' not in line]
        build.require(len(problems) == 1 and SUMMARY.match(problems[0]), 'Source', str(manifest),
                      'luslc did not finish the migration; nothing was changed: ' +
                      ('; '.join(line for line in problems if not SUMMARY.match(line)) or
                       f'exit code {result.returncode}'))
        changes = {}
        for relative, data in sorted(staged.items()):
            edited = stage.path(relative).read_bytes()
            if edited != data:
                build.require(relative in snapshot.files and relative not in snapshot.external and
                              relative not in snapshot.generated, 'Source', relative,
                              'the migration may only edit sources of this package')
                changes[relative] = edited
    diff = ''.join(line for relative, edited in changes.items() for line in _describe_change(
        relative, staged[relative].decode('utf-8'), edited.decode('utf-8')))
    snapshot.verify()
    if should_write:
        _publish(snapshot, changes)
    return {'files': sorted(changes), 'diff': diff, 'unchecked': unchecked, 'written': should_write and bool(changes),
            'notes': [line for line in result.stderr.splitlines() if ': note ' in line]}


def _describe_change(relative, before, after):
    """Unified diff lines of one file; line endings and a missing final line feed stay visible."""
    for line in difflib.unified_diff(before.splitlines(keepends=True), after.splitlines(keepends=True),
                                     fromfile=relative, tofile=relative):
        yield line if line.endswith('\n') else line + '\n\\ No newline at end of file\n'
