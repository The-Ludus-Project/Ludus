"""Bind v2 surface and blocker collections to the existing scene query reducers.

Membership is per role. Geometry, traversal ownership and the compiled kernel are shared.
Only the known pure scene providers are admitted, so canonicalization can change visitation
order without moving a side effect. Object counts never affect the specialization.
"""
from . import render_graph_domains as domains
from . import render_graph_ray as ray
from . import render_graph_operation_plan as planning

FIELD = 'query_collections'
VERSION = 2
CAPABILITIES = ['compute-storage']
REDUCERS = {'surface': 'NearestSurface', 'blocker': 'AnyBlocker'}
EMPTY = {'surface': 'Miss', 'blocker': 'Clear'}
FAILURE = {'surface': 'FailIfNearestUndecided', 'blocker': 'FailUnlessBlocked'}
RESOURCES = {'TriangleBvh': ['Triangles', 'BvhNodes', 'MaskCoverage'],
             'TriangleScan': ['Triangles', 'MaskCoverage'], 'Analytic': ['AnalyticSurfaces'],
             'Voxel': ['VoxelGrids'], 'Field': ['BoundedFields']}


def _canonical(providers):
    return [name for name in ray.SCENE_QUERY_PROVIDERS if name in providers]


def _check_ownership(providers, where, build):
    build.require(sum(name in providers for name in ray.TRIANGLE_QUERY_PROVIDERS) <= 1,
                  'Operation', where, 'overlapping triangle traversal ownership. '
                  'Choose TriangleBvh or TriangleScan consistently across both collections')


def validate(operation, build):
    build.keys(operation, ('id', 'version', 'role', 'cardinality', 'providers'), 'collection', ('reducer',))
    build.name(operation['id'], 'collection id')
    where = 'operations.' + operation['id']
    build.integer(operation['version'], VERSION, VERSION, where + '.version')
    role = operation['role']
    build.enum(role, tuple(REDUCERS), where + '.role')
    expected = REDUCERS[role]
    build.require(operation.get('reducer') == expected, 'Operation', where + '.reducer',
                  f'{role} requires {expected}. Set reducer to {expected} for scene query v2')
    providers = operation['providers']
    build.bounded_list(providers, len(ray.SCENE_QUERY_PROVIDERS), where + '.providers')
    for provider in providers:
        build.enum(provider, ray.SCENE_QUERY_PROVIDERS, where + '.providers')
    build.require(len(providers) == len(set(providers)), 'Operation', where,
                  'overlapping ownership. Name each provider once in this collection')
    _check_ownership(providers, where, build)
    return {**operation, 'providers': _canonical(providers)}


def bind(techniques, declarations, profiles, build):
    """Return normalized bindings on a private copy of the validated technique."""
    technique = techniques.get(ray.TECHNIQUE, {})
    interface = technique.get('scene_interface', {})
    if not declarations and FIELD not in interface:
        return
    where = 'scene_interface.' + FIELD
    build.require('scene_query_providers' not in interface, 'Operation', where,
                  'remove scene_query_providers when binding query collections')
    build.require(set(profiles) <= {'metal', 'spirv'}, 'Capability', where,
                  'select Metal or SPIR-V scene compute for collection queries')
    selection = interface.get(FIELD)
    build.keys(selection, tuple(REDUCERS), where)
    resolved = {}
    for role, reducer in REDUCERS.items():
        identity = selection[role]
        build.name(identity, where + '.' + role)
        operation = declarations.get(identity)
        build.require(operation is not None and operation['role'] == role, 'Operation', where + '.' + role,
                      f'select a declared {role} collection with reducer {reducer} instead of {identity}')
        resolved[role] = operation
    unused = sorted(declarations.keys() - set(selection.values()))
    build.require(not unused, 'Operation', where, f'remove unused collections {", ".join(unused)}')
    union = _canonical({name for row in resolved.values() for name in row['providers']})
    _check_ownership(union, where, build)
    techniques[ray.TECHNIQUE] = {**technique, 'scene_interface': {
        **interface, FIELD: resolved, 'scene_query_providers': union}}


def check_budget(members, scoped_count, budgets, build):
    count = len(members) + scoped_count
    limit = budgets.get(planning.BUDGET, planning.MAX_SPECIALIZATIONS)
    build.require(count <= limit, 'Capacity', FIELD,
                  f'{count} operation specializations exceed budgets.{planning.BUDGET} {limit}. '
                  'Reuse a provider or increase the budget')


