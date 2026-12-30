"""Exclusive project operations in version 2 shader manifests.

The graph selects a complete tuple by compute program ID. The program names a
shared estimator header and binds one versioned proposal. Only the generated
entry is specialized. The runtime consumes ordinary scene compute programs.
"""
from __future__ import annotations

import re

from . import render_graph_buffers as buffers
from . import render_graph_language as language
from . import render_graph_query_slots as slots

MANIFEST_VERSION = 2
FIELD = 'operations'
BINDING = 'operation'
ENTRY_PREFIX = '_ludus_proposal_'
# The only admitted family. Providers supply arithmetic over arguments. The
# calling scene compute kernel owns the random stream and any observable effects.
DIRECTION = {'version': 1, 'role': 'DirectionProposal', 'cardinality': 'Exclusive',
             'stage': 'compute', 'space': 'Tangent', 'measure': 'SolidAngle',
             'units': 'InverseSteradian', 'resources': [], 'effects': [],
             'capabilities': ['compute-storage']}
PROFILES = ('metal', 'spirv')


def _header(path, where, build):
    # These paths become literal includes in a generated entry.
    reserved = {'.', '..', language.SDK_DIRECTORY, language.GRAPH_DIRECTORY, slots.GENERATED_DIRECTORY}
    build.require(type(path) is str and re.fullmatch(r'(?:[\w.-]+/)*[\w.-]+\.luslh', path, re.ASCII)
                  and reserved.isdisjoint(path.split('/')), 'Source', where, 'choose a package-relative .luslh header')


def _profiles(profiles, admitted, where, build):
    build.bounded_list(profiles, len(admitted), where)
    build.require(profiles and all(item in admitted for item in profiles) and len(set(profiles)) == len(profiles),
                  'Schema', where, f'choose unique profiles from {", ".join(admitted)}')


def validate(value, programs, build):
    """Return each legal program's declaration and selected provider, before any compilation."""
    declarations = value.get(FIELD, [])
    build.bounded_list(declarations, slots.MAX_SLOTS, FIELD)
    operations = {}
    for operation in declarations:
        build.keys(operation, ('id', 'interface', 'profiles', 'providers', *DIRECTION), FIELD)
        build.name(operation['id'], 'operation id')
        where = f"operations.{operation['id']}"
        build.require(operation['id'] not in operations, 'Schema', where, 'choose a distinct operation id')
        build.name(operation['interface'], where + '.interface')
        for field, expected in DIRECTION.items():
            actual = operation[field]
            build.require(type(actual) is type(expected) and actual == expected, 'Schema', where + '.' + field,
                          f'unsupported {field} {actual!r}. Set {field} to {expected!r} for DirectionProposal v1')
        _profiles(operation['profiles'], PROFILES, where + '.profiles', build)
        providers = {}
        build.bounded_list(operation['providers'], slots.MAX_PROVIDERS, where + '.providers')
        for provider in operation['providers']:
            build.keys(provider, ('id', 'type', 'source', 'measure', 'profiles'), where + '.providers')
            build.name(provider['id'], where + ' provider id')
            location = f"{where}.{provider['id']}"
            build.require(provider['id'] not in providers, 'Schema', location, 'choose a distinct provider id')
            build.name(provider['type'], location + '.type')
            _header(provider['source'], location, build)
            build.require(provider['measure'] == operation['measure'], 'Schema', provider['source'],
                          f"{location} requires SolidAngle. Supply a solid-angle density and set measure to SolidAngle")
            _profiles(provider['profiles'], operation['profiles'], location + '.profiles', build)
            providers[provider['id']] = provider
        operations[operation['id']] = operation, providers

    bindings = {}
    for identity, program in programs.items():
        if BINDING not in program:
            continue
        choice = program[BINDING]
        where = f"programs.{identity}.operation"
        build.keys(choice, ('id', 'version', 'provider'), where)
        build.name(choice['id'], where + '.id')
        build.name(choice['provider'], where + '.provider')
        build.require(choice['id'] in operations, 'Schema', where, 'select a declared operation id')
        operation, providers = operations[choice['id']]
        build.require(type(choice['version']) is int and choice['version'] == operation['version'], 'Schema', where,
                      f"select version {operation['version']} of {operation['id']} or install a compatible SDK")
        build.require(choice['provider'] in providers, 'Schema', where,
                      f"choose a provider of {operation['id']} from {', '.join(sorted(providers)) or 'none declared'}")
        provider = providers[choice['provider']]
        _header(program['source'], where, build)
        missing = sorted(set(value['profiles']) - set(provider['profiles']))
        build.require(not missing, 'Capability', provider['source'],
                      f"choose a provider supporting {', '.join(missing)} or remove those package profiles")
        bindings[identity] = operation, provider
    return bindings


