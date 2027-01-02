"""The Algorithm Library inventory: every query provider a package can see, and how it fits each slot.

`ludus render-graph providers` and the Editor's Algorithm Library both print this inventory. It is
read-only and applies the build's own declaration, binding and lowering rules (render_graph_query_slots),
so an implementation it calls compatible is one the build accepts, and a rejected one keeps the slot and
dependency path with the missing requirement and its repair.

Evidence has four separate states: what the declaration states, what luslc accepted now, what the
current published generation compiled, and what a recorded run measured. The last two name the source
revision they apply to, and one from another revision is reported as not current.

The contract is docs/development/render-graph-ray-passes.md#use-the-algorithm-library.
"""
from __future__ import annotations

from copy import deepcopy
from pathlib import Path

from . import render_graph, render_graph_build as build
from . import render_graph_language as language
from . import render_graph_query_catalog as catalog
from . import render_graph_query_slots as query_slots
from . import render_graph_ray_invocation as invocation
from .errors import ToolingError

VERSION = 1
MAX_REPORT_BYTES = 64 * 1024 * 1024
# The traversal slot a package without one declares when it first binds an implementation.
PROPOSED_SLOT = 'SceneTriangles'
HARDWARE_REASON = ('This node runs as Hardware RT, which owns its traversal. Set Invocation type to Compute in the '
                   "node's Details to bind a query provider.")
# Requirements an implementation can miss, in the order they are checked.
INTERFACE, ROLE, STAGE, RESOURCE, CAPACITY = 'interface', 'role', 'stage', 'resource', 'capacity'
TARGET, SOURCE, DEPENDENCY, INSTALLED, DECLARATION = 'target', 'source', 'dependency', 'installation', 'declaration'


def _diagnostic(error):
    return {'code': error.code, 'message': error.message, 'location': error.location or {}}


def _probe(slot):
    """A stand-in for the pass that would bind a slot, for checks that no authored node has requested."""
    return {'id': slot['id'], 'source': '', 'asset_configuration': '', 'pipeline': {'id': '', 'invocation': {}}}


def _is_scene_ray_node(node):
    """Whether an authored node launches scene rays: a ray pipeline, or a compute pipeline with a Scene input."""
    if type(node) is not dict or type(node.get('invocation')) is not dict:
        return False
    inputs = node.get('inputs')
    return node.get('kind') == 'RayTracingPipeline' or node.get('kind') == 'ComputePipeline' and \
        any(type(port) is dict and port.get('type') == 'Scene' for port in (inputs if type(inputs) is list else []))


def _strip_subject(error, subject):
    prefix = subject + ': '
    return error.message[len(prefix):] if error.message.startswith(prefix) else error.message


def _get_unique_name(name, taken):
    candidate = name
    suffix = 2
    while candidate in taken:
        candidate = f'{name}{suffix}'
        suffix += 1
    return candidate


