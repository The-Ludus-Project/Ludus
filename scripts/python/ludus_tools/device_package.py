"""Play on Device preparation: cook a frozen World view and a project render graph for a device target.

One job serves the Editor and the CLI (`ludus device prepare`). It freezes the applied World, the
viewport camera, the project graph with its configuration and Graph settings, and the exact source
and artifact revisions. It reuses the Editor's World extraction and SceneCook (`ludus_editor
--capture-device-world`), the RG1 graph and shader build, the RG3 runtime cook and the pinned
shader chain. For iPadOS it compiles each Metal stage with the platform's own Metal compiler; for
Android the runtime generation already carries the SPIR-V the device loads, so it admits each module's
version and capabilities against what the player's Vulkan device enables.
It never selects Engine Raster or any other renderer in place of the project graph. A project with
saved graph bindings must admit the root and configuration for the World (render_graph_binding_cook).

Publication follows the RG1 build tree contract (see docs/architecture/playable-world-workflow.md,
"Play on Device"): each verified demo is an immutable generation named by its manifest identity, and
`current.json`, written last, names it and the previous good generation. A failure, a stale input or
a cancellation leaves both in place. `verify_package` checks a moved generation without project
files, caches or tools.
"""
from __future__ import annotations

from pathlib import Path
import hashlib
import math
import os
import shutil
import struct
import subprocess
import tempfile

from . import render_graph_binding_cook as bound
from . import render_graph_build as build
from . import render_graph_execution as execution
from . import render_graph_reload as reload
from .buildlock import BuildTreeLock
from .errors import ToolingError

FORMAT = 'LudusDeviceDemo'
VERSION = 1
TREE_FORMAT = 'LudusDeviceDemoTree'
MANIFEST = 'demo.json'
POINTER = 'current.json'
GENERATIONS = 'generations'
BUILD_TREE = 'graph-build'
STAGING_PREFIX = '.demo-'
WORLD_SCENE = 'world/scene.luscn'
GRAPH_RUNTIME = 'graph/runtime.lurgrt'
SHADER_DIRECTORY = 'shaders'
# Targets admitted by this job. Each names the RG1 profile it cooks, the device compiler and the
# operations it can run. Other targets need their own player and evidence first (see the mobile plan).
TARGETS = {
    'ipados-metal': {
        'platform': 'iPadOS',
        'backend': 'Metal',
        'profile': 'metal',
        'sdk': 'iphoneos',
        # The language version the Metal RHI requests for raster shaders (MTLLanguageVersion2_3 in rhi_metal.mm).
        'language': 'ios-metal2.3',
        # iPadOS 17 runs on every iPad with an Apple GPU that the first acceptance device class covers.
        'minimum_os': '17.0',
        'operations': ('Raster',),
        'stages': ('vertex', 'fragment'),
    },
    'android-vulkan': {
        'platform': 'Android',
        'backend': 'Vulkan',
        'profile': 'spirv',
        # The shader profile of RG1 raster stages (spirv_1_3, validated for vulkan1.1 in compile_graph_stage.py).
        'language': 'vulkan1.1-spirv1.3',
        # minSdk 29 of the Android player (apps/device_player/android/build.gradle) is Android 10.
        'minimum_os': '10.0',
        'operations': ('Raster',),
        'stages': ('vertex', 'fragment'),
    },
}
# Thanks to Khronos Group, "SPIR-V Specification", 2.3 "Physical Layout of a SPIR-V Module" and 3.31 "Capability",
# https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html, for the header and instruction encoding read here.
SPIRV_MAGIC = 0x07230203
SPIRV_HEADER_WORDS = 5
SPIRV_MAX_VERSION = 0x00010300
SPIRV_OP_EXTENSION = 10
SPIRV_OP_MEMORY_MODEL = 14
SPIRV_OP_CAPABILITY = 17
# Capabilities that need no Vulkan feature, or one the RHI enables wherever the driver has it (rhi_vulkan.cpp).
# Anything else would make pipeline creation fail on the device, far from the shader that asked for it.
SPIRV_CAPABILITIES = {0: 'Matrix', 1: 'Shader', 29: 'SampledImageArrayDynamicIndexing', 40: 'InputAttachment',
                      43: 'Sampled1D', 44: 'Image1D', 46: 'SampledBuffer', 47: 'ImageBuffer', 50: 'ImageQuery',
                      51: 'DerivativeControl'}
# Names for the message about a refused capability; others are reported by number.
REFUSED_SPIRV_CAPABILITIES = {
    2: 'Geometry', 3: 'Tessellation', 9: 'Float16', 10: 'Float64', 11: 'Int64', 12: 'Int64Atomics', 22: 'Int16',
    25: 'ImageGatherExtended', 32: 'ClipDistance', 33: 'CullDistance', 35: 'SampleRateShading', 39: 'Int8',
    45: 'SampledCubeArray', 49: 'StorageImageExtendedFormats', 55: 'StorageImageReadWithoutFormat',
    56: 'StorageImageWriteWithoutFormat', 61: 'GroupNonUniform', 4427: 'DrawParameters', 4472: 'RayQueryKHR',
    5284: 'FragmentBarycentricKHR', 5301: 'ShaderNonUniform', 5302: 'RuntimeDescriptorArray',
    5307: 'SampledImageArrayNonUniformIndexing', 5347: 'PhysicalStorageBufferAddresses',
    5379: 'DemoteToHelperInvocation'}
