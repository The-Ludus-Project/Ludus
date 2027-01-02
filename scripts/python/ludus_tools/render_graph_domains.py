"""Per-role scene domains: which World classes a Scene is authored to supply to each role.

A Scene node may declare `domains`, one list of classes per role. The declaration follows the Scene wire through
subgraph interfaces to every pass that reads it. derive_service states what each pass serves, from its technique
family or its declared query budgets, and check rejects a declaration the passes contradict before any shader compiles.

Service is a declaration, not proof that a shader calls a query: a budget only bounds the calls. A role whose use the
declarations cannot establish is Unproved and stays unknown at runtime.
See docs/development/render-graph-authoring.md#declare-scene-domains-per-role.
"""

from . import render_graph_forward as forward
from . import render_graph_ray as ray

# Roles and classes in code order; mirrors render_graph_format::SceneRole and SceneClass (scene_domains.h).
ROLES = ('receiver', 'blocker', 'surface', 'boundary')
CLASSES = ('Opaque', 'Masked', 'Transparent', 'Analytic', 'Voxel', 'Field')
# Classes whose bits are packed by role at the start of a word: every class before Field, whose bits follow the flags.
PACKED_CLASS_COUNT = 5
# Classes that a ray technique serves only through the scene query provider of the same name.
PROVIDER_CLASSES = (ray.ANALYTIC_QUERY_PROVIDER, ray.VOXEL_QUERY_PROVIDER, ray.FIELD_QUERY_PROVIDER)
ROLE_MEANINGS = {
    'receiver': 'surfaces the camera sees directly',
    'blocker': 'occluders of shadow and visibility tests',
    'surface': 'surfaces that reflected and continued paths hit',
    'boundary': 'edges that diffract',
}
# Classes that supply no role until a model exists for it. A diffracting edge needs a feature model that fields lack.
UNMODELLED_CLASSES = {'boundary': (ray.FIELD_QUERY_PROVIDER,)}
APPROXIMATE_SHIFT = len(ROLES) * PACKED_CLASS_COUNT
UNPROVED_SHIFT = APPROXIMATE_SHIFT + len(ROLES)
FIELD_CLASS_SHIFT = UNPROVED_SHIFT + len(ROLES)
# Bit of the intent word that marks a role as declared; the same position as the service word's approximate bit.
DECLARED_SHIFT = APPROXIMATE_SHIFT
# A camera ray uses one surface query; a pass that traces its own needs another to continue the path.
PRIMARY_SURFACE_QUERIES = 1


def validate(domains, where, graph):
    """Validate an authored declaration: at least one known role, each naming known classes once in code order."""
    graph._keys(domains, (), where, ROLES)
    graph._require(domains, 'Schema', where, 'declare at least one role or remove domains',
                   field='domains', repair='Remove the empty declaration or choose the classes of a role.')
    for role, classes in domains.items():
        place = where + '/' + role
        graph._list(classes, len(CLASSES), place)
        for name in classes:
            graph._enum(name, CLASSES, place)
        graph._require(classes == [name for name in CLASSES if name in classes], 'Schema', place,
                       'name each class once, in the order ' + ', '.join(CLASSES))


def _bit(role, name):
    if name == ray.FIELD_QUERY_PROVIDER:
        return 1 << (FIELD_CLASS_SHIFT + ROLES.index(role))
    return 1 << (ROLES.index(role) * PACKED_CLASS_COUNT + CLASSES.index(name))


def intent_word(domains, collection_roles=()):
    """Encode a declaration: one bit per role and class, then one declared bit per role."""
    word = 0
    for role, classes in domains.items():
        word |= 1 << (DECLARED_SHIFT + ROLES.index(role))
        # The intent word uses the service word's unproved positions for role-specific traversal.
        if role in collection_roles:
            word |= 1 << (UNPROVED_SHIFT + ROLES.index(role))
        for name in classes:
            word |= _bit(role, name)
    return word


def service_word(service):
    """Encode derived service: one served bit per role and class, then approximate and unproved bits per role."""
    word = 0
    for role, record in service.items():
        for name in record['classes']:
            word |= _bit(role, name)
        word |= int(record['quality'] == 'Approximate') << (APPROXIMATE_SHIFT + ROLES.index(role))
        word |= int(record['quality'] == 'Unproved') << (UNPROVED_SHIFT + ROLES.index(role))
    return word


def _raster_service(operation, technique):
    masked = operation['material'] == 'DefaultMasked'
    coverage = operation.get('pipeline', {}).get('invocation', {}).get('coverage', ())
    name = 'Transparent' if 'Transparent' in coverage else 'Masked' if masked else 'Opaque'
    service = {'receiver': {'classes': [name], 'quality': 'Exact'}}
    if operation['configuration'] == 'ColorAndDepth' and forward.is_forward(technique):
        # Shadow maps resolve blockers to a texel and a depth bias, whatever the light.
        service['blocker'] = {'classes': ['Opaque'], 'quality': 'Approximate'}
    return service


