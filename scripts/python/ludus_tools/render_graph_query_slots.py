"""Typed LUSL query providers, resolved during the offline render-graph build.

A build manifest's optional `query_slots` declare named, typed extension points. Each slot names a
LUSL interface, a role, a stage, the prepared resources its implementations may read and a finite
list of providers: concrete LUSL structs in package headers. A scene ray pass selects a slot with
`invocation.traversal: "Provider"` and `invocation.query_slot`, and may choose one provider with
`invocation.query_provider` (a scalar field that a public option can expose).

Resolution binds the pass's choice, or the slot default, then each declared dependency recursively.
It generates one concrete LUSL entry per binding, `_ludus_query/<slot>/<provider>.lusl`, that checks
conformance with static assertions and implements the pass's closest and opaque queries. luslc lowers
the entry from the captured snapshot, and the pass then uses it as its Custom traversal source.
Nothing is chosen or linked at draw time; the runtime package records an ordinary Custom traversal.

A provider is either package-owned LUSL (`type`, `source`, `resources`) or a reference to an engine
implementation (`implementation: "Ludus.ComputeBvh"`), which the build completes from the selected SDK's
catalog (render_graph_query_catalog). render_graph_provider_library reports both to the CLI and Editor.

docs/development/render-graph-ray-passes.md#bind-triangle-query-providers owns the authoring
contract. docs/architecture/rendering-algorithms.md#bind-implementations-at-build-time owns the
design: thanks to Simon Taylor, "Flexible and Extensible Shader Authoring in Frostbite with Serac",
SIGGRAPH Advances 2024, slides 29-39, for typed component replacement resolved before compilation.
"""
from __future__ import annotations

import posixpath
import re

from . import render_graph_language as language
from . import render_graph_query_catalog as catalog
from . import render_graph_ray_invocation as invocation

FIELD = 'query_slots'
SLOT_FIELDS = ('id', 'interface', 'role', 'stage', 'resources', 'providers')
SLOT_OPTIONAL_FIELDS = ('interface_source', 'profiles', 'default')
PROVIDER_FIELDS = ('id', 'type', 'source', 'resources')
PROVIDER_OPTIONAL_FIELDS = ('requires', 'profiles')
# A provider that binds an engine implementation by its full ID; the SDK catalog supplies the rest.
REFERENCE_FIELDS = ('id', 'implementation')
IMPLEMENTATION_ID = re.compile(r'[A-Za-z][A-Za-z0-9_]{0,62}\.[A-Za-z][A-Za-z0-9_]{0,62}\Z')
# SceneTraversal slots implement a pass's closest and opaque triangle queries. Component slots are
# bound only through another provider's `requires`.
SCENE_TRAVERSAL = 'SceneTraversal'
COMPONENT = 'Component'
ROLES = (SCENE_TRAVERSAL, COMPONENT)
STAGES = ('compute',)
# Prepared scene resources a provider may read. Every ray graph's scene words hold both.
TRIANGLES = 'Triangles'
BVH_NODES = 'BvhNodes'
RESOURCES = (TRIANGLES, BVH_NODES)
# Engine functions declared by scene_triangle_queries.luslh, and the resources a call reads.
RESOURCE_FUNCTIONS = {'TraceTriangleLoop': (TRIANGLES,), 'TraceComputeBvh': (TRIANGLES, BVH_NODES)}
# The engine interface every SceneTraversal provider implements, and the SDK header declaring it.
TRAVERSAL_INTERFACE = 'TriangleQueries'
ENGINE_HEADER = 'scene_triangle_queries.luslh'
GENERATED_DIRECTORY = '_ludus_query'
# The macro that names a bound slot's provider type for dependent providers.
SLOT_MACRO_PREFIX = 'QUERY_SLOT_'
MAX_SLOTS = 8
MAX_PROVIDERS = 8
MAX_REQUIRES = 4
# Comments and #line directives of a lowered module, removed before the reflected-use scan.
LOWERED_NOISE = re.compile(r'/\*.*?\*/|//[^\n]*|^[ \t]*#[ \t]*line\b[^\n]*', re.S | re.M)
SPECIALIZATION_BUDGET_ERROR = 'specialization-budget'