# SPIR-V extensions core in Vulkan 1.1, so they need nothing from the device.
SPIRV_EXTENSIONS = frozenset(('SPV_KHR_storage_buffer_storage_class', 'SPV_KHR_multiview', 'SPV_KHR_device_group',
                              'SPV_KHR_shader_draw_parameters', 'SPV_KHR_16bit_storage',
                              'SPV_KHR_variable_pointers'))
# The repair for each operation kind the first device player cannot run yet.
UNSUPPORTED_OPERATIONS = {
    'RayTracing': 'Ray tracing and compute passes need their own device evidence before Play on Device admits '
                  'them. Select a raster configuration for the demo.',
    'Upscale': 'Upscaling needs its own device evidence before Play on Device admits it. Disable the Upscale '
               'node for the demo configuration.',
}
# Inputs read from the capture and the request. The World manifest lists material slots and artifacts.
MAX_REQUEST_BYTES = 64 * 1024
MAX_WORLD_MANIFEST_BYTES = 1024 * 1024
# A saved World document: WorldDocument::MAX_BYTES, MAX_WORLD_ENTITIES (1024 imported objects + 128 authored
# entities, scene_format/playable_world.h) x MAX_ENTITY_BYTES (4096).
MAX_WORLD_BYTES = (1024 + 128) * 4096
# The composed scene the Editor assembles for a World (MAX_ASSEMBLED_BUNDLE_BYTES in scene_format/limits.h).
MAX_SCENE_BYTES = 576 * 1024 * 1024
# A cooked runtime generation (MAX_PACKAGE_BYTES in render_graph_format/runtime_package.h).
MAX_RUNTIME_BYTES = 16 * 1024 * 1024
# One compiled device library. A stage's source is at most build.MAX_ARTIFACT_BYTES of MSL.
MAX_LIBRARY_BYTES = 8 * 1024 * 1024
# Distinct device libraries: at most one per RG1 stage artifact (render_graph_build.LIMITS).
MAX_LIBRARIES = build.LIMITS['artifacts']
MAX_PAYLOADS = build.MAX_PACKAGE_FILES
MAX_PAYLOAD_BYTES = MAX_SCENE_BYTES + MAX_RUNTIME_BYTES + MAX_LIBRARIES * MAX_LIBRARY_BYTES
# Bytes hashed per read when verifying a payload.
HASH_CHUNK_BYTES = 1024 * 1024
MAX_MANIFEST_BYTES = 4 * 1024 * 1024
# Members of one JSON object in the player's reader (FoundationParsing, MAX_JSON_OBJECT_MEMBERS).
MAX_GRAPH_SOURCES = 256
MAX_COORDINATE = 1.0e7
# Bounds of a captured drawable, in pixels, for the camera aspect policy.
MAX_DRAWABLE_EXTENT = 16384
HEX = frozenset('0123456789abcdef')


def fail(code, message, *, location=None):
    raise ToolingError('DeviceDemo' + code, message[:4096], location=location)


def require(condition, code, message, *, location=None):
    if not condition:
        fail(code, message, location=location)


def checkpoint(cancel):
    require(not (cancel and cancel()), 'Cancelled', 'Play on Device preparation was cancelled. The previous demo '
            'package is unchanged.')


def is_digest(value):
    return type(value) is str and len(value) == 64 and set(value) <= HEX


def read_bounded(path, limit, what):
    try:
        with Path(path).open('rb') as stream:
            data = stream.read(limit + 1)
    except OSError as error:
        fail('Source', f'Cannot read the {what} at {path}: {error.strerror or error}. Restore it and prepare again.')
    require(len(data) <= limit, 'Capacity', f'The {what} at {path} exceeds {limit} bytes.')
    return data


def read_json(path, limit, what):
    data = read_bounded(path, limit, what)
    try:
        return build.document(data, what)
    except ToolingError as error:
        fail('Source', f'The {what} at {path} is not valid JSON: {error.message} Restore it and prepare again.')


def project_relative(root, relative, what):
    """Resolve a project-relative input; links and paths outside the project are refused."""
    require(type(relative) is str and relative != '' and not Path(relative).is_absolute() and
            '..' not in Path(relative).parts, 'Source', f'Name the {what} by a path inside the project: {relative}')
    path = root / relative
    require(path.resolve().is_relative_to(root), 'Source', f'The {what} {relative} leaves the project.')
    require(not path.is_symlink(), 'Source', f'The {what} {relative} is a link; replace it with the file.')
    require(path.is_file(), 'Source', f'The {what} {relative} is missing. Restore it, or choose another, and '
            'prepare again.', location={'source': relative})
    return path


