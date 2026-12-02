"""Admit reflected sampled descriptor counts against authored target budgets.

Thanks to Flanagan, Flatt, Krishnamurthi, Weirich and Felleisen, Static
Debugging: Browsing the Web of Program Invariants (PLDI '96, sections 2–3),
https://doi.org/10.1145/231379.231387, for presenting a derived result alongside
the evidence that explains it. The count comes from target reflection. The
lowered graph can explain which textures supply the reflected scene inputs.
"""

from .errors import ToolingError
from .render_graph_buffers import SAMPLED_TEXTURE_SLOTS, get_sampled_textures, sampled_texture_name
from .render_graph_build_inventory import recipe_stage_keys

BUDGET = 'sampled_textures_per_stage'
SAMPLED_KINDS = frozenset(('Texture2D', 'Texture2DArray', 'TextureCube', 'Texture3D',
                           'TextureDepth2D', 'TextureStencil2D'))


def scene_bindings(plan):
    owners = {context['instance']: context for context in plan['activity']}
    for operation in plan['passes']:
        if operation['kind'] != 'RayTracing':
            continue
        instance, node = operation['id'].rsplit('/', 1)
        owner = owners[instance]
        location = {'source': owner['source'], 'configuration': owner['configuration'], 'node': node}
        yield operation['id'], location, get_sampled_textures(operation)


def recipe_users(plans, recipes, limits):
    """Index just the merged scene stages whose pass/binding route is evidenced."""
    users = {}
    for recipe in recipes:
        if (recipe['profile'] not in limits or 'ray_programs' not in recipe or
                any(key in recipe for key in ('program_computes', 'record_read_compute'))):
            continue
        for plan in plans:
            if plan['configuration'] in recipe.get('configurations', (plan['configuration'],)):
                routes = users.setdefault((recipe['profile'], recipe['compute']), {})
                for operation, location, textures in scene_bindings(plan):
                    routes[(plan['configuration'], operation)] = (location, textures)
    return users


def describe_binding(entry, routes):
    binding = {key: entry[key] for key in ('binding', 'kind', 'name')}
    binding['count'] = entry.get('count', 1)
    if entry.get('runtime_sized', False):
        binding['runtime_sized'] = True
    sources = []
    if entry['binding'] in SAMPLED_TEXTURE_SLOTS:
        slot = SAMPLED_TEXTURE_SLOTS.index(entry['binding'])
        if entry['name'] == sampled_texture_name(slot):
            for (configuration, operation), (location, textures) in sorted(routes.items()):
                source = {'root_configuration': configuration, 'pass': operation}
                if slot < len(textures):
                    texture = textures[slot]
                    sources.append({**source, 'origin': 'authored', 'resource': texture['resource'],
                                    'location': {**location, 'port': texture['port'], 'direction': 'input'}})
                else:
                    sources.append({**source, 'origin': 'generated', 'location': location,
                                    'feature': 'Scene compute shared layout black fallback'})
    binding['sources'] = sources
    return binding


def binding_note(binding):
    message = f"Binding {binding['binding']} {binding['name']} ({binding['kind']}, {binding['count']} sampled descriptors)."
    sources = binding['sources']
    for source in sources:
        operation = f"{source['root_configuration']} / {source['pass']}"
        if source['origin'] == 'authored':
            message += f" {operation}.{source['location']['port']} reads {source['resource']}."
        else:
            message += f" {operation} uses {source['feature']}."
    if not sources:
        message += ' Authored or generated provenance is unavailable for this reflection entry.'
    note = {'severity': 'note', 'code': 'RenderGraphBuildSampledBinding', 'message': message}
    if sources:
        note['location'] = next((source['location'] for source in sources if source['origin'] == 'authored'),
                                sources[0]['location'])
    return note


def admit(limits, plans, recipes, entries, compiled):
    """Return evidence by artifact or raise before the candidate can publish."""
    if not limits:
        return []
    users = recipe_users(plans, recipes, limits)
    recipes_by_stage = {}
    for recipe in recipes:
        for key in recipe_stage_keys(recipe).values():
            recipes_by_stage.setdefault(key, set()).add(recipe['key'])
    reports = {}
    for (program, target), key in sorted(entries.items()):
        if target not in limits or key in reports:
            continue
        descriptor = compiled[(program, target)]
        routes = users.get((target, key), {})
        bindings = [describe_binding(entry, routes)
                    for entry in sorted(descriptor['interface']['entries'], key=lambda entry: entry['binding'])
                    if entry['kind'] in SAMPLED_KINDS]
        if not bindings:
            continue
        actual = sum(binding['count'] for binding in bindings)
        allowed = limits[target]
        report = {'target': target, 'stage': descriptor['stage'], 'program': program, 'artifact': key,
                  'recipes': sorted(recipes_by_stage.get(key, ())), 'actual': actual, 'allowed': allowed,
                  'owner': f'budgets.{BUDGET}.{target}', 'bindings': bindings}
        reports[key] = report
        is_unbounded = any(binding.get('runtime_sized', False) for binding in bindings)
        if actual <= allowed and not is_unbounded:
            continue
        route = max(routes, key=lambda route: len(routes[route][1]), default=None)
        location = routes[route][0] if route is not None else {
            'source': descriptor['source_map']['function'], 'program': program}
        pass_label = f' for {route[0]} / {route[1]}' if route is not None else ''
        actual_text = f"at least {actual} (runtime-sized array)" if is_unbounded else str(actual)
        message = (f"{target} {descriptor['stage']} stage {program}{pass_label} uses {actual_text} sampled descriptors. "
                   f"The authored limit is {allowed} ({report['owner']}).")
        repair = ('Remove an active sampled texture read and its unused graph input, or split the reads across '
                  'stages with separate resource layouts.')
        if is_unbounded:
            repair += ' Give the runtime-sized array a fixed descriptor count.'
        diagnostic = {'severity': 'error', 'code': 'RenderGraphBuildSampledResourceLimit', 'message': message,
                      'target': target, 'expected': str(allowed), 'actual': actual_text, 'repair': repair,
                      'sampled_resources': report, 'location': location}
        raise ToolingError(diagnostic['code'], message, location=location,
                           diagnostics=[diagnostic, *(binding_note(binding) for binding in bindings)])
    return list(reports.values())
