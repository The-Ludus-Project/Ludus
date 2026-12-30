"""Cook the selected live DAG into Renderer executor requirements, without creating devices."""
from __future__ import annotations

from copy import deepcopy
from pathlib import Path

from . import render_graph as graph
from . import render_graph_build as build
from . import render_graph_cpu as cpu
from . import render_graph_execution as execution
from . import render_graph_forward as forward
from . import render_graph_ray as ray
from . import render_graph_ray_invocation as invocation


def _target_mask(targets):
    return sum(1 << execution.TARGET_CODES[target] for target in set(targets))


def _limits(plan, operation, view):
    names = {name for name, *_ in graph._operation_resource_uses(operation)}
    if 'resource' in operation:
        names.add(operation['resource'])
    extent = storage = 0
    for name in names:
        resource = plan['resources'][name]
        if 'stride' in resource:
            size = graph.resolve_structured_buffer_bytes(plan['resources'], operation, resource, view)
        else:
            width, height = graph.resolve_resource_extent(resource, view)
            if resource['type'] != 'Buffer':
                extent = max(extent, width, height)
                continue
            size = graph.resolved_buffer_bytes(resource, width, height)
        storage = max(storage, size)
    return extent, storage


def _select_programs(plan, operation, techniques, profiles):
    kind = operation['kind']
    if kind == 'Raster':
        technique = techniques[operation['technique']]
        return kind, [technique['vertex'], technique['fragment']]
    if kind == 'RayTracing':
        pipeline = operation['pipeline']
        if invocation.resolve_type(pipeline) == invocation.HARDWARE_PIPELINE:
            variant = ray.get_callback_variant(pipeline)
            matches = [profile['native_compute'] for profile in profiles if variant in profile['native_slots']]
            build.require(len(matches) == 1, 'Package', operation['id'], 'rebuild the selected native ray stages')
            return 'RayPipeline', matches
        kernel, _ = ray.find_compute_kernel(profiles, plan, operation, build)
        return 'Compute', [kernel]
    if kind == 'Upscale' and operation.get('algorithm') == 'metalfx-spatial':
        return 'MetalFxSpatial', []
    build.require(kind in ('Accumulate', 'ToneMap', 'Upscale', 'Export', 'Present', 'Denoise', 'Antialias'),
                  'Capability', operation['id'], f'no executor for {kind}. Select a supported configuration')
    return 'Present' if kind == 'Present' else 'BuiltIn', []


def _gpu_programs(package, expected_generation, sources, plan):
    path = execution.resolve_generation(package)
    build.require(path.name == expected_generation, 'Stale', str(path),
                  'select the trusted GPU generation or rebuild the graph')
    payload = build.verify_package(path)
    build.require(any(entry['configuration'] == plan['configuration'] and
                      entry['semantic_digest'] == plan['semantic_digest'] for entry in payload['plans']) and
                  all(payload['provenance'].get(key) == value for key, value in sources.items()),
                  'Stale', str(path), 'rebuild GPU artifacts for the selected graph and sources')
    return {(entry['id'], entry['profile']): entry['descriptor']['interface']
            for entry in payload['programs']}


def _gpu_layouts(operation, selected, profiles, targets, gpu):
    # Renderer binds the image stages and the base compute kernel even for a native ray pipeline.
    # Do not include a sibling's optional per-program kernels in this pass's requirements.
    stages = list(selected)
    if operation['kind'] == 'RayTracing':
        stages.extend((ray.IMAGE_VERTEX_ID, ray.IMAGE_FRAGMENT_ID))
        if invocation.resolve_type(operation['pipeline']) == invocation.HARDWARE_PIPELINE:
            stages.extend(profile['compute'] for profile in profiles if profile.get('native_compute') in selected)
    available = []
    groups = set()
    layouts = []
    for target in sorted(execution.TARGET_CODES, key=execution.TARGET_CODES.get):
        layout = {'BindingSpan': 0, 'StorageBindings': 0, 'HasRayScene': False}
        if target in targets and stages and all((name, target) in gpu for name in stages):
            available.append(target)
            for name in stages:
                interface = gpu[name, target]
                entries = interface['entries']
                for entry in entries:
                    layout['BindingSpan'] = max(layout['BindingSpan'], entry['binding'] + 1)
                    layout['HasRayScene'] |= entry['kind'] == 'RayScene'
                if operation['kind'] == 'RayTracing' and name not in (ray.IMAGE_VERTEX_ID, ray.IMAGE_FRAGMENT_ID):
                    groups.add(tuple(interface['workgroup']))
                    count = sum(entry['kind'] in ('StorageRead', 'StorageReadWrite') for entry in entries)
                    layout['StorageBindings'] = max(layout['StorageBindings'], count)
        layouts.append(layout)
    # A bundle links one workgroup shape across its configurations. A selected source configuration
    # alone can have a different default. Use the compiled shape for GPU dispatch checks.
    build.require(len(groups) <= 1, 'Package', operation['id'], 'rebuild GPU stages with matching workgroups')
    return _target_mask(available), layouts, list(groups.pop()) if groups else None