def validate_camera(camera):
    """The captured view: position, target and up in world units, vertical field of view in radians,
    and the drawable size whose aspect the device fits inside its own drawable."""
    build.keys(camera, ('eye', 'target', 'up', 'fov', 'width', 'height'), 'camera')
    vectors = []
    for name in ('eye', 'target', 'up'):
        value = camera[name]
        require(type(value) is list and len(value) == 3 and
                all(type(x) in (int, float) and abs(x) <= MAX_COORDINATE and x == x for x in value),
                'Source', f'The camera {name} must be three finite coordinates.')
        vectors.append([float(x) for x in value])
    forward = [t - e for t, e in zip(vectors[1], vectors[0])]
    up = vectors[2]
    cross = [forward[1] * up[2] - forward[2] * up[1], forward[2] * up[0] - forward[0] * up[2],
             forward[0] * up[1] - forward[1] * up[0]]
    require(sum(x * x for x in forward) > 1e-12 and sum(x * x for x in cross) > 1e-12, 'Source',
            'The camera view is degenerate. Move the viewport camera away from its target and prepare again.')
    fov = camera['fov']
    require(type(fov) in (int, float) and 0 < fov < math.pi, 'Source',
            'Switch the viewport to Perspective: the camera needs a vertical field of view in (0, pi) radians.')
    for name in ('width', 'height'):
        require(type(camera[name]) is int and 0 < camera[name] <= MAX_DRAWABLE_EXTENT, 'Source',
                f'The captured drawable {name} must be 1 to {MAX_DRAWABLE_EXTENT} pixels.')
    return {'eye': vectors[0], 'target': vectors[1], 'up': up, 'vertical_fov': float(fov), 'projection': 'perspective',
            'drawable': [camera['width'], camera['height']], 'aspect': camera['width'] / camera['height'],
            'aspect_policy': 'fit'}


def digest_file(path, limit, what):
    """SHA-256 and size of a file of at most limit bytes, read in bounded chunks."""
    hasher, size = hashlib.sha256(), 0
    try:
        with Path(path).open('rb') as stream:
            while chunk := stream.read(HASH_CHUNK_BYTES):
                size += len(chunk)
                require(size <= limit, 'Capacity', f'The {what} at {path} exceeds {limit} bytes.')
                hasher.update(chunk)
    except OSError as error:
        fail('Source', f'Cannot read the {what} at {path}: {error.strerror or error}. Restore it and prepare again.')
    return hasher.hexdigest(), size


# --- World capture -----------------------------------------------------------


def capture_world(*, editor, root, world, camera_path, applied_world, destination, cancel):
    """Run the Editor's headless World capture into destination; return the parsed capture manifest."""
    require(editor is not None and Path(editor).is_absolute() and Path(editor).is_file() and
            os.access(editor, os.X_OK), 'Tools', 'Open Play on Device from an installed Ludus Editor, or pass its '
            'absolute executable path with --editor.')
    command = [str(editor), '--capture-device-world', str(root), world, str(camera_path), str(destination)]
    if applied_world is not None:
        command.append(str(applied_world))
    checkpoint(cancel)
    environment = {**os.environ, 'QT_QPA_PLATFORM': os.environ.get('QT_QPA_PLATFORM', 'offscreen')}
    process = subprocess.Popen(command, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment)
    try:
        while True:
            try:
                output, errors = process.communicate(timeout=0.2)
                break
            except subprocess.TimeoutExpired:
                if cancel and cancel():
                    process.kill()
                    process.communicate()
                    checkpoint(cancel)
    except BaseException:
        process.kill()
        process.communicate()
        raise
    message = errors.decode('utf-8', 'replace').strip()[-2048:]
    require(process.returncode == 0, 'World', (message or 'The World capture failed.') +
            ' Repair the World in the Editor and prepare again.', location={'source': world})
    return read_json(Path(destination) / 'world.json', MAX_WORLD_MANIFEST_BYTES, 'World capture manifest')


# Every field of the Editor's capture. apps/editor/tests/device_world_capture_tests.cpp holds the Editor to this list.
WORLD_CAPTURE_FIELDS = ('version', 'world', 'worldSha256', 'savedWorldSha256', 'savedFileSha256', 'sceneSha256',
                        'camera', 'artifacts', 'materialSlots', 'objects', 'meshes', 'textures', 'lights', 'foliage')


def validate_world_capture(capture, world, scene):
    build.keys(capture, WORLD_CAPTURE_FIELDS, 'World capture manifest')
    require(capture['version'] == 1 and capture['world'] == world and is_digest(capture['worldSha256']) and
            is_digest(capture['sceneSha256']) and is_digest(capture['savedWorldSha256']) and
            is_digest(capture['savedFileSha256']),
            'World', 'The World capture manifest does not describe this World. Rebuild the Editor and prepare again.')
    scene_digest, scene_bytes = digest_file(scene, MAX_SCENE_BYTES, 'captured World scene')
    require(scene_digest == capture['sceneSha256'], 'World', 'The captured World scene does not match its manifest.')
    artifacts = capture['artifacts']
    require(type(artifacts) is list and all(type(a) is dict and set(a) == {'id', 'key'} for a in artifacts),
            'World', 'The World capture lists malformed cooked artifacts.')
    return scene_digest, scene_bytes