def check_pass(plan, operation, interface, build):
    """Do not let an omitted provider silently narrow the authored scene or another pass cover the gap."""
    collections = interface[FIELD]
    node = operation['pipeline']
    variant = ray.program_tuple(node)
    where = f"{plan['configuration']}/{operation['id']}"
    build.require(ray.is_compute_variant(variant) and ray.get_traversal(variant) in ('TriangleLoop', 'ComputeBvh'),
                  'Capability', where, 'use scene compute with software traversal for v2 query collections')
    intent = (plan.get('scene_domains') or {}).get('domains', {})
    for role, service in operation['scene_service'].items():
        if role == 'boundary':
            continue
        members = service['classes']
        collection = collections['surface' if role == 'receiver' else role]
        # Without an explicit exclusion a blocker must cover everything linked for surface queries and vice versa.
        required = intent.get(role, ray.query_provider_classes(interface['scene_query_providers']))
        if service['quality'] == 'Unproved':
            # Raster passes supply the mesh receivers of a shared primary hit; this collection adds the others.
            members = ['Opaque', *ray.query_provider_classes(collection['providers'])]
            required = [name for name in intent.get(role, ()) if name in domains.PROVIDER_CLASSES]
        missing = sorted(set(required) - set(members))
        build.require(not missing, 'SceneDomain', where + '/' + collection['id'],
                      f'missing {role} coverage for {", ".join(missing)}. Add the provider to '
                      f"{collection['id']} or declare the intended exclusions on the Scene")
        build.require('Opaque' in members or role in intent, 'SceneDomain', where + '/' + collection['id'],
                      f'declare Scene.domains.{role} explicitly before omitting the triangle domain')
    operation[FIELD] = {role: row['id'] for role, row in collections.items()}


def inventory(package, bindings):
    """Record the concrete shared implementations, reduction semantics and exact per-caller stage keys."""
    providers = _canonical({name for row in bindings.values() for name in row['providers']})
    members = {name: {'implementation': 'Ludus.SceneQuery.' + name, 'resources': RESOURCES[name]}
               for name in providers}
    operations = {role: {**record, 'empty': EMPTY[role], 'failure': FAILURE[role],
                         'interval': 'ClosedWorld', 'order': 'SourceInstanceFeature' if role == 'surface' else 'Any'}
                  for role, record in bindings.items()}
    callers = []
    for plan in package['plans']:
        for item in plan['passes']:
            if FIELD not in item:
                continue
            program = ray.program_tuple(item['pipeline'])[0]
            configuration = plan['configuration']
            callers.append({'configuration': configuration, 'caller': item['id'], 'source': item['source'],
                            'program': program, 'kernels': planning.kernels(package, configuration, program)})
    return {'operations': operations, 'members': members, 'callers': callers,
            'specialization_count': len(members), 'stage': 'compute', 'capabilities': CAPABILITIES}


def for_execution(contents, build, available=None):
    """Keep only active callers and targets when the player cook strips routes."""
    package = contents.get('package', {})
    table = package.get(FIELD)
    if not table:
        return None
    plan = contents['plan']
    passes = {item['id'] for item in plan['passes']}
    callers = [{**row, 'kernels': {profile: keys for profile, keys in row['kernels'].items()
                                    if profile in package['profiles']}}
               for row in table['callers']
               if row['configuration'] == plan['configuration'] and row['caller'] in passes]
    if callers and available is not None:
        missing = sorted(set(CAPABILITIES) - set(available))
        build.require(not missing, 'Capability', callers[0]['caller'],
                      f"scene collections require {', '.join(missing)}. Select a qualified device")
    return {**table, 'callers': callers} if callers else None


def verify(package, build):
    """Reconstruct the inventory from its declarations and the linked passes on offline load."""
    repair = 'inconsistent query collections. Rebuild the graph from its manifest'
    try:
        passes = [item for plan in package.get('plans', ()) for item in plan['passes']]
        if FIELD not in package and not any(FIELD in item for item in passes):
            return
        table = package[FIELD]
        bindings = {}
        for role in REDUCERS:
            row = table['operations'][role]
            declaration = {key: row[key] for key in ('id', 'role', 'version', 'cardinality', 'reducer', 'providers')}
            build.require(row['cardinality'] == 'Collection' and row['role'] == role, 'Package', FIELD, repair)
            bindings[role] = validate(declaration, build)
        selection = {role: row['id'] for role, row in bindings.items()}
        _check_ownership({name for row in bindings.values() for name in row['providers']}, FIELD, build)
        build.require(len(set(selection.values())) == len(selection) and table == inventory(package, bindings),
                      'Package', FIELD, repair)
        for item in passes:
            if item.get('technique') == ray.TECHNIQUE and 'scene' in item:
                build.require(item.get(FIELD) == selection, 'Package', FIELD, repair)
                for role, service in item['scene_service'].items():
                    if role != 'boundary':
                        members = bindings['surface' if role == 'receiver' else role]['providers']
                        is_shared_primary = role == 'receiver' and 'visibility' in item
                        expected = ({'classes': [], 'quality': 'Unproved'} if is_shared_primary else
                                    {'classes': ray.query_provider_classes(members), 'quality': 'Exact'})
                        build.require(service == expected, 'Package', FIELD, repair)
            else:
                build.require(FIELD not in item, 'Package', FIELD, repair)
        check_budget(table['members'], len(package.get('operation_inventory', {}).get('specializations', {})),
                     package['budgets'], build)
        stages = {(record['profile'], record['key']) for record in package['programs']}
        for row in table['callers']:
            build.require(set(row['kernels']) == set(package['profiles']) and
                          all((target, key) in stages for target, keys in row['kernels'].items() for key in keys),
                          'Package', FIELD, repair)
    except (KeyError, IndexError, TypeError, AttributeError) as error:
        raise build.ToolingError('RenderGraphBuildPackage', f'{FIELD}: {repair}') from error
