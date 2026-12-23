"""Print the LUSL headers the build generates for shader manifests, as JSON, for comparison with the
Editor's in-process contexts (apps/editor/tests/render_graph_lusl_context_tests.cpp).

usage: lusl_context_reference.py PYTHON_ROOT HELPER MANIFEST...

HELPER is the directory of the renderer's shader headers. Each manifest lies in a staged package with its graph and
sources. A graph with Buffer record types also needs $LUDUS_TEST_SLANG, the Slang compiler that reflects them, and
$LUDUS_LUSLC, which lowers their LUSL headers; every other graph needs neither.
"""
import json
import os
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path


def text(header):
    return '' if header is None else header.decode('utf-8')


def describe(root, helper, manifest):
    """The generated headers of one manifest's LUSL sources."""
    sys.path.insert(0, root)
    from ludus_tools import render_graph_build as build
    from ludus_tools import render_graph_language as language

    try:
        snapshot, value, schemas, programs, techniques, *_ = build.capture_graph_shader_inputs(
            manifest, helper=Path(helper), compiler=os.environ.get('LUDUS_TEST_SLANG') or None,
            allow_resource_upgrades=True)
    except build.ToolingError as error:
        # A ToolingError cannot be pickled, so it would reach the parent as a broken pool without its message.
        raise RuntimeError(f'{manifest}: {error}') from None
    sources = sorted({program['source'] for program in programs.values()
                      if language.is_language_source(program['source'])})
    result = {
        'settings': text(language.settings_header(value.get('settings', []))),
        'schemas': {source: text(language.schema_header(source, programs, schemas, build, techniques=techniques))
                    for source in sources},
        'resources': {source: text(snapshot.language_resource_headers.get(source)) for source in sources},
        'payload': text(language.payload_header(snapshot, techniques)),
        'defines': {identity: language.configuration_arguments(language.configuration_values(program, build))
                    for identity, program in programs.items()},
    }
    return manifest, result


def main():
    root, helper, *manifests = sys.argv[1:]
    with ProcessPoolExecutor(max_workers=4) as pool:
        results = pool.map(describe, [root] * len(manifests), [helper] * len(manifests), manifests)
        json.dump(dict(results), sys.stdout)


if __name__ == '__main__':
    main()