# --- Graph build and target admission --------------------------------------


def build_graph(*, manifest, root, output, runtime, configuration, cancel, tools):
    """Build the RG1 package, cook its RG3 runtime generation into runtime and summarize both."""
    report = build.build_package(manifest, output, root=root, cancel=cancel, **tools)
    checkpoint(cancel)
    cooked = execution.cook_runtime(report['package'], runtime, configuration=configuration)
    generation = Path(report['package'])
    package = build.verify_package(generation)
    contents = execution._runtime_contents(generation, configuration)
    programs = package['source_map']['programs']
    stages = [{'program': program, 'stage': stage, 'profile': profile, 'entry': artifact['entry'],
               'source': artifact['bytes'], 'source_file': programs.get(program, {}).get('source', '')}
              for (program, stage, profile), artifact in sorted(contents['artifacts'].items(),
                                                                 key=lambda item: item[1]['ordinal'])]
    plan = contents['plan']
    exports_color = any(output['kind'] == 'Export' and plan['resources'][output['resource']]['type'] == 'ColorTexture'
                        for output in plan['roots'])
    return {'generation': generation.name, 'provenance': package['provenance'], 'tools': package['tools'],
            'root_graph': package['source_map']['root_graph'],
            'operations': [{'node': operation['id'], 'kind': operation['kind']}
                           for operation in execution.runtime_operations(plan)], 'exports_color': exports_color,
            'stages': stages, 'runtime_sha256': cooked['sha256'], 'interface_identity': cooked['interface_identity'],
            'uniform_values': cooked['uniform_values'], 'cache_hits': report.get('cache_hits', 0),
            'cache_misses': report.get('cache_misses', 0)}


def admit_operations(graph, target, configuration):
    """Reject an operation the target cannot run, or a graph without an image to show, naming the repair."""
    settings = TARGETS[target]
    for operation in graph['operations']:
        kind = operation['kind']
        if kind in settings['operations']:
            continue
        node = str(operation['node']).split('/')[0]
        repair = UNSUPPORTED_OPERATIONS.get(kind, 'Select a configuration the target supports.')
        fail('Unsupported', f'{graph["root_graph"]}#{configuration}: node {node} is a {kind} pass, which '
             f'{settings["platform"]} {settings["backend"]} cannot run in Play on Device. {repair}',
             location={'source': graph['root_graph'], 'configuration': configuration, 'node': node})
    require(graph['exports_color'], 'Unsupported', f'{graph["root_graph"]}#{configuration} exports no color texture for '
            'the device to show. Connect its final color to an Export node, as the World viewport also requires, and '
            'prepare again.', location={'source': graph['root_graph'], 'configuration': configuration})


def device_stages(graph, target, manifest_label):
    """Stage artifacts of the cooked configuration for the target profile, in runtime order."""
    settings = TARGETS[target]
    stages = [stage for stage in graph['stages'] if stage['profile'] == settings['profile']]
    for stage in stages:
        require(stage['stage'] in settings['stages'], 'Unsupported', f'{stage["program"]} is a {stage["stage"]} '
                f'stage, which {settings["platform"]} Play on Device cannot run yet.',
                location={'source': stage['source_file'] or manifest_label})
    require(stages, 'Unsupported', f'{manifest_label} cooks no {settings["profile"]} stages for this configuration. '
            f'Add "{settings["profile"]}" to its profiles and prepare again.', location={'source': manifest_label})
    return stages


def read_spirv_module(source, label, location):
    """Capabilities and extensions one SPIR-V module declares, and its version word."""
    def damaged(condition):
        require(condition, 'Shader', f'{label} is not a complete SPIR-V module. Prepare the demo again; if this '
                'repeats, repair the shader tools with Project > Repair Project Setup.', location=location)
    damaged(len(source) % 4 == 0 and len(source) >= SPIRV_HEADER_WORDS * 4)
    words = struct.unpack(f'<{len(source) // 4}I', source)
    damaged(words[0] == SPIRV_MAGIC)
    capabilities, extensions, cursor = [], [], SPIRV_HEADER_WORDS
    while cursor < len(words):
        opcode, count = words[cursor] & 0xffff, words[cursor] >> 16
        damaged(count > 0 and cursor + count <= len(words))
        if opcode == SPIRV_OP_MEMORY_MODEL:
            return words[1], capabilities, extensions
        if opcode == SPIRV_OP_CAPABILITY:
            damaged(count == 2)
            capabilities.append(words[cursor + 1])
        elif opcode == SPIRV_OP_EXTENSION:
            text = source[(cursor + 1) * 4:(cursor + count) * 4].split(b'\0', 1)[0]
            extensions.append(text.decode('utf-8', 'replace'))
        cursor += count
    damaged(False)


