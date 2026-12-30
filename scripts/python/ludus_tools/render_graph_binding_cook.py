"""Cook a project's bound render graph choices into one portable table (WB4).

The installed CLI (`ludus render-graph cook-bindings`) and the Editor's RenderGraphJob share this
job. It freezes the saved `ludus.rendering.json` revision through the WB1 resolver
(render_graph_bindings), the included Worlds and direct scenes, each admitted root with its
configurations and the source closure of every root build. Each root is built once with the RG1
graph and shader build into its own reusable build tree and each admitted configuration is cooked
with the RG3 runtime cook. Imported libraries, nested graphs and shader sources stay part of their
root's build closure; they never become choices.

The published generation is a deterministic, versioned table (`bindings.json`) of target IDs, their
admitted graph and configuration choices, their defaults and content-addressed runtime artifacts.
Identical runtime bytes are stored once, and each target keeps its own list of choices, so a shared
artifact never widens a target's permissions. A single-choice job (Play on Device or an explicit
request) carries only that choice, which becomes the target's local default.

Publication follows the device demo contract: a verified generation is named by its manifest
identity, and `current.json`, written last, names it and the previous good generation. Missing,
stale, mixed, malformed, unsupported and out-of-scope requests fail before publication and keep
both. `verify_package` and `select_choice` check a moved generation without project files, caches
or tools.

When a choice has render scripts or callbacks (RS6), the table is version 2 and names one logic
payload per such choice (render_logic_cook). A shipping cook also removes Development attachments
and the exports only they read. A project without render scripts keeps the version 1 table. See docs/architecture/render-graph-authoring.md, "World and scene graph bindings".
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import shutil
import tempfile

from . import render_graph
from . import render_graph_bindings as bindings
from . import render_graph_build as build
from . import render_graph_execution as execution
from . import render_graph_scripts as scripts
from . import render_graph_strip as strip
from . import render_logic_cook as logic_cook
from .buildlock import BuildTreeLock
from .errors import ToolingError

FORMAT = 'LudusBoundGraphs'
TREE_FORMAT = 'LudusBoundGraphsTree'
VERSION = 1
LOGIC_VERSION = 2
MANIFEST = 'bindings.json'
POINTER = 'current.json'
GENERATIONS = 'generations'
BUILD_TREES = 'graph-build'
ARTIFACTS = 'graphs'
LOGIC = 'logic'
RUNTIME_SUFFIX = '.lurgrt'
NAMES_SUFFIX = execution.RESOURCE_NAMES_SUFFIX
STAGING_PREFIX = '.bound-'
ROOT_SUFFIX = '.lurender.json'
BUILD_MANIFEST_SUFFIX = '.lushader.json'
RASTER = bindings.RASTER
RASTER_CONFIGURATION = 'Default'
KINDS = tuple(bindings.TARGET_SUFFIX)
SOURCES = ('legacy', 'shared', 'target')
# project: every saved World and every bound direct scene. targets: the named targets with all of
# their choices. choice: one target and one choice, which becomes its local default.
SCOPES = ('project', 'targets', 'choice')
MAX_TARGETS = bindings.MAX_PROJECT_FILES
MAX_ARTIFACTS = bindings.MAX_ROOTS * render_graph.MAX_CONFIGURATIONS
MAX_CHOICES = MAX_ARTIFACTS + 1  # Every root configuration, plus Engine Raster.
MAX_RUNTIME_BYTES = execution.MAX_RUNTIME_BYTES
# The names sidecar lists at most execution.MAX_RESOURCES short resource names.
MAX_NAMES_BYTES = 1024 * 1024
MAX_MANIFEST_BYTES = 16 * 1024 * 1024
MAX_POINTER_BYTES = 4 * 1024
MAX_LOGIC = 256  # The player's JSON reader admits 256 members per object.
MAX_PAYLOADS = 2 * MAX_ARTIFACTS + MAX_LOGIC
MAX_PAYLOAD_BYTES = MAX_ARTIFACTS * (MAX_RUNTIME_BYTES + MAX_NAMES_BYTES) + MAX_LOGIC * logic_cook.MAX_BYTES
# Characters of the root path digest naming a root's reusable build tree; short for Windows paths.
BUILD_TREE_NAME_CHARACTERS = 16
HASH_CHUNK_BYTES = 1024 * 1024
HEX = frozenset('0123456789abcdef')


def fail(code, message, *, location=None):
    raise ToolingError('RenderGraphBindingCook' + code, message[:4096], location=location)


def require(condition, code, message, *, location=None):
    if not condition:
        fail(code, message, location=location)


def checkpoint(cancel):
    require(not (cancel and cancel()), 'Cancelled', 'Cooking the bound graph choices was cancelled. The previous '
            'package is unchanged.')


def is_digest(value):
    return type(value) is str and len(value) == 64 and set(value) <= HEX


def read_bounded(path, limit, what):
    try:
        with Path(path).open('rb') as stream:
            data = stream.read(limit + 1)
    except OSError as error:
        fail('Source', f'Cannot read the {what} at {path}: {error.strerror or error}. Restore it and cook again.')
    require(len(data) <= limit, 'Capacity', f'The {what} at {path} exceeds {limit} bytes.')
    return data


def digest_file(path, limit, what):
    hasher = hashlib.sha256()
    size = 0
    try:
        with Path(path).open('rb') as stream:
            while chunk := stream.read(HASH_CHUNK_BYTES):
                size += len(chunk)
                require(size <= limit, 'Capacity', f'The {what} at {path} exceeds {limit} bytes.')
                hasher.update(chunk)
    except OSError as error:
        fail('Package', f'Cannot read the {what} at {path}: {error.strerror or error}.')
    return hasher.hexdigest(), size


# --- Policy, targets and choices ---------------------------------------------


def _revision_record(revision):
    return {'source': 'legacy' if revision is None else 'file', 'sha256': revision}


def _legacy_allowed(policy):
    document, _, rows = policy
    return list(document['shared']['allowed']) if rows is None else None


def _included_targets(root, policy, worlds, scenes):
    requested = [('world', path) for path in worlds] + [('scene', path) for path in scenes]
    if requested:
        require(len(requested) <= MAX_TARGETS, 'Capacity', f'Name at most {MAX_TARGETS} targets.')
        require(len(set(requested)) == len(requested), 'Mixed', 'A World or scene is named more than once. Name '
                'each target once.')
        for kind, path in requested:
            bindings.check_target(root, kind, path)
        return sorted(requested), 'targets'
    found, is_truncated = bindings.list_targets(root)
    require(is_truncated == False, 'Capacity', f'The project holds more than {MAX_TARGETS} Worlds and scenes. Name '
            'the targets to cook with --world or --scene.')
    rows = policy[2] or {}
    targets = {('world', path) for path in found['world']} | set(rows)
    require(targets, 'Source', 'The project has no saved World or bound scene to cook. Save a World or bind a '
            'scene in Project Settings, then cook again.')
    return sorted(targets), 'project'


def _expand(root, policy, kind, path, *, graph, configuration, is_choice):
    """One target row: its policy source, local default and admitted (graph, configuration) choices."""
    if is_choice:
        resolved = bindings.resolve_target(root, policy, kind, path, graph=graph, configuration=configuration)
        choice = (resolved['graph'], resolved['configuration'])
        return resolved['source'], choice, [choice]
    resolved = bindings.resolve_target(root, policy, kind, path)
    choices = []
    for key in resolved['allowed']:
        info = bindings.project_graph(root, policy, key)
        choices.extend((key, item) for item in info['configurations'])
    return resolved['source'], (resolved['graph'], resolved['configuration']), choices


def admit_root_choice(project, kind, target, manifest, configuration):
    """Check one explicit root build manifest and configuration against the saved policy.

    Play on Device names a project-relative `.lushader.json`; its sibling `.lurender.json` must be a
    root the target may select, with an exposed configuration. Returns the binding record to freeze:
    the policy source, its SHA-256 and the selected graph key. Legacy projects without a bindings file
    keep accepting any root, as before WB4.
    """
    root = bindings.project_root(project)
    policy, revision = bindings.load_revision(root)
    record = {**_revision_record(revision), 'graph': None}
    if revision is None:
        return record
    relative = Path(manifest).resolve().relative_to(root).as_posix()
    require(relative.endswith(BUILD_MANIFEST_SUFFIX), 'Source', f'{relative} is not a graph build manifest.')
    graph_root = relative[:-len(BUILD_MANIFEST_SUFFIX)] + ROOT_SUFFIX
    keys = [key for key, info in policy[1].items() if info['root'] == graph_root]
    require(keys, 'OutOfScope', f'{graph_root} is not declared in {bindings.FILE_NAME}, so {target} cannot select '
            'it. Bind the graph to this target in Project Settings, or choose an allowed graph.',
            location={'source': graph_root})
    resolved = bindings.resolve_target(root, policy, kind, target, graph=keys[0], configuration=configuration)
    return {**record, 'graph': resolved['graph']}


def binding_revision(project):
    """The current policy record for a later staleness check: source and SHA-256 of the saved file."""
    _, revision = bindings.load_revision(bindings.project_root(project))
    return _revision_record(revision)


# --- Root builds -------------------------------------------------------------


def compile_root(*, manifest, package_root, output, configurations, work, tools, cancel, dropped_exports=None,
                 runtime_profile=None):
    """Build one root with RG1 and cook each configuration with RG3 into work.

    Returns the generation, its source closure and tool identities, and per configuration the
    runtime and names sidecar paths with the interface identity, cooked profiles and script interface.
    dropped_exports lists, per configuration, the diagnostic exports a shipping cook removes.
    A single-backend player may restrict the runtime payload with runtime_profile. The root build
    still validates every authored profile.
    """
    extra_cancel = tools.pop('cancel', None)

    def is_cancelled():
        return bool((cancel and cancel()) or (extra_cancel and extra_cancel()))
    report = build.build_package(manifest, output, root=package_root, cancel=is_cancelled, **tools)
    checkpoint(is_cancelled)
    generation = Path(report['package'])
    package = build.verify_package(generation)
    artifacts = {}
    for index, configuration in enumerate(configurations):
        destination = Path(work) / f'{index}{RUNTIME_SUFFIX}'
        cooked = execution.cook_runtime(generation, destination, configuration=configuration,
                                        dropped_exports=(dropped_exports or {}).get(configuration, ()),
                                        runtime_profile=runtime_profile)
        artifacts[configuration] = {'runtime': destination, 'names': execution.resource_names_path(destination),
                                    'interface_identity': cooked['interface_identity'],
                                    'profiles': cooked['profiles'], 'script_interface': cooked['script_interface']}
        checkpoint(is_cancelled)
    return {'generation': generation.name, 'sources': package['provenance'], 'tools': package['tools'],
            'cache_hits': report.get('cache_hits', 0), 'cache_misses': report.get('cache_misses', 0),
            'artifacts': artifacts}


def _root_build(root, graph_root, profile, output):
    package_root = (root / graph_root).parent
    manifest = package_root / (Path(graph_root).name[:-len(ROOT_SUFFIX)] + BUILD_MANIFEST_SUFFIX)
    require(manifest.is_file() and not manifest.is_symlink(), 'Unsupported', f'{graph_root} has no build manifest '
            f'{manifest.name}. Open it in the Editor and use Build & Preview, or run `ludus render-graph new-build '
            f'{graph_root} --renderer-static --profiles ...`, then cook again.', location={'source': graph_root})
    require(not output.is_relative_to(package_root) and not package_root.is_relative_to(output), 'Source',
            f'Choose a cook output outside the graph package {package_root.relative_to(root).as_posix()}.')
    label = manifest.relative_to(root).as_posix()
    try:
        value = build.document(build.read(manifest), label)
        build.validate_manifest(value)
    except ToolingError as error:
        fail('Source', f'{label}: {error.message}', location={'source': label})
    require(profile is None or profile in value['profiles'], 'Unsupported', f'{label} does not build the {profile} '
            f'profile. Add "{profile}" to its profiles and cook again.', location={'source': label})
    name = build.digest(graph_root.encode())[:BUILD_TREE_NAME_CHARACTERS]
    return manifest, package_root, output / BUILD_TREES / name


def snapshot_sources(package_root):
    """Digests of a root package's files when the job starts, bounded like an RG1 source snapshot."""
    files = {}
    total = 0
    for directory, names, entries in os.walk(package_root):
        names[:] = sorted(name for name in names if not name.startswith('.') and name != 'out')
        for name in sorted(entries):
            path = Path(directory) / name
            if name.startswith('.') or path.is_symlink() or not path.is_file():
                continue
            require(len(files) < build.MAX_FILES, 'Capacity', f'{package_root} holds more than {build.MAX_FILES} '
                    'source files.')
            files[path.relative_to(package_root).as_posix()], size = digest_file(path, build.MAX_FILE, 'graph source')
            total += size
            require(total <= build.MAX_BYTES, 'Capacity', f'{package_root} exceeds {build.MAX_BYTES} source bytes.')
    return files


