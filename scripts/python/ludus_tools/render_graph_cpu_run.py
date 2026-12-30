"""Lower a trusted, selected CPU package to the installed renderer's frame API."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from . import render_graph_cpu as cpu
from . import render_graph_controls as controls
from . import render_graph_scene as scene_bundle
from . import render_graph as graph
from .errors import ToolingError


FORMATS = {'RGBA8Unorm': ('Rgba8Unorm', 4), 'RGBA16Float': ('Rgba16Float', 8),
           'RGBA32Float': ('Rgba32Float', 16), 'Depth32Float': ('Depth32Float', 4)}
MAX_CAPTURE_BYTES = 1 << 32
MAX_FRAMES = 4096


def _require(condition, node, message):
    if not condition:
        raise ToolingError('RenderGraphCpuExecution', f'CPU / {node}: {message}')


def _resource(name, resource, view):
    _require(not resource.get('imported'), name, 'supply imported data through the SDK before running this graph')
    _require(resource.get('samples') == 1 and resource.get('format') in (*FORMATS, 'Bytes'), name,
             'choose a single-sampled RGBA or Depth32Float target or a graph Buffer')
    width, height = graph.resolve_resource_extent(resource, view)
    if 'view_scale' in resource:
        _require(max(width, height) <= graph.MAX_TARGET_EXTENT, name, 'reduce the view size or RenderSize scale')
    if resource['format'] == 'Bytes':
        size = graph.resolved_buffer_bytes(resource, width, height)
        _require(0 < size <= cpu.host_profile()['max_storage_bytes'], name, 'reduce the graph Buffer capacity')
        return {'buffer_bytes': size}
    return {'width': width, 'height': height, 'format': resource['format']}


def select_frame(plan, width, height):
    """Validate versions before folding the shader-owned mean and display curve into their producer."""
    _require(plan.get('target') == 'cpu' and 'roots' in plan and 'resources' in plan, 'plan',
             'rebuild the selected CPU package with the current SDK')
    _require(0 < width <= graph.MAX_TARGET_EXTENT and 0 < height <= graph.MAX_TARGET_EXTENT,
             'view', f'select dimensions in 1..{graph.MAX_TARGET_EXTENT}')
    resources = {name: _resource(name, value, (width, height)) for name, value in plan['resources'].items()}
    indices = {name: index for index, name in enumerate(resources)}
    versions = dict.fromkeys(resources, 0)
    producers = {}
    ordered = []
    seen = set()
    fused = {}
    program_indices = {program['id']: index for index, program in enumerate(plan['programs'])}
    for item in plan['passes']:
        node, kind = item['node'], item['kind']
        dependencies = item['dependencies']
        _require(node not in seen and set(dependencies) <= seen, node,
                 'dependency order is invalid. Rebuild the graph from its source')
        seen.add(node)
        _require(kind in ('Raster', 'RayTracing', 'Export', 'Accumulate', 'ToneMap'), node,
                 f'{kind} is unavailable for headless CPU capture. Use an offscreen Export or a capable device')
        _require(not any(item.get(field) for field in ('buffers', 'storage_texture', 'storage_textures',
                                                       'sampled_textures', 'external_inputs')), node,
                 'this binding profile is unavailable. Use graph Buffers or the visibility texture pair')

        def read(use):
            name = use['resource']
            _require(name in versions and versions[name] == use['input_version'] and
                     (name not in producers or producers[name] in dependencies), node,
                     f'{name} has no matching producer version. Reconnect its current output')
            return indices[name]

        def write(use):
            name = use['resource']
            _require(use['output_version'] == versions[name] + 1, node, f'rebuild stale writer of {name}')
            versions[name] += 1
            producers[name] = node

        operation = {'node': node, 'kind': kind, 'bindings': []}
        if kind == 'Export':
            read({'resource': item['resource'], 'input_version': item['version']})
            continue
        if kind == 'RayTracing':
            ray = item['ray']
            mask = ray['scene_data']
            geometry = 1 << scene_bundle.PARTS.index('geometry')
            _require(type(mask) is int and mask & geometry and not mask & ~scene_bundle.ALL_DATA,
                     node, 'connect Geometry and only supported Scene members')
            operation.update(kernel=program_indices[ray['kernel']], ray=ray,
                             neutral=item.get('tone_mapping', {}).get('curve') == 'PbrNeutral')
            for key, symbol in (('visibility', 'GraphVisibility'), ('visibility_depth', 'GraphVisibilityDepth')):
                if key in item:
                    operation['bindings'].append((symbol, read(item[key]), False))
            for use in ray['buffers']:
                slot = use['slot']
                _require(slot in (0, 1), node, 'choose a supported graph Buffer slot')
                writable = use['output_version'] is not None
                operation['bindings'].append((f'LudusPrivateGraphBuffer{slot}', read(use), writable))
                if writable:
                    write(use)
            for field, builtin in (('accumulation', 'Accumulate'), ('tone_mapping', 'ToneMap')):
                if field in item:
                    fused[item[field]['id']] = builtin
        elif kind == 'Raster':
            _require('raster' in item and len(item['raster']['recipes']) == 1 and len(item['programs']) == 2,
                     node, 'select one RendererStatic raster recipe')
            operation.update(recipe=item['raster']['recipes'][0],
                             stages=[program_indices[name] for name in item['programs']])
        else:
            _require(fused.pop(node, None) == kind, node, f'connect {kind} to a scene compute color output')

        for aspect, use in item.get('attachments', {}).items():
            operation[aspect] = read(use)
            operation[aspect + '_load'] = use['load'] == 'Load'
            write(use)
        if kind in ('RayTracing', 'Raster'):
            ordered.append(operation)
    _require(not fused and ordered, 'configuration', 'rebuild the complete graph including its display operations')
    outputs = []
    for root in plan['roots']:
        name = root['resource']
        _require(root['kind'] == 'Export' and name in producers and root['version'] == versions[name],
                 root['id'], 'connect an offscreen Export to the last written version')
        resource = resources[name]
        _require('format' in resource, root['id'], 'read graph Buffers through the SDK and export a texture')
        resource['exported'] = True
        outputs.append({'id': root['id'], 'index': indices[name], 'file': f'output{len(outputs)}.raw',
                        'bytes': resource['width'] * resource['height'] * FORMATS[resource['format']][1],
                        'format': resource['format'], 'width': resource['width'], 'height': resource['height']})
    _require(outputs, 'configuration', 'add an offscreen Export')
    return list(resources.values()), ordered, outputs


def _boolean(value):
    return 'true' if value else 'false'


def _raster_fields(node, recipe):
    values = []
    for key, enum, options in (
        ('cull', 'CpuCullMode', ('None', 'Back', 'Front')),
        ('front', 'CpuFrontFace', ('CounterClockwise', 'Clockwise')),
        ('depth_compare', 'CpuDepthCompare', ('Never', 'Less', 'LessEqual', 'Equal', 'Greater', 'GreaterEqual', 'Always')),
        ('blend', 'CpuBlendMode', ('Opaque', 'Premultiplied')),
    ):
        _require(recipe[key] in options, node, f'select a supported {key} from {options}')
        values.append((key, enum, options.index(recipe[key])))
    return values


def _raster_state(node, recipe):
    values = [f'{enum}::{recipe[key]}' for key, enum, _ in _raster_fields(node, recipe)]
    return '{' + ', '.join(values + [_boolean(recipe['depth_write'])]) + '}'


def _admit_fresh_package(package):
    """Use a one-run trust root only for output freshly compiled from explicitly reviewed source."""
    key = os.urandom(32)
    cpu.sign_cpu_package(package, key_id='capture', signing_key=key)
    return cpu.admit_cpu_package(package, host=cpu.host_profile(),
                                 trust_policy={'mode': 'authenticated', 'trusted_keys': {'capture': key}})


def _stage_kernels(work, package, plan, admitted):
    for index, program in enumerate(plan['programs']):
        key = program['key']
        stage = admitted['programs'][key]
        source = package / 'programs' / key
        _require(stage['entry'] in ('rgEntry', 'EvaluateStage'), program['id'], 'rebuild the checked shader wrapper')
        library = f'stage{index}' + cpu.library_suffix(cpu.host_profile()['os'])
        shutil.copyfile(source / stage['artifact'], work / library)
        layout = (source / 'layout.bin').read_bytes()
        yield library, stage['entry'], layout


def prepare_editor_frame(manifest, output, *, width, height, trust_source, execution=None, **options):
    """Return the same selected operations as the CLI to the native Editor's private worker."""
    _require(trust_source is True, 'trust', 'review the source and confirm native execution before running')
    policy = controls.read_controls(execution)
    work = Path(output)
    _require(not work.exists() and not work.is_symlink(), work, 'choose a fresh private build directory')
    work.mkdir()
    report = cpu.build_cpu_package(manifest, work / 'build', bounds_checks=True, **options)
    package = Path(report['package'])
    plan = cpu.verify_cpu_package(package)
    resources, operations, outputs = select_frame(plan, width, height)
    # Retain final named intermediate textures as well as Export roots for paused pixel reads.
    for name, item in zip(plan['resources'], resources):
        item['name'] = name
    for operation in operations:
        if 'recipe' in operation:
            recipe = operation.pop('recipe')
            operation['raster'] = {key: index for key, _, index in _raster_fields(operation['node'], recipe)}
            operation['raster']['depth_write'] = recipe['depth_write']
    admitted = _admit_fresh_package(package)
    stages = []
    for library, entry, layout in _stage_kernels(work, package, plan, admitted):
        (work / (library + '.layout')).write_bytes(layout)
        stages.append({'library': library, 'entry': entry})
    frame = {'resources': resources, 'operations': operations, 'outputs': outputs, 'stages': stages}
    if policy:
        frame['execution'] = controls.capture_request(policy, plan, (width, height), options['helper'])
    return frame


