"""The installed SDK's query provider catalog and provider source revisions.

`query_providers.json`, beside the SDK's shader helpers, lists engine implementations that a build
manifest may bind by ID: `{"id": "Bvh", "implementation": "Ludus.ComputeBvh"}`. The catalog owns an
implementation's type, source, resources and measured evidence, so a package never copies them.
Projects read the catalog and its headers; they change a provider only through a project-owned copy.

docs/development/render-graph-ray-passes.md#use-the-algorithm-library owns the authoring contract.
"""
from __future__ import annotations

import hashlib
from pathlib import Path

from . import render_graph_language as language

CATALOG_FILE = 'query_providers.json'
CATALOG_SCHEMA = 'ludus.query_providers'
CATALOG_VERSION = 1
MAX_IMPLEMENTATIONS = 32
MAX_EVIDENCE = 32
IMPLEMENTATION_FIELDS = ('id', 'summary', 'interface', 'role', 'stage', 'type', 'source', 'resources', 'result',
                         'fixture', 'evidence')
# `revision` is the source revision that the recorded run measured (compute_revision).
EVIDENCE_FIELDS = ('backend', 'capability', 'device', 'result', 'revision', 'date', 'record')
REINSTALL = 'The selected SDK is damaged or unsupported; reinstall it'
# Engine sources behind the functions that scene_triangle_queries.luslh declares. The LUSL closure names
# no file for them, so a revision adds them: a changed traversal changes every provider that may call it.
TRAVERSAL_HEADER = 'scene_triangle_queries.luslh'
TRAVERSAL_SOURCES = ('ray_triangle_loop.slang', 'ray_bvh_nodes.slang', 'ray_bvh_box.slang', 'ray_bvh_traversal.slang')


def is_available(helper):
    """Whether the selected SDK ships a query provider catalog."""
    return (Path(helper) / CATALOG_FILE).is_file()


def load(helper, build):
    """The SDK's implementations by full ID (`Ludus.ComputeBvh`); sources name staged SDK headers."""
    path = Path(helper) / CATALOG_FILE
    build.require(path.is_file(), 'Tools', CATALOG_FILE,
                  'the selected SDK has no query provider catalog. Select an SDK that installs '
                  f'lib/cmake/Ludus/shaders/{CATALOG_FILE}, or replace the implementation with a project provider')
    value = build.document(build.read(path, build.MAX_HELPER_FILE), CATALOG_FILE)
    build.keys(value, ('schema', 'version', 'package', 'implementations'), CATALOG_FILE)
    build.require(value['schema'] == CATALOG_SCHEMA and value['version'] == CATALOG_VERSION, 'Tools', CATALOG_FILE,
                  f'expected {CATALOG_SCHEMA} version {CATALOG_VERSION}. {REINSTALL}')
    build.name(value['package'], CATALOG_FILE + ' package')
    build.bounded_list(value['implementations'], MAX_IMPLEMENTATIONS, CATALOG_FILE)
    implementations = {}
    for item in value['implementations']:
        build.keys(item, IMPLEMENTATION_FIELDS, 'SDK implementation')
        build.name(item['id'], 'SDK implementation id')
        identity = f"{value['package']}.{item['id']}"
        build.require(identity not in implementations, 'Schema', identity, 'duplicate SDK implementation')
        source = item['source']
        build.require(type(source) is str and '/' not in source and source.endswith(language.HEADER_SUFFIX) and
                      (Path(helper) / source).is_file(), 'Tools', identity,
                      f'the SDK does not install its source {source}. {REINSTALL}')
        build.bounded_list(item['evidence'], MAX_EVIDENCE, identity + '.evidence')
        for record in item['evidence']:
            build.keys(record, EVIDENCE_FIELDS, identity + '.evidence')
        implementations[identity] = {**item, 'implementation': identity, 'package': value['package'],
                                     'source': f'{language.SDK_DIRECTORY}/{source}'}
    return implementations


def compute_revision(snapshot, helper, build, source):
    """The revision of a provider source: SHA-256 over its LUSL include closure and the engine traversals.

    Line endings are normalized, so a checkout and an installed SDK agree. Paths take part because
    moving a header can change which file an include selects.
    """
    files = language._collect(snapshot, helper, build, source)
    if f'{language.SDK_DIRECTORY}/{TRAVERSAL_HEADER}' in files:
        for name in TRAVERSAL_SOURCES:
            path = Path(helper) / name
            if path.is_file():
                files.setdefault(f'{language.SDK_DIRECTORY}/{name}', build.read(path, build.MAX_HELPER_FILE))
    digest = hashlib.sha256()
    for relative in sorted(files):
        data = files[relative].replace(b'\r\n', b'\n')
        digest.update(f'{relative}\0{len(data)}\0'.encode('utf-8'))
        digest.update(data)
    return digest.hexdigest()