def admit_spirv_stage(stage, target, configuration, graph):
    """Reject a module the target's Vulkan device cannot load, naming the shader and the repair."""
    settings = TARGETS[target]
    location = {'source': stage['source_file'] or graph['root_graph'], 'configuration': configuration}
    label = f'{location["source"]}: {stage["entry"]} ({stage["stage"]})'
    version, capabilities, extensions = read_spirv_module(stage['source'], label, location)
    where = f'{settings["platform"]} {settings["backend"]}'
    require(version <= SPIRV_MAX_VERSION, 'Unsupported', f'{label} is SPIR-V {version >> 16}.{version >> 8 & 0xff}, '
            f'newer than {where} Play on Device loads ({settings["language"]}). Select a raster configuration '
            'without ray queries and prepare again.', location=location)
    refused = [REFUSED_SPIRV_CAPABILITIES.get(value, f'capability {value}') for value in capabilities
               if value not in SPIRV_CAPABILITIES]
    refused += [value for value in extensions if value not in SPIRV_EXTENSIONS]
    require(not refused, 'Unsupported', f'{label} needs {", ".join(refused[:8])}, which {where} Play on Device does '
            'not enable. Remove that operation from the shader, or select a configuration without it, and prepare '
            'again.', location=location)


def package_spirv_stages(stages, target, configuration, graph):
    """Shader records of an Android demo. The runtime generation holds the modules, so the package adds no file."""
    shaders = []
    for stage in stages:
        admit_spirv_stage(stage, target, configuration, graph)
        shaders.append({'program': stage['program'], 'stage': stage['stage'], 'entry': stage['entry'],
                        'spirv_sha256': build.digest(stage['source'])})
    return shaders