def _require_source(source, where, build):
    path = posixpath.normpath(source) if type(source) is str else ''
    build.require(type(source) is str and source == path and not posixpath.isabs(source) and
                  not source.startswith(('../', GENERATED_DIRECTORY + '/')) and '\\' not in source and
                  source.endswith(language.HEADER_SUFFIX), 'Source', where,
                  'name a package-relative .luslh header without parent traversal or the generated _ludus_query directory')


def _require_resources(resources, where, build):
    build.bounded_list(resources, len(RESOURCES), where)
    build.require(all(item in RESOURCES for item in resources) and len(set(resources)) == len(resources),
                  'Schema', where, f'resources are unique names from {", ".join(RESOURCES)}')


def _require_profiles(profiles, admitted, where, build):
    build.bounded_list(profiles, len(build.TARGETS), where)
    build.require(profiles and len(set(profiles)) == len(profiles) and all(item in admitted for item in profiles),
                  'Schema', where, f'profiles are a nonempty, unique subset of {", ".join(admitted)}')


def is_reference(provider):
    """Whether a provider declaration names an engine implementation instead of package LUSL."""
    return type(provider) is dict and 'implementation' in provider


def references_engine(value):
    """Whether any declared provider needs the SDK catalog."""
    return any(is_reference(provider) for slot in value.get(FIELD, []) for provider in slot['providers'])


def _validate_authored_provider(provider, slot, where, location, value, build):
    build.keys(provider, PROVIDER_FIELDS, 'query provider', PROVIDER_OPTIONAL_FIELDS)
    build.name(provider['type'], location + '.type')
    _require_source(provider['source'], location + '.source', build)
    _require_provider_contract(provider, slot, where, location, build)
    _require_profiles(provider.get('profiles', slot.get('profiles', value['profiles'])),
                      slot.get('profiles', value['profiles']), location + '.profiles', build)
    build.bounded_list(provider.get('requires', []), MAX_REQUIRES, location + '.requires')
    for required in provider.get('requires', []):
        build.name(required, location + '.requires')


def _require_provider_contract(provider, slot, where, location, build):
    _require_resources(provider['resources'], location + '.resources', build)
    excess = [item for item in provider['resources'] if item not in slot['resources']]
    build.require(not excess, 'Schema', location + '.resources',
                  f"the slot does not admit {', '.join(excess)}; add it to {where}.resources "
                  + ('or bind another implementation' if is_reference(provider) else 'or remove it from the provider'))


def _complete_reference(provider, slot, where, location, implementations, build):
    """An engine provider's full declaration, checked against the slot that names it."""
    implementation = implementations.get(provider['implementation'])
    build.require(implementation is not None, 'Schema', location + '.implementation',
                  f"the selected SDK has no implementation '{provider['implementation']}'. Choose one of "
                  f"{', '.join(sorted(implementations)) or 'none installed'}, or select the SDK that installs it")
    for field in ('interface', 'role', 'stage'):
        build.require(implementation[field] == slot[field], 'Schema', location + '.implementation',
                      f"{provider['implementation']} has {field} {implementation[field]}, but the slot needs "
                      f'{slot[field]}. Bind an implementation with that {field}, or declare a matching slot')
    completed = {**provider, **{field: implementation[field] for field in ('type', 'source', 'resources', 'package')}}
    _require_provider_contract(completed, slot, where, location, build)
    return completed


