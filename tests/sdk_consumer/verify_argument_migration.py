"""Upgrade graph sources copied before named arguments, using only the installed SDK's tools.

`rg2/legacy_arguments/legacy` holds an older sensor-footprint experiment and an atomic kernel. The
migration, followed by the formatter, must produce `rg2/legacy_arguments/migrated` exactly, keep the generated shaders and their
reflection, change nothing when it runs again, and leave a package that builds.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

FIXTURE = Path(__file__).resolve().parent / 'rg2/legacy_arguments'
TEMPLATE = 'compute-ray-tracing'
GRAPH_SOURCES = ('sensor_footprint.luslh', 'shade.lusl')
KERNEL = 'counters.lusl'
LEGACY_ERRORS = ('unnamed-argument', 'legacy-argument-mark')
TIMEOUT_SECONDS = 600
SPIRV_HEADER_WORDS = 5
SPIRV_WORD_COUNT_SHIFT = 16
SPIRV_OPCODE_MASK = 0xffff
SPIRV_NAME_INSTRUCTIONS = (5, 6)  # OpName and OpMemberName
TOKEN = re.compile(r'"[^"\n]*"|[A-Za-z_]\w*|\d[\w.]*|\S')
DIRECTION_PREFIX = re.compile(r'(?:inout|out)([A-Z])(\w*)')


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(*command, accepted=(0,)):
    result = subprocess.run([str(part) for part in command], capture_output=True, text=True,
                            timeout=TIMEOUT_SECONDS, check=False)
    require(result.returncode in accepted, f'{command[0]} exited with {result.returncode}:\n{result.stdout}{result.stderr}')
    return result


def read_tokens(generated):
    """Tokens of a generated module, without comments and line directives."""
    generated = re.sub(r'^\s*#line[^\n]*$', '', generated, flags=re.MULTILINE)
    return TOKEN.findall(re.sub(r'//[^\n]*|/\*.*?\*/', ' ', generated, flags=re.DOTALL))


def drop_prefix(name):
    match = DIRECTION_PREFIX.fullmatch(name)
    return match[1].lower() + match[2] if match else name


def require_same_module(before, after, name):
    """The modules differ only in parameters that lost their `out` or `inout` prefix."""
    before, after = read_tokens(before), read_tokens(after)
    require(len(before) == len(after), f'{name}: the migration changed the generated code')
    renamed = {(old, new) for old, new in zip(before, after) if old != new}
    require(all(new == drop_prefix(old) for old, new in renamed), f'{name}: unexpected changes {sorted(renamed)}')
    require(renamed, f'{name}: the fixture no longer renames a parameter')


def read_unnamed_spirv(path):
    """The instructions of a SPIR-V module without its debug names."""
    data = path.read_bytes()
    words = struct.unpack(f'<{len(data) // 4}I', data)
    instructions = [words[:SPIRV_HEADER_WORDS]]
    offset = SPIRV_HEADER_WORDS
    while offset < len(words):
        count = words[offset] >> SPIRV_WORD_COUNT_SHIFT
        require(count > 0, f'{path.name}: invalid SPIR-V')
        if words[offset] & SPIRV_OPCODE_MASK not in SPIRV_NAME_INSTRUCTIONS:
            instructions.append(words[offset:offset + count])
        offset += count
    return instructions


def lower(luslc, root, source, output, rule, *options):
    run(luslc, 'lower', '--root', root, '--argument-bindings', rule, *options, source, '--output', output)
    return output.read_text(encoding='utf-8')


def read_editor_diagnostics(luslc, path):
    """Codes that `luslc lsp`, which the Editor uses, reports for the default rule."""
    def frame(message):
        body = json.dumps({'jsonrpc': '2.0', **message}).encode()
        return b'Content-Length: %d\r\n\r\n%s' % (len(body), body)
    uri = path.resolve().as_uri()
    messages = [{'id': 1, 'method': 'initialize',
                 'params': {'processId': None, 'rootUri': path.resolve().parent.as_uri(), 'capabilities': {}}},
                {'method': 'initialized', 'params': {}},
                {'method': 'textDocument/didOpen',
                 'params': {'textDocument': {'uri': uri, 'languageId': 'lusl', 'version': 1,
                                             'text': path.read_text(encoding='utf-8')}}},
                {'id': 2, 'method': 'shutdown'}, {'method': 'exit'}]
    result = subprocess.run([str(luslc), 'lsp'], input=b''.join(map(frame, messages)), capture_output=True,
                            timeout=TIMEOUT_SECONDS, check=True)
    output, published = result.stdout, None
    while output:
        header, _, rest = output.partition(b'\r\n\r\n')
        length = int(re.search(rb'Content-Length: (\d+)', header)[1])
        message, output = json.loads(rest[:length]), rest[length:]
        if message.get('method') == 'textDocument/publishDiagnostics' and message['params']['uri'] == uri:
            published = sorted(item['code'] for item in message['params']['diagnostics'])
    require(published is not None, f'{path.name}: luslc lsp published no diagnostics')
    return published


def read_cli_diagnostics(luslc, path):
    result = run(luslc, 'check', '--root', path.parent, path.name, accepted=(0, 1))
    return sorted(re.findall(r': error (LUSL\d+) ', result.stderr)), result.stderr


def qualify_kernel(luslc, compiler, output):
    """The atomic kernel: `luslc migrate`, then the same SPIR-V, reflection and Editor diagnostics."""
    root = output / 'kernel'
    root.mkdir()
    source = root / KERNEL
    shutil.copyfile(FIXTURE / 'legacy' / KERNEL, source)
    before = lower(luslc, root, KERNEL, output / 'before.slang', 'compatible')
    rejected, report = read_cli_diagnostics(luslc, source)
    require(rejected and all(name in report for name in LEGACY_ERRORS) and 'luslc migrate' in report,
            f'the default rule must reject legacy atomics and name the migration:\n{report}')
    require(read_editor_diagnostics(luslc, source) == rejected, 'the Editor and luslc disagree on legacy atomics')
    run(luslc, 'migrate', '--write', '--all-callers', '--root', root, KERNEL)
    run(luslc, 'format', '--write', '--root', root, KERNEL)
    require(source.read_text() == (FIXTURE / 'migrated' / KERNEL).read_text(), f'unexpected migration:\n{source.read_text()}')
    again = run(luslc, 'migrate', '--check', '--all-callers', '--root', root, KERNEL)
    require(again.stdout == '', f'a second migration changed the kernel:\n{again.stdout}')
    require(read_cli_diagnostics(luslc, source)[0] == [] and read_editor_diagnostics(luslc, source) == [],
            'the migrated kernel has diagnostics')
    require_same_module(before, lower(luslc, root, KERNEL, output / 'after.slang', 'directional'), KERNEL)
    compiled = []
    for name in ('before', 'after'):
        module, reflection = output / f'{name}.spv', output / f'{name}.json'
        run(compiler, output / f'{name}.slang', '-entry', 'Main', '-stage', 'compute', '-target', 'spirv',
            '-reflection-json', reflection, '-o', module)
        compiled.append((read_unnamed_spirv(module), json.loads(reflection.read_text())))
    require(compiled[0][0] == compiled[1][0], 'the migration changed the compiled atomics')
    require(compiled[0][1] == compiled[1][1], 'the migration changed the kernel reflection')


def qualify(cli, flags, output, *, sdk, compiler, profiles, build_flags=()):
    """`flags` select the shader tools; `build_flags` are the options that only `build` accepts."""
    output = Path(output)
    output.mkdir(parents=True)
    luslc = Path(sdk) / 'bin/luslc'
    qualify_kernel(luslc, compiler, output)

    def run_graph(*arguments, accepted=(0,)):
        result = run(cli, '--json', 'render-graph', *arguments, accepted=accepted)
        return json.loads(result.stdout)
    # A fresh graph of the installed SDK builds as created and needs no migration.
    package = output / 'project'
    run_graph('new', package, '--template', TEMPLATE, '--output', 'offscreen', '--renderer-static', '--profiles', *profiles)
    manifest = package / 'main.lushader.json'
    fresh = run_graph('migrate-arguments', manifest, *flags)['argument_migration']
    require(fresh['files'] == [] and fresh['notes'] == [], f'a fresh graph must already be current: {fresh}')
    build = output / 'build'
    run_graph('build', manifest, build, *flags, *build_flags)
    published = (build / 'current.json').read_bytes()

    # The same graph with sources copied from an older project.
    shaders = package / 'main_shaders'
    for name in GRAPH_SOURCES:
        shutil.copyfile(FIXTURE / 'legacy' / name, shaders / name)
    failed = run_graph('build', manifest, build, *flags, *build_flags, accepted=range(1, 256))['error']
    require(all(name in failed['message'] for name in LEGACY_ERRORS) and
            'ludus render-graph migrate-arguments' in failed['message'],
            f'a legacy graph must fail with its migration: {failed}')
    require(failed['location']['source'] in {f'main_shaders/{name}' for name in GRAPH_SOURCES},
            f'the failure must locate the legacy call: {failed}')
    require((build / 'current.json').read_bytes() == published, 'a rejected graph replaced the published build')
    preview = run_graph('migrate-arguments', manifest, *flags)['argument_migration']
    require(preview['files'] == [f'main_shaders/{name}' for name in GRAPH_SOURCES] and preview['notes'] == [],
            f'unexpected migration preview: {preview}')
    require(all((shaders / name).read_bytes() == (FIXTURE / 'legacy' / name).read_bytes() for name in GRAPH_SOURCES),
            'the preview changed a source')
    written = run_graph('migrate-arguments', manifest, '--write', *flags)['argument_migration']
    require(written['diff'] == preview['diff'] and written['written'], 'the published migration differs from its preview')
    run(luslc, 'format', '--write', '--root', shaders, *GRAPH_SOURCES)
    for name in GRAPH_SOURCES:
        require((shaders / name).read_text() == (FIXTURE / 'migrated' / name).read_text(),
                f'unexpected migration of {name}:\n{(shaders / name).read_text()}')
    again = run_graph('migrate-arguments', manifest, '--write', *flags)['argument_migration']
    require(again['files'] == [] and again['written'] is False, f'a second migration changed the graph: {again}')
    run_graph('build', manifest, build, *flags, *build_flags)

    # Both forms of the shade program generate the same Slang. The stub replaces the graph's generated header.
    modules = []
    for name, rule in (('legacy', 'compatible'), ('migrated', 'directional')):
        root = output / name
        shutil.copytree(FIXTURE / name, root)
        shutil.copytree(Path(sdk) / 'lib/cmake/Ludus/shaders', root / 'sdk', ignore=lambda directory, names: [
            entry for entry in names if not entry.endswith(('.slang', '.slangh', '.luslh', '.h'))])
        (root / 'graph_resources.luslh').write_text(
            '#pragma once\nstruct ShadeRecordedHitResources\n{\n    uint32 Unused;\n};\n')
        modules.append(lower(luslc, root, 'shade.lusl', output / f'{name}.slang', rule, '--include-directory', 'sdk'))
    require_same_module(*modules, 'shade.lusl')
    print('Installed argument migration: fresh graph, legacy rejection, rewrite, no-op and matching shaders passed.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('cli', 'sdk', 'slang', 'output'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--profiles', nargs='+', default=['spirv', 'wgsl'])
    parser.add_argument('--validator')
    parser.add_argument('--spirv-cross')
    arguments = parser.parse_args()
    sdk = Path(arguments.sdk).resolve()
    compiler = Path(arguments.slang).resolve()
    flags = ['--helper', sdk / 'lib/cmake/Ludus/shaders', '--compiler', compiler]
    build_flags = [part for name in ('validator', 'spirv_cross') if getattr(arguments, name)
                   for part in ('--' + name.replace('_', '-'), Path(getattr(arguments, name)).resolve())]
    qualify(Path(arguments.cli).resolve(), flags, arguments.output, sdk=sdk, compiler=compiler,
            profiles=arguments.profiles, build_flags=build_flags)


if __name__ == '__main__':
    main()
