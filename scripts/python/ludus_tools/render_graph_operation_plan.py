"""Resolve the finite operation graph against authored scene domains, before LUSL lowering.

The caller owns each path. The specialization owns only the concrete code and its direct
dependencies. Neither object counts nor camera state participate in resolution.
"""
from __future__ import annotations

from collections import deque

from . import render_graph_domains as domains
from . import render_graph_query_slots as slots

BUDGET = 'operation_specializations'
MAX_SPECIALIZATIONS = 128
VERSION = 1


def validate_provider(provider, where, build):
    if 'domains' in provider:
        table = provider['domains']
        build.keys(table, (), where + '.domains', domains.ROLES)
        for role, classes in table.items():
            build.bounded_list(classes, len(domains.CLASSES), where + '.' + role)
            for name in classes:
                build.enum(name, domains.CLASSES, where)
            build.require(len(classes) == len(set(classes)), 'Schema', where, 'list each class once per role')
    requirements = provider.get('requires', [])
    build.bounded_list(requirements, slots.MAX_REQUIRES, where + '.requires')
    seen = set()
    for item in requirements:
        build.keys(item, ('id', 'version'), where + '.requires')
        build.name(item['id'], where)
        build.integer(item['version'], 1, 65535, where)
        build.require(item['id'] not in seen, 'Schema', where, 'require each operation once')
        seen.add(item['id'])
    capabilities = provider.get('capabilities', [])
    build.bounded_list(capabilities, slots.MAX_REQUIRES, where + '.capabilities')
    build.require(all(type(name) is str for name in capabilities), 'Schema', where,
                  'use capability names such as compute-storage')


def validate_choice(choice, where, build):
    build.keys(choice, ('id', 'version', 'scene_role'), where, ('provider', 'selections'))
    build.name(choice['id'], where)
    build.integer(choice['version'], 1, 65535, where)
    build.enum(choice['scene_role'], domains.ROLES, where)
    if 'provider' in choice:
        build.name(choice['provider'], where)
    selections = choice.get('selections', [])
    build.bounded_list(selections, slots.MAX_SLOTS * len(domains.CLASSES), where)
    seen = set()
    for item in selections:
        build.keys(item, ('id', 'class', 'provider'), where + '.selections')
        build.name(item['id'], where)
        build.enum(item['class'], domains.CLASSES, where)
        build.name(item['provider'], where)
        key = item['id'], item['class']
        build.require(key not in seen and not ('provider' in choice and item['id'] == choice['id']),
                      'Schema', where, 'choose one explicit provider per operation and class')
        seen.add(key)


def _matches(provider, role, name):
    return 'domains' not in provider or name in provider['domains'].get(role, ())


def _select(operations, request, choice, name, profiles, capabilities, selected):
    identity = request['id']
    if identity not in operations:
        return None, 'missing operation. Declare it in operations or remove the requirement'
    operation, providers = operations[identity]
    if request['version'] != operation['version']:
        return None, f"unsupported version {request['version']}. Select version {operation['version']}"
    admitted = sorted(key for key, provider in providers.items() if _matches(provider, choice['scene_role'], name))
    explicit = selected.get((identity, name), choice.get('provider') if identity == choice['id'] else None)
    key = explicit or operation.get('default')
    if key is None and len(admitted) > 1:
        return None, f"ambiguous providers {', '.join(admitted)}. Set a default or select one in the program"
    if key is None and not admitted:
        return None, 'missing provider. Add a provider for this role and class'
    key = key or admitted[0]
    if key not in admitted:
        return None, f"provider {key} does not cover this domain. Select one of {', '.join(admitted) or 'no providers'} or extend its domains"
    provider = providers[key]
    missing = sorted(set(profiles) - set(provider['profiles']))
    if missing:
        return None, f"{key} lacks {', '.join(missing)}. Choose a provider supporting all package profiles"
    missing = sorted(set(provider.get('capabilities', ())) - set(capabilities))
    if missing:
        return None, f"{key} requires unsupported {', '.join(missing)}. Select a compatible provider or recipe"
    return provider, None