def _check_sources(root, graph_root, package_root, sources, frozen):
    """The build's closure must match the job's starting snapshot and the files at publication.

    The closure also names inputs that are not package files: SDK helpers staged under reserved
    `_ludus_*` paths and sources the build generates. RG1 verifies those against the tools at
    publication. A closure entry that was not in the package when the job started and is still
    absent is one of them; a package file that appeared, changed or vanished is stale.
    """
    for relative, expected in sources.items():
        path = package_root / relative
        if relative not in frozen and not path.is_file():
            continue
        actual = digest_file(path, build.MAX_FILE, 'graph source')[0] if path.is_file() else None
        require(actual == expected and frozen.get(relative, expected) == expected, 'Stale',
                f'{(package_root / relative).relative_to(root).as_posix()} changed while {graph_root} was cooked. '
                'Save it and cook again.', location={'source': graph_root})


# --- Render logic ------------------------------------------------------------


def _resolve_scripts(root, rows, is_shipping):
    """Resolve every included choice against the sidecar before any graph is built.

    Returns the choices with active scripts and, for a shipping cook, the exports to drop per root and
    configuration. An export stays while a script of any included target still reads it.
    """
    if not (root / scripts.FILE_NAME).exists() and not (root / scripts.FILE_NAME).is_symlink():
        return {}, {}
    selected, plans, retained = {}, {}, {}
    for row in rows:
        for key, item in row['choices']:
            if key == RASTER:
                continue
            choice = scripts.resolve(root, row['kind'], row['path'], graph=key, configuration=item, check_sources=True,
                                     is_shipping=is_shipping, is_scheduled=True, plans=plans)
            reads = retained.setdefault((choice['root'], item), set())
            for invocation in choice['scripts']['invocations']:
                reads.update(port['resource'] for port in invocation['ports'] if port['kind'] == 'Export')
            if choice['scripts']['invocations']:
                selected[row['kind'], row['path'], key, item] = choice
    dropped = {}
    for (graph_root, item), reads in retained.items() if is_shipping else ():
        plan = plans.get((graph_root, item)) or render_graph.compile_graph(root / graph_root, configuration=item)
        exports = strip.droppable_exports(plan, reads)
        if exports:
            dropped.setdefault(graph_root, {})[item] = exports
    return selected, dropped


