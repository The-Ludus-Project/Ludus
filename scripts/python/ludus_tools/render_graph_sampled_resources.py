"""Admit reflected sampled descriptor counts against authored target budgets.

Thanks to Flanagan, Flatt, Krishnamurthi, Weirich and Felleisen, Static
Debugging: Browsing the Web of Program Invariants (PLDI '96, sections 2–3),
https://doi.org/10.1145/231379.231387, for presenting a derived result alongside
the evidence that explains it. The count comes from target reflection. The
lowered graph can explain which textures supply the reflected scene inputs.
"""

import hashlib
import json
import re

from .errors import ToolingError
from .render_graph_diagnostics import SourceLocations
from . import render_graph_ray as ray
from .render_graph_buffers import SAMPLED_TEXTURE_SLOTS, get_sampled_textures, sampled_texture_name
from .render_graph_build_inventory import recipe_stage_keys

BUDGET = 'sampled_textures_per_stage'
DUPLICATE_BINDING = re.compile(r'^Ludus shader build: Raster binding (\d+) is duplicated$', re.M)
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


def find_conflict(reflection, binding, program, compiler_diagnostics, compiled_sources):
    """Identify a graph-sampled color binding and one incompatible live declaration."""
    if binding not in SAMPLED_TEXTURE_SLOTS[:program['sampled_texture_count']]:
        return None
    slot = SAMPLED_TEXTURE_SLOTS.index(binding)
    name = sampled_texture_name(slot)
    stage, = reflection['entryPoints']
    live = {item['name'] for item in stage.get('bindings', []) if item.get('binding', {}).get('used')}
    declarations = {item['name']: item['type'] for item in reflection.get('parameters', [])
                    if item['name'] in live and item.get('binding', {}).get('index') == binding and
                    item['binding']['kind'] == 'descriptorTableSlot' and item['binding'].get('space', 0) == 0}
    if len(declarations) != 2 or name not in declarations:
        return None

    def describe(identity, kind):
        result = kind.get('resultType', {})
        if kind.get('baseShape') != 'texture2D' or kind.get('array') or kind.get('multisample'):
            return None
        access = kind.get('access', 'read')
        if result == {'kind': 'scalar', 'scalarType': 'float32'} and access == 'read':
            return {'name': identity, 'kind': 'TextureDepth2D', 'access': 'read', 'type': 'Texture2D<float>'}
        if (result.get('kind') == 'vector' and result.get('elementCount') == 4 and
                result.get('elementType', {}).get('scalarType') == 'float32'):
            if access == 'read':
                return {'name': identity, 'kind': 'Texture2D', 'access': 'read', 'type': 'Texture2D<float4>'}
            if access == 'readWrite':
                return {'name': identity, 'kind': 'Texture2D', 'access': 'readWrite', 'type': 'RWTexture2D<float4>'}
        return None

    expected = describe(name, declarations.pop(name))
    actual = describe(*next(iter(declarations.items())))
    if (expected is None or actual is None or expected['kind'] != 'Texture2D' or expected['access'] != 'read' or
            (expected['kind'], expected['access']) == (actual['kind'], actual['access'])):
        return None
    overlap = f"explicit binding for parameter {actual['name']!r} overlaps with parameter {name!r}"
    reverse_overlap = f"explicit binding for parameter {name!r} overlaps with parameter {actual['name']!r}"
    locations = []
    for item in compiler_diagnostics:
        location = item.get('location', {})
        source = location.get('source')
        if item['message'] not in (overlap, reverse_overlap) or source not in compiled_sources:
            continue
        if 'column' in location and 'length' in location:
            line = compiled_sources[source].decode('utf-8').split('\n')[location['line'] - 1]
            start = location['column'] - 1
            if line[start:start + location['length']] != actual['name']:
                continue
        if location not in locations:
            locations.append(location)
    # The compiler may repeat a warning. A caret is used only when it refers to
    # the authored declaration name at that exact position in captured source.
    return {'binding': binding, 'slot': slot, 'expected': expected, 'actual': actual, 'locations': locations}


def authored_configuration(sources, location):
    configs = json.loads(sources[location['source']])['configurations']
    return next((index, config) for index, config in enumerate(configs) if config['id'] == location['configuration'])


def graph_site(sources, location, path, label):
    source = location['source']
    return SourceLocations(sources[source]).site(source, path, label)


