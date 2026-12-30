"""Read-only Algorithm Library operations, resolved against each compute program's draft."""
from copy import deepcopy

from . import render_graph_build as build, render_graph_operation_plan as planning
from . import render_graph_operations as operations, render_graph_query_slots as slots
from .errors import ToolingError


def _replacement(choice, operation, name, provider, classes):
    if not name:
        return {**choice, 'provider': provider}
    # An explicit root applies to every class. Preserve its other assignments when splitting it.
    result = dict(choice)
    selected = {(item['id'], item['class']): item['provider'] for item in choice.get('selections', ())}
    if operation == choice['id'] and 'provider' in result:
        previous = result.pop('provider')
        selected.update({(operation, other): previous for other in classes})
    selected[operation, name] = provider
    result['selections'] = [{'id': identity, 'class': domain, 'provider': value}
                            for (identity, domain), value in sorted(selected.items())]
    return result


def _check_source(library, program, provider, prefix, headers, origins):
    """Use the build's pure proposal checker once per distinct generated wrapper."""
    if library.tool is None or not library.tool.is_file():
        return
    key = build.digest(prefix)
    if key not in library.checked_proposals:
        operations._check_provider(build.Snapshot(library.snapshot.root), library.helper, build, library.tool,
                                   library.style, f'{operations.ENTRY_PREFIX}{program}.lusl', prefix,
                                   provider, headers, origins)
        library.checked_proposals.add(key)


def _resolve(library, program, choice):
    """Use the compiler's actual specialization keys. Never publish a candidate during inspection."""
    value = deepcopy(library.value)
    for item in value['programs']:
        if item['id'] == program:
            item['operation'] = choice
    _, programs, techniques, _, validated = build._validate_manifest(value, False)
    direct, declarations = validated
    if program in direct:
        operation, provider = direct[program]
        source = provider['source']
        data = operations._provider_data(library.snapshot, build, source)
        _check_source(library, program, provider, operations._proposal(operation, provider).encode(), {source: data}, {})
        revision = build.digest(data)
        return {'': {operation['id']: {'implementation': slots.get_implementation_id(library.package, operation, provider),
                                      'revision': revision, 'path': [operation['id'] + '.' + provider['id']]}}}
    plans = [dict(plan, operation_plan=[]) for plan in library.plans]
    table, roots = planning.resolve(plans, declarations, programs, library.package, library.snapshot,
                                    build, value['profiles'], value['budgets'].get(planning.BUDGET,
                                    planning.MAX_SPECIALIZATIONS), operations.DIRECTION['capabilities'])
    interface = techniques.get(build.ray.TECHNIQUE, {}).get('scene_interface', {})
    if build.collections.FIELD in interface:
        build.collections.check_budget(interface['scene_query_providers'], len(table), value['budgets'], build)
    prefix, headers, origins = operations._scoped_proposal(
        roots[program], table, build.Snapshot(library.snapshot.root), build)
    _check_source(library, program, table[next(iter(roots[program].values()))], prefix, headers, origins)
    result = {}
    for name, root in roots[program].items():
        result[name] = {}
        pending = [(root, [])]
        while pending:
            key, parents = pending.pop(0)
            row = table[key]
            if row['operation'] in result[name]:
                continue
            path = [*parents, row['implementation']]
            result[name][row['operation']] = {**row, 'key': key, 'roots': roots[program], 'path': path}
            pending.extend((child, path) for child in row['requires'].values())
    return result


def _compiled(published, program, resolved, name):
    for row in published.get('operation_bindings', []):
        if row.get('program') != program:
            continue
        if name:
            matches = row.get('roots') == resolved['roots']
        else:
            matches = (resolved.get('implementation'), resolved.get('revision')) == (
                row.get('implementation'), row.get('revision'))
        if matches:
            return [{'generation': published['generation'], 'profiles': row['profiles'], 'is_current': True,
                     'kernels': [caller['kernels'] for caller in published.get('operation_inventory', {}).get('callers', [])
                                 if caller['program'] == program]}]
    return []


def _choices(library, program, choice, callers, published):
    role = choice.get('scene_role', '')
    classes = sorted({name for plan, item, _ in planning._callers(library.plans, {program})
                      for name in plan.get('scene_domains', {}).get('domains', {}).get(role, ())}) if role else ['']
    try:
        current = _resolve(library, program, choice)
    except ToolingError as error:
        current = {}
        failure = {'code': error.code, 'message': error.message, 'location': error.location or {}}
        if failure not in library.diagnostics:
            library.diagnostics.append(failure)
    for name in classes:
        for operation in library.value['operations']:
            identity = operation['id']
            if operation['cardinality'] != 'Exclusive' or (not name and identity != choice['id']):
                continue
            selected = current.get(name, {}).get(identity, {})
            if current and not selected:
                continue
            for provider in operation['providers']:
                implementation = slots.get_implementation_id(library.package, operation, provider)
                candidate = _replacement(choice, identity, name, provider['id'], classes)
                row = {'id': implementation, 'package': library.package, 'source': provider['source'],
                       'type': provider['type'], 'program': program, 'operation': identity, 'class': name,
                       'provider': provider['id'], 'role': role, 'profiles': provider['profiles'],
                       'callers': callers, 'before': choice, 'after': candidate, 'compiled': [],
                       'is_bound': selected.get('implementation') == implementation,
                       'source_checked': library.tool is not None and library.tool.is_file(),
                       **{key: operation[key] for key in ('stage', 'measure', 'space', 'units', 'capabilities')}}
                try:
                    resolved = selected if row['is_bound'] else _resolve(library, program, candidate)[name][identity]
                except ToolingError as error:
                    if 'unreachable selection' in error.message and identity != choice['id']:
                        continue
                    row.update(is_compatible=False, message=error.message, path=getattr(error, 'binding_path', ''))
                else:
                    row.update(is_compatible=True, revision=resolved['revision'], key=resolved.get('key', ''),
                               path=' -> '.join(resolved['path']), compiled=_compiled(published, program, resolved, name))
                yield row


def describe(library, published):
    """Keep identities program-scoped even when a subgraph is called from several configurations."""
    result = []
    programs = library.value.get('programs')
    if not isinstance(programs, list):
        return []
    for program in programs:
        if not isinstance(program, dict) or not isinstance(program.get('operation'), dict):
            continue
        identity = program.get('id')
        if not isinstance(identity, str):
            continue
        callers = [{'source': item['source'], 'configuration': item['asset_configuration'],
                    'node': item['pipeline']['id'], 'root_configuration': plan['configuration'], 'instance': item['id']}
                   for plan, item, _ in planning._callers(library.plans, {identity})]
        if callers:
            try:
                for choice in _choices(library, identity, program['operation'], callers, published):
                    if len(result) >= planning.MAX_SPECIALIZATIONS:
                        library.diagnostics.append({'code': 'RenderGraphBuildCapacity', 'location': {},
                            'message': 'Too many operation choices to inspect. Split the package or reduce providers.'})
                        return []
                    result.append(choice)
            except (KeyError, TypeError, AttributeError, IndexError):
                # read() already reports malformed declarations. Never offer a partially decoded edit.
                return []
    return result