def _cook_scripts(root, package, selected, interfaces, artifact_of, *, is_shipping, script_compiler):
    """Write each choice's logic payload once and return its records, choice references and source digests."""
    provider = None

    def compile_source(text):
        return provider[0](text)
    records, chosen, sources = {}, {}, {scripts.FILE_NAME: logic_cook.source_digest(root, scripts.FILE_NAME)}
    profile = bytes(logic_cook.DIGEST_BYTES).hex()
    for identity, choice in selected.items():
        if provider is None and any(item['source'].endswith('.luau') for item in choice['scripts']['invocations']):
            require(script_compiler is not None, 'Provider', f'{identity[1]} uses Luau render scripts, and this cook has '
                    'no Luau compiler. Install an SDK with the Behavior component, or use C++ render callbacks.')
            provider = script_compiler()
            profile = provider[1]
        artifact = artifact_of[identity[2:]]
        data, summary = logic_cook.cook_logic(root, choice, interfaces[identity[2:]], artifact=artifact,
                                              is_shipping=is_shipping, compile_source=compile_source, profile=profile)
        for source, digest in summary['sources'].items():
            require(sources.setdefault(source, digest) == digest, 'Stale', f'{source} changed during the cook. Save it '
                    'and cook again.', location={'source': source})
        name = build.digest(data)
        path = f'{LOGIC}/{name}{logic_cook.SUFFIX}'
        if name not in records:
            (package / LOGIC).mkdir(exist_ok=True)
            (package / path).write_bytes(data)
            records[name] = {'path': path, 'artifact': artifact, 'plan': summary['plan'],
                             'registry': summary['registry'], 'operations': summary['operations']}
        chosen[identity] = name
    require(len(records) <= MAX_LOGIC, 'Capacity', f'The included targets cook more than {MAX_LOGIC} distinct script '
            'selections. Cook fewer targets.')
    return records, chosen, dict(sorted(sources.items()))