def _emit(work, package, plan, admitted, selection, frames, reset_at, request, validate_only):
    """Generate only numeric tables, fixed enum/symbol names and layout bytes. Never emit user identifiers."""
    resources, operations, outputs = selection
    lines = [f'constexpr uint32 FRAME_COUNT = {frames};', f'constexpr uint32 RESET_AT = {reset_at or 0};',
             f'constexpr usize KERNEL_COUNT = {len(plan["programs"])};',
             f'constexpr usize OPERATION_COUNT = {len(operations)};']
    data = json.dumps(request, separators=(',', ':')).encode('utf-8') if request else b''
    lines.append(f'constexpr bool VALIDATE_ONLY = {_boolean(validate_only)};')
    lines.append(f'constexpr usize REQUEST_SIZE = {len(data)};')
    lines.append('constexpr uint8 REQUEST[] = {')
    for offset in range(0, len(data), 64):
        lines.append(','.join(map(str, data[offset:offset + 64])) + ',')
    lines.append('0};')
    stages = []
    for index, (library, entry, layout) in enumerate(_stage_kernels(work, package, plan, admitted)):
        lines.append(f'constexpr uint8 LAYOUT{index}[] = {{' + ','.join(map(str, layout)) + '};')
        stages.append(f'{{"./{library}", "{entry}", LAYOUT{index}}}')
    lines.append('constexpr Stage STAGES[] = {' + ','.join(stages) + '};')
    lines.append('constexpr CpuGraphResource RESOURCES[] = {')
    for item in resources:
        if 'buffer_bytes' in item:
            lines.append('{.BufferBytes = %d, .Initial = {}},' % item['buffer_bytes'])
        else:
            lines.append('{.Texture = {CpuTextureFormat::%s, %d, %d}, .IsExported = %s, .Initial = {}},' %
                         (FORMATS[item['format']][0], item['width'], item['height'], _boolean(item.get('exported'))))
    lines.append('};')
    lines.append('constexpr Output OUTPUTS[] = {')
    for output in outputs:
        lines.append('{%d, %d, "%s"},' % (output['index'], output['bytes'], output['file']))
    lines.append('};')
    lines.append('void Bind(const CpuKernel* kernels, CpuGraphOperation* outOperations) noexcept {')
    for index, op in enumerate(operations):
        prefix = f'outOperations[{index}]'
        for aspect in ('color', 'depth'):
            if aspect in op:
                lines.append(f'{prefix}.{aspect.title()} = {op[aspect]};')
                lines.append(f'{prefix}.ShouldLoad{aspect.title()} = {_boolean(op[aspect + "_load"])};')
        if op['kind'] == 'Raster':
            vertex, fragment = op['stages']
            lines.extend([f'{prefix}.VertexOrNull = &kernels[{vertex}];',
                          f'{prefix}.FragmentOrNull = &kernels[{fragment}];',
                          f'{prefix}.Raster = {_raster_state(op["node"], op["recipe"])};'])
        else:
            ray = op['ray']
            lines.extend([f'{prefix}.ComputeOrNull = &kernels[{op["kernel"]}];',
                          f'{prefix}.SceneData = {ray["scene_data"]};',
                          f'{prefix}.Launch.Program = {ray["program"]};',
                          f'{prefix}.Launch.WorkItemCount = {ray["launch"].get("work_items", 0)};',
                          f'{prefix}.Launch.AccumulationSamples = {ray["accumulation_samples"]};',
                          f'{prefix}.Launch.ToneMappingExposure = {ray["tone_mapping_exposure"]!r}F;',
                          f'{prefix}.Launch.ShouldUsePbrNeutral = {_boolean(op["neutral"])};'])
            if op['bindings']:
                lines.append(f'static constexpr CpuGraphBinding BINDINGS{index}[] = {{')
                for name, resource, writable in op['bindings']:
                    lines.append(f'{{"{name}", {resource}, {_boolean(writable)}}},')
                lines.extend(['};', f'{prefix}.Bindings = BINDINGS{index};'])
    lines.append('}')
    (work / 'capture.hpp').write_text('\n'.join(lines), encoding='utf-8')