class _Inventory:
    def __init__(self, manifest, helper, root, output, luslc, style):
        self.manifest = Path(manifest).resolve()
        self.helper = Path(helper).resolve()
        self.snapshot = build.Snapshot(root if root is not None else self.manifest.parent)
        build.require(self.manifest.is_relative_to(self.snapshot.root), 'Source', str(manifest), 'manifest outside root')
        self.output = Path(output) if output else None
        self.tool = language.find_luslc(self.helper, luslc)
        self.style = style
        self.diagnostics = []
        self.revisions = {}
        self.slots = {}
        self.engine = {}
        self.engine_message = ''
        self.implementations = {}
        self.package = ''
        self.graph_label = ''
        self.value = {}
        self.plans = []
        self.checked_proposals = set()
        self.published = {}

    # Reading ------------------------------------------------------------------------------------

    def read(self):
        label = self.manifest.relative_to(self.snapshot.root).as_posix()
        self.value = build.document(self.snapshot.load(label), label)
        build.require(type(self.value) is dict and type(self.value.get('profiles')) is list and
                      type(self.value.get(query_slots.FIELD, [])) is list, 'Schema', label,
                      'expected a shader build manifest object with profiles')
        try:
            self.engine = catalog.load(self.helper, build)
        except ToolingError as error:
            self.engine_message = error.message
        try:
            build.validate_manifest(self.value, check_ray_targets=False)
        except ToolingError as error:
            self.diagnostics.append(_diagnostic(error))
        try:
            self.slots = deepcopy(query_slots.validate(self.value, build))
        except ToolingError as error:
            if not self.diagnostics:
                self.diagnostics.append(_diagnostic(error))
        return label

    def read_callers(self):
        """Authored compute ray nodes and the instance each root configuration makes of them."""
        graph_path = self.manifest.with_suffix('').with_suffix('.lurender.json')
        build.require(graph_path.is_file(), 'Source', str(graph_path), 'expected sibling .lurender.json graph')
        self.graph_label = graph_path.relative_to(self.snapshot.root).as_posix()
        try:
            library, graph_path = render_graph._library(graph_path, self.snapshot.root)
            assets = {library.label(path): asset for path, asset in library.assets.items()}
            asset = library.assets[graph_path]
        except ToolingError as error:
            self.diagnostics.append(_diagnostic(error))
            asset = build.document(build.read(graph_path), self.graph_label)
            build.require(type(asset) is dict and type(asset.get('configurations')) is list, 'Schema',
                          self.graph_label, 'expected a render graph with configurations')
            assets = {self.graph_label: asset}
        self.package = asset.get('id', '') if type(asset.get('id', '')) is str else ''
        callers = {}
        for source, document in assets.items():
            for configuration in document.get('configurations', []):
                for node in configuration.get('nodes', []) if type(configuration) is dict else []:
                    if _is_scene_ray_node(node):
                        key = (source, configuration.get('id'), node.get('id'))
                        callers[key] = self.describe_caller(key, node)
        for configuration in asset['configurations']:
            self.read_instances(graph_path, configuration, callers)
        return list(callers.values())

    @staticmethod
    def describe_caller(key, node):
        source, configuration, identity = key
        fields = node['invocation']
        is_hardware = fields.get('type') == invocation.HARDWARE_PIPELINE
        return {'source': source, 'configuration': configuration, 'node': identity,
                'traversal': '' if is_hardware else invocation.resolve_traversal(node),
                'slot': fields.get('query_slot', ''), 'provider': fields.get('query_provider', ''),
                'is_bindable': not is_hardware, 'message': HARDWARE_REASON if is_hardware else '', 'instances': []}

    def read_instances(self, graph_path, configuration, callers):
        try:
            plan = render_graph.compile_graph(graph_path, root=self.snapshot.root, configuration=configuration['id'])
        except (ToolingError, KeyError, TypeError) as error:
            if isinstance(error, ToolingError) and _diagnostic(error) not in self.diagnostics:
                self.diagnostics.append(_diagnostic(error))
            return
        self.plans.append(plan)
        for operation in plan['passes']:
            if operation['kind'] != 'RayTracing' or 'pipeline' not in operation:
                continue
            node = operation['pipeline']
            key = (operation['source'], operation['asset_configuration'], node['id'])
            if key not in callers or invocation.resolve_type(node) != invocation.COMPUTE_PIPELINE:
                continue
            instance = {'root_configuration': configuration['id'],
                        'instance': operation['id'], 'traversal': invocation.resolve_traversal(node)}
            if instance['traversal'] == invocation.PROVIDER_QUERY:
                instance.update(slot=node['invocation']['query_slot'], provider='', implementation='', binding=[],
                                choice=node['invocation'].get('query_provider', ''))
                self.bind_instance(operation, instance)
            callers[key]['instances'].append(instance)

    def bind_instance(self, operation, instance):
        try:
            binding = query_slots.bind_pass(self.slots, operation, build)
        except ToolingError as error:
            instance['failure'] = {**_diagnostic(error), 'path': getattr(error, 'binding_path', None) or instance['slot']}
            return
        slot, provider = binding[-1]
        instance.update(provider=provider['id'],
                        implementation=query_slots.get_implementation_id(self.package, slot, provider),
                        binding=[{'slot': bound['id'], 'provider': item['id'],
                                  'implementation': query_slots.get_implementation_id(self.package, bound, item)}
                                 for bound, item in binding])

    # Implementations ----------------------------------------------------------------------------

    def compute_revision(self, source):
        if source not in self.revisions:
            try:
                self.revisions[source] = catalog.compute_revision(self.snapshot, self.helper, build, source)
            except ToolingError:
                self.revisions[source] = ''
        return self.revisions[source]

    def add_implementations(self):
        for identity, item in sorted(self.engine.items()):
            name = item['source'].rpartition('/')[2]
            self.implementations[identity] = {
                'id': identity, 'name': item['id'], 'package': item['package'], 'is_read_only': True,
                'summary': item['summary'], 'type': item['type'], 'source': item['source'], 'interface': item['interface'],
                'interface_source': '', 'role': item['role'], 'stage': item['stage'], 'resources': item['resources'],
                'profiles': self.value['profiles'], 'requires': [], 'result': item['result'], 'fixture': item['fixture'],
                'text': build.read(self.helper / name, build.MAX_HELPER_FILE).decode('utf-8').replace('\r\n', '\n'),
                'declarations': [], 'measured': item['evidence']}
        for slot in self.slots.values():
            for index, provider in enumerate(slot['providers']):
                if query_slots.is_reference(provider):
                    slot['providers'][index] = provider = self.complete_reference(slot, provider)
                identity = query_slots.get_implementation_id(self.package, slot, provider)
                if identity not in self.implementations:
                    self.implementations[identity] = self.describe_project_implementation(identity, slot, provider)
                self.implementations[identity]['declarations'].append(
                    {'slot': slot['id'], 'provider': provider['id'], 'is_default': slot.get('default') == provider['id']})
        try:
            query_slots.validate(self.value, build, self.engine)
        except ToolingError as error:
            if not self.diagnostics:
                self.diagnostics.append(_diagnostic(error))
        for item in self.implementations.values():
            item['revision'] = self.compute_revision(item['source']) if item['source'] else ''

    def complete_reference(self, slot, provider):
        """An engine provider's declaration, or one that records why the selected SDK cannot supply it."""
        where = f"{query_slots.FIELD}.{slot['id']}"
        location = f"{where}.providers.{provider['id']}"
        try:
            return query_slots._complete_reference(provider, slot, where, location, self.engine, build)
        except ToolingError as error:
            found = self.engine.get(provider['implementation'], {})
            return {**provider, 'type': found.get('type', ''), 'source': found.get('source', ''),
                    'resources': found.get('resources', []),
                    'package': provider['implementation'].partition('.')[0], 'failure': error.message}

    def describe_project_implementation(self, identity, slot, provider):
        is_engine = query_slots.is_reference(provider)  # The selected SDK does not install it.
        return {'id': identity, 'name': provider['id'], 'package': provider.get('package', self.package),
                'is_read_only': is_engine, 'summary': '', 'type': provider['type'], 'source': provider['source'],
                'interface': slot['interface'], 'interface_source': slot.get('interface_source', ''),
                'role': slot['role'], 'stage': slot['stage'], 'resources': provider['resources'],
                'profiles': provider.get('profiles', slot.get('profiles', self.value['profiles'])),
                'requires': provider.get('requires', []), 'result': '', 'fixture': '', 'text': '',
                'declarations': [], 'measured': []}

    # Compatibility ------------------------------------------------------------------------------

    def describe_slots(self):
        """Declared slots, with a proposed traversal slot when a package has none to bind."""
        slots = [{'id': slot['id'], 'interface': slot['interface'], 'interface_source': slot.get('interface_source', ''),
                  'role': slot['role'], 'stage': slot['stage'], 'resources': slot['resources'],
                  'profiles': slot.get('profiles', self.value['profiles']), 'default': slot.get('default', ''),
                  'providers': [provider['id'] for provider in slot['providers']], 'is_declared': True}
                 for slot in self.slots.values()]
        if not any(slot['role'] == query_slots.SCENE_TRAVERSAL for slot in slots) and \
                len(slots) < query_slots.MAX_SLOTS:
            slots.append({'id': _get_unique_name(PROPOSED_SLOT, self.slots), 'interface': query_slots.TRAVERSAL_INTERFACE,
                          'interface_source': '', 'role': query_slots.SCENE_TRAVERSAL, 'stage': query_slots.STAGES[0],
                          'resources': list(query_slots.RESOURCES), 'profiles': self.value['profiles'], 'default': '',
                          'providers': [], 'is_declared': False})
        return slots

    def check_contract(self, item, slot):
        """The first declared requirement of `slot` that `item` misses, as (requirement, message)."""
        interface = item['interface'], item['interface_source']
        if interface != (slot['interface'], slot['interface_source']):
            wanted = slot['interface'] + (f" from {slot['interface_source']}" if slot['interface_source'] else '')
            return INTERFACE, (f"implements {item['interface']}, but the slot needs {wanted}. Write an adapter that "
                               f"implements {slot['interface']}, or choose another implementation")
        for requirement in (ROLE, STAGE):
            if item[requirement] != slot[requirement]:
                return requirement, (f'has {requirement} {item[requirement]}, but the slot needs {slot[requirement]}. '
                                     f'Choose a {slot[requirement]} implementation')
        excess = [resource for resource in item['resources'] if resource not in slot['resources']]
        if excess:
            return RESOURCE, (f"reads {', '.join(excess)}, which the slot does not admit. Add {', '.join(excess)} to "
                              f"{query_slots.FIELD}.{slot['id']}.resources, or choose another implementation")
        missing = [profile for profile in slot['profiles'] if profile not in item['profiles']]
        if missing:
            return TARGET, (f"admits {', '.join(item['profiles'])}, but the slot also builds {', '.join(missing)}. "
                            'Choose an implementation that admits every slot profile')
        return None

    def find_dependency_failure(self, slot, provider):
        """The nearest unmet requirement below a provider: breadth first, so its path is the shortest."""
        pending = [(slot, provider, ())]
        visited = set()
        while pending:
            current, item, chain = pending.pop(0)
            chain = (*chain, (current['id'], item['id']))
            path = ' -> '.join(f'{slot_id}.{provider_id}' for slot_id, provider_id in chain)
            if 'failure' in item:
                return INSTALLED, path, item['failure']
            failure = query_slots.describe_profile_failure(current, item, self.value['profiles'])
            if failure is not None:
                return TARGET, path, failure
            failure = query_slots.describe_source_failure(current, item, self.snapshot)
            if failure is not None:
                return SOURCE, path, failure
            for required in item.get('requires', []):
                probe = _probe(self.slots[required])
                try:
                    if required in (slot_id for slot_id, _ in chain):
                        query_slots._bind(self.slots, required, None, probe, build, chain)
                    selected = query_slots._select(self.slots[required], None, chain, probe, build)
                except ToolingError as error:
                    return DEPENDENCY, error.binding_path or path, _strip_subject(error, probe['id'])
                if required not in visited:
                    visited.add(required)
                    pending.append((self.slots[required], selected, chain))
        return None

    def check_source(self, slot, provider):
        """Lower the binding as the build would; returns (state, requirement, message, uses)."""
        if self.tool is None or not self.tool.is_file():
            return 'NotRun', '', 'luslc is not available, so the source was not checked. Select an SDK that installs ' \
                                 'bin/luslc.', []
        slots = {**self.slots, slot['id']: slot}
        probe = _probe(slot)
        try:
            binding = query_slots._bind(slots, slot['id'], provider['id'], probe, build)
            snapshot = build.Snapshot(self.snapshot.root)
            _, _, _, _, _, used = query_slots.lower_binding(
                snapshot, self.helper, build, self.tool, self.style,
                self.value.get('budgets', {}).get('specializations'), binding, probe)
        except ToolingError as error:
            message = _strip_subject(error, probe['id'])
            requirement = INTERFACE if 'does not implement' in message else \
                RESOURCE if 'which its declaration omits' in message else SOURCE
            return 'Failed', requirement, message, []
        return 'Passed', '', '', sorted(used)

    def declare(self, item, slot):
        """The provider declaration that binds `item` in a slot which does not declare it yet."""
        identity = _get_unique_name(item['name'], slot['providers'])
        if item['is_read_only']:
            return {'id': identity, 'implementation': item['id']}
        declaration = {'id': identity, 'type': item['type'], 'source': item['source'], 'resources': item['resources']}
        if item['requires']:
            declaration['requires'] = item['requires']
        return declaration

    def check(self, item, slot):
        """How one implementation fits one slot: every rejection names a path and a repair."""
        declared = next((entry['provider'] for entry in item['declarations'] if entry['slot'] == slot['id']), '')
        record = {'slot': slot['id'], 'provider': declared, 'is_compatible': False, 'requirement': '', 'path': '',
                  'message': '', 'state': 'NotRun', 'uses': []}
        subject = f"{slot['id']} -> {item['id']}"

        def reject(requirement, message, path=''):
            record.update(requirement=requirement, message=message, path=path or subject)
            return record

        if declared:
            authored = self.slots[slot['id']]
            provider = next(entry for entry in authored['providers'] if entry['id'] == declared)
        else:
            failure = self.check_contract(item, slot)
            if failure is not None:
                return reject(failure[0], f"{item['id']} {failure[1]}.")
            if len(slot['providers']) >= query_slots.MAX_PROVIDERS:
                return reject(CAPACITY, f"The slot already declares {query_slots.MAX_PROVIDERS} providers, its limit. "
                              'Remove an unused provider from the slot first.')
            record['declaration'] = self.declare(item, slot)
            provider = {**record['declaration'], **{field: item[field] for field in ('type', 'source', 'resources')}}
            taken = [entry['id'] for entry in self.slots.get(slot['id'], {}).get('providers', [])
                     if entry['type'] == item['type']]
            if taken:
                return reject(DECLARATION, f"Provider {taken[0]} of the slot already uses the type {item['type']}. "
                              'Rename the struct in one source, or bind the declared provider.')
            authored = {**self.slots.get(slot['id'], slot)}
            authored['providers'] = [*self.slots.get(slot['id'], {}).get('providers', []), provider]
            if not authored.get('interface_source'):
                authored.pop('interface_source', None)
        failure = self.find_dependency_failure(authored, provider)
        if failure is not None:
            return reject(failure[0], failure[2], failure[1])
        if slot['role'] != query_slots.SCENE_TRAVERSAL:
            # A Component is lowered with the traversal provider that requires it.
            return reject(ROLE, f"{slot['id']} is a Component slot. A pass binds it only through a traversal provider "
                          'that requires it.')
        record['state'], requirement, message, record['uses'] = self.check_source(authored, provider)
        if record['state'] == 'Failed':
            return reject(requirement, message)
        record.update(is_compatible=True, message=message)
        return record

    # Evidence -----------------------------------------------------------------------------------

    def read_published(self):
        """Provider records of the generation that current.json selects; empty when none was built."""
        if self.output is None or not (self.output / 'current.json').is_file() or \
                not (self.output / 'build-report.json').is_file():
            return []
        try:
            current = build.document(build.read(self.output / 'current.json'), 'current.json')
            report = build.document(build.read(self.output / 'build-report.json', MAX_REPORT_BYTES),
                                    'build-report.json')
            if report.get('generation') != current.get('generation'):
                return []
            self.published = report
            return [{'generation': report['generation'], 'profiles': record['profiles'], **item}
                    for record in report.get('query_bindings', []) if 'revision' in record
                    for item in record['bindings']]
        except (ToolingError, AttributeError, KeyError, TypeError):
            return []

    def describe(self):
        manifest_label = self.read()
        # Engine providers are completed before callers bind, so both see one inventory.
        self.package = self.read_package()
        self.add_implementations()
        callers = self.read_callers()
        slots = self.describe_slots()
        published = self.read_published()
        for item in self.implementations.values():
            item['compatibility'] = [self.check(item, slot) for slot in slots]
            compiled = {}
            for record in published:
                if record['implementation'] == item['id']:
                    key = record['generation'], record['revision']
                    compiled[key] = {'generation': record['generation'], 'profiles': record['profiles'],
                                     'revision': record['revision'], 'is_current': record['revision'] == item['revision']}
            item['compiled'] = list(compiled.values())
            item['measured'] = [{**record, 'is_current': record['revision'] == item['revision']}
                                for record in item['measured']]
            item['callers'] = [{'source': caller['source'], 'configuration': caller['configuration'],
                                'node': caller['node'], 'root_configuration': instance['root_configuration'],
                                'instance': instance['instance'], 'slot': bound['slot'], 'provider': bound['provider']}
                               for caller in callers for instance in caller['instances']
                               for bound in instance.get('binding', []) if bound['implementation'] == item['id']]
        from . import render_graph_operation_choices
        choices = render_graph_operation_choices.describe(self, self.published) if self.value.get('operations') else []
        return {'version': VERSION, 'package': self.package, 'manifest': manifest_label, 'graph': self.graph_label,
                'profiles': self.value['profiles'], 'operation_choices': choices,
                'query_collections': self.published.get('query_collections', {}),
                'published_generation': self.published.get('generation', ''),
                'sdk': {'is_available': bool(self.engine), 'message': self.engine_message},
                'diagnostics': self.diagnostics, 'slots': slots,
                'implementations': [self.implementations[identity] for identity in sorted(self.implementations)],
                'callers': callers}

    def read_package(self):
        """The root graph ID, which names the package's own implementations."""
        path = self.manifest.with_suffix('').with_suffix('.lurender.json')
        build.require(path.is_file(), 'Source', str(path), 'expected sibling .lurender.json graph')
        asset = build.document(build.read(path), path.name)
        return asset['id'] if type(asset) is dict and type(asset.get('id')) is str else ''