# --- Manifest, verification and selection ------------------------------------


def _row_key(row):
    return (row['kind'], row['path'])


def _choice_key(choice):
    return (choice['graph'], choice['configuration'])


def verify_package(path, *, expected_identity=None):
    """Verify a bound graph generation's table and complete payload inventory, without tools or sources.

    Returns the manifest with its identity. The directory may have been moved or renamed; when
    expected_identity is given, the manifest identity must equal it.
    """
    path = Path(path)
    require(path.is_dir() and not path.is_symlink(), 'Package', f'{path} is not a bound graph package directory.')
    data = read_bounded(path / MANIFEST, MAX_MANIFEST_BYTES, 'bound graph table')
    try:
        manifest = build.document(data, 'bound graph table')
    except ToolingError as error:
        fail('Package', f'The bound graph table is unreadable: {error.message} Cook the package again.')
    require(type(manifest) is dict and manifest.get('format') == FORMAT, 'Package',
            f'{path} is not a bound graph package.')
    version = manifest.get('version')
    require(type(version) is int and version in (VERSION, LOGIC_VERSION), 'Package', f'Bound graph package version '
            f'{version} is not supported; this tool reads versions {VERSION} and {LOGIC_VERSION}. Cook the package '
            'again.')
    require(manifest.keys() == {'format', 'version', 'scope', 'binding', 'profile', 'targets', 'graphs', 'artifacts',
                                'payloads'} | ({'flavor', 'logic', 'scripts'} if version == LOGIC_VERSION else set()),
            'Package', 'The bound graph table has unexpected fields.')
    identity = build.digest(data)
    require(expected_identity is None or identity == expected_identity, 'Package',
            'The bound graph table does not match its published identity.')
    payloads = _verify_inventory(path, manifest['payloads'], has_logic=version == LOGIC_VERSION)
    if version == LOGIC_VERSION:
        _verify_logic(path, manifest, payloads)
    _verify_table(manifest, payloads)
    return {**manifest, 'identity': identity}


def _verify_logic(path, manifest, payloads):
    """Each logic payload states the flavor and the graph artifact it was cooked for."""
    require(manifest['flavor'] in logic_cook.FLAVORS and type(manifest['logic']) is dict and
            0 < len(manifest['logic']) <= MAX_LOGIC and type(manifest['scripts']) is dict and
            scripts.FILE_NAME in manifest['scripts'] and
            all(is_digest(value) for value in manifest['scripts'].values()), 'Package',
            'The bound graph table lists malformed render logic.')
    for name, record in manifest['logic'].items():
        require(is_digest(name) and type(record) is dict and
                record.keys() == {'path', 'artifact', 'plan', 'registry', 'operations'} and
                record['path'] == f'{LOGIC}/{name}{logic_cook.SUFFIX}' and
                payloads.get(record['path'], {}).get('sha256') == name, 'Package', f'Render logic {name} is not carried '
                'with its content identity.')
        header = logic_cook.read_header(read_bounded(path / record['path'], logic_cook.MAX_BYTES, 'render logic'))
        require(header['flavor'] == manifest['flavor'] and
                all(header[key] == record[key] for key in ('artifact', 'plan', 'registry', 'operations')), 'Package',
                f'Render logic {name} was cooked for another graph or build. Cook the package again.')