def _command(command, work):
    try:
        result = subprocess.run(command, cwd=work, stderr=subprocess.STDOUT, stdout=subprocess.PIPE, text=True)
    except OSError as error:
        raise ToolingError('RenderGraphCpuExecution', f'Check the native SDK and tools: {error}') from error
    _require(result.returncode == 0, command[0], f'failed ({result.returncode}). Check the selected SDK, '
             f'graph bindings and storage limits. {result.stdout[-3000:]}')


def run_graph(manifest, output, *, executor, sdk, compiler, configuration='Default', frames=1,
              width=640, height=480, trust_source=False, reset_at=None, execution=None, validate_only=False):
    """Build from trusted source in a new private tree. Never authorize a project-supplied artifact cache."""
    _require((executor == 'cpu' and execution is None) or (executor is None and execution is not None),
             'executor', 'explicitly select cpu or an execution request')
    policy = controls.read_controls(execution)
    if validate_only and policy is None:
        policy = controls.single_cpu()
    _require(trust_source is True, 'trust', 'review the source before allowing native code with --trust-source')
    _require(type(frames) is int and 1 <= frames <= MAX_FRAMES and
             (reset_at is None or type(reset_at) is int and 1 <= reset_at <= frames),
             'frames', f'select 1..{MAX_FRAMES} frames and a reset within the run')
    sdk = Path(sdk).resolve()
    tools = sdk / 'lib/cmake/Ludus'
    host = tools / 'render_graph/cpu_host'
    _require((host / 'main.cpp').is_file(), sdk, 'install a native SDK with the CPU capture host')
    output = Path(output).absolute()
    _require(not output.exists() and not output.is_symlink(), output, 'choose a new capture directory')
    try:
        return _capture(manifest, output, tools, host, sdk, compiler, configuration, frames, width, height, reset_at, policy, validate_only)
    except OSError as error:
        raise ToolingError('RenderGraphCpuExecution', f'Cannot write CPU capture. Check paths and storage: {error}') from error