def describe(manifest, *, helper, root=None, output=None, luslc=None, style='strict'):
    """The provider inventory of a package, for the CLI and Editor. Reads only; publishes nothing.

    An invalid draft still returns the implementations that can be read, with its failures in
    `diagnostics`. Raises only when the manifest or graph is not a readable document.
    """
    return _Inventory(manifest, helper, root, output, luslc, style).describe()


def format_inventory(inventory):
    """Compact text for the terminal; `--json` prints the complete inventory."""
    lines = [f"Package {inventory['package']} ({', '.join(inventory['profiles'])})"]
    for diagnostic in inventory['diagnostics']:
        lines.append(f"  {diagnostic['code']}: {diagnostic['message']}")
    if inventory['sdk']['message']:
        lines.append('  SDK: ' + inventory['sdk']['message'])
    for item in inventory['implementations']:
        owner = 'SDK, read-only' if item['is_read_only'] else 'project'
        lines.append(f"{item['id']} [{owner}] {item['source']} revision {item['revision'][:12] or 'unavailable'}")
        for entry in item['compatibility']:
            state = 'compatible' if entry['is_compatible'] else f"rejected ({entry['requirement']})"
            alias = f" as {entry['provider']}" if entry['provider'] else ''
            lines.append(f"  {entry['slot']}{alias}: {state}; source check {entry['state']}")
            if entry['message']:
                lines.append(f"    {entry['path'] + ': ' if entry['path'] else ''}{entry['message']}")
        for record in item['compiled']:
            lines.append(f"  compiled for {', '.join(record['profiles'])} in generation {record['generation'][:12]}"
                         + ('' if record['is_current'] else ' from another source revision'))
        for record in item['measured']:
            lines.append(f"  measured on {record['device']} ({record['backend']}): {record['result']}"
                         + ('' if record['is_current'] else ' for another source revision'))
        if not item['measured']:
            lines.append('  not measured')
        for caller in item['callers']:
            lines.append(f"  used by {caller['root_configuration']} {caller['instance']} through "
                         f"{caller['slot']}.{caller['provider']}")
    for row in inventory.get('operation_choices', []):
        state = 'bound' if row['is_bound'] else 'available' if row['is_compatible'] else 'rejected'
        lines.append(f"{row['program']} {row['role']} {row['class']} {row['id']} [{state}] {row['source']}")
        lines.append(f"  {row['stage']} {row['measure']} {row['path']} {row.get('message', '')}".rstrip())
        for target in row['compiled']:
            lines.append(f"  compiled for {', '.join(target['profiles'])} in generation {target['generation']}")
    for role, group in inventory.get('query_collections', {}).get('operations', {}).items():
        lines.append(f"Published {role} {group['reducer']}: {', '.join(group['providers'])}")
    return '\n'.join(lines)