def describe_executor_plan(manifest, *, helper, view, configuration='Default', compiler=None, luslc=None,
                           host=None, cpu_package=None, trust_policy=None, expected_project_id=None,
                           gpu_package=None, expected_gpu_generation=None):
    """Return ordered requirements and the original DAG. No compilation of executable stages or fallback.

    Supply the current view extent in pixels. Optional GPU bytes require an independently trusted generation
    digest. CPU bytes go through the normal authenticated host ABI and reflection checks. Missing targets
    leave their artifact bits clear. Host and GPU configurations are never merged to satisfy one pass.
    """
    build.require(len(view) == 2 and all(type(axis) is int and 0 < axis <= graph.MAX_TARGET_EXTENT for axis in view),
                  'Configuration', 'view', f'choose two dimensions in 1..{graph.MAX_TARGET_EXTENT}')
    host = deepcopy(host) if host is not None else cpu.host_profile()
    snapshot, manifest_data, schemas, programs, techniques, _, closures, plans, _, _, profiles = build.prepare_sources(
        Path(manifest).resolve(), helper, compiler=compiler, luslc=luslc, check_gpu_profiles=False,
        configuration=configuration)
    plan = plans[0]
    settings = manifest_data.get('settings', [])
    sources = {name: build.digest(data) for name, data in snapshot.files.items()}
    gpu = {} if gpu_package is None else _gpu_programs(gpu_package, expected_gpu_generation, sources, plan)
    admitted = {}
    if cpu_package is not None:
        admitted = cpu.admit_cpu_package(cpu_package, host=host, trust_policy=trust_policy,
                                         expected_project_id=expected_project_id, expected_sources=sources,
                                         expected_settings_digest=build.identity(settings), allow_stage_package=True)
        build.require(admitted['configuration'] == configuration, 'Configuration', configuration,
                      'select the CPU generation for this configuration')
    host_passes = {item['node']: item for item in admitted.get('passes', ())}
    targets = manifest_data['profiles']
    rows = []
    fused = {}
    for operation in plan['passes']:
        node = operation['id']
        if node in fused:
            # A logical output transform executes inside its producer. It has the same eligible owners.
            producer = fused[node]
            rows.append({**producer, 'node': node, 'fused_with': producer['node']})
            continue
        kind, selected = _select_programs(plan, operation, techniques, profiles)
        # The single-device analyzer normally inspects the whole plan. Limit it to this pass and its
        # exact linked kernel, including native queries. A sibling's unsupported stage cannot veto this pass.
        live = {name: programs[name] for name in selected}
        analysis = cpu.analyze_plan({**plan, 'passes': [operation], 'resources': {}}, live, techniques,
                                    schemas, closures, snapshot, host=host, settings=settings)
        record = analysis['passes'][0]
        build.require(set(record['programs']) == set(selected), 'Package', node,
                      'rebuild to resolve the exact stages for this pass')
        requirements = record['requirements']
        # CPU admission excludes forward stages before analyzing their GPU-only entry points.
        for name, program in live.items():
            if 'forward_wrapper' in program:
                features = cpu._scan_reachable_requirements(cpu._program_entry_names(program), closures[name],
                                                            snapshot, stage=program['stage'])
                requirements['float64'] |= features['float64']
        extent, storage = _limits(plan, operation, view)
        bindings = (len(operation.get('persistent_buffers', ())) + len(operation.get('storage_textures', ())) +
                    len(operation.get('buffers', ())) + int('visibility' in operation) + int('visibility_depth' in operation) +
                    len(operation.get('sampled_textures', ())) + len(operation.get('external_inputs', ())) +
                    len({binding['slot'] for program in live.values() for binding in program.get('bindings', ())}))
        targets_used = [plan['resources'][use['resource']] for use in operation.get('attachments', {}).values()]
        samples = max((resource.get('samples', 1) for resource in targets_used), default=1)
        # Display conversion after a raster pass exists only inside the clustered deferred profile.
        deferred = kind == 'Raster' and (forward.is_deferred(techniques[operation['technique']]) or
                                         'tone_mapping' in operation or 'antialiasing' in operation)
        group = cpu._program_workgroup_size(live[selected[0]]) if kind in ('Compute', 'RayPipeline') else [1, 1, 1]
        launch = operation.get('dimensions', [1, 1, 1])
        if kind in ('Compute', 'RayPipeline') and operation['pipeline']['invocation'].get('dimensions') == 'ColorTarget':
            color = operation['attachments']['color']['resource']
            launch = [*graph.resolve_resource_extent(plan['resources'][color], view), 1]
        can_run_on_cpu = ('denoising' not in operation and 'antialiasing' not in operation and
                          not (kind == 'Raster' and 'tone_mapping' in operation) and
                          not analysis['violations'] and samples == 1 and extent <= host['max_texture_extent'] and
                          storage <= host['max_storage_bytes'] and bindings <= host['max_bindings'] and
                          all(size <= limit for size, limit in zip(group, host['max_workgroup_size'])) and
                          group[0] * group[1] * group[2] <= host['max_workgroup_invocations'] and
                          operation['kind'] in ('Raster', 'RayTracing', 'Accumulate', 'ToneMap', 'Export') and
                          not any(operation.get(key) for key in ('buffers', 'storage_texture', 'storage_textures',
                                                                 'sampled_textures', 'external_inputs')))
        keys = host_passes.get(node, {}).get('artifact_keys', {})
        has_host = bool(selected) and all(keys.get(name) in admitted.get('programs', {}) for name in selected)
        mask, layouts, compiled_group = _gpu_layouts(operation, selected, profiles, targets, gpu)
        rows.append({'node': node, 'operation': kind, 'programs': selected,
                     'requirements': {'CanRunOnCpu': can_run_on_cpu, 'TargetMask': _target_mask(targets),
                                      'IsFloat64Required': requirements['float64'],
                                      'IsInlineQueryRequired': requirements['hardware_ray_queries'],
                                      'IsRayPipelineRequired': requirements['hardware_ray_pipeline'],
                                      'TextureExtent': extent, 'StorageBytes': storage, 'Bindings': bindings,
                                      'IsDeferredRequired': deferred,
                                      'IsHdrTargetRequired': any(resource['format'] == 'RGBA16Float'
                                                                 for resource in targets_used),
                                      'IsDenoisingRequired': 'denoising' in operation, 'SampleCount': samples},
                     'cpu_artifact': has_host, 'artifact_mask': mask, 'layouts': layouts,
                     'group': compiled_group or group, 'launch': launch, 'work_items': operation.get('work_items', 0)})
        for field in ('accumulation', 'tone_mapping', 'denoising', 'antialiasing'):
            if field in operation:
                fused[operation[field]['id']] = rows[-1]
    snapshot.verify()
    result = {'plan': plan, 'view': list(view), 'host': host, 'sources': sources,
              'configuration': {'CanRunOnCpu': True, 'TargetMask': _target_mask(targets)},
              'cpu_generation': admitted.get('generation'), 'gpu_generation': expected_gpu_generation if gpu else None,
              'passes': rows}
    return {**result, 'identity': build.identity(result)}