def validate(value, build, implementations=None):
    """Check the closed slot declarations of a build manifest; returns them by ID.

    With the SDK catalog's `implementations`, the returned slots hold every engine provider's type, source
    and resources. Without it, references are checked for form only and the slots are the authored objects.
    """
    slots = {}
    declarations = value.get(FIELD, [])
    build.bounded_list(declarations, MAX_SLOTS, FIELD)
    for slot in declarations:
        build.keys(slot, SLOT_FIELDS, 'query slot', SLOT_OPTIONAL_FIELDS)
        build.name(slot['id'], 'query slot id')
        where = f"{FIELD}.{slot['id']}"
        build.require(slot['id'] not in slots, 'Schema', where, 'duplicate query slot')
        build.name(slot['interface'], where + '.interface')
        build.enum(slot['role'], ROLES, where + '.role')
        build.enum(slot['stage'], STAGES, where + '.stage')
        _require_resources(slot['resources'], where + '.resources', build)
        if 'interface_source' in slot:
            _require_source(slot['interface_source'], where + '.interface_source', build)
        else:
            build.require(slot['interface'] == TRAVERSAL_INTERFACE, 'Schema', where + '.interface',
                          f'set interface_source to the package header that declares {slot["interface"]}; '
                          f'only the engine interface {TRAVERSAL_INTERFACE} needs none')
        _require_profiles(slot.get('profiles', value['profiles']), value['profiles'], where + '.profiles', build)
        build.bounded_list(slot['providers'], MAX_PROVIDERS, where + '.providers')
        providers = set()
        declared = []
        for provider in slot['providers']:
            build.require(type(provider) is dict and 'id' in provider, 'Schema', where + '.providers',
                          'each query provider is an object with an id')
            build.name(provider['id'], where + ' provider id')
            location = f"{where}.providers.{provider['id']}"
            build.require(provider['id'] not in providers, 'Schema', location, 'duplicate query provider')
            providers.add(provider['id'])
            if is_reference(provider):
                build.keys(provider, REFERENCE_FIELDS, 'engine query provider')
                build.require(type(provider['implementation']) is str and
                              IMPLEMENTATION_ID.fullmatch(provider['implementation']) is not None, 'Schema',
                              location + '.implementation', 'name an SDK implementation as Package.Implementation')
                if implementations is not None:
                    provider = _complete_reference(provider, slot, where, location, implementations, build)
            else:
                _validate_authored_provider(provider, slot, where, location, value, build)
            declared.append(provider)
        types = [provider['type'] for provider in declared if 'type' in provider]
        build.require(len(set(types)) == len(types), 'Schema', where + '.providers',
                      'two providers name one type; a second provider must be another implementation')
        if 'default' in slot:
            build.require(slot['default'] in providers, 'Schema', where + '.default',
                          f"default names no provider; choose one of {', '.join(sorted(providers)) or 'none declared'}")
        slots[slot['id']] = slot if implementations is None else {**slot, 'providers': declared}
    for slot in slots.values():
        for provider in slot['providers']:
            for required in provider.get('requires', []):
                build.require(required in slots and slots[required]['role'] == COMPONENT, 'Schema',
                              f"{FIELD}.{slot['id']}.providers.{provider['id']}.requires",
                              f"'{required}' is not a declared Component query slot; declare it or remove the requirement")
    return slots


def _location(operation, field):
    return {'source': operation['source'], 'configuration': operation['asset_configuration'],
            'node': operation['pipeline']['id'], 'instance': operation['id'], 'field': field}


def _fail(build, code, operation, field, message, *, path=None):
    """Reject a pass's binding. `path` names the slot and dependency path for provider inspection."""
    error = build.ToolingError('RenderGraphBuild' + code, f"{operation['id']}: {message}"[:4096],
                               location=_location(operation, field))
    error.binding_path = path
    raise error


def get_implementation_id(package, slot, provider):
    """The full implementation ID: the engine's, or the owning package, slot and provider of project LUSL."""
    return provider.get('implementation') or f"{package}.{slot['id']}.{provider['id']}"


def _describe(chain, slot_id):
    return ' -> '.join((*(f'{slot}.{provider}' for slot, provider in chain), slot_id))


def _select(slot, chosen, chain, operation, build):
    """The provider a slot binds: the explicit choice, the default, or its only provider."""
    path = _describe(chain, slot['id'])
    names = ', '.join(provider['id'] for provider in slot['providers'])
    field = 'invocation.query_provider' if not chain else 'invocation.query_slot'
    if chosen is not None:
        provider = next((item for item in slot['providers'] if item['id'] == chosen), None)
        if provider is None:
            _fail(build, 'QuerySlot', operation, field,
                  f"query slot path {path}: no provider '{chosen}'. Choose one of {names or 'no declared provider'}, "
                  f"or declare '{chosen}' in {FIELD}.{slot['id']}.providers", path=path)
        return provider
    if 'default' in slot:
        return next(item for item in slot['providers'] if item['id'] == slot['default'])
    if len(slot['providers']) == 1:
        return slot['providers'][0]
    if not slot['providers']:
        _fail(build, 'QuerySlot', operation, field,
              f"query slot path {path}: the slot has no provider. Add one to {FIELD}.{slot['id']}.providers", path=path)
    _fail(build, 'QuerySlot', operation, field,
          f"query slot path {path}: {len(slot['providers'])} providers ({names}) match and the slot has no default. "
          f"Set {FIELD}.{slot['id']}.default" +
          (', or choose one with invocation.query_provider' if not chain else ''), path=path)