def _ray_service(operation, technique):
    interface = technique.get('scene_interface')
    has_raster_primary = 'visibility' in operation
    # A pass that reads a raster visibility image, or that has no camera, traces no camera rays.
    has_camera_rays = 'view' in operation and not has_raster_primary
    is_custom = ray.get_traversal(ray.program_tuple(operation['pipeline'])) == 'Custom'
    unproved = {'classes': [], 'quality': 'Unproved'}
    if interface is None or is_custom:
        # Callbacks of the plain profile and an authored traversal decide for themselves what a ray may hit.
        service = {'blocker': dict(unproved), 'surface': dict(unproved)}
        if has_camera_rays:
            service['receiver'] = dict(unproved) if is_custom else {'classes': ['Opaque'], 'quality': 'Exact'}
        if is_custom:
            service['boundary'] = dict(unproved)
        return service
    def exact(role):
        providers = interface.get('scene_query_providers', ray.DEFAULT_SCENE_QUERY_PROVIDERS)
        if 'query_collections' in interface:
            providers = interface['query_collections'][role]['providers']
        ordered = [name for name in ray.SCENE_QUERY_PROVIDERS if name in providers]
        return {'classes': ray.query_provider_classes(ordered), 'quality': 'Exact'}

    service = {}
    if has_camera_rays:
        service['receiver'] = exact('surface')
    elif has_raster_primary and 'query_collections' in interface:
        # ResolveHybridPrimaryInteraction adds the collection's procedural classes to the raster first hit. Nothing
        # declares whether a kernel calls it, so those receivers are unproved rather than missing.
        if any(name in PROVIDER_CLASSES for name in exact('surface')['classes']):
            service['receiver'] = dict(unproved)
    if interface['surface_queries'] > (PRIMARY_SURFACE_QUERIES if has_camera_rays else 0):
        service['surface'] = exact('surface')
    if interface['visibility_queries'] > 0:
        service['blocker'] = exact('blocker')
    # Any scene kernel can call the edge functions; no budget declares it.
    service['boundary'] = dict(unproved)
    return service


def derive_service(operation, technique):
    """Classes a scene pass serves per role with their quality: Exact, Approximate or Unproved."""
    return _ray_service(operation, technique) if operation['kind'] == 'RayTracing' else _raster_service(operation, technique)


def _location(scene):
    return {'source': scene['source'], 'configuration': scene['configuration'], 'node': scene['node'],
            'field': 'domains'}


def check(plan, build):
    """Reject a declaration that names a class no pass serves, or excludes a class a pass still draws or traces.

    A class only an Unproved role could serve is accepted: the build cannot tell, so the runtime reports it unknown. A
    class without a model for the role is rejected whatever the passes do, because none of them can supply it.
    """
    scene = plan.get('scene_domains')
    if scene is None:
        return
    passes = [operation for operation in plan['passes'] if 'scene_service' in operation]
    for role, intended in scene['domains'].items():
        for name in UNMODELLED_CLASSES.get(role, ()):
            if name in intended:
                build.fail('SceneDomain', scene['id'],
                           f"missing {role} coverage. The Scene includes {name} objects as {ROLE_MEANINGS[role]}, but "
                           f"distance fields have no edge feature model, so no pass can supply their edges. Remove {name} "
                           f"from the Scene's {role.title()} role; the fields keep blocking light in the Blocker role. "
                           f"Use a mesh where edges must diffract.", location=_location(scene))
        records = [(operation, operation['scene_service'][role]) for operation in passes
                   if role in operation['scene_service']]
        is_unproved = any(record['quality'] == 'Unproved' for _, record in records)
        for name in CLASSES:
            serving = [operation for operation, record in records if name in record['classes']]
            if name in intended and not serving and not is_unproved:
                build.fail('SceneDomain', scene['id'],
                           f"missing {role} coverage. The Scene includes {name} objects as {ROLE_MEANINGS[role]}, but no "
                           f"pass of '{plan['configuration']}' serves them. {_missing_repair(role, name)} "
                           f"Or remove {name} from the Scene's {role.title()} role.", location=_location(scene))
            if name not in intended and serving:
                build.fail('SceneDomain', scene['id'],
                           f"conflicting {role} coverage. The Scene excludes {name} objects as {ROLE_MEANINGS[role]}, but "
                           f"'{serving[0]['id']}' still includes them. Add {name} to the Scene's {role.title()} role, or "
                           f"{_conflict_repair(role, name, serving[0])}.", location=_location(scene))


def _missing_repair(role, name):
    if name in PROVIDER_CLASSES:
        return f'Add the {name} scene query provider to the ray technique.'
    if role == 'receiver':
        return f'Add a raster pass whose Coverage includes {name}.'
    if role == 'blocker' and name == 'Opaque':
        return 'Use the ForwardLit or ClusteredDeferred scene profile, or give the ray technique visibility queries.'
    if role == 'surface' and name == 'Opaque':
        return 'Give the ray technique another surface query.'
    return f'No scene query or shadow map serves {name} objects in this role yet.'


def _conflict_repair(role, name, operation):
    if name in PROVIDER_CLASSES:
        return f'remove the {name} scene query provider'
    if operation['kind'] == 'RayTracing':
        return ("set the ray technique's visibility queries to 0" if role == 'blocker' else
                "reduce the ray technique's surface queries" if role == 'surface' else 'remove the pass')
    return 'use a graph profile without shadow maps' if role == 'blocker' else 'remove the pass or change its Coverage'


def describe(domains):
    """One readable line per declared role, for the plan dump."""
    return [f"{role}: {', '.join(classes) if classes else 'none (intentionally excluded)'}"
            for role, classes in domains.items()]