def _expand(operations, choice, name, profiles, capabilities, selected, snapshot, error):
    """Explore simple paths breadth first, including cross edges of a diamond for cycle detection.

    At most MAX_SLOTS distinct operations occur on any path. Each obligation selects exactly
    one provider, independent of the parent, so a valid DAG has at most 2^(MAX_SLOTS-1) paths.
    """
    pending = deque([(choice, (), ())])
    resolved = {}
    while pending:
        request, ancestors, path = pending.popleft()
        identity = request['id']
        step = f"{identity}@{request['version']}"
        if identity in ancestors:
            error((*path, step), 'dependency cycle. Remove a requires edge on this path')
            return None
        provider, failure = _select(operations, request, choice, name, profiles, capabilities, selected)
        if failure:
            error((*path, step), failure)
            return None
        path = (*path, step + '.' + provider['id'])
        source = provider['source']
        if source not in snapshot.files and not snapshot.path(source).is_file():
            error(path, f'missing {source}. Restore the header or select another provider')
            return None
        resolved.setdefault(identity, (provider, path))
        for child in sorted(provider.get('requires', []), key=lambda item: item['id']):
            pending.append((child, (*ancestors, identity), path))
    return resolved


def _callers(plans, scoped):
    for plan in plans:
        for item in plan['passes']:
            node = item.get('pipeline', {})
            if node.get('kind') != 'ComputePipeline':
                continue
            program = next(shader['program'] for shader in node['shaders'] if shader['stage'] == 'compute')
            if program in scoped:
                yield plan, item, program


def _specialize(identity, resolved, operations, package, snapshot, build, table, keys, budget, caller):
    if identity in keys:
        return keys[identity]
    provider, path = resolved[identity]
    operation = operations[identity][0]
    dependencies = {item['id']: _specialize(item['id'], resolved, operations, package, snapshot, build,
                                            table, keys, budget, caller)
                    for item in sorted(provider.get('requires', []), key=lambda item: item['id'])}
    source = provider['source']
    record = {'operation': identity, 'version': operation['version'], 'interface': operation['interface'],
              'role': operation['role'], 'stage': operation['stage'], 'measure': operation['measure'],
              'implementation': slots.get_implementation_id(package, operation, provider),
              'type': provider['type'], 'source': source, 'revision': build.digest(snapshot.load(source)),
              'resources': operation['resources'], 'capabilities': operation['capabilities'],
              'requires': dependencies}
    key = build.identity(record)
    table.setdefault(key, record)
    build.require(len(table) <= budget, 'Capacity', ' -> '.join((caller, *path)),
                  f'{len(table)} operation specializations exceed budgets.{BUDGET} {budget}. '
                  f'Reuse a binding or increase the budget up to {MAX_SPECIALIZATIONS}')
    keys[identity] = key
    return key