def _bind(slots, slot_id, chosen, operation, build, chain=(), binding=None):
    """Bind a slot and its dependencies; returns [(slot, provider)] with dependencies first.

    `chain` holds the (slot, provider) pairs that led here, so a repeated slot is a cycle.
    """
    binding = [] if binding is None else binding
    active = [slot for slot, _ in chain]
    if slot_id in active:
        cycle = _describe(chain[active.index(slot_id):], slot_id)
        _fail(build, 'QuerySlot', operation, 'invocation.query_slot',
              f'query slot dependency cycle {cycle}. Remove one requires '
              'entry on this path, or move the shared code into a provider that requires neither slot', path=cycle)
    if any(slot['id'] == slot_id for slot, _ in binding):
        return binding
    slot = slots[slot_id]
    provider = _select(slot, chosen, chain, operation, build)
    for required in provider.get('requires', []):
        _bind(slots, required, None, operation, build, (*chain, (slot_id, provider['id'])), binding)
    binding.append((slot, provider))
    return binding


def bind_pass(slots, operation, build):
    """Bind one Provider pass; returns [(slot, provider)] with the pass's own slot last."""
    invocation_fields = operation['pipeline']['invocation']
    slot_id = invocation_fields['query_slot']
    if slot_id not in slots:
        declared = ', '.join(sorted(slots)) or 'none'
        _fail(build, 'QuerySlot', operation, 'invocation.query_slot',
              f"the build manifest declares no query slot '{slot_id}' (declared: {declared}). Declare it in "
              f"{FIELD}, or select another Ray traversal", path=slot_id)
    if slots[slot_id]['role'] != SCENE_TRAVERSAL:
        _fail(build, 'QuerySlot', operation, 'invocation.query_slot',
              f"query slot {slot_id} has role {slots[slot_id]['role']}; a pass binds only a {SCENE_TRAVERSAL} slot. "
              'Select a SceneTraversal slot, or require this slot from a provider', path=slot_id)
    return _bind(slots, slot_id, invocation_fields.get('query_provider'), operation, build)


def describe_profile_failure(slot, provider, profiles):
    """Why a provider cannot serve every package profile, with the repair; None when it can."""
    admitted = provider.get('profiles', slot.get('profiles', profiles))
    missing = [profile for profile in profiles if profile not in admitted]
    if not missing:
        return None
    return (f"query provider {slot['id']}.{provider['id']} admits {', '.join(admitted)}, but the package also "
            f"builds {', '.join(missing)}. Bind a provider that admits every package profile, or remove "
            f"{', '.join(missing)} from the manifest profiles")


def describe_source_failure(slot, provider, snapshot):
    """Why a project provider's header cannot be read, with the repair; None when it exists."""
    if is_reference(provider) or snapshot.path(provider['source']).is_file():
        return None
    return (f"query provider {slot['id']}.{provider['id']} names {provider['source']}, which does not exist. "
            f'Restore the header, or correct the provider source in {FIELD}.{slot["id"]}')


def _check_binding(binding, profiles, snapshot, operation, build):
    for slot, provider in binding:
        failure = describe_profile_failure(slot, provider, profiles) or \
            describe_source_failure(slot, provider, snapshot)
        if failure is not None:
            _fail(build, 'QuerySlot', operation, 'invocation.query_provider', failure,
                  path=f"{slot['id']}.{provider['id']}")


def _type_conformance(name, interface, provider_type, message):
    return (f'concept {name}<T> = (T : {interface});\n'
            f'static_assert({name}<{provider_type}> == true, "{message}");\n')