def metal_compiler_identity(target, runner=subprocess.run):
    sdk = TARGETS[target]['sdk']
    try:
        version = runner(['xcrun', '-sdk', sdk, 'metal', '--version'], capture_output=True, timeout=60)
        sdk_version = runner(['xcrun', '-sdk', sdk, '--show-sdk-version'], capture_output=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        version = sdk_version = None
    require(version is not None and version.returncode == 0 and sdk_version.returncode == 0, 'Tools',
            f'Install Xcode with the {TARGETS[target]["platform"]} platform and its Metal toolchain '
            '(Xcode > Settings > Components), then prepare again.')
    return {'compiler': version.stdout.decode('utf-8', 'replace').splitlines()[0].strip()[:256],
            'sdk': sdk + ' ' + sdk_version.stdout.decode('ascii', 'replace').strip()[:32]}


def compile_metal_library(source, entry, target, work, cancel, runner=subprocess.run):
    """Compile one MSL stage to a device Metal library with the platform compiler."""
    checkpoint(cancel)
    settings = TARGETS[target]
    work.mkdir(parents=True, exist_ok=True)
    stage_source = work / 'stage.metal'
    stage_source.write_bytes(source)
    air = work / 'stage.air'
    library = work / 'stage.metallib'
    commands = (['xcrun', '-sdk', settings['sdk'], 'metal', '-std=' + settings['language'],
                 '-mios-version-min=' + settings['minimum_os'], '-c', stage_source.name, '-o', air.name],
                ['xcrun', '-sdk', settings['sdk'], 'metallib', air.name, '-o', library.name])
    for command in commands:
        try:
            result = runner(command, cwd=work, capture_output=True, timeout=600)
        except (OSError, subprocess.TimeoutExpired) as error:
            fail('Tools', f'The {settings["platform"]} Metal compiler did not run: {error}')
        require(result.returncode == 0, 'Shader', f'{entry} does not compile for {settings["platform"]} Metal: ' +
                result.stderr.decode('utf-8', 'replace').strip()[-1536:])
    return read_bounded(library, MAX_LIBRARY_BYTES, 'device Metal library')


def package_metal_stages(stages, target, *, package, work, cancel, metal_compiler, identity):
    """Compile each distinct stage into a device library below package and return the shader records."""
    shaders, libraries = [], {}
    (package / SHADER_DIRECTORY).mkdir()
    for index, stage in enumerate(stages):
        key = build.identity({'target': target, 'compiler': identity, 'stage': stage['stage'],
                              'entry': stage['entry'], 'source': build.digest(stage['source'])})
        if key not in libraries:
            library = metal_compiler(stage['source'], stage['entry'], target, work / f'stage-{index}', cancel)
            relative = f'{SHADER_DIRECTORY}/{key}.metallib'
            (package / relative).write_bytes(library)
            libraries[key] = (relative, build.digest(library))
        relative, library_digest = libraries[key]
        shaders.append({'program': stage['program'], 'stage': stage['stage'], 'entry': stage['entry'],
                        'msl_sha256': build.digest(stage['source']), 'library': relative,
                        'library_sha256': library_digest})
    return shaders


# --- Presented generation and staleness --------------------------------------


def presented_provenance(path):
    """Source provenance of the generation the viewport presented (a generation or build tree)."""
    package = build.verify_package(execution.resolve_generation(Path(path)))
    return package['provenance']


# --- Manifest, verification and publication ----------------------------------


def encode_manifest(value):
    data = build.encoded(value)
    require(len(data) <= MAX_MANIFEST_BYTES, 'Capacity', 'The demo manifest exceeds its byte limit.')
    return data


def verify_package(path, *, expected_identity=None):
    """Verify a demo generation's manifest and its complete payload inventory, without tools or sources.

    Returns the manifest with its identity. The directory may have been moved or renamed; when
    expected_identity is given, the manifest identity must equal it.
    """
    path = Path(path)
    require(path.is_dir() and not path.is_symlink(), 'Package', f'{path} is not a demo package directory.')
    data = read_bounded(path / MANIFEST, MAX_MANIFEST_BYTES, 'demo manifest')
    try:
        manifest = build.document(data, 'demo manifest')
    except ToolingError as error:
        fail('Package', f'The demo manifest is unreadable: {error.message} Prepare the demo again.')
    require(type(manifest) is dict and manifest.get('format') == FORMAT, 'Package',
            f'{path} is not a Play on Device package.')
    require(manifest.get('version') == VERSION, 'Package', f'Demo package version {manifest.get("version")} is not '
            f'supported; this tool reads version {VERSION}. Prepare the demo again.')
    require(manifest.get('target', {}).get('id') in TARGETS, 'Package', 'The demo names an unknown target.')
    identity = build.digest(data)
    require(expected_identity is None or identity == expected_identity, 'Package',
            'The demo manifest does not match its published identity.')
    payloads = manifest.get('payloads')
    require(type(payloads) is list and 0 < len(payloads) <= MAX_PAYLOADS, 'Package',
            'The demo payload inventory is missing or too large.')
    expected, total = {}, 0
    for payload in payloads:
        require(type(payload) is dict and set(payload) == {'path', 'bytes', 'sha256'} and
                type(payload['path']) is str and type(payload['bytes']) is int and 0 <= payload['bytes'] and
                is_digest(payload['sha256']), 'Package', 'A demo payload entry is malformed.')
        relative = Path(payload['path'])
        require(not relative.is_absolute() and '..' not in relative.parts and payload['path'] != MANIFEST and
                payload['path'] not in expected, 'Package', f'Invalid payload path {payload["path"]}.')
        total += payload['bytes']
        require(total <= MAX_PAYLOAD_BYTES, 'Capacity', 'The demo payloads exceed their byte limit.')
        expected[payload['path']] = payload
    actual, visited = set(), 0
    for item in path.rglob('*'):
        visited += 1
        require(visited <= MAX_PAYLOADS * 2, 'Capacity', 'The demo directory holds too many entries.')
        require(not item.is_symlink(), 'Package', f'{item.relative_to(path).as_posix()} is a link; demo packages '
                'contain only files.')
        if item.is_file():
            actual.add(item.relative_to(path).as_posix())
    require(actual == set(expected) | {MANIFEST}, 'Package', 'The demo files differ from its inventory: missing ' +
            ', '.join(sorted(set(expected) - actual)[:8]) + '; unexpected ' +
            ', '.join(sorted(actual - set(expected) - {MANIFEST})[:8]) + '. Prepare the demo again.')
    for relative, payload in expected.items():
        try:
            actual_digest, size = digest_file(path / relative, payload['bytes'], 'demo payload ' + relative)
        except ToolingError:
            actual_digest, size = None, None
        require(size == payload['bytes'] and actual_digest == payload['sha256'], 'Package',
                f'The demo payload {relative} is damaged. Prepare the demo again.')
    try:
        backend = TARGETS[manifest['target']['id']]['backend']
        require(type(manifest['shaders']) is list and manifest['shaders'], 'Package', 'The demo lists no shaders. '
                'Prepare the demo again.')
        for shader in manifest['shaders']:
            digest_name = 'msl_sha256' if backend == 'Metal' else 'spirv_sha256'
            require(is_digest(shader[digest_name]), 'Package', 'The demo shader list is malformed. Prepare the demo '
                    'again.')
        references = [manifest['world']['scene'], manifest['graph']['runtime'],
                      *(shader['library'] for shader in manifest['shaders'] if backend == 'Metal')]
        for name in ('eye', 'target', 'up', 'vertical_fov', 'drawable', 'aspect_policy'):
            require(name in manifest['camera'], 'Package', 'The demo camera is incomplete.')
    except (KeyError, TypeError):
        fail('Package', 'The demo manifest is incomplete. Prepare the demo again.')
    for reference in references:
        require(reference in expected, 'Package', f'The demo manifest names {reference}, which it does not carry.')
    return {**manifest, 'identity': identity}


def read_pointer(output):
    pointer = output / POINTER
    if not pointer.exists():
        return None
    value = read_json(pointer, MAX_REQUEST_BYTES, 'demo publication pointer')
    require(type(value) is dict and value.get('format') == TREE_FORMAT and value.get('version') == VERSION and
            is_digest(value.get('generation')) and (value.get('previous') is None or is_digest(value['previous'])),
            'Package', f'{pointer} is damaged. Move the demo output aside and prepare again.')
    return value


def publish(output, staged, identity, cancel):
    """Move a verified staged generation into place and point current.json at it.

    The previous current generation remains as `previous`; older generations are removed after
    the pointer names the new pair. Nothing is replaced before the new generation is verified.
    """
    generations = output / GENERATIONS
    generations.mkdir(exist_ok=True)
    pointer = read_pointer(output)
    destination = generations / identity
    if destination.exists():
        verify_package(destination, expected_identity=identity)
        shutil.rmtree(staged)
    else:
        os.replace(staged, destination)
    previous = None
    if pointer is not None and pointer['generation'] != identity:
        previous = pointer['generation']
    elif pointer is not None:
        previous = pointer['previous']
    checkpoint(cancel)
    build.atomic(output / POINTER, build.encoded({'format': TREE_FORMAT, 'version': VERSION,
                                                  'generation': identity, 'previous': previous}))
    for generation in generations.iterdir():
        if generation.name not in (identity, previous):
            shutil.rmtree(generation, ignore_errors=True)
    return previous


def remove_stale_staging(output):
    for entry in output.iterdir():
        if entry.name.startswith(STAGING_PREFIX) and entry.is_dir():
            shutil.rmtree(entry, ignore_errors=True)


def prepare(*, root, world, camera, graph, output, configuration='Default', target='ipados-metal',
            applied_world=None, presented_generation=None, editor=None, graph_root=None, tools=None, cancel=None,
            world_capture=None, graph_builder=None, metal_compiler=None, compiler_identity=None):
    """Prepare one Play on Device generation and publish it under output. See the module docstring.

    root: project directory. world: project-relative World. camera: path of the captured camera JSON.
    graph: project-relative RG1 build manifest (.lushader.json); its directory is the graph package root
    unless graph_root names a project-relative one. applied_world: optional frozen World document with
    applied unsaved edits. presented_generation: optional RG1 generation (or build tree) the viewport
    presented; a different source revision is rejected as stale. tools: build_package tool options.
    The remaining callables replace the Editor, graph builder and Metal compiler in tests.
    """
    require(target in TARGETS, 'Unsupported', f'Play on Device prepares {", ".join(sorted(TARGETS))}; '
            f'{target} is not available yet.')
    root = Path(root).resolve()
    require(root.is_dir(), 'Source', f'The project directory {root} is missing.')
    project_relative(root, world, 'World')
    manifest_path = project_relative(root, graph, 'graph build manifest')
    package_root = (root / graph_root).resolve() if graph_root else manifest_path.parent
    require(package_root.is_relative_to(root) and manifest_path.is_relative_to(package_root), 'Source',
            'The graph package root must contain its build manifest inside the project.')
    output = Path(output).absolute()
    require(not output.resolve().is_relative_to(package_root) and not package_root.is_relative_to(output.resolve()),
            'Source', 'Choose a demo output outside the graph package.')
    camera_view = validate_camera(read_json(camera, MAX_REQUEST_BYTES, 'captured camera'))
    graph_label = manifest_path.relative_to(root).as_posix()
    value = read_json(manifest_path, build.MAX_FILE, 'graph build manifest')
    try:
        build.validate_manifest(value)
    except ToolingError as error:
        fail('Source', f'{graph_label}: {error.message}', location={'source': graph_label})
    # The saved graph bindings must admit this root and configuration for the World (WB4).
    binding = bound.admit_root_choice(root, 'world', world, manifest_path, configuration)
    profile = TARGETS[target]['profile']
    require(profile in value['profiles'], 'Unsupported', f'{graph_label} does not build the {profile} profile. Add '
            f'"{profile}" to its profiles and prepare again.', location={'source': graph_label})
    expected_sources = presented_provenance(presented_generation) if presented_generation else None
    world_capture = world_capture or capture_world
    graph_builder = graph_builder or build_graph
    output.mkdir(parents=True, exist_ok=True)
    with BuildTreeLock(output):
        remove_stale_staging(output)
        with tempfile.TemporaryDirectory(prefix=STAGING_PREFIX, dir=output) as staging:
            staging = Path(staging)
            package = staging / 'package'
            (package / 'world').mkdir(parents=True)
            (package / 'graph').mkdir()
            work = staging / 'work'
            work.mkdir()
            sources_before = reload.fingerprint(package_root)
            checkpoint(cancel)
            capture = world_capture(editor=editor, root=root, world=world, camera_path=Path(camera),
                                    applied_world=applied_world, destination=package / 'world', cancel=cancel)
            checkpoint(cancel)
            scene_path = package / WORLD_SCENE
            scene_digest, scene_bytes = validate_world_capture(capture, world, scene_path)
            (package / 'world' / 'world.json').unlink()
            summary = graph_builder(manifest=manifest_path, root=package_root, output=output / BUILD_TREE,
                                    runtime=work / 'runtime.lurgrt', configuration=configuration, cancel=cancel,
                                    tools=tools or {})
            checkpoint(cancel)
            if expected_sources is not None:
                require(summary['provenance'] == expected_sources, 'Stale', 'The viewport presents a build of '
                        f'{graph_label} that differs from its saved sources. Save the graph, Build & Preview it, wait '
                        'for the viewport to show it, and prepare again.', location={'source': graph_label})
            admit_operations(summary, target, configuration)
            stages = device_stages(summary, target, graph_label)
            runtime_bytes = read_bounded(work / 'runtime.lurgrt', MAX_RUNTIME_BYTES, 'cooked graph runtime')
            require(build.digest(runtime_bytes) == summary['runtime_sha256'], 'Stale', 'The cooked graph runtime changed '
                    'while it was staged. Prepare again.')
            (package / GRAPH_RUNTIME).write_bytes(runtime_bytes)
            tool_identities = {'graph': summary['tools']}
            if TARGETS[target]['backend'] == 'Metal':
                identity = (compiler_identity or metal_compiler_identity)(target)
                tool_identities['metal'] = identity
                shaders = package_metal_stages(stages, target, package=package, work=work, cancel=cancel,
                                               metal_compiler=metal_compiler or compile_metal_library,
                                               identity=identity)
            else:
                shaders = package_spirv_stages(stages, target, configuration, summary)
            checkpoint(cancel)
            require(len(summary['provenance']) <= MAX_GRAPH_SOURCES, 'Capacity', f'{graph_label} has '
                    f'{len(summary["provenance"])} source files; a device demo holds at most {MAX_GRAPH_SOURCES}. '
                    'Remove unused files from the graph package.', location={'source': graph_label})
            require(reload.fingerprint(package_root) == sources_before, 'Stale', f'The sources of {graph_label} '
                    'changed during preparation. Save them and prepare again.', location={'source': graph_label})
            require(bound.binding_revision(root) == {key: binding[key] for key in ('source', 'sha256')}, 'Stale',
                    'The graph bindings changed during preparation. Save them and prepare again.',
                    location={'source': 'ludus.rendering.json'})
            if applied_world is None:
                saved_digest, _ = digest_file(root / world, MAX_WORLD_BYTES, 'World')
                require(saved_digest == capture['savedFileSha256'], 'Stale', f'{world} changed during '
                        'preparation. Save or apply it and prepare again.', location={'source': world})
            require(len({shader.get('library') for shader in shaders}) <= MAX_LIBRARIES, 'Capacity', f'{graph_label} cooks more than {MAX_LIBRARIES} '
                    'distinct stages for the device.', location={'source': graph_label})
            payloads = []
            for item in sorted(package.rglob('*')):
                if item.is_file():
                    payload_digest, size = digest_file(item, MAX_PAYLOAD_BYTES, 'staged payload')
                    payloads.append({'path': item.relative_to(package).as_posix(), 'bytes': size,
                                     'sha256': payload_digest})
            settings = {setting['id']: setting['value'] for setting in value.get('settings', [])}
            demo = {
                'format': FORMAT, 'version': VERSION,
                'target': {'id': target, 'platform': TARGETS[target]['platform'],
                           'backend': TARGETS[target]['backend'], 'language': TARGETS[target]['language'],
                           'minimum_os': TARGETS[target]['minimum_os'],
                           'operations': list(TARGETS[target]['operations']),
                           'stages': list(TARGETS[target]['stages'])},
                'world': {'path': world, 'document_sha256': capture['worldSha256'],
                          'saved_document_sha256': capture['savedWorldSha256'],
                          'applied_edits': capture['worldSha256'] != capture['savedWorldSha256'],
                          'scene': WORLD_SCENE, 'scene_sha256': scene_digest, 'scene_bytes': scene_bytes,
                          'artifacts': sorted(capture['artifacts'], key=lambda a: (a['id'], a['key'])),
                          'counts': {name: capture[name] for name in ('objects', 'meshes', 'textures', 'lights')}},
                'camera': camera_view,
                'graph': {'manifest': graph_label, 'root_graph': summary['root_graph'],
                          'configuration': configuration, 'generation': summary['generation'],
                          'interface_identity': summary['interface_identity'], 'runtime': GRAPH_RUNTIME,
                          'runtime_sha256': summary['runtime_sha256'], 'settings': settings,
                          'uniform_values': summary['uniform_values'], 'passes': summary['operations'],
                          'sources': summary['provenance'], 'binding': binding},
                'shaders': shaders,
                'tools': tool_identities,
                'payloads': payloads,
            }
            data = encode_manifest(demo)
            (package / MANIFEST).write_bytes(data)
            identity_digest = build.digest(data)
            verify_package(package, expected_identity=identity_digest)
            checkpoint(cancel)
            previous = publish(output, package, identity_digest, cancel)
    return {'identity': identity_digest, 'package': str(output / GENERATIONS / identity_digest),
            'previous': previous, 'target': target, 'world': demo['world'], 'camera': camera_view,
            'graph': {key: demo['graph'][key] for key in ('manifest', 'configuration', 'generation', 'runtime_sha256',
                                                          'settings')},
            'shaders': len(shaders), 'graph_cache_hits': summary['cache_hits'],
            'graph_cache_misses': summary['cache_misses']}


def current_package(output):
    """The published current generation of a demo output tree, verified."""
    output = Path(output)
    pointer = read_pointer(output)
    require(pointer is not None, 'Package', f'{output} has no published demo. Prepare one first.')
    return verify_package(output / GENERATIONS / pointer['generation'], expected_identity=pointer['generation'])