def resolve(plans, operations, programs, package, snapshot, build, profiles, budget, capabilities):
    """Return a shared table and the class-to-root maps needed by each concrete program."""
    scoped = {key: p['operation'] for key, p in programs.items() if 'scene_role' in p.get('operation', {})}
    if not scoped:
        return {}, {}
    errors = []
    requests = []
    callers = sorted(_callers(plans, scoped), key=lambda row: (row[1]['id'].count('/'), row[1]['id'],
                                                              row[0]['configuration']))
    for plan, item, program in callers:
        choice = scoped[program]
        role = choice['scene_role']
        classes = plan.get('scene_domains', {}).get('domains', {}).get(role)
        caller = f"{plan['configuration']}/{item['id']}/{program}/{role}"

        def error(path, reason):
            chain = (caller, *path)
            errors.append((item['id'].count('/') + len(path), chain, reason, item))

        if not classes:
            error((), f'declare the admitted {role} classes on the Scene, even when their counts are zero')
            continue
        selected = {(row['id'], row['class']): row['provider'] for row in choice.get('selections', [])}
        roots = {}
        for name in classes:
            def reject(path, reason):
                error((name, *path), reason)
            resolved = _expand(operations, choice, name, profiles, capabilities, selected, snapshot, reject)
            if resolved:
                roots[name] = resolved
        if len(roots) == len(classes):
            for identity, name in sorted(selected):
                if identity not in roots.get(name, {}):
                    error((name, identity), 'unreachable selection. Remove it or connect the requirement')
            requests.append((plan, item, program, caller, roots))
    if errors:
        _, chain, reason, item = min(errors, key=lambda row: row[:3])
        path = ' -> '.join(chain)
        failure = build.ToolingError('RenderGraphBuildOperation', f'{path}: {reason}',
                                    location={'source': item['source'], 'configuration': item['asset_configuration'],
                                              'node': item['pipeline']['id'], 'instance': item['id'],
                                              'field': 'shaders.compute.program'})
        failure.binding_path = path
        raise failure
    table = {}
    programs_to_roots = {}
    for plan, item, program, caller, roots in requests:
        choice = scoped[program]
        bindings = {}
        for name, resolved in roots.items():
            keys = {}
            root = _specialize(choice['id'], resolved, operations, package, snapshot, build,
                               table, keys, budget, caller + '/' + name)
            bindings[name] = root
        build.require(programs_to_roots.setdefault(program, bindings) == bindings, 'Configuration', caller,
                      'the same program has different scene domains. Assign distinct program IDs to these tuples')
        plan.setdefault('operation_plan', []).append({
            'caller': item['id'], 'source': item['source'], 'configuration': item['asset_configuration'],
            'program': program, 'scene_role': choice['scene_role'], 'roots': bindings})
    unused = sorted(set(scoped) - programs_to_roots.keys())
    build.require(not unused, 'Configuration', ', '.join(unused),
                  'connect the program to a compute pass with a declared Scene domain or remove its scoped binding')
    return table, programs_to_roots


def _kernels(package, configuration, program):
    """Target evidence comes from linked recipes, including PerProgram dispatch slots."""
    result = {}
    for recipe in package['recipes']:
        if configuration not in recipe.get('configurations', (configuration,)):
            continue
        for index, variant in enumerate(recipe.get('ray_programs', ())):
            if variant[0] != program:
                continue
            key = dict(recipe.get('program_computes', ())).get(index)
            if key is None:
                key = recipe['record_read_compute'] if recipe.get('record_reader_mask', 0) & (1 << index) else recipe['compute']
            result.setdefault(recipe['profile'], set()).add(key)
    return {profile: sorted(keys) for profile, keys in result.items()}


def inventory(snapshot, package):
    """Expose the same bounded, versioned records to the offline loader and the Editor."""
    wrappers = {record['program']: record for record in snapshot.operation_bindings if 'roots' in record}
    callers = [{**row, 'root_configuration': plan['configuration'],
                'kernels': _kernels(package, plan['configuration'], row['program'])}
               for plan in package['plans'] for row in plan.get('operation_plan', ())]
    return {'version': VERSION, 'specializations': snapshot.operation_specializations,
            'wrappers': wrappers, 'callers': callers}