def entry_source(binding):
    """The generated LUSL entry of a binding, deterministic for equal declarations."""
    slot, provider = binding[-1]
    lines = [f"// Generated by the render-graph build: query slot {slot['id']} bound to provider {provider['id']}.",
             '// Do not edit; change the manifest query_slots or the provider source.',
             f'#include "{ENGINE_HEADER}"']
    headers = []
    for bound_slot, bound_provider in binding:
        if 'interface_source' in bound_slot and bound_slot['interface_source'] not in headers:
            headers.append(bound_slot['interface_source'])
    lines += [f'#include "{header}"' for header in headers]
    lines += [f"#define {SLOT_MACRO_PREFIX}{bound_slot['id']} {bound_provider['type']}"
              for bound_slot, bound_provider in binding]
    sources = []
    for _, bound_provider in binding:
        if bound_provider['source'] not in sources:
            sources.append(bound_provider['source'])
    lines += [f'#include "{source}"' for source in sources]
    text = '\n'.join(lines) + '\n'
    for index, (bound_slot, bound_provider) in enumerate(binding):
        text += _type_conformance(f'ProviderConforms{index}', bound_slot['interface'], bound_provider['type'],
                                  f"query slot {bound_slot['id']}: provider {bound_provider['id']} type "
                                  f"{bound_provider['type']} does not implement {bound_slot['interface']}")
    text += _type_conformance('SceneTraversalConforms', TRAVERSAL_INTERFACE, provider['type'],
                              f"query slot {slot['id']} has role {SCENE_TRAVERSAL}: provider {provider['id']} type "
                              f"{provider['type']} does not implement {TRAVERSAL_INTERFACE}")
    text += f'''
template <{TRAVERSAL_INTERFACE} Queries>
Hit TraceSlotQuery(in Queries queries,
                   in float32x3 originWorld,
                   in float32x3 directionWorld,
                   in float32 nearDistanceWorld,
                   in float32 farDistanceWorld,
                   in bool isVisibility)
{{
    if (isVisibility == true)
    {{
        return queries.Opaque(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld);
    }}
    return queries.Closest(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld);
}}

Hit TraceWorld(in float32x3 originWorld,
               in float32x3 directionWorld,
               in float32 nearDistanceWorld,
               in float32 farDistanceWorld,
               in bool isVisibility)
{{
    {SLOT_MACRO_PREFIX}{slot['id']} queries = 0;
    return TraceSlotQuery(queries, originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, isVisibility);
}}
'''
    return text


def reflected_uses(lowered):
    """Prepared resources that the engine calls of a lowered entry read."""
    text = LOWERED_NOISE.sub(' ', lowered.decode('utf-8', 'replace'))
    used = set()
    for function, resources in RESOURCE_FUNCTIONS.items():
        if re.search(r'\b' + function + r'\b', text):
            used.update(resources)
    return used


def _lower(snapshot, helper, build, tool, source, style, budget, binding, operation):
    files = language._collect(snapshot, helper, build, source)
    try:
        return language._lower(files, build, tool, source, style, budget, [language.SDK_DIRECTORY], {}, False,
                               argument_rule=snapshot.argument_rule)
    except build.ToolingError as error:
        slot, provider = binding[-1]
        repair = ('Increase budgets.specializations, or constrain the provider\'s templates by interfaces only so '
                  'they lower to one Slang generic' if SPECIALIZATION_BUDGET_ERROR in error.message else
                  'Repair the provider source, or bind another provider')
        raise build.ToolingError(error.code, f"{operation['id']}: query slot {slot['id']} bound to provider "
                                 f"{provider['id']} ({provider['source']}): {error.message}. {repair}"[:4096],
                                 location=error.location or _location(operation, 'invocation.query_provider'))


def lower_binding(snapshot, helper, build, tool, style, budget, binding, operation):
    """Generate and lower one binding's entry, checking its interface and declared resources.

    Returns the entry and module paths, the lowered module, its report, and the declared and reflected
    resources. Only the entry and its sources join the snapshot.
    """
    slot, provider = binding[-1]
    identity = f"{slot['id']}.{provider['id']}"
    entry = f"{GENERATED_DIRECTORY}/{slot['id']}/{provider['id']}{language.LANGUAGE_SUFFIX}"
    module = entry + language.GENERATED_SUFFIX
    build.require(entry not in snapshot.files and module not in snapshot.files, 'Source', entry,
                  'the generated query entry would replace an authored file; rename the _ludus_query directory')
    for _, bound_provider in binding:
        language._load(snapshot, helper, build, bound_provider['source'])
    snapshot.capture(entry, entry_source(binding).encode('utf-8'), generated=True)
    lowered, report = _lower(snapshot, helper, build, tool, entry, style, budget, binding, operation)
    declared = {resource for _, bound_provider in binding for resource in bound_provider['resources']}
    used = reflected_uses(lowered)
    undeclared = sorted(used - declared)
    if undeclared:
        _fail(build, 'QuerySlot', operation, 'invocation.query_provider',
              f"query provider {identity} calls engine queries that read {', '.join(undeclared)}, which its "
              f"declaration omits. Add {', '.join(undeclared)} to the provider's resources (and its slot's), "
              'or call another engine query', path=identity)
    return entry, module, lowered, report, declared, used


