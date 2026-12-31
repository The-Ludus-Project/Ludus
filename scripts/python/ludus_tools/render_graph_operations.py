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
from . import render_graph_operation_plan as planning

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
    collections = {}
    for operation in declarations:
        if isinstance(operation, dict) and operation.get('cardinality') == 'Collection':
            record = build.collections.validate(operation, build)
            identity = record['id']
            build.require(identity not in operations and identity not in collections, 'Schema', identity,
                          'choose a distinct operation id')
            collections[identity] = record
            continue
        build.keys(operation, ('id', 'interface', 'profiles', 'providers', *DIRECTION), FIELD, ('default',))
        build.name(operation['id'], 'operation id')
        where = f"operations.{operation['id']}"
        build.require(operation['id'] not in operations and operation['id'] not in collections, 'Schema', where, 'choose a distinct operation id')
        build.name(operation['interface'], where + '.interface')
        for field, expected in DIRECTION.items():
            actual = operation[field]
            build.require(type(actual) is type(expected) and actual == expected, 'Schema', where + '.' + field,
                          f'unsupported {field} {actual!r}. Set {field} to {expected!r} for DirectionProposal v1')
        _profiles(operation['profiles'], PROFILES, where + '.profiles', build)
        providers = {}
        build.bounded_list(operation['providers'], slots.MAX_PROVIDERS, where + '.providers')
        for provider in operation['providers']:
            build.keys(provider, ('id', 'type', 'source', 'measure', 'profiles'), where + '.providers',
                       ('domains', 'requires', 'capabilities'))
            build.name(provider['id'], where + ' provider id')
            location = f"{where}.{provider['id']}"
            build.require(provider['id'] not in providers, 'Schema', location, 'choose a distinct provider id')
            build.name(provider['type'], location + '.type')
            _header(provider['source'], location, build)
            build.require(provider['measure'] == operation['measure'], 'Schema', provider['source'],
                          f"{location} requires SolidAngle. Supply a solid-angle density and set measure to SolidAngle")
            _profiles(provider['profiles'], operation['profiles'], location + '.profiles', build)
            planning.validate_provider(provider, location, build)
            providers[provider['id']] = provider
        if 'default' in operation:
            build.name(operation['default'], where + '.default')
            build.require(operation['default'] in providers, 'Schema', where, 'set default to a declared provider')
        operations[operation['id']] = operation, providers

    bindings = {}
    for identity, program in programs.items():
        if BINDING not in program:
            continue
        choice = program[BINDING]
        where = f"programs.{identity}.operation"
        if isinstance(choice, dict) and 'scene_role' in choice:
            planning.validate_choice(choice, where, build)
            _header(program['source'], where, build)
            continue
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
        build.require(not any(key in provider for key in ('requires', 'domains', 'capabilities')),
                      'Schema', where, 'add scene_role and declare Scene domains to bind a scoped provider')
        missing = sorted(set(value['profiles']) - set(provider['profiles']))
        build.require(not missing, 'Capability', provider['source'],
                      f"choose a provider supporting {', '.join(missing)} or remove those package profiles")
        bindings[identity] = operation, provider
    return (bindings, operations), collections


def _preamble():
    return f'''#include "{language.SDK_DIRECTORY}/foundation_math.luslh"
struct DirectionSample
{{
    float32x3 DirectionTangent;
    float32 Density;
}};
'''


def _interface(interface):
    return f'''interface {interface}
{{
    DirectionSample Sample(in float32x2 unitSample);
    float32 EvaluateDensity(in float32x3 directionTangent);
}};
'''


def _proposal(operation, provider):
    interface = operation['interface']
    implementation = provider['type']
    return _preamble() + _interface(interface) + f'''#include "{provider['source']}"
concept ProposalConforms<T> = (T : {interface});
static_assert(ProposalConforms<{implementation}> == true, "Implement Sample and EvaluateDensity on {implementation}");

''' + _methods(implementation)


def _methods(implementation, suffix=''):
    return f'''DirectionSample SampleDirection{suffix}(in float32x2 unitSample)
{{
    {implementation} proposal = 0;
    return proposal.Sample(unitSample);
}}

float32 EvaluateDirectionDensity{suffix}(in float32x3 directionTangent)
{{
    {implementation} proposal = 0;
    return proposal.EvaluateDensity(directionTangent);
}}
'''


def _provider_data(snapshot, build, source):
    # Check in isolation. The estimator may import scene state, graph resources
    # and settings that a pure proposal must not be able to reference.
    if source not in snapshot.files and not snapshot.path(source).is_file():
        build.fail('Source', source, 'restore the proposal header or select another provider',
                   location={'source': source})
    data = snapshot.load(source)
    text = re.sub(r'/\*.*?\*/|//[^\n]*', ' ', data.decode('utf-8', 'replace'), flags=re.S)
    if re.search(r'#(?![ \t]*pragma[ \t]+once\b)|\b(?:extern|groupshared|barrier|discard|clip|ddx|ddy|fwidth)\b',
                 text):
        build.fail('Source', source, 'use only arithmetic and FoundationMath in the proposal. '
                   'Move includes, external state and effects to the estimator', location={'source': source})
    return data