def _verify_inventory(path, payloads, *, has_logic=False):
    require(type(payloads) is list and len(payloads) <= MAX_PAYLOADS, 'Package',
            'The bound graph payload inventory is malformed or too large.')
    expected = {}
    total = 0
    for payload in payloads:
        require(type(payload) is dict and payload.keys() == {'path', 'bytes', 'sha256'} and
                type(payload['path']) is str and type(payload['bytes']) is int and payload['bytes'] >= 0 and
                is_digest(payload['sha256']), 'Package', 'A bound graph payload entry is malformed.')
        parts = payload['path'].split('/')
        require(len(parts) == 2 and parts[0] in ((ARTIFACTS, LOGIC) if has_logic else (ARTIFACTS,)) and parts[1] not in ('', '.', '..') and
                payload['path'] not in expected, 'Package', f'Invalid payload path {payload["path"]!r}.')
        total += payload['bytes']
        require(total <= MAX_PAYLOAD_BYTES, 'Capacity', 'The bound graph payloads exceed their byte limit.')
        expected[payload['path']] = payload
    actual = set()
    visited = 0
    for item in path.rglob('*'):
        visited += 1
        require(visited <= 2 * MAX_PAYLOADS + 3, 'Capacity', 'The bound graph directory holds too many entries.')
        require(not item.is_symlink(), 'Package', f'{item.relative_to(path).as_posix()} is a link; bound graph '
                'packages contain only files.')
        if item.is_file():
            actual.add(item.relative_to(path).as_posix())
    require(actual == set(expected) | {MANIFEST}, 'Package', 'The bound graph files differ from the inventory: '
            'missing ' + ', '.join(sorted(set(expected) - actual)[:8]) + '; unexpected ' +
            ', '.join(sorted(actual - set(expected) - {MANIFEST})[:8]) + '. Cook the package again.')
    for relative, payload in expected.items():
        try:
            actual_digest, size = digest_file(path / relative, payload['bytes'], 'bound graph payload ' + relative)
        except ToolingError:
            actual_digest, size = None, None
        require(size == payload['bytes'] and actual_digest == payload['sha256'], 'Package',
                f'The bound graph payload {relative} is damaged. Cook the package again.')
    return expected


def _verify_table(manifest, payloads):
    require(manifest['scope'] in SCOPES, 'Package', 'The bound graph table names an unknown scope.')
    binding = manifest['binding']
    require(type(binding) is dict and binding.keys() == {'source', 'sha256'} and
            ((binding['source'] == 'legacy' and binding['sha256'] is None) or
             (binding['source'] == 'file' and is_digest(binding['sha256']))), 'Package',
            'The bound graph table names a malformed binding revision.')
    require(manifest['profile'] is None or type(manifest['profile']) is str, 'Package',
            'The bound graph table names a malformed profile.')
    graphs = manifest['graphs']
    artifacts = manifest['artifacts']
    require(type(graphs) is dict and type(artifacts) is dict and len(artifacts) <= MAX_ARTIFACTS, 'Package',
            'The bound graph table lists malformed graphs or artifacts.')
    for key, graph in graphs.items():
        require(type(graph) is dict and graph.keys() == {'root', 'manifest', 'default_configuration', 'generation',
                                                         'sources'}, 'Package', f'Graph {key!r} is malformed.')
        if key == RASTER:
            require(graph == {'root': None, 'manifest': None, 'default_configuration': RASTER_CONFIGURATION,
                              'generation': None, 'sources': {}}, 'Package', f'{RASTER} carries no artifacts.')
            continue
        require(type(graph['root']) is str and graph['root'].endswith(ROOT_SUFFIX) and
                type(graph['manifest']) is str and graph['manifest'].endswith(BUILD_MANIFEST_SUFFIX) and
                type(graph['default_configuration']) is str and is_digest(graph['generation']) and
                type(graph['sources']) is dict and all(type(source) is str and is_digest(value)
                                                        for source, value in graph['sources'].items()),
                'Package', f'Graph {key!r} is malformed.')
    for artifact, record in artifacts.items():
        runtime = f'{ARTIFACTS}/{artifact}{RUNTIME_SUFFIX}'
        names = runtime + NAMES_SUFFIX
        require(is_digest(artifact) and type(record) is dict and
                record.keys() == {'runtime', 'names', 'interface_identity', 'profiles'} and
                record['runtime'] == runtime and record['names'] == names and
                is_digest(record['interface_identity']) and type(record['profiles']) is list and
                all(type(profile) is str for profile in record['profiles']), 'Package',
                f'Artifact {artifact} is malformed.')
        require(runtime in payloads and payloads[runtime]['sha256'] == artifact and names in payloads, 'Package',
                f'Artifact {artifact} is not carried with its content identity.')
        require(manifest['profile'] is None or manifest['profile'] in record['profiles'], 'Package',
                f'Artifact {artifact} lacks the package profile.')
    logic = manifest.get('logic', {})
    require(len(payloads) == 2 * len(artifacts) + len(logic), 'Package', 'The bound graph table carries unreferenced '
            'payloads.')
    targets = manifest['targets']
    require(type(targets) is list and 0 < len(targets) <= MAX_TARGETS, 'Package',
            'The bound graph table lists no targets or too many.')
    used_graphs = set()
    used_artifacts = set()
    used_logic = set()
    choice_keys = {'graph', 'configuration', 'artifact'} | ({'logic'} if logic else set())
    previous = None
    for row in targets:
        require(type(row) is dict and row.keys() == {'kind', 'path', 'source', 'default', 'choices'} and
                row['kind'] in KINDS and type(row['path']) is str and
                row['path'].endswith(bindings.TARGET_SUFFIX[row['kind']]) and row['source'] in SOURCES,
                'Package', 'A bound graph target row is malformed.')
        require(previous is None or _row_key(row) > previous, 'Package', 'Bound graph targets must be sorted and '
                'unique.')
        previous = _row_key(row)
        choices = row['choices']
        require(type(choices) is list and 0 < len(choices) <= MAX_CHOICES, 'Package',
                f'{row["path"]} lists no choices or too many.')
        seen = set()
        for choice in choices:
            require(type(choice) is dict and choice.keys() == choice_keys and
                    choice['graph'] in graphs and type(choice['configuration']) is str and
                    _choice_key(choice) not in seen, 'Package', f'{row["path"]} lists a malformed choice.')
            seen.add(_choice_key(choice))
            if choice['graph'] == RASTER:
                require(choice['configuration'] == RASTER_CONFIGURATION and choice['artifact'] is None, 'Package',
                        f'{RASTER} has only {RASTER_CONFIGURATION} and no artifact.')
            else:
                require(choice['artifact'] in artifacts, 'Package', f'{row["path"]} names a missing artifact.')
                used_artifacts.add(choice['artifact'])
            if choice.get('logic') is not None:
                require(choice['logic'] in logic and logic[choice['logic']]['artifact'] == choice['artifact'], 'Package',
                        f'{row["path"]} names render logic of another graph.')
                used_logic.add(choice['logic'])
            used_graphs.add(choice['graph'])
        default = row['default']
        require(type(default) is dict and default.keys() == {'graph', 'configuration'} and
                (default['graph'], default['configuration']) in seen, 'Package',
                f'The default of {row["path"]} is not one of its choices.')
    require(used_graphs == set(graphs) and used_artifacts == set(artifacts) and used_logic == set(logic), 'Package',
            'The bound graph table carries graphs, artifacts or render logic that no target can select.')
    if manifest['scope'] == 'choice':
        require(len(targets) == 1 and len(targets[0]['choices']) == 1, 'Package',
                'A single-choice package carries exactly one target and one choice.')