def _proposal(operation, provider):
    """The signature owner. Both calls use the same statically checked type."""
    interface = operation['interface']
    implementation = provider['type']
    return f'''#include "{language.SDK_DIRECTORY}/foundation_math.luslh"
struct DirectionSample
{{
    float32x3 DirectionTangent;
    float32 Density;
}};
interface {interface}
{{
    DirectionSample Sample(in float32x2 unitSample);
    float32 EvaluateDensity(in float32x3 directionTangent);
}};
#include "{provider['source']}"
concept ProposalConforms<T> = (T : {interface});
static_assert(ProposalConforms<{implementation}> == true, "Implement Sample and EvaluateDensity on {implementation}");

DirectionSample SampleDirection(in float32x2 unitSample)
{{
    {implementation} proposal = 0;
    return proposal.Sample(unitSample);
}}

float32 EvaluateDirectionDensity(in float32x3 directionTangent)
{{
    {implementation} proposal = 0;
    return proposal.EvaluateDensity(directionTangent);
}}
'''


def _check_provider(snapshot, helper, build, tool, style, entry, prefix, provider):
    # Check in isolation. The estimator may import scene state, graph resources
    # and settings that a pure proposal must not be able to reference.
    source = provider['source']
    if source not in snapshot.files and not snapshot.path(source).is_file():
        build.fail('Source', source, 'restore the proposal header or select another provider',
                   location={'source': source})
    data = snapshot.load(source)
    text = re.sub(r'/\*.*?\*/|//[^\n]*', ' ', data.decode('utf-8', 'replace'), flags=re.S)
    if re.search(r'#(?![ \t]*pragma[ \t]+once\b)|\b(?:extern|groupshared|barrier|discard|clip|ddx|ddy|fwidth)\b',
                 text):
        build.fail('Source', source, 'use only arithmetic and FoundationMath in the proposal. '
                   'Move includes, external state and effects to the estimator', location={'source': source})
    files = language._collect(snapshot, helper, build, language.SDK_DIRECTORY + '/foundation_math.luslh')
    files.update({entry: prefix, source: data})
    try:
        language._lower(files, build, tool, entry, style, None, [language.SDK_DIRECTORY], {}, False,
                        allow_bindings=False)
    except build.ToolingError as error:
        raise build.ToolingError(error.code, f"{source}: implement Sample and EvaluateDensity on {provider['type']} "
                                 f"without resource bindings or select another provider. {error.message}",
                                 location=error.location if (error.location or {}).get('source') == source
                                 else {'source': source}) from error


def resolve(bindings, programs, package, snapshot, helper, build, *, profiles, luslc, style):
    """Stage one LUSL entry per authored tuple, retaining package-relative provenance."""
    if not bindings:
        return []
    tool = language.find_luslc(helper, luslc)
    records = []
    checked = set()
    for identity, (operation, provider) in sorted(bindings.items()):
        program = programs[identity]
        estimator = program['source']
        # Root-relative includes resolve the exact headers checked above, even
        # when a subdirectory contains a file with the same name.
        entry = f'{ENTRY_PREFIX}{identity}.lusl'
        build.require(tool is not None and tool.is_file(), 'Tools', identity,
                      'install an SDK with bin/luslc or set LUDUS_LUSLC')
        implementation = slots.get_implementation_id(package, operation, provider)
        prefix = _proposal(operation, provider).encode()
        if implementation not in checked:
            _check_provider(snapshot, helper, build, tool, style, entry, prefix, provider)
            checked.add(implementation)
        snapshot.capture(entry, prefix + f'#include "{estimator}"\n'.encode(), generated=True)
        # Detect the optional Resources parameter on the authored function before
        # replacing its source with an include. Explicit choices still win.
        programs[identity] = {**program, 'source': entry,
                              'graph_resources': buffers.requests_named_resources(program, snapshot)}
        records.append({**DIRECTION, 'operation': operation['id'], 'interface': operation['interface'],
                        'implementation': implementation, 'type': provider['type'], 'source': provider['source'],
                        'revision': build.digest(snapshot.files[provider['source']]), 'program': identity,
                        'estimator': estimator, 'entry': entry, 'profiles': sorted(profiles)})
    return records