def _describe_implementation(slot, provider, package, revisions):
    return {'implementation': get_implementation_id(package, slot, provider),
            'package': provider.get('package', package), 'revision': revisions[provider['source']]}


def resolve(plans, value, snapshot, helper, build, *, package, luslc=None, style='strict'):
    """Bind every Provider pass, generate and lower its entry, and select it as a Custom source.

    `package` is the root graph ID, which owns the package's own implementations. Returns the binding
    records for the build report. Failures name the graph node, the slot path and a repair; they occur
    before compilation, so the published generation is unchanged.
    """
    operations = [operation for plan in plans for operation in plan['passes']
                  if operation['kind'] == 'RayTracing' and 'pipeline' in operation and
                  invocation.resolve_type(operation['pipeline']) == invocation.COMPUTE_PIPELINE and
                  invocation.resolve_traversal(operation['pipeline']) == invocation.PROVIDER_QUERY]
    snapshot.query_resources = {}
    snapshot.query_reports = {}
    if not operations:
        return []
    slots = validate(value, build, catalog.load(helper, build) if references_engine(value) else {})
    # Bind every pass first, so a binding, profile or source error is reported before luslc is needed.
    bound = []
    for operation in operations:
        binding = bind_pass(slots, operation, build)
        _check_binding(binding, value['profiles'], snapshot, operation, build)
        bound.append((operation, binding))
    build.require(style in language.STYLES, 'Configuration', 'lusl_style',
                  f"LUSL style '{style}' is not one of {', '.join(language.STYLES)}")
    tool = language.find_luslc(helper, luslc)
    records = {}
    for operation, binding in bound:
        node = operation['pipeline']
        slot, provider = binding[-1]
        identity = f"{slot['id']}.{provider['id']}"
        record = records.get(identity)
        if record is None:
            build.require(tool is not None and tool.is_file(), 'Tools', identity,
                          'query providers are LUSL sources and need luslc: build with an SDK that installs bin/luslc, '
                          'or set LUDUS_LUSLC to its path')
            entry, module, lowered, report, declared, used = lower_binding(
                snapshot, helper, build, tool, style, value['budgets'].get('specializations'), binding, operation)
            snapshot.capture(module, lowered, generated=True)
            snapshot.query_resources[module] = tuple(sorted(declared))
            snapshot.query_reports[entry] = report
            revisions = {bound_provider['source']: catalog.compute_revision(snapshot, helper, build,
                                                                            bound_provider['source'])
                         for _, bound_provider in binding}
            record = records[identity] = {
                'id': identity, 'slot': slot['id'], 'provider': provider['id'], 'type': provider['type'],
                'role': slot['role'], 'stage': slot['stage'], 'entry': entry, 'module': module,
                **_describe_implementation(slot, provider, package, revisions), 'profiles': list(value['profiles']),
                'bindings': [{'slot': bound_slot['id'], 'provider': bound_provider['id'],
                              'type': bound_provider['type'], 'source': bound_provider['source'],
                              **_describe_implementation(bound_slot, bound_provider, package, revisions)}
                             for bound_slot, bound_provider in binding],
                'resources': sorted(declared), 'uses': sorted(used),
                'specializations': len(report['specializations']), 'passes': []}
        record['passes'].append({'configuration': operation['asset_configuration'], 'instance': operation['id'],
                                 'source': operation['source']})
        resolved = {key: item for key, item in node['invocation'].items() if key not in invocation.PROVIDER_FIELDS}
        resolved.update(traversal=invocation.CUSTOM_QUERY, traversal_source=record['module'])
        node['invocation'] = resolved
    return [records[identity] for identity in sorted(records)]


def check_specialization_total(snapshot, budget, build):
    """Bound the specializations of program sources and query entries together."""
    if budget is None or not snapshot.query_reports:
        return
    reports = {**snapshot.language_reports, **snapshot.query_reports}
    total = sum(len(report['specializations']) for report in reports.values())
    largest = max(reports, key=lambda source: len(reports[source]['specializations']))
    build.require(total <= budget, 'Capacity', 'budgets.specializations',
                  f'the LUSL sources and query provider entries need {total} template specializations together, '
                  f'over budgets.specializations {budget}; increase budgets.specializations to at least {total}, or '
                  f'constrain templates by interfaces only so they lower to one Slang generic ({largest} has the most)')