def _check_provider(snapshot, helper, build, tool, style, entry, prefix, provider, headers, origins):
    files = language._collect(snapshot, helper, build, language.SDK_DIRECTORY + '/foundation_math.luslh')
    files.update(headers)
    files[entry] = prefix
    try:
        language._lower(files, build, tool, entry, style, None, [language.SDK_DIRECTORY], {}, False,
                        allow_bindings=False)
    except build.ToolingError as error:
        location = error.location or {}
        header = location.get('source')
        origin = origins.get(header, provider)
        source = origin['source']
        location = {**location, 'source': source} if header in headers else {'source': source}
        message = error.message
        for alias, row in origins.items():
            message = message.replace(alias, row['source'])
        raise build.ToolingError(error.code, f"{source}: implement Sample and EvaluateDensity on {origin['type']} "
                                 f"without resource bindings or select another provider. {message}",
                                 location=location) from error


def resolve(validated, programs, package, snapshot, helper, build, *, plans, budgets, profiles, luslc, style):
    """Stage one LUSL entry per authored tuple, retaining package-relative provenance."""
    bindings, operations = validated
    table, roots = planning.resolve(plans, operations, programs, package, snapshot, build, profiles,
                                    budgets.get(planning.BUDGET, planning.MAX_SPECIALIZATIONS),
                                    DIRECTION['capabilities'])
    snapshot.operation_specializations = table
    if not bindings and not roots:
        return []
    tool = language.find_luslc(helper, luslc)
    records = []
    checked = set()
    for identity in sorted(bindings.keys() | roots.keys()):
        program = programs[identity]
        estimator = program['source']
        # Root-relative includes resolve the exact headers checked above, even
        # when a subdirectory contains a file with the same name.
        entry = f'{ENTRY_PREFIX}{identity}.lusl'
        build.require(tool is not None and tool.is_file(), 'Tools', identity,
                      'install an SDK with bin/luslc or set LUDUS_LUSLC')
        if identity in roots:
            prefix, headers, origins = _scoped_proposal(roots[identity], table, snapshot, build)
            provider = table[next(iter(roots[identity].values()))]
            record = {'scene_role': program[BINDING]['scene_role'], 'roots': roots[identity],
                      'operation': provider['operation'], 'interface': provider['interface']}
        else:
            operation, provider = bindings[identity]
            prefix = _proposal(operation, provider).encode()
            origins = {}
            headers = {provider['source']: _provider_data(snapshot, build, provider['source'])}
            record = {'operation': operation['id'], 'interface': operation['interface'],
                      'implementation': slots.get_implementation_id(package, operation, provider),
                      'type': provider['type'], 'source': provider['source'],
                      'revision': build.digest(snapshot.files[provider['source']])}
        check_key = build.digest(prefix)
        if check_key not in checked:
            _check_provider(snapshot, helper, build, tool, style, entry, prefix, provider, headers, origins)
            checked.add(check_key)
        snapshot.capture(entry, prefix + f'#include "{estimator}"\n'.encode(), generated=True)
        # Detect the optional Resources parameter on the authored function before
        # replacing its source with an include. Explicit choices still win.
        programs[identity] = {**program, 'source': entry,
                              'graph_resources': buffers.requests_named_resources(program, snapshot)}
        records.append({**DIRECTION, **record, 'program': identity, 'estimator': estimator,
                        'entry': entry, 'profiles': sorted(profiles)})
    return records


def _scoped_proposal(roots, table, snapshot, build):
    """Specialize dependencies before parents. Macros are local to one header expansion."""
    lines = [_preamble()]
    interfaces = set()
    headers = {}
    origins = {}
    types = {}

    def emit(key):
        if key in types:
            return types[key]
        row = table[key]
        dependencies = {name: emit(child) for name, child in sorted(row['requires'].items())}
        interface = row['interface']
        if interface not in interfaces:
            lines.append(_interface(interface))
            interfaces.add(interface)
        source = row['source']
        data = _provider_data(snapshot, build, source)
        # A provider with different children is a different concrete type. Keep a separate
        # include identity for those instances, even if the authored header uses pragma once.
        label = 'BoundProposal' + key[:24]
        header = f'{ENTRY_PREFIX}{key}.luslh'
        if header not in snapshot.generated:
            snapshot.capture(header, data, generated=True)
        headers[header] = data
        origins[header] = row
        macros = {row['type']: label, **{'PROPOSAL_' + name: child for name, child in dependencies.items()}}
        lines.extend(f'#define {name} {value}' for name, value in macros.items())
        lines.append(f'#include "{header}"')
        lines.extend(f'#undef {name}' for name in macros)
        lines.append(f'concept Check{label}<T> = (T : {interface});')
        lines.append(f'static_assert(Check{label}<{label}> == true, "Implement Sample and EvaluateDensity in {source}");')
        types[key] = label
        return label

    for name, key in sorted(roots.items()):
        lines.append(_methods(emit(key), 'For' + name))
    if len(set(roots.values())) == 1:
        lines.append(_methods(emit(next(iter(roots.values())))))
    return '\n'.join(lines).encode(), headers, origins