def select_choice(manifest, kind, path, *, graph=None, configuration=None):
    """Admit one request against a verified table, as a player does before activation.

    Without graph the target's default applies. Switching graphs without a configuration uses the
    graph's declared default. A request outside the target's own choices is denied even when the
    package carries its bytes for another target.
    """
    row = next((row for row in manifest['targets'] if _row_key(row) == (kind, path)), None)
    require(row is not None, 'OutOfScope', f'{kind} {path} is not included in this package. Cook it with this '
            'target, or open an included World or scene.', location={'source': path})
    default = row['default']
    graph = default['graph'] if graph is None else graph
    if configuration is None:
        configuration = (default['configuration'] if graph == default['graph']
                         else manifest['graphs'].get(graph, {}).get('default_configuration'))
    choice = next((choice for choice in row['choices']
                   if (choice['graph'], choice['configuration']) == (graph, configuration)), None)
    allowed = sorted({f'{item["graph"]}#{item["configuration"]}' for item in row['choices']})
    require(choice is not None, 'Denied', f'{graph}#{configuration} is not allowed for {path}. Choose one of '
            f'{", ".join(allowed[:16])}, or bind the graph to this target and cook again.',
            location={'source': path})
    artifact = None if choice['artifact'] is None else manifest['artifacts'][choice['artifact']]
    return {'kind': kind, 'path': path, 'graph': graph, 'configuration': configuration,
            'artifact': choice['artifact'], 'runtime': None if artifact is None else artifact['runtime'],
            'logic': choice.get('logic')}


def _changes(previous, manifest):
    """Targets whose admitted choices, default or artifacts differ from the previous good package."""
    old = {} if previous is None else {_row_key(row): row for row in previous['targets']}
    new = {_row_key(row): row for row in manifest['targets']}
    changes = []
    for key in sorted(old.keys() | new.keys()):
        if key not in old:
            change = 'added'
        elif key not in new:
            change = 'removed'
        elif old[key] != new[key]:
            change = 'changed'
        else:
            continue
        changes.append({'kind': key[0], 'path': key[1], 'change': change})
    return changes


def read_pointer(output):
    pointer = output / POINTER
    if not pointer.exists():
        return None
    data = read_bounded(pointer, MAX_POINTER_BYTES, 'bound graph publication pointer')
    try:
        value = build.document(data, 'bound graph publication pointer')
    except ToolingError:
        value = None
    require(type(value) is dict and value.keys() == {'format', 'version', 'generation', 'previous'} and
            value['format'] == TREE_FORMAT and value['version'] == VERSION and is_digest(value['generation']) and
            (value['previous'] is None or is_digest(value['previous'])), 'Package',
            f'{pointer} is damaged. Move the cook output aside and cook again.')
    return value


def current_package(output):
    """The published current generation of a bound graph output tree, verified."""
    output = Path(output)
    pointer = read_pointer(output)
    require(pointer is not None, 'Package', f'{output} has no published bound graph package. Cook one first.')
    return verify_package(output / GENERATIONS / pointer['generation'], expected_identity=pointer['generation'])


