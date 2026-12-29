"""RS6. Remove diagnostic Export roots from one compiled plan, with every pass and resource only they need.

A shipping cook calls this for the exports that no remaining render script reads. The result keeps each
remaining pass byte for byte, so the presented image cannot change.
"""
from __future__ import annotations

from . import render_graph as graph
from . import render_graph_build as build
from . import render_graph_buffers as buffers
from . import render_graph_domains as domains
from . import render_graph_ray as ray


def presented_export(plan):
    """The exported color image a player presents: the first that follows the view size, else the first.

    Names sort like the runtime's resource records, so PlayerRenderer::Resize chooses the same record.
    """
    exported = {root['resource'] for root in plan['roots'] if root['kind'] == 'Export'}
    colors = [name for name in sorted(exported) if plan['resources'][name]['type'] == 'ColorTexture']
    scaled = [name for name in colors if 'view_scale' in plan['resources'][name]]
    return next(iter(scaled or colors), None)


def droppable_exports(plan, retained):
    """Script-only Export resources of the plan. `retained` names the ones a remaining script still reads."""
    ports = plan.get('script_endpoints', {}).get('ports', [])
    presented = presented_export(plan)
    return sorted({port['resource'] for port in ports if port['kind'] == 'Export'} - set(retained) - {presented})


def _touched(operation):
    """Every resource an operation names, and those it writes."""
    uses = list(graph._operation_resource_uses(operation))
    return {use[0] for use in uses}, {use[0] for use in uses if use[2] is not None}


def _ray_interface(plan):
    """Properties that select the linked ray recipe. A recipe is built once, for the complete plan."""
    operations = [operation for operation in plan['passes'] if operation['kind'] == 'RayTracing']
    return (any('visibility' in operation for operation in operations),
            max((len(buffers.get_sampled_textures(operation)) for operation in operations), default=0),
            any(operation.get('storage_texture', False) for operation in operations),
            max((len(operation.get('storage_textures', ())) for operation in operations), default=0),
            buffers.get_external_input_count(operations),
            ray.requires_native_queries(plan))


def strip_exports(plan, dropped):
    """Return the plan without the named Export resources and without work that nothing else observes.

    Persistent contents feed the next frame, so a needed resource keeps all of its writers, not only
    those that precede its readers.
    """
    dropped = set(dropped)
    if not dropped:
        return plan
    roots = [root for root in plan['roots'] if root['kind'] != 'Export' or root['resource'] not in dropped]
    build.require(any(root['kind'] in ('Export', 'Present') for root in roots), 'Configuration',
                  plan['configuration'], 'stripping would remove every output. Export the image the player presents')
    root_ids = {root['id'] for root in roots}
    needed = {root['resource'] for root in roots}
    kept = set()
    has_grown = True
    while has_grown:
        has_grown = False
        for index, operation in enumerate(plan['passes']):
            if index in kept or operation['kind'] in ('Export', 'Present'):
                continue
            touched, written = _touched(operation)
            if written & needed:
                kept.add(index)
                needed |= touched
                has_grown = True
    passes = [operation for index, operation in enumerate(plan['passes'])
              if index in kept or (operation['kind'] in ('Export', 'Present') and operation['id'] in root_ids)]
    views = {operation['view'] for operation in passes if 'view' in operation}
    result = {**plan, 'roots': roots, 'passes': passes,
              'resources': {name: value for name, value in plan['resources'].items() if name in needed},
              'cameras': [camera for camera in plan['cameras'] if camera['id'] in views],
              'techniques': sorted({operation['technique'] for operation in passes if 'technique' in operation})}
    if _ray_interface(result) != _ray_interface(plan) and any(
            operation['kind'] == 'RayTracing' for operation in passes):
        build.fail('Capability', plan['configuration'], 'a development-only ray pass has inputs that no remaining ray '
                   'pass has, so the linked kernel cannot run without it. Give both the same visibility, external and '
                   'sampled-image inputs, or set the script that reads its export to Required')
    # A development-only pass may have been the last to serve a role that the Scene declares.
    domains.check(result, build)
    return result