def verify(package, build):
    """Validate references against the package before publication and again at offline load."""
    where = 'operation_inventory'
    repair = 'inconsistent operation plan. Rebuild the graph from its manifest'
    try:
        inventory = package.get('operation_inventory')
        if inventory is None and not any('operation_plan' in plan for plan in package.get('plans', ())):
            return
        build.keys(inventory, ('version', 'specializations', 'wrappers', 'callers'), where)
        table = inventory['specializations']
        wrappers = inventory['wrappers']
        build.require(type(inventory['version']) is int and inventory['version'] == VERSION and
                      type(wrappers) is dict and wrappers and type(table) is dict and 0 < len(table) <= min(MAX_SPECIALIZATIONS,
                          package['budgets'].get(BUDGET, MAX_SPECIALIZATIONS)), 'Package', where, repair)
        for key, row in table.items():
            build.require(build.identity(row) == key and row['version'] == build.operations.DIRECTION['version'] and
                          row['measure'] == build.operations.DIRECTION['measure'] and
                          row['role'] == build.operations.DIRECTION['role'] and row['stage'] == 'compute' and
                          row['capabilities'] == build.operations.DIRECTION['capabilities'] and
                          row['resources'] == build.operations.DIRECTION['resources'] and
                          row['revision'] == package['provenance'][row['source']] and
                          all(table[child]['operation'] == name for name, child in row['requires'].items()),
                          'Package', where, repair)
        stages = {(row['profile'], row['key']) for row in package['programs']
                  if row['descriptor']['stage'] == 'compute'}
        expected = []
        seen = set()
        pending = []
        for plan in package['plans']:
            configuration = plan['configuration']
            calls = {item['id']: (item, program) for _, item, program in _callers([plan], wrappers)}
            rows = plan.get('operation_plan', [])
            build.require(len(calls) == len(rows), 'Package', where, repair)
            for row in rows:
                item, program = calls.pop(row['caller'])
                wrapper = wrappers[program]
                role = wrapper['scene_role']
                roots = row['roots']
                keys = _kernels(package, configuration, program)
                build.require(row['program'] == wrapper['program'] == program and row['scene_role'] == role and
                              row['source'] == item['source'] and row['configuration'] == item['asset_configuration'] and
                              role in domains.ROLES and wrapper['profiles'] == package['profiles'] and
                              all(wrapper[field] == value for field, value in build.operations.DIRECTION.items()) and
                              wrapper['entry'] == f'{build.operations.ENTRY_PREFIX}{program}.lusl' and
                              wrapper['entry'] in package['provenance'] and wrapper['estimator'] in package['provenance'] and
                              roots == wrapper['roots'] and set(roots) == set(plan['scene_domains']['domains'][role]) and
                              all(table[key]['operation'] == wrapper['operation'] and
                                  table[key]['interface'] == wrapper['interface'] for key in roots.values()) and
                              set(keys) == set(package['profiles']) and
                              all((profile, key) in stages for profile, values in keys.items() for key in values),
                              'Package', where, repair)
                pending.extend(roots.values())
                seen.add(program)
                expected.append({**row, 'root_configuration': configuration, 'kernels': keys})
        build.require(seen == set(wrappers) and expected == inventory['callers'], 'Package', where, repair)
        reachable = set()
        while pending:
            key = pending.pop()
            if key not in reachable:
                reachable.add(key)
                pending.extend(table[key]['requires'].values())
        build.require(reachable == set(table), 'Package', where, repair)
    except (KeyError, IndexError, TypeError, AttributeError) as error:
        raise build.ToolingError('RenderGraphBuildPackage', f'{where}: {repair}') from error


def for_execution(contents, build, available=None):
    """Keep only callers that survived route/target stripping, without considering live scene counts."""
    package = contents.get('package', {})
    inventory = package.get('operation_inventory')
    if not inventory:
        return None
    plan = contents['plan']
    passes = {item['id'] for item in plan['passes']}
    callers = [{**row, 'kernels': {profile: keys for profile, keys in row['kernels'].items()
                                  if profile in package['profiles']}}
               for row in inventory['callers']
               if row['root_configuration'] == plan['configuration'] and row['caller'] in passes]
    if not callers:
        return None
    wrappers = {}
    table = {}
    for caller in callers:
        program = caller['program']
        wrappers[program] = inventory['wrappers'][program]
        for name, root in caller['roots'].items():
            pending = [root]
            while pending:
                key = pending.pop()
                if key in table:
                    continue
                row = inventory['specializations'][key]
                if available is not None:
                    missing = sorted(set(row['capabilities']) - set(available))
                    build.require(not missing, 'Capability', f"{caller['caller']}/{caller['scene_role']}/{name}",
                                  f"{row['implementation']} requires {', '.join(missing)}. Select a qualified "
                                  'device or a configuration without this requirement')
                table[key] = row
                pending.extend(row['requires'].values())
    return {'version': VERSION, 'callers': callers, 'wrappers': wrappers, 'specializations': table}