def _publish(output, staged, identity, pointer, cancel):
    generations = output / GENERATIONS
    generations.mkdir(exist_ok=True)
    destination = generations / identity
    if destination.exists():
        verify_package(destination, expected_identity=identity)
        shutil.rmtree(staged)
    else:
        os.replace(staged, destination)
    previous = None
    if pointer is not None:
        previous = pointer['generation'] if pointer['generation'] != identity else pointer['previous']
    checkpoint(cancel)
    build.atomic(output / POINTER, build.encoded({'format': TREE_FORMAT, 'version': VERSION,
                                                  'generation': identity, 'previous': previous}))
    for generation in generations.iterdir():
        if generation.name not in (identity, previous):
            shutil.rmtree(generation, ignore_errors=True)
    return previous


# --- Cook --------------------------------------------------------------------


def cook(*, project, output, worlds=(), scenes=(), graph=None, configuration=None, profile=None,
         presented_generation=None, tool_resolver=None, cancel=None, root_compiler=None, is_shipping=False,
         script_compiler=None):
    """Cook the bound graph choices of the included targets and publish one verified generation.

    worlds and scenes name project-relative targets; without either, every saved World and every
    bound direct scene is included. graph or configuration requests a single choice for exactly one
    target; presented_generation (an RG1 generation or build tree the viewport presented) also does,
    and must match the cooked root's sources. profile requires every artifact to carry that shader
    profile. tool_resolver(manifest) returns build_package tool options for one root; root_compiler
    replaces compile_root in tests. is_shipping removes Development scripts with the exports only they
    read. script_compiler() returns (compile(text) -> bytecode, profile) and is called only when an
    included choice has a Luau script.
    """
    root = bindings.project_root(project)
    output = Path(output).absolute()
    output.mkdir(parents=True, exist_ok=True)
    output = output.resolve()
    require(not root.is_relative_to(output), 'Source', 'Choose a cook output that does not contain the '
            'project.')
    is_choice = graph is not None or configuration is not None or presented_generation is not None
    policy, revision = bindings.load_revision(root)
    legacy_allowed = _legacy_allowed(policy)
    targets, scope = _included_targets(root, policy, worlds, scenes)
    if is_choice:
        require(len(targets) == 1 and scope == 'targets', 'Mixed', 'A single graph choice needs exactly one '
                '--world or --scene. Name one target, or omit --graph, --configuration and --presented-generation '
                'to cook every admitted choice.')
        scope = 'choice'
    rows = []
    roots = {}
    for kind, path in targets:
        source, default, choices = _expand(root, policy, kind, path, graph=graph, configuration=configuration,
                                           is_choice=is_choice)
        require(len(choices) <= MAX_CHOICES, 'Capacity', f'{path} admits more than {MAX_CHOICES} choices.')
        rows.append({'kind': kind, 'path': path, 'source': source, 'default': default, 'choices': choices})
        for key, item in choices:
            info = bindings.project_graph(root, policy, key)
            if info['root'] is not None:
                roots.setdefault(info['root'], {'key': key, 'info': info, 'configurations': []})
                if item not in roots[info['root']]['configurations']:
                    roots[info['root']]['configurations'].append(item)
    selected, dropped = _resolve_scripts(root, rows, is_shipping)
    expected_sources = None
    if presented_generation is not None:
        require(rows[0]['default'][0] != RASTER, 'Mixed', f'{RASTER} has no presented graph generation. Omit '
                '--presented-generation for Engine Raster.')
        try:
            expected_sources = build.verify_package(execution.resolve_generation(Path(presented_generation)))[
                'provenance']
        except ToolingError as error:
            fail('Stale', f'The presented generation cannot be read: {error.message} Build & Preview again.')
    tool_resolver = tool_resolver or (lambda manifest: {})
    root_compiler = root_compiler or compile_root
    with BuildTreeLock(output):
        for entry in output.iterdir():
            if entry.name.startswith(STAGING_PREFIX) and entry.is_dir():
                shutil.rmtree(entry, ignore_errors=True)
        pointer = read_pointer(output)
        previous_package = None
        if pointer is not None:
            previous_package = verify_package(output / GENERATIONS / pointer['generation'],
                                              expected_identity=pointer['generation'])
        with tempfile.TemporaryDirectory(prefix=STAGING_PREFIX, dir=output) as staging:
            staging = Path(staging)
            package = staging / 'package'
            (package / ARTIFACTS).mkdir(parents=True)
            graphs = {}
            artifact_of = {}
            artifacts = {}
            interfaces = {}
            hits = 0
            misses = 0
            frozen = {graph_root: snapshot_sources((root / graph_root).parent) for graph_root in sorted(roots)}
            for index, graph_root in enumerate(sorted(roots)):
                checkpoint(cancel)
                entry = roots[graph_root]
                manifest, package_root, tree = _root_build(root, graph_root, profile, output)
                work = staging / 'work' / str(index)
                work.mkdir(parents=True)
                stripping = {'dropped_exports': dropped[graph_root]} if graph_root in dropped else {}
                compiled = root_compiler(manifest=manifest, package_root=package_root, output=tree,
                                         configurations=list(entry['configurations']), work=work,
                                         tools=dict(tool_resolver(manifest)), cancel=cancel, **stripping)
                checkpoint(cancel)
                hits += compiled['cache_hits']
                misses += compiled['cache_misses']
                if expected_sources is not None:
                    require(compiled['sources'] == expected_sources, 'Stale', 'The viewport presents a build of '
                            f'{graph_root} that differs from its saved sources. Save the graph, Build & Preview it, '
                            'wait for the viewport to show it, and cook again.', location={'source': graph_root})
                graphs[entry['key']] = {'root': graph_root, 'manifest': manifest.relative_to(root).as_posix(),
                                        'default_configuration': entry['info']['default'],
                                        'generation': compiled['generation'], 'sources': compiled['sources'],
                                        'package_root': package_root}
                for item in entry['configurations']:
                    cooked = compiled['artifacts'][item]
                    data = read_bounded(cooked['runtime'], MAX_RUNTIME_BYTES, 'cooked graph runtime')
                    names = read_bounded(cooked['names'], MAX_NAMES_BYTES, 'cooked resource names')
                    artifact = build.digest(data)
                    require(profile is None or profile in cooked['profiles'], 'Unsupported', f'{graph_root}#{item} '
                            f'cooks no {profile} stages. Add "{profile}" to its profiles and cook again.',
                            location={'source': graph_root, 'configuration': item})
                    if artifact not in artifacts:
                        runtime = f'{ARTIFACTS}/{artifact}{RUNTIME_SUFFIX}'
                        (package / runtime).write_bytes(data)
                        (package / (runtime + NAMES_SUFFIX)).write_bytes(names)
                        artifacts[artifact] = {'runtime': runtime, 'names': runtime + NAMES_SUFFIX,
                                               'interface_identity': cooked['interface_identity'],
                                               'profiles': sorted(cooked['profiles'])}
                    artifact_of[entry['key'], item] = artifact
                    interfaces[entry['key'], item] = cooked.get('script_interface')
            require(len(artifacts) <= MAX_ARTIFACTS, 'Capacity', f'The included targets cook more than '
                    f'{MAX_ARTIFACTS} distinct graph artifacts. Cook fewer targets.')
            checkpoint(cancel)
            logic, logic_of, script_sources = {}, {}, {}
            if selected:
                logic, logic_of, script_sources = _cook_scripts(
                    root, package, selected, interfaces, artifact_of, is_shipping=is_shipping,
                    script_compiler=script_compiler)
                checkpoint(cancel)
            # Freeze: every root's sources, the binding revision and the targets are unchanged.
            for record in graphs.values():
                _check_sources(root, record['root'], record.pop('package_root'), record['sources'],
                               frozen[record['root']])
            frozen_policy, frozen_revision = bindings.load_revision(root)
            require(frozen_revision == revision and _legacy_allowed(frozen_policy) == legacy_allowed, 'Stale',
                    f'{bindings.FILE_NAME} or the discovered graphs changed during the cook. Save the bindings and '
                    'cook again.', location={'source': bindings.FILE_NAME})
            for kind, path in targets:
                bindings.check_target(root, kind, path)
            for source, digest in script_sources.items():
                require(logic_cook.source_digest(root, source) == digest, 'Stale', f'{source} changed during the cook. '
                        'Save it and cook again.', location={'source': source})
            table_rows = []
            for row in rows:
                choices = [{'graph': key, 'configuration': item,
                            'artifact': None if key == RASTER else artifact_of[key, item],
                            **({'logic': logic_of.get((row['kind'], row['path'], key, item))} if logic else {})}
                           for key, item in row['choices']]
                table_rows.append({'kind': row['kind'], 'path': row['path'], 'source': row['source'],
                                   'default': {'graph': row['default'][0], 'configuration': row['default'][1]},
                                   'choices': choices})
                if any(choice['graph'] == RASTER for choice in choices):
                    graphs[RASTER] = {'root': None, 'manifest': None, 'default_configuration': RASTER_CONFIGURATION,
                                      'generation': None, 'sources': {}}
            payloads = []
            for item in sorted(package.rglob('*')):
                if item.is_file():
                    payload_digest, size = digest_file(item, MAX_PAYLOAD_BYTES, 'staged payload')
                    payloads.append({'path': item.relative_to(package).as_posix(), 'bytes': size,
                                     'sha256': payload_digest})
            table = {'format': FORMAT, 'version': LOGIC_VERSION if logic else VERSION, 'scope': scope,
                     'binding': _revision_record(revision), 'profile': profile, 'targets': table_rows,
                     'graphs': graphs, 'artifacts': artifacts, 'payloads': payloads}
            if logic:
                table.update(flavor=logic_cook.FLAVORS[is_shipping], logic=logic, scripts=script_sources)
            data = build.encoded(table)
            require(len(data) <= MAX_MANIFEST_BYTES, 'Capacity', 'The bound graph table exceeds its byte limit. '
                    'Cook fewer targets.')
            (package / MANIFEST).write_bytes(data)
            identity = build.digest(data)
            verify_package(package, expected_identity=identity)
            checkpoint(cancel)
            previous = _publish(output, package, identity, pointer, cancel)
    return {'identity': identity, 'package': str(output / GENERATIONS / identity), 'previous': previous,
            'scope': scope, 'binding': table['binding'], 'targets': len(table_rows), 'graphs': sorted(graphs),
            'artifacts': len(artifacts), 'choices': sum(len(row['choices']) for row in table_rows),
            'invalidated': _changes(previous_package, table), 'graph_cache_hits': hits,
            'graph_cache_misses': misses, 'logic': len(logic), 'flavor': logic_cook.FLAVORS[is_shipping],
            'stripped_exports': sum(len(names) for item in dropped.values() for names in item.values())}