def describe_color_route(sources, plan, operation, location, texture):
    """Follow direct typed forwarding and verify the source against the lowered version."""
    index, config = authored_configuration(sources, location)
    node_index, node = next((i, item) for i, item in enumerate(config['nodes']) if item['id'] == location['node'])
    port = texture['port']
    port_index = next(i for i, item in enumerate(node['inputs']) if item['id'] == port)
    consumer = graph_site(sources, location, ('configurations', index, 'nodes', node_index, 'inputs', port_index, 'type'),
                          'Expected graph input')
    route, sites = [], [consumer]
    instance = operation['id'].rsplit('/', 1)[0]
    endpoint = next((edge['from'] for edge in config['edges'] if edge['to'] == f"{node['id']}.{port}"), None)
    owners = {owner['instance']: owner for owner in plan['activity']}
    while endpoint is not None:
        owner, output = endpoint.split('.')
        qualified = f'{instance}/{owner}'
        child = owners.get(qualified)
        if child is None:
            break
        child_index, child_config = authored_configuration(sources, child)
        forwarded = next(((i, item) for i, item in enumerate(child_config['outputs']) if item['id'] == output), None)
        if forwarded is None or not forwarded[1]['source'].startswith('input.'):
            endpoint = None
            break
        input_port = forwarded[1]['source'].split('.', 1)[1]
        route.append({'instance': qualified, 'configuration': child['configuration'],
                      'input': input_port, 'output': output})
        sites.append(graph_site(sources, child, ('configurations', child_index, 'outputs', forwarded[0], 'source'),
                                f'Forwarding {qualified}.{output}'))
        endpoint = next((edge['from'] for edge in config['edges'] if edge['to'] == f'{owner}.{input_port}'), None)

    if endpoint is None:
        return [], sites[:1], False
    owner, output = endpoint.split('.')
    producer = next((item for item in plan['passes'] if item['id'] == f'{instance}/{owner}'), None)
    if producer is None:
        return [], sites[:1], False
    producer_index, producer_node = next((i, item) for i, item in enumerate(config['nodes']) if item['id'] == owner)
    for output_index, declaration in enumerate(producer_node.get('outputs', [])):
        if declaration['id'] != output:
            continue
        writes = [use for use in producer.get('storage_textures', []) if use['port'] == declaration['target']]
        if producer.get('pipeline', {}).get('kind') == 'ComputePipeline' and declaration.get('access') != 'ShaderReadWrite':
            writes.extend(producer.get('attachments', {}).values())
        if not any(use['resource'] == texture['resource'] and use['output_version'] == texture['input_version']
                   for use in writes):
            break
        route.insert(0, {'pass': producer['id'], 'output': output})
        sites.insert(0, graph_site(sources, location, ('configurations', index, 'nodes', producer_index,
                                                       'outputs', output_index, 'id'), 'Producer output'))
        return route, sites, True
    return [], sites[:1], False


def diagnose_conflict(conflict, plans, profiles, stage_program, authored_programs, sources):
    """Join compiler evidence to the exact graph callback when it can be identified."""
    locations = conflict['locations']
    authored_sources = {item['source'] for item in locations}
    candidates = []
    for profile in profiles:
        variants = profile['variants']
        if stage_program == profile.get('record_read_compute'):
            variants = profile['record_readers']
        elif stage_program in profile['program_computes'].values():
            variants = [variants[next(index for index, program in profile['program_computes'].items()
                                      if program == stage_program)]]
        elif stage_program == profile['compute']:
            variants = [variant for variant in variants
                        if variant not in profile['native_slots'] and variant not in profile['record_readers']]
            if profile['per_program']:
                variants = variants[:1]
        else:
            continue
        for plan in plans:
            if profile['configurations'] and plan['configuration'] not in profile['configurations']:
                continue
            owners = {context['instance']: context for context in plan['activity']}
            for operation in plan['passes']:
                if operation['kind'] != 'RayTracing':
                    continue
                textures = get_sampled_textures(operation)
                if conflict['slot'] >= len(textures):
                    continue
                variant = ray.get_callback_variant(operation['pipeline'])
                if variant not in variants:
                    continue
                shader_sources = {authored_programs[identity]['source'] for identity in ray.callback_programs(variant)}
                if authored_sources and not authored_sources & shader_sources:
                    continue
                instance, node = operation['id'].rsplit('/', 1)
                owner = owners[instance]
                texture = textures[conflict['slot']]
                location = {'source': owner['source'], 'configuration': owner['configuration'], 'node': node,
                            'instance': operation['id'], 'port': texture['port'], 'direction': 'input'}
                candidates.append((plan, operation, location, texture, shader_sources))
    if len(candidates) != 1:
        return None
    plan, operation, location, texture, shader_sources = candidates[0]
    route, sites, has_verified_route = describe_color_route(sources, plan, operation, location, texture)
    actual, expected = conflict['actual'], conflict['expected']
    shader_location = next((item for item in locations if item['source'] in shader_sources), None)
    declaration = f"{actual['name']!r}"
    if shader_location is not None:
        declaration += f" in {shader_location['source']}"
        if 'line' in shader_location:
            data = sources[shader_location['source']]
            sites.append({'label': 'Conflicting shader declaration', **shader_location,
                          'sha256': hashlib.sha256(data).hexdigest()})
        else:
            declaration += ' (source range unavailable)'
    else:
        declaration += ' (source location unavailable)'
    expected_text = f"{expected['kind']} ({expected['access']}, {expected['type']})"
    actual_text = f"{actual['kind']} ({actual['access']}, {actual['type']})"
    qualified = f"{plan['configuration']} / {operation['id']}.{texture['port']}"
    message = (f"Vulkan compute binding {conflict['binding']} for {qualified} expects {expected_text}. "
               f"Target reflection also uses {declaration} as {actual_text} at this binding. Build rejected.")
    if has_verified_route:
        path = [f"{route[0]['pass']}.{route[0]['output']}"]
        path.extend(f"{hop['instance']}.{hop['input']} → {hop['output']} ({hop['configuration']})" for hop in route[1:])
        message += f" Connection: {' → '.join([*path, qualified])}."
    else:
        message += ' The authored producer path is unavailable for this lowered resource.'
    repair = (f"Replace the explicit declaration of {actual['name']} at this slot with a read of the graph-owned "
              f"{expected['name']} binding, or change the graph input and shader together if a different resource was intended.")
    code = 'RenderGraphBuildResourceContract'
    details = {'binding': conflict['binding'], 'stage': 'compute', 'root_configuration': plan['configuration'],
               'pass': operation['id'], 'expected': expected, 'actual': actual, 'route': route,
               'resource': texture['resource'], 'version': texture['input_version'],
               'shader_location': shader_location}
    diagnostic = {'severity': 'error', 'code': code, 'message': message, 'location': location, 'target': 'spirv',
                  'expected': expected_text, 'actual': actual_text, 'repair': repair,
                  'resource_contract': details, 'sites': sites}
    return ToolingError(code, message, location=location, diagnostics=[diagnostic])