def executor_header(description):
    """Emit numeric C++ inputs only. The ordered plan retains node IDs and dependencies for diagnostics."""
    def literal(value):
        return str(value).lower()

    def requirements(values):
        return '{' + ', '.join(f'.{key} = {literal(value)}' for key, value in values.items()) + '}'

    build.require(description['identity'] == build.identity({key: value for key, value in description.items()
                                                             if key != 'identity'}),
                  'Stale', 'executor plan', 'requirements changed. Describe the graph again before emitting a header')
    count = len(description['passes'])
    build.require(0 < count <= graph.MAX_PASSES, 'Capacity', 'passes', 'select a bounded, nonempty graph')
    lines = ['#pragma once', '#include <ludus/foundation/containers/static_array.hpp>',
             '#include <ludus/graphics/renderer/graph_executors.hpp>',
             'namespace ludus::graphics::renderer::selected_graph {',
             f'inline constexpr foundation::usize PASS_COUNT = {count};',
             'inline constexpr foundation::StaticArray<GraphPassRequirements, PASS_COUNT> PASSES{{']
    for row in description['passes']:
        group = ', '.join(map(str, row['group']))
        launch = ', '.join(map(str, row['launch']))
        layouts = ', '.join(requirements(layout) for layout in row['layouts'])
        lines.append('    {' + requirements(row['requirements']) + ', GraphOperation::' + row['operation'] +
                     ', ' + literal(row['cpu_artifact']) + ', ' + str(row['artifact_mask']) + ', {' + group + '}, {' +
                     launch + '}, ' + str(row['work_items']) + ', {{' + layouts + '}}},')
    digest = ', '.join(map(str, bytes.fromhex(description['identity'])))
    lines.extend(['}};', 'inline constexpr GraphExecutorPlan PLAN{ {{' + digest + '}}, ' +
                  requirements(description['configuration']) + ', PASSES };', '}', ''])
    return '\n'.join(lines)