def _configure_command(host, tools, *, build='.', os_name=os.name, find=shutil.which):
    """Configure a consumer of the installed SDK with the compiler family of the SDK's libraries."""
    command = ['cmake', '-G', 'Ninja', '-S', str(host), '-B', build, f'-DLudus_DIR={tools}',
               '-DCMAKE_BUILD_TYPE=RelWithDebInfo']
    if os_name == 'nt':
        # With Ninja, CMake can pick a MinGW c++ from PATH, which cannot link the SDK's MSVC libraries.
        _require(find('cl'), 'compiler',
                 'cl.exe is not on PATH. Run this command from an x64 Native Tools Command Prompt for Visual Studio')
        command.append('-DCMAKE_CXX_COMPILER=cl.exe')
    return command


def _capture(manifest, output, tools, host, sdk, compiler, configuration, frames, width, height, reset_at, policy, validate_only):
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.cpu-build-') as temporary:
        work = Path(temporary)
        report = cpu.build_cpu_package(manifest, work / 'build', helper=tools / 'shaders', compiler=compiler,
                                       configuration=configuration, bounds_checks=True,
                                       luslc=sdk / 'bin' / ('luslc.exe' if os.name == 'nt' else 'luslc'))
        package = Path(report['package'])
        plan = cpu.verify_cpu_package(package)
        selection = select_frame(plan, width, height)
        _, operations, outputs = selection
        _require(frames * sum(item['bytes'] for item in outputs) <= MAX_CAPTURE_BYTES,
                 'capture', 'reduce the frame count or view size to keep raw outputs within 4 GiB')
        # Only the artifacts just compiled from explicitly trusted source cross into this one child process.
        admitted = _admit_fresh_package(package)
        request = controls.capture_request(policy, plan, (width, height), tools / 'shaders')
        _emit(work, package, plan, admitted, selection, frames, reset_at, request, validate_only)
        _command(_configure_command(host, tools), work)
        _command(['cmake', '--build', '.', '--target', 'cpu_capture'], work)
        executable = work / ('cpu_capture.exe' if os.name == 'nt' else 'cpu_capture')
        result = {'executor': cpu.CPU_TARGET, 'configuration': configuration, 'frames': frames, 'reset_at': reset_at,
                  'passes': [{'node': op['node'], 'dependencies': op['dependencies']} for op in plan['passes']],
                  'traversals': [op['ray']['traversal'] for op in operations if 'ray' in op], 'outputs': outputs}
        with tempfile.TemporaryDirectory(dir=output.parent, prefix='.cpu-output-') as staging:
            capture = Path(staging) / 'frames'
            capture.mkdir()
            _command([str(executable)], work)
            if request:
                report = json.loads((work / 'execution.json').read_bytes())
                report['allowed'] = request['allowed']
                (capture / 'execution.json').write_text(json.dumps(report, ensure_ascii=False) + '\n', encoding='utf-8')
                if validate_only:
                    capture.rename(output)
                    return {'validated': True, 'execution': report}
                result['execution'] = report
            for number in range(1, frames + 1):
                (capture / str(number)).mkdir()
            for item in outputs:
                stream = work / item['file']
                _require(stream.is_file() and stream.stat().st_size == frames * item['bytes'], stream,
                         'incomplete export. Check available disk space and retry')
                with stream.open('rb') as source:
                    for number in range(1, frames + 1):
                        with (capture / str(number) / item['file']).open('wb') as destination:
                            remaining = item['bytes']
                            while remaining:
                                chunk = source.read(min(remaining, 1 << 20))
                                _require(chunk, stream, 'truncated export. Rebuild the capture')
                                destination.write(chunk)
                                remaining -= len(chunk)
            (capture / 'capture.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
            capture.rename(output)
        return result
