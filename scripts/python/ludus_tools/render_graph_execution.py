"""Cook verified RG1 packages into typed, numeric Renderer execution headers.

The neutral records belong to Ludus::RenderGraphFormat, not this tool or Renderer.
Only the static six-location profile is admitted, with opaque and explicitly
authored masked technique families and per-draw scalar/vector uniform bindings;
runtime scene/camera/uniform values remain separate. Unsupported resource topology
and recipes reject before writing the output. No shader configurations are synthesized.
"""
from __future__ import annotations

import json
from pathlib import Path
import struct

from . import render_graph as graph
from . import render_graph_build as build
from . import render_graph_ray as ray
from . import render_graph_forward as forward
from . import render_graph_domains as domains
from . import render_graph_operation_plan as operation_plan
from . import render_graph_buffers as buffers
from . import render_graph_quality as quality
from . import render_graph_settings as settings
from .render_graph_strip import strip_exports

MAX_PASSES = 16
MAX_RESOURCES = 32
MAX_CAMERAS = 8
MAX_RAY_PASSES = ray.MAX_RAY_PASSES
MAX_UNIFORM_VALUES = 64
MAX_UNIFORM_BINDINGS = 16
MAX_UNIFORM_FIELDS = 256
MAX_UNIFORM_BLOCK_BYTES = 1024
UNIFORM_SLOT_COUNT = 8
FORMAT_VERSION = 17
ABSENT = 0xFFFFFFFF
# Exact technique identities and their numeric program roles, in format order.
PROGRAMS = {'DefaultStaticOpaque.ColorAndDepth': 'ColorAndDepth', 'DefaultStaticOpaque.DepthOnly': 'DepthOnly',
            'DefaultStaticMasked.ColorAndDepth': 'MaskedColorAndDepth', 'DefaultStaticMasked.DepthOnly': 'MaskedDepthOnly', ray.TECHNIQUE: 'RayTracing'}
PROGRAM_CODES = {name: code for code, name in enumerate(PROGRAMS.values())}
PROGRAM_MEMBERS = {'ColorAndDepth': 'Color', 'DepthOnly': 'Depth', 'MaskedColorAndDepth': 'MaskedColor',
                   'MaskedDepthOnly': 'MaskedDepth', 'RayTracing': 'RayImage'}
# Preserve the five historical program IDs. Additional bounded raster pairs carry
# their coverage family in the low position of each four-role variant group.
LEGACY_PROGRAM_COUNT = len(PROGRAMS)
RASTER_FAMILY_COUNT = LEGACY_PROGRAM_COUNT - 1
MAX_AUTHORED_TECHNIQUES = build.LIMITS['configurations']
LEGACY_STAGE_ROLE_COUNT = 12
PERSISTENT_RAY_STAGE_ROLE = LEGACY_STAGE_ROLE_COUNT + (MAX_AUTHORED_TECHNIQUES - 1) * RASTER_FAMILY_COUNT * 2
FORWARD_STAGE_ROLE_FIRST = PERSISTENT_RAY_STAGE_ROLE + 1
LEGACY_FORWARD_STAGE_COUNT = 6
NATIVE_RAY_STAGE_ROLE = FORWARD_STAGE_ROLE_FIRST + LEGACY_FORWARD_STAGE_COUNT
CLUSTERED_FORWARD_FRAGMENT_ROLE = NATIVE_RAY_STAGE_ROLE + 1
FORWARD_DEPTH_STAGE_ROLE = CLUSTERED_FORWARD_FRAGMENT_ROLE + 1
for variant in range(1, MAX_AUTHORED_TECHNIQUES):
    for family, base in enumerate(tuple(PROGRAM_MEMBERS)[:RASTER_FAMILY_COUNT]):
        name = base + 'Variant' + str(variant)
        code = LEGACY_PROGRAM_COUNT + (variant - 1) * RASTER_FAMILY_COUNT + family
        PROGRAM_CODES[name] = code
PROGRAM_CODES['BilinearUpscale'] = len(PROGRAM_CODES)
PROGRAM_CODES['MetalFxSpatialUpscale'] = len(PROGRAM_CODES)
PROGRAM_CODES['MetalFxSpatialPerceptualUpscale'] = len(PROGRAM_CODES)
VISIBILITY = {'Vertex': 1, 'Fragment': 2, 'Both': 3}


def program_roles(package):
    """Assign deterministic bounded shader-pair slots within each coverage family."""
    result = dict(PROGRAMS)
    for identity, base in PROGRAMS.items():
        if base == 'RayTracing':
            continue
        variants = sorted({recipe['technique'] for recipe in package.get('recipes', [])
                           if recipe['technique'].startswith(identity + '.')})
        build.require(len(variants) < MAX_AUTHORED_TECHNIQUES, 'Capacity', identity,
                      'too many independent shader pairs for one raster family')
        result.update({technique: base + 'Variant' + str(index + 1) for index, technique in enumerate(variants)})
    return result


def program_member(program, stage):
    if (program, stage) in forward.ROLE_KEYS:
        return forward.MEMBERS[forward.ROLE_KEYS.index((program, stage))]
    """C++ member expression of one cooked stage; declaration names stay separate."""
    code = PROGRAM_CODES[program]
    if code >= LEGACY_PROGRAM_COUNT:
        return 'AdditionalRasterStages[' + str((code - LEGACY_PROGRAM_COUNT) * 2 + (stage == 'fragment')) + ']'
    return 'RayCompute' if stage == 'compute' else PROGRAM_MEMBERS[program] + stage.title()


def resolve_generation(path):
    path = Path(path).resolve()
    if (path / 'current.json').is_file():
        pointer = build.document(build.read(path / 'current.json'), 'current generation')
        build.keys(pointer, ('version', 'generation'), 'current generation')
        build.require(pointer['version'] == 1 and type(pointer['generation']) is str and
                      len(pointer['generation']) == 64 and all(c in '0123456789abcdef' for c in pointer['generation']),
                      'Package', str(path), 'invalid generation pointer')
        path = path / 'generations' / pointer['generation']
    return path


def lowered_resources(plan):
    """Return the plan resources that become runtime resource records, in record order.

    Structured buffers (with a stride) and external inputs are bound separately and get no record;
    textures and per-pixel Buffers do. lower_plan and encode_resource_names share this list, so the
    names sidecar always lists exactly the runtime records.
    """
    return sorted(name for name, value in plan['resources'].items()
                  if 'stride' not in value and not buffers.is_external_input(value.get('shader_struct')))


def runtime_operations(plan):
    """Return authored operations in cooked pass-record order."""
    return [operation for operation in plan['passes'] if operation['kind'] in ('Raster', 'RayTracing', 'Upscale')]


def _validate_deferred_attachments(operation):
    # Thanks to Chao Wang, Cross-Platform Mobile and PC Rendering in ‘Earth Revival’, GDC 2023, slides 83–85.
    # https://media.gdcvault.com/gdc2023/Slides/Cross-Platform%2BRendering_Wang_Chao.pdf#page=83
    # Account for physical readers before discarding. We check authored actions against RenderGraph::Initialize
    # because RenderGraphDeferredPass::Draw reloads both outputs for overlays inside one logical color pass.
    for aspect, action, required in (('color', 'load', 'Clear'), ('color', 'store', 'Store'),
                                     ('depth', 'store', 'Store')):
        actual = operation['attachments'][aspect][action]
        if actual != required:
            reason = 'the lighting resolve clears its target' if action == 'load' else 'overlays reload color and depth'
            build.fail('Capability', operation['id'],
                       f'ClusteredDeferred {aspect} {action} is {actual}. Set it to {required} because {reason}.',
                       location={'source': operation['source'], 'configuration': operation['asset_configuration'],
                                 'node': operation['id'].rsplit('/', 1)[-1]})


def lower_plan(package, configuration):
    roles = program_roles(package)
    plans = [p for p in package['plans'] if p['configuration'] == configuration]
    build.require(len(plans) == 1, 'Configuration', configuration, 'one declared root configuration required')
    plan = plans[0]
    resources = lowered_resources(plan)
    rasters = [p for p in plan['passes'] if p['kind'] in ('Raster', 'RayTracing')]
    operations = runtime_operations(plan)
    collection_roles = {role for item in operations if build.collections.FIELD in item
                        for role in item['scene_service'] if role != 'boundary'}
    cameras = sorted({p['view'] for p in rasters if 'view' in p})
    build.require(sum(p['kind'] == 'RayTracing' for p in rasters) <= MAX_RAY_PASSES, 'Capacity', configuration,
                  f'at most {MAX_RAY_PASSES} triangle ray passes are admitted per configuration')
    build.require(all(p['kind'] in ('Raster', 'RayTracing', 'Upscale', 'Accumulate', 'ToneMap', 'Denoise', 'Antialias', 'Export', 'Present') for p in plan['passes']) and
                  all((p['kind'] == 'RayTracing' and p['technique'] == ray.TECHNIQUE) or (p['configuration'] in graph.MODES and p['material'] in graph.MATERIALS and
                      (p['technique'] == graph.MATERIALS[p['material']] + '.' + p['configuration'] or
                       p['technique'].startswith(graph.MATERIALS[p['material']] + '.' + p['configuration'] + '.')) and
                      p['technique'] in roles and p['vertex_layout'] == 'RendererStatic') for p in rasters),
                  'Configuration', configuration, 'unqualified operation/layout/material/technique')
    build.require(0 < len(operations) <= MAX_PASSES and 0 < len(resources) <= MAX_RESOURCES and len(cameras) <= MAX_CAMERAS,
                  'Capacity', configuration, 'Renderer execution limits exceeded')
    build.require(len({p['scene'] for p in rasters}) == 1, 'Configuration', configuration, 'one World extraction per execution profile')
    native_resources = {use['resource'] for operation in operations for use in operation.get('persistent_buffers', [])
                        if 'binding_slot' in use}
    build.require(len(native_resources) <= 1, 'Package', configuration,
                  'native structured shaders require one shared graph Buffer')
    native_slot_resource = resources.index(next(iter(native_resources))) if native_resources else ABSENT
    ray_positions = [index for index, operation in enumerate(operations) if operation['kind'] == 'RayTracing']
    build.require(not ray_positions or ray_positions == list(range(ray_positions[0], ray_positions[-1] + 1)),
                  'Capability', configuration, 'ray passes must form one consecutive ordered sequence')
    backing = {r: r for r in resources}
    for operation in rasters:
        attachments = operation['attachments']
        if operation['kind'] == 'RayTracing':
            continue
        depth = attachments['depth']['resource']
        if 'color' in attachments:
            color = attachments['color']['resource']
            build.require(backing[depth] in (depth, color), 'Configuration', depth, 'independent/shared depth attachment topology unsupported')
            backing[depth] = color
    depth_owners = [backing[r] for r in resources if plan['resources'][r]['type'] == 'DepthTexture']
    surface_owners = {backing[r] for r in resources if plan['resources'][backing[r]]['presentation']}
    build.require(len(depth_owners) == len(set(depth_owners)) and len(surface_owners) <= 1,
                  'Configuration', configuration, 'distinct logical images cannot alias one private depth/surface')
    output_resources = {r['resource'] for r in plan['roots'] if r['kind'] == 'Export'}
    resource_records = []
    for resource in resources:
        value = plan['resources'][resource]
        build.require('shader_struct' not in value or 'stride' in value['shader_struct'],
                      'Package', resource, 'shader struct size is unresolved. Build the graph before cooking it.')
        build.require(value['type'] == 'Buffer' or (value['format'] in (*graph.FORMATS['ColorTexture'], 'Depth32Float') and value['samples'] == 1 and
                      (not value['initialized'] or value.get('storage_texture', False)) and
                      (not value['imported'] or value['presentation'])),
                      'Configuration', resource, 'unqualified format/sample/import/history profile')
        parent = plan['resources'][backing[resource]]
        resource_records.append({'Width': value['extent'][0], 'Height': value['extent'][1],
                                 'Kind': {'ColorTexture': 'Color', 'DepthTexture': 'Depth', 'Buffer': 'Buffer'}[value['type']],
                                 'Backing': resources.index(backing[resource]), 'IsSurface': int(parent['presentation']),
                                 'IsExported': int(resource in output_resources),
                                 'ViewNumerator': value.get('view_scale', [0, 1])[0],
                                 'ViewDenominator': value.get('view_scale', [0, 1])[1],
                                 'BytesPerPixel': value.get('bytes_per_pixel', 0)})
        if value['format'] == 'RGBA16Float':
            build.require(not parent['presentation'], 'Configuration', resource, 'RGBA16Float requires an offscreen raster target')
            resource_records[-1]['Encoding'] = 'Rgba16Float'
    pass_records = []
    raster_encodings = {}
    raster_blends = {}
    color_defined = {r: False for r in resources}
    sampled_texture_count = max((len(buffers.get_sampled_textures(operation)) for operation in operations), default=0)
    has_storage_texture = any(operation.get('storage_texture', False) for operation in operations)
    named_texture_count = max((len(operation.get('storage_textures', ())) for operation in operations), default=0)
    external_inputs = buffers.get_plan_external_inputs(plan)
    build.require(len(external_inputs) <= buffers.MAX_PLAN_EXTERNAL_INPUTS, 'Capacity', configuration,
                  f'at most {buffers.MAX_PLAN_EXTERNAL_INPUTS} external inputs per configuration; '
                  f'received {len(external_inputs)}')
    external_input_count = buffers.get_external_input_count(operations)
    ray_colors = {}
    visibility_producers = {}
    for operation in operations:
        if operation['kind'] == 'Upscale':
            build.require(operation.get('algorithm') in ('bilinear', 'metalfx-spatial'), 'Capability', operation['id'], 'unsupported upscaler')
            source = operation['source_color']['resource']
            color = operation['attachments']['color']['resource']
            program = ('BilinearUpscale' if operation['algorithm'] == 'bilinear' else
                       'MetalFxSpatialPerceptualUpscale' if operation.get('color_processing', 'Linear') == 'Perceptual' else
                       'MetalFxSpatialUpscale')
            pass_records.append({'Program': program, 'Camera': cameras.index(operation['view']),
                'Color': resources.index(color), 'Depth': ABSENT, 'ColorLoad': 'Clear', 'ColorStore': 'Store',
                'DepthLoad': 'Discard', 'DepthStore': 'Discard', 'AllowsRepeatedCoverage': 0, 'SceneData': 0,
                'RayProgram': 0, 'Buffer0': ABSENT, 'Buffer1': ABSENT, 'Visibility': ABSENT,
                'VisibilityDepth': ABSENT, 'AccumulationSamples': 0, 'ToneMappingExposure': 0.0,
                'SourceColor': resources.index(source)})
            color_defined[color] = True
            continue
        if operation['kind'] == 'RayTracing':
            if 'visibility' in operation:
                producer = operations[operations.index(operation) - 1] if operations.index(operation) != 0 else {}
                visibility = operation['visibility']['resource']
                visibility_depth = operation['visibility_depth']['resource']
                build.require(operation['attachments']['color']['resource'] not in (visibility, visibility_depth),
                              'Configuration', operation['id'], 'a ray pass cannot write the visibility image it reads')
                if producer.get('kind') == 'RayTracing':
                    # Later passes of one ray sequence reread the first pass's raster image.
                    build.require(producer.get('view') == operation['view'] and
                                  all(producer.get(key) == operation[key] for key in ('visibility', 'visibility_depth')),
                                  'Configuration', operation['id'],
                                  'consecutive ray passes must read the same visibility/depth versions using the same view')
                else:
                    visibility_producers[operations.index(operation)] = _visibility_producers(operations, operation)
            color = operation['attachments'].get('color')
            sampled_colors = buffers.get_sampled_textures(operation)
            for sampled_color in sampled_colors:
                source = sampled_color['resource']
                build.require(ray_colors.get(source) == sampled_color['input_version'],
                              'Capability', operation['id'],
                              'scene compute color input must read the current color output of an earlier ordered ray or scene compute pass')
            if color is not None:
                ray_colors[color['resource']] = color['output_version']
            for texture in operation.get('storage_textures', ()):
                ray_colors[texture['resource']] = texture['output_version']
            recipes = [recipe for recipe in package.get('recipes', []) if recipe['technique'] == ray.TECHNIQUE and
                       plan['configuration'] in recipe.get('configurations', (plan['configuration'],)) and
                       recipe.get('visibility_buffer', False) == ('visibility' in operation) and
                       recipe.get('sampled_texture_count', int(recipe.get('color_input', False))) == sampled_texture_count and
                       recipe.get('storage_texture', False) == has_storage_texture and
                       recipe.get('named_texture_count', 0) == named_texture_count and
                       recipe.get('external_input_count', 0) == external_input_count and
                       recipe.get('native_ray_queries', True) == ray.requires_native_queries(plan)]
            variants = recipes[0].get('ray_programs', [list(ray.get_callback_variant(operation['pipeline']))]) if recipes else [list(ray.get_callback_variant(operation['pipeline']))]
            variant = list(ray.get_callback_variant(operation['pipeline']))
            build.require(variant in variants and all(recipe.get('ray_programs', variants) == variants for recipe in recipes),
                          'Package', operation['id'], 'ray callback selection differs between target artifacts')
            persistent_slots = [ABSENT] * ray.MAX_BUFFERS
            # In the linked kernel, callbacks without a typed port leave this bound
            # allocation untouched. Bind it anyway to satisfy the shader's layout.
            persistent_slots[buffers.NATIVE_RECORD_SLOT] = native_slot_resource
            for use in operation.get('persistent_buffers', []):
                persistent_slots[use.get('binding_slot', use['slot'])] = resources.index(use['resource'])
            pass_records.append({'Program': 'RayTracing', 'Camera': cameras.index(operation['view']) if 'view' in operation else ABSENT,
                'Color': resources.index(color['resource']) if color else ABSENT, 'Depth': ABSENT,
                'ColorLoad': color['load'] if color else 'Discard', 'ColorStore': 'Store' if color else 'Discard',
                'DepthLoad': 'Discard', 'DepthStore': 'Discard', 'AllowsRepeatedCoverage': 0, 'SceneData': operation.get('scene_data', graph.scene_bundle.ALL_DATA),
                'RayProgram': variants.index(variant), 'Buffer0': persistent_slots[0], 'Buffer1': persistent_slots[1],
                'Visibility': resources.index(operation['visibility']['resource']) if 'visibility' in operation else ABSENT,
                'VisibilityDepth': resources.index(operation['visibility_depth']['resource']) if 'visibility_depth' in operation else ABSENT,
                'AccumulationSamples': operation.get('accumulation', {}).get('samples', 0),
                'ToneMappingExposure': float(operation.get('tone_mapping', {}).get('exposure', 0)),
                'SourceColor': resources.index(sampled_colors[0]['resource']) if sampled_colors else ABSENT})
            continue
        attachment = operation['attachments']
        depth = attachment['depth']['resource']
        color = attachment.get('color')
        physical = backing[depth]
        encoding = plan['resources'][physical]['format'] if physical != depth else 'RGBA8Unorm'
        technique = operation['technique']
        build.require(raster_encodings.setdefault(technique, encoding) == encoding,
                      'Configuration', operation['id'], 'Use a separate raster technique for each color format.')
        invocation = operation.get('pipeline', {}).get('invocation', {})
        coverage = invocation.get('coverage', graph.pipeline.DEFAULT_COVERAGE)
        transparent = 'Transparent' in coverage
        build.require(raster_blends.setdefault(technique, transparent) == transparent,
                      'Configuration', operation['id'], 'Use separate technique IDs for opaque and blended recipes.')
        build.require(not transparent or (color and color['load'] == attachment['depth']['load'] == 'Load' and
                      all(entry['kind'] == 'Raster' for entry in operations) and
                      not any('forward_stages' in recipe for recipe in package['recipes']
                              if recipe['technique'] in plan['techniques'])), 'Configuration', operation['id'],
                      'Load both color and depth from a flat raster pass before drawing Transparent.')
        choices = [r for r in package['recipes'] if r['technique'] == technique and
                   r['state']['color'] == (encoding if color else 'None') and
                   ('pipeline' not in operation or all(r['state'][key] == value
                    for key, value in operation['pipeline']['state'].items()))]
        build.require(choices and all(r['state']['depth'] == 'Depth32Float' and r['state']['samples'] == 1 and r['state']['topology'] == 'TriangleList' and r['state']['cull'] == 'None' and r['state']['front'] == 'CounterClockwise' and
                      r['state']['depth_compare'] == ('LessEqual' if r.get('clustered_forward', False) and operation['configuration'] == 'ColorAndDepth' else 'Less') and
                      r['state']['depth_write'] != transparent and
                      r['state']['blend'] == ('Premultiplied' if transparent else 'Opaque')
                      for r in choices), 'Configuration', operation['id'], 'recipe differs from admitted static Renderer state')
        is_deferred = any(recipe.get('clustered_deferred', False) for recipe in choices)
        if color and is_deferred:
            _validate_deferred_attachments(operation)
        color_load = color['load'] if color else ('Load' if color_defined[physical] else 'Discard')
        color_store = color['store'] if color else ('Store' if color_defined[physical] else 'Discard')
        color_defined[physical] = color_store == 'Store' and (color_load == 'Clear' or color_load == 'Load' and color_defined[physical])
        pass_records.append({'Program': roles[operation['technique']], 'Camera': cameras.index(operation['view']),
                             'Color': resources.index(color['resource']) if color else ABSENT,
                             'Depth': resources.index(depth), 'ColorLoad': color_load, 'ColorStore': color_store,
                             'DepthLoad': attachment['depth']['load'], 'DepthStore': attachment['depth']['store'],
                             'AllowsRepeatedCoverage': 0, 'SceneData': operation.get('scene_data', graph.scene_bundle.ALL_DATA),
                             'RayProgram': 0, 'Buffer0': ABSENT, 'Buffer1': ABSENT,
                             'Visibility': ABSENT, 'VisibilityDepth': ABSENT, 'AccumulationSamples': 0,
                             'ToneMappingExposure': float(operation.get('tone_mapping', {}).get('exposure', 0))})
        if 'tone_mapping' in operation:
            build.require(is_deferred, 'Capability', operation['id'],
                          'ToneMap after raster output requires the ClusteredDeferred scene profile; its lighting resolve applies the conversion')
        if 'antialiasing' in operation:
            build.require(is_deferred, 'Capability', operation['id'],
                          'Antialias requires the ClusteredDeferred scene profile; its pass filters the finished image')
    # Distinct explicitly authored shader pairs represent deliberate passes (for
    # example GBuffer and beauty), rather than an accidental duplicate scene route.
    for operation, record in zip(operations, pass_records):
        if operation['kind'] != 'Raster':
            continue
        peers = [peer for peer in rasters if peer['kind'] == 'Raster' and
                 peer['view'] == operation['view'] and peer['material'] == operation['material'] and
                 peer['configuration'] == operation['configuration']]
        if len(peers) > 1 and len({peer['technique'] for peer in peers}) == len(peers):
            record['AllowsRepeatedCoverage'] = 1
    # An authored clustered depth prepass deliberately covers depth again in the
    # immediately dependent color pass. Unrelated duplicate routes still reject.
    for index in range(1, len(pass_records)):
        previous, current = pass_records[index - 1], pass_records[index]
        operation = operations[index]
        is_clustered_color = any(recipe.get('clustered_forward', False) and
                                 recipe['technique'] == operation.get('technique')
                                 for recipe in package['recipes'])
        if (is_clustered_color and previous['Program'] == 'DepthOnly' and current['Program'] == 'ColorAndDepth' and
                previous['Camera'] == current['Camera'] and previous['Depth'] == current['Depth'] and
                previous['DepthStore'] == 'Store' and current['DepthLoad'] == 'Load'):
            previous['AllowsRepeatedCoverage'] = current['AllowsRepeatedCoverage'] = 1
    for index, record in enumerate(pass_records):
        if record.get('Visibility', ABSENT) != ABSENT:
            record['AllowsRepeatedCoverage'] = 1
            for producer in range(visibility_producers.get(index, 1)):
                pass_records[index - 1 - producer]['AllowsRepeatedCoverage'] = 1
    for operation, record in zip(operations, pass_records):
        record.setdefault('SourceColor', ABSENT)
        record['DenoisingQuality'] = quality.QUALITY_CODES[operation['denoising']['quality']] if 'denoising' in operation else 0
        record['Traversal'] = (ray.get_traversal(ray.program_tuple(operation['pipeline']))
                               if operation['kind'] == 'RayTracing' else 'NativeQuery')
        record['ToneMappingCurve'] = operation.get('tone_mapping', {}).get('curve', 'Reinhard')
        if 'work_items' in operation:
            record['WorkItemCount'] = operation['work_items']
        if operation.get('storage_texture', False):
            build.require(not any(field in operation for field in ('accumulation', 'denoising', 'tone_mapping')),
                          'Capability', operation['id'],
                          'storage texture results bypass image processing; sample the texture in a later image pass')
        if (operation['kind'] == 'RayTracing' and 'dimensions' in operation and
                operation['pipeline']['invocation']['dimensions'] != 'ColorTarget'):
            record['ImageLaunchWidth'], record['ImageLaunchHeight'] = operation['dimensions'][:2]
        if operation.get('storage_texture', False):
            record['HasStorageTexture'] = True
        textures = operation.get('storage_textures', ())
        if textures:
            record['ShaderTextures'] = [resources.index(texture['resource']) for texture in textures]
        sampled_colors = buffers.get_sampled_textures(operation)
        if len(sampled_colors) > 1:
            record['AdditionalSampledTextures'] = [resources.index(use['resource']) for use in sampled_colors[1:]]
        clear_mask = sum(1 << slot for slot, texture in enumerate(textures) if texture.get('load') == 'Clear')
        if clear_mask:
            record['ShaderTextureClearMask'] = clear_mask
        if operation['kind'] == 'Raster':
            coverage = operation.get('pipeline', {}).get('invocation', {}).get('coverage', graph.pipeline.DEFAULT_COVERAGE)
            if len(coverage) == 1:
                record['Selection'] = coverage[0]
        mode = operation.get('antialiasing', {}).get('mode', 'Off')
        if mode != 'Off':
            record['Antialiasing'] = mode
        if 'scene_domains' in plan and 'scene' in operation:
            build.require('scene_service' in operation, 'Package', operation['id'],
                          'the generation predates scene domains; build the graph again')
            record['SceneIntent'] = domains.intent_word(plan['scene_domains']['domains'], collection_roles)
            record['SceneService'] = domains.service_word(operation['scene_service'])
        # Last: a generated header initializes Pass members in declaration order.
        if operation.get('external_inputs'):
            record['ExternalInputs'] = [external_inputs.index(use['resource']) for use in operation['external_inputs']]
        for attachment in operation.get('attachments', {}).values():
            build.require(not plan['resources'][attachment['resource']].get('storage_texture') or
                          operation.get('storage_texture', False), 'Capability', operation['id'],
                          'a storage output must have a dedicated Target; connect a separate attachment for image writes')
    return plan, resource_records, pass_records, cameras


STATIC_INPUTS = [{'location': i, 'format': 'Float3' if i == 0 else 'Float4'} for i in range(6)]
VISIBILITY_INPUTS = STATIC_INPUTS + [{'location': i, 'format': 'Float2'} for i in (6, 7)]

VISIBILITY_MATERIALS = ('DefaultOpaque', 'DefaultMasked')


def _visibility_producers(operations, consumer):
    """Return how many rasters immediately before consumer write the visibility/depth pair it reads.

    One Clear/Store raster of either material family produces the pair. A Clear/Store raster
    followed by a Load/Store raster of the other family adds that family's items to the same pair,
    so a scene with opaque and masked coverage keeps one visible surface per pixel. The renderer
    records the whole producer chain in the consumer's ordered graph.
    """
    index = operations.index(consumer)
    targets = {'color': consumer['visibility'], 'depth': consumer['visibility_depth']}

    def writes_pair(producer, reads):
        attachments = producer.get('attachments', {})
        return (producer.get('kind') == 'Raster' and producer.get('view') == consumer['view'] and
                all(attachments.get(aspect, {}).get('resource') == targets[aspect]['resource'] and
                    attachments[aspect].get('output_version') == reads[aspect] and
                    attachments[aspect].get('store') == 'Store' for aspect in targets))

    producer = operations[index - 1]
    reads = {aspect: targets[aspect]['input_version'] for aspect in targets}
    build.require(writes_pair(producer, reads), 'Configuration', consumer['id'],
                  'visibility/depth must come from the immediately preceding Clear/Store or Load/Store raster that '
                  'writes both using the same view')
    build.require(producer.get('material') in VISIBILITY_MATERIALS, 'Configuration', producer['id'],
                  f'a visibility producer draws DefaultOpaque or DefaultMasked items, not {producer.get("material")}')
    loads = {producer['attachments'][aspect]['load'] for aspect in targets}
    if loads == {'Clear'}:
        return 1
    earlier = operations[index - 2] if index >= 2 else {}
    build.require(loads == {'Load'} and earlier.get('kind') == 'Raster', 'Configuration', producer['id'],
                  f'{producer["id"]} loads the visibility/depth pair that {consumer["id"]} reads; an immediately '
                  'preceding Clear/Store raster of the other material family must write it')
    attachments = producer['attachments']
    reads = {aspect: attachments[aspect]['input_version'] for aspect in targets}
    build.require(writes_pair(earlier, reads) and
                  all(earlier['attachments'][aspect]['load'] == 'Clear' for aspect in targets),
                  'Configuration', producer['id'],
                  f'{earlier["id"]} must clear and store the visibility/depth pair that {producer["id"]} loads, '
                  'using the same view')
    build.require(earlier.get('material') in VISIBILITY_MATERIALS and earlier.get('material') != producer.get('material'),
                  'Configuration', producer['id'],
                  f'visibility producers {earlier["id"]} and {producer["id"]} both draw {producer.get("material")} '
                  'items, so each would be drawn twice; give one DefaultOpaque and the other DefaultMasked')
    return 2


def stage_inputs(item):
    return [{k: v for k, v in x.items() if k != 'name'} for x in item['descriptor']['interface']['inputs']]


def _cpu_vertex_interface(schema, stages):
    """Describe host-owned inputs without counting shader-pair or shader-target copies of that contract.

    Renderer already packs both static and visibility vertex streams. Only the exact
    built-in identity-field suffix is optional for compatibility; retain the base
    schema verbatim so renamed, retyped, reordered or relocated fields still differ.
    The host packs one stream whatever the shader targets, so a manifest's profile
    list does not change the identity: a Metal-only graph matches a Metal/WGSL host.
    Shader descriptors/serialized inputs are not changed by this normalization.
    """
    visibility_fields = [
        {'id': 'Primitive', 'type': 'Float2', 'semantic': 'TEXCOORD4', 'location': 6},
        {'id': 'DrawInstance', 'type': 'Float2', 'semantic': 'TEXCOORD5', 'location': 7},
    ]
    fields = schema['fields']
    has_visibility = (len(fields) == len(VISIBILITY_INPUTS) and
                      fields[len(STATIC_INPUTS):] == visibility_fields)
    if has_visibility:
        schema = {**schema, 'fields': fields[:len(STATIC_INPUTS)]}
    inputs, seen = [], set()
    for (name, stage, _), record in stages.items():
        if stage != 'vertex' or name in RAY_STAGE_PROGRAMS or (name, stage) in forward.ROLE_KEYS:
            continue
        stage_interface = stage_inputs(record)
        if has_visibility and stage_interface == VISIBILITY_INPUTS:
            stage_interface = STATIC_INPUTS
        # Extra shader pairs and extra targets do not change what the host supplies:
        # every target consumes the same CPU stream when their cooked inputs match.
        # Keep different input contracts distinct, in their first-seen order.
        key = build.encoded(stage_interface)
        if key not in seen:
            seen.add(key)
            inputs.append(stage_interface)
    return {'vertex_schema': schema, 'inputs': inputs}


TARGET_FIELDS = {'metal': 'Msl', 'spirv': 'Spirv', 'wgsl': 'Wgsl', 'glsl': 'GlslEs', 'dxil': 'Dxil'}
# Serialized runtime generation (RG3); mirrors render_graph_format/runtime_package.h.
PACKAGE_MAGIC = 0x4752554C
# Editor-only diagnostic ray path capture generation; same layout, refused by runtime decoding.
RAY_PATH_CAPTURE_PACKAGE_MAGIC = 0x5052554C
# Frame capture profile generation ("LURC"); same layout, admitted only by RenderGraphPackage::DecodeCaptureProfile.
CAPTURE_PROFILE_PACKAGE_MAGIC = 0x4352554C
# Version 32 admits the Light Transformer scene resource and preserves the version 31 opaque G-buffer stage.
# Version 31: clustered deferred packages add DeferredOpaqueGBufferFragment, the G-buffer without its coverage discard.
# Version 30: the clustered deferred resolve reads a bounding-sphere header word in each mesh-light record.
# Version 29 appends each pass's ToneMappingCurve and admits ToneMap on clustered deferred raster output.
# Version 28: ray kernels dispatch the ray uniform's tile region (a 240-byte uniform), so captures may tile.
# Version 33: per-callback capture warm-up counts follow the scene resource word.
# Version 34 adds the optional forward surface-chart fragment and a chart-free realtime fragment.
# Version 36 adds the optional deferred probe G-buffer fragment for passes with Baked Lighting connected.
# Version 37 adds the optional deferred surface-chart G-buffer fragment for the same passes.
# Version 38 admits the World-feature scene resource bits: the linked ray kernel reads the Atmosphere sky or the
# aerial perspective table.
# Version 39 appends the buffer-only scene dispatch work item count to each pass.
# Version 42 appends a storage output's explicit 2D launch size and native Metal workgroup metadata.
# Version 43 appends an independent 2D launch size for image returns.
PACKAGE_VERSION = 43
NATIVE_GRAPH_RECORD_PACKAGE_VERSION = 44
RECORD_READER_PACKAGE_VERSION = 45
# Version 46 separates color access from dispatch size and can append named texture mappings.
SHADER_TEXTURE_ACCESS_PACKAGE_VERSION = 46
SAMPLED_TEXTURES_PACKAGE_VERSION = 47
SHADER_TEXTURE_CLEAR_PACKAGE_VERSION = 48
# Version 49 appends the vertex interface identity for packages with per-draw uniform values.
NAMED_UNIFORM_PACKAGE_VERSION = 49
# Version 50 appends the per-program compute mask: bit k means Pass::RayProgram k dispatches its own kernel, cooked in
# role RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST + k (scene_interface.kernel_linking "PerProgram").
PROGRAM_COMPUTE_PACKAGE_VERSION = 50
PROGRAM_NAME_PACKAGE_VERSION = 51
COLOR_ENCODING_PACKAGE_VERSION = 52
DRAW_SELECTION_PACKAGE_VERSION = 53
POINT_SHADOW_FACE_PACKAGE_VERSION = 54
# Version 55 appends each pass's spatial antialiasing mode, written only when a pass filters its image.
SPATIAL_ANTIALIASING_PACKAGE_VERSION = 55
# Version 56 appends each pass's scene intent and service words, written only when the Scene declares domains.
SCENE_DOMAIN_PACKAGE_VERSION = 56
# Version 57 declares that every authored lit stage samples layered terrain materials; it appends nothing.
TERRAIN_LAYER_PACKAGE_VERSION = 57
# Version 58 appends the external input table and each pass's external slots, written only when a pass reads one.
EXTERNAL_INPUT_PACKAGE_VERSION = 58
ATMOSPHERE_LIGHTING_PACKAGE_VERSION = 59
DRAW_SELECTIONS = ('OpaqueAndMasked', 'Opaque', 'Masked', 'Transparent')
# Runtime program names of the per-program kernels, indexed by Pass::RayProgram.
RAY_PROGRAM_COMPUTES = tuple(f'RayProgram{index}' for index in range(ray.MAX_RAY_PROGRAMS))
RAY_STAGE_PROGRAMS = ('RayTracing', 'NativeRayStages', 'RecordReadCompute', *RAY_PROGRAM_COMPUTES)
# Compute kernels that dispatch ordered scene compute passes; they share the optional scene tables.
RAY_COMPUTE_PROGRAMS = ('RayTracing', 'RecordReadCompute', *RAY_PROGRAM_COMPUTES)
# RenderGraphPrograms members that hold a complete ray stage description besides RayCompute and the image stages.
RAY_SUPPORT_PROGRAMS = ('NativeRayStages', 'RecordReadCompute')
# render_graph_format::DisplayCurve codes, by index; zero (Reinhard) also marks a pass without a ToneMap.
DISPLAY_CURVE_CODES = ('Reinhard', 'PbrNeutral')
# Version 25 scene resource word: the linked ray kernel reads the renderer's LTC table.
SCENE_RESOURCE_LTC_TABLE = 1
# Scene resource bit: the linked ray kernels count latched pixels by failure reason (LUDUS_GRAPH_FAILURE_BINDING).
SCENE_RESOURCE_FAILURE_SUMMARY = 2
SCENE_RESOURCE_LIGHT_TRANSFORMER = 4
# Version 38 World-feature bits: reflection kept the Atmosphere sky (EvaluateEnvironment) or the aerial perspective
# table (ApplyAerialPerspective) of the linked ray kernel. docs/development/render-graph-scene-shaders.md#world-features.
SCENE_RESOURCE_ATMOSPHERE_SKY = 8
SCENE_RESOURCE_AERIAL_PERSPECTIVE = 16
# The package declares the "Analytic" scene query provider (scene_interface.scene_query_providers).
SCENE_RESOURCE_ANALYTIC_QUERIES = 32
SCENE_RESOURCE_VOXEL_QUERIES = 64
# The linked "Analytic" provider intersects half-planes; kernels cooked before the bit would trace one as a sphere.
SCENE_RESOURCE_HALF_PLANE_QUERIES = 128
# The package declares the "Field" scene query provider.
SCENE_RESOURCE_FIELD_QUERIES = 256
# The linked "Analytic" provider intersects planar masks.
SCENE_RESOURCE_PLANAR_MASK_QUERIES = 512
SCENE_RESOURCE_CONTOUR_QUERIES = 1024
RESOURCE_FIELD_COUNT = 9
RESOURCE_RECORD_BYTES = RESOURCE_FIELD_COUNT * 4
PASS_RECORD_BYTES = 26 * 4
MAX_PASS_NAME_BYTES = 127
IDENTITY_BYTES = 32
MAX_RUNTIME_BYTES = 16 * 1024 * 1024
MAX_ENTRY_BYTES = 63
# render_graph_format::ShaderTarget; DXIL (4) carries signed container bytes, not text.
TARGET_CODES = {'metal': 0, 'spirv': 1, 'wgsl': 2, 'glsl': 3, 'dxil': 4}
TARGET_NAMES = {'metal': 'Metal', 'spirv': 'Spirv', 'wgsl': 'Wgsl', 'glsl': 'GlslEs', 'dxil': 'Dxil'}
FORMAT_CODES = {'Float32': 0, 'Float2': 1, 'Float3': 2, 'Float4': 3}


def role(program, stage):
    """Numeric StageRole: two consecutive roles (vertex, fragment) per program."""
    if program == 'NativeRayStages':
        return NATIVE_RAY_STAGE_ROLE
    if program == 'DeferredAtmosphereLighting':
        return role(RAY_PROGRAM_COMPUTES[-1], 'compute') + 1
    if program == 'RecordReadCompute':
        return role('DeferredSurfaceChartGBuffer', 'fragment') + 1
    if program in RAY_PROGRAM_COMPUTES:
        return role('RecordReadCompute', 'compute') + 1 + RAY_PROGRAM_COMPUTES.index(program)
    if program == 'ForwardDepth':
        return FORWARD_DEPTH_STAGE_ROLE
    if program == 'RayTracing':
        return {'compute': 8, 'vertex': 9, 'fragment': 10}[stage]
    if program == 'ForwardSurfaceChart':
        return role('DeferredOpaqueGBuffer', 'fragment') + 1
    if program == 'DeferredProbeGBuffer':
        # Follows ForwardSurfaceChart and the ForwardRealtime fragment.
        return role('ForwardSurfaceChart', 'fragment') + 2
    if program == 'DeferredSurfaceChartGBuffer':
        return role('DeferredProbeGBuffer', 'fragment') + 1
    if program.startswith('Deferred'):
        return FORWARD_DEPTH_STAGE_ROLE + 1 + forward.ROLE_KEYS.index((program, stage)) - forward.ROLE_KEYS.index(('DeferredGBuffer', 'fragment'))
    if (program, stage) in forward.ROLE_KEYS:
        return PERSISTENT_RAY_STAGE_ROLE + 1 + forward.ROLE_KEYS.index((program, stage))
    code = PROGRAM_CODES[program]
    return (code * 2 if code < LEGACY_PROGRAM_COUNT else
            LEGACY_STAGE_ROLE_COUNT + (code - LEGACY_PROGRAM_COUNT) * 2) + (stage == 'fragment')


def _lower_uniforms(package, stages):
    """Merge per-stage reflected layouts into neutral uniform tables.

    Each technique slot reads one schema; a slot declared by both stages must have
    the identical schema and target layout. Logical values are grouped by schema,
    in identifier order, so techniques sharing a schema share one value span.
    """
    schemas = {s['id']: s for s in package['schemas'] if s['role'] == 'Uniform'}
    targets = sorted({key[2] for key in stages}, key=TARGET_CODES.get)
    merged = {}
    for (program, stage, target), record in sorted(stages.items()):
        for layout in record['descriptor'].get('layouts', []):
            slot = layout['slot']
            build.require(type(slot) is int and 0 <= slot < UNIFORM_SLOT_COUNT and layout['schema'] in schemas,
                          'Configuration', record['id'], 'uniform binding outside the admitted profile')
            shape = {'size': layout['size'], 'fields': [(f['id'], f['type'], f['offset']) for f in layout['fields']]}
            entry = merged.setdefault((program, slot), {'schema': layout['schema'], 'stages': set(), 'layouts': {}})
            build.require(entry['schema'] == layout['schema'] and entry['layouts'].get(target, shape) == shape,
                          'Configuration', record['id'], 'one technique slot needs one schema and layout in every stage')
            entry['stages'].add(stage)
            entry['layouts'][target] = shape
    for (program, slot), entry in merged.items():
        build.require(set(entry['layouts']) == set(targets), 'Configuration', program,
                      'every carried target needs the binding layout')
    used = sorted({entry['schema'] for entry in merged.values()})
    offsets, count = {}, 0
    for schema in used:
        offsets[schema] = count
        count += sum(build.SHAPES[f['type']][1] for f in schemas[schema]['fields'])
    build.require(count <= MAX_UNIFORM_VALUES and len(merged) <= MAX_UNIFORM_BINDINGS, 'Capacity', 'uniforms',
                  'per-draw uniform values or bindings exceed the runtime profile')
    bindings, blocks, fields = [], [], []
    for index, ((program, slot), entry) in enumerate(sorted(merged.items(), key=lambda x: (PROGRAM_CODES[x[0][0]], x[0][1]))):
        schema = schemas[entry['schema']]
        values = sum(build.SHAPES[f['type']][1] for f in schema['fields'])
        visibility = 'Both' if len(entry['stages']) == 2 else ('Vertex' if 'vertex' in entry['stages'] else 'Fragment')
        bindings.append({'Program': program, 'Slot': slot, 'Stages': visibility,
                         'ValueOffset': offsets[entry['schema']], 'ValueCount': values, 'schema': entry['schema'],
                         'layouts': {t: entry['layouts'][t] for t in targets}})
        for target in targets:
            layout = entry['layouts'][target]
            build.require(type(layout['size']) is int and 0 < layout['size'] <= MAX_UNIFORM_BLOCK_BYTES,
                          'Configuration', program, 'uniform block size outside the runtime profile')
            blocks.append({'Binding': index, 'Target': target, 'Size': layout['size']})
            relative = 0
            build.require([f[0] for f in layout['fields']] == [f['id'] for f in schema['fields']],
                          'Configuration', program, 'uniform layout fields differ from schema order')
            for (fid, kind, offset), source in zip(layout['fields'], schema['fields']):
                components = build.SHAPES[kind][1]
                build.require(kind == source['type'] and type(offset) is int and offset % 4 == 0 and
                              offset + 4 * components <= layout['size'],
                              'Configuration', program, 'invalid uniform field extent')
                fields.append({'Binding': index, 'Target': target, 'ValueOffset': relative,
                               'Components': components, 'ByteOffset': offset})
                relative += components
    build.require(len(fields) <= MAX_UNIFORM_FIELDS, 'Capacity', 'uniforms', 'uniform field records exceed the runtime profile')
    interface = [{'schema': schemas[s], 'value_offset': offsets[s],
                  'bindings': [{'technique': b['Program'], 'slot': b['Slot'], 'stages': b['Stages'], 'layouts': b['layouts']}
                               for b in bindings if b['schema'] == s]} for s in used]
    return count, bindings, blocks, fields, interface


def _stage_bindings(program, stage, bindings):
    """RasterBinding requirements of one stage: its slots, with the largest carried block size."""
    result = []
    for binding in bindings:
        if binding['Program'] == program and (binding['Stages'] == 'Both' or binding['Stages'] == stage.title()):
            result.append({'slot': binding['Slot'], 'visibility': stage.title(),
                           'size': max(layout['size'] for layout in binding['layouts'].values())})
    return result


def _block_names(descriptor):
    """GLSL ES uniform block names by slot, from the verified emitted interface."""
    names = []
    for slot, name in sorted((int(k), v) for k, v in descriptor['interface'].get('blocks', {}).items()):
        build.require(type(name) is str and 0 < len(name) <= MAX_ENTRY_BYTES and name.isascii() and
                      (name[0].isalpha() or name[0] == '_') and all(c.isalnum() or c == '_' for c in name),
                      'Package', descriptor.get('entry', 'stage'), 'invalid GLSL ES uniform block name')
        names.append((slot, name))
    return names


def _stage_program(package, key, profile, technique, label):
    """Return the package program cooked under one stage key and profile.

    Programs with different identities can share a key: per-program kernels of configurations with the same first
    program compile identically. Equal keys name the same artifact, so any of them serves.
    """
    matches = [p for p in package['programs'] if p['key'] == key and p['profile'] == profile]
    build.require(matches and all(p['descriptor'] == matches[0]['descriptor'] for p in matches),
                  'Package', technique, label + 'stage identity is ambiguous')
    return matches[0]


def script_interface(plan):
    """Runtime indices of the graph values that render scripts name by authored ID (RS6).

    `inputs` maps a ToneMap or Accumulate node to the cooked pass that applies it and its authored value.
    `resources` maps a resource name to its runtime record.
    """
    inputs = {}
    for index, operation in enumerate(runtime_operations(plan)):
        for key, value in (('tone_mapping', 'exposure'), ('accumulation', 'samples')):
            if key in operation:
                inputs[operation[key]['id']] = {'pass': index, 'port': value, 'authored': operation[key][value],
                                                'denoised': 'denoising' in operation}
    return {'semantic_digest': plan['semantic_digest'], 'inputs': inputs,
            'resources': {name: index for index, name in enumerate(lowered_resources(plan))}}


def validate_forward_passes(passes, is_clustered, configuration):
    """Require opaque scene passes with the whole Scene, and at least one that draws color.

    An Upscale pass reads a finished image, not the Scene. RenderGraph::Initialize and Update skip it too.
    """
    allowed = {'ColorAndDepth', 'DepthOnly'} if is_clustered else {'ColorAndDepth'}
    scene = [item for item in passes if item['SourceColor'] == ABSENT]
    build.require(any(item['Program'] == 'ColorAndDepth' for item in scene) and
                  all(item['Program'] in allowed and item['SceneData'] == graph.scene_bundle.ALL_DATA
                      for item in scene),
                  'Capability', configuration, 'forward-lit requires opaque color passes with the complete Scene bundle')


def _runtime_contents(path, configuration, dropped_exports=(), *, runtime_profile=None):
    """Lower one verified static generation into numeric plan records and stage artifacts.

    Shared by the compiled-header and runtime-package emitters, so both carry the
    same plan, uniform tables, programs and CPU interface identity for a generation.
    """
    path = resolve_generation(path)
    package = build.verify_package(path)
    build.require(package['id'] == 'RendererStaticBuild', 'Configuration', package['id'],
                  'use an explicitly authored --renderer-static build manifest')
    # Thanks to Christophe Riccio, “Stripping scriptable shader variants” (Unity, “Shader build pipeline”),
    # https://unity.com/blog/engine-platform/stripping-scriptable-shader-variants
    # Select the player's API after full build verification, before deriving layouts and recipe keys.
    # A graph's current view cannot tell us which features the player will need.
    if runtime_profile is not None:
        build.require(runtime_profile in package['profiles'], 'Configuration', runtime_profile,
                      f'Add "{runtime_profile}" to the graph profiles and rebuild before packaging.')
        package = {**package, 'profiles': [runtime_profile],
                   'programs': [program for program in package['programs'] if program['profile'] == runtime_profile],
                   'recipes': [recipe for recipe in package['recipes'] if recipe['profile'] == runtime_profile]}
    if dropped_exports:
        package = {**package, 'plans': [strip_exports(plan, dropped_exports) if plan['configuration'] == configuration
                                        else plan for plan in package['plans']]}
    plan, resources, passes, cameras = lower_plan(package, configuration)
    has_visibility = any(p.get('Visibility', ABSENT) != ABSENT for p in passes)
    sampled_texture_count = max((1 + len(p.get('AdditionalSampledTextures', ())) for p in passes
                                 if p['Program'] == 'RayTracing' and p['SourceColor'] != ABSENT), default=0)
    has_storage_texture = any(p.get('HasStorageTexture', False) for p in passes)
    named_texture_count = max((len(p.get('ShaderTextures', ())) for p in passes), default=0)
    external_input_count = max((len(p.get('ExternalInputs', ())) for p in passes), default=0)
    selected_techniques = set(plan['techniques'])
    ray_recipes = [recipe for recipe in package['recipes'] if ray.TECHNIQUE in selected_techniques and
                   recipe['technique'] == ray.TECHNIQUE and
                   plan['configuration'] in recipe.get('configurations', (plan['configuration'],)) and
                   recipe.get('visibility_buffer', False) == has_visibility and
                   recipe.get('sampled_texture_count', int(recipe.get('color_input', False))) == sampled_texture_count and
                   recipe.get('storage_texture', False) == has_storage_texture and
                   recipe.get('named_texture_count', 0) == named_texture_count and
                   recipe.get('external_input_count', 0) == external_input_count and
                   recipe.get('native_ray_queries', True) == ray.requires_native_queries(plan)]
    stages = {}
    roles = program_roles(package)
    vertex_schemas = []
    # Scene compute also carries the static setup shaders. Only executed techniques
    # select the configuration's lighting profile and its supporting stages.
    stage_techniques = selected_techniques.copy()
    if ray.TECHNIQUE in selected_techniques:
        stage_techniques.add('DefaultStaticOpaque.ColorAndDepth')
    for technique in sorted(stage_techniques):
        program_name = roles[technique]
        recipes = ray_recipes if technique == ray.TECHNIQUE else [r for r in package['recipes'] if r['technique'] == technique]
        build.require(recipes, 'Configuration', technique, 'no shader profile matches the selected visibility inputs')
        for recipe in recipes:
            if technique != ray.TECHNIQUE:
                vertex_schemas.append(recipe['vertex_schema'])
            for stage in (('compute', 'vertex', 'fragment') if technique == ray.TECHNIQUE else ('vertex', 'fragment')):
                match = _stage_program(package, recipe[stage], recipe['profile'], technique, '')
                key = (program_name, stage, recipe['profile'])
                build.require(key not in stages or stages[key]['key'] == match['key'],
                              'Configuration', technique, 'multiple stage programs for one static role/profile')
                stages[key] = match
            if technique == ray.TECHNIQUE:
                for field, program in (('native_pipeline', 'NativeRayStages'),
                                       ('record_read_compute', 'RecordReadCompute')):
                    if field not in recipe or (field == 'native_pipeline' and not ray.requires_native_pipeline(plan)):
                        continue
                    stages[(program, 'compute', recipe['profile'])] = _stage_program(
                        package, recipe[field], recipe['profile'], technique, program + ' ')
                for index, key in recipe.get('program_computes', []):
                    build.require(type(index) is int and 0 <= index < len(recipe.get('ray_programs', ())),
                                  'Package', technique, 'per-program kernel names no ray program of its recipe')
                    stages[(RAY_PROGRAM_COMPUTES[index], 'compute', recipe['profile'])] = _stage_program(
                        package, key, recipe['profile'], technique, RAY_PROGRAM_COMPUTES[index] + ' ')
    has_forward = any('forward_stages' in recipe for recipe in package['recipes'] if recipe['technique'] in selected_techniques)
    is_clustered_forward = has_forward and any(recipe.get('clustered_forward', False) for recipe in package['recipes'] if recipe['technique'] in selected_techniques)
    has_hdr = any(resource.get('Encoding') == 'Rgba16Float' for resource in resources)
    build.require(not has_hdr or (not has_forward and all(operation['kind'] == 'Raster'
                  for operation in runtime_operations(plan))),
                  'Capability', configuration, 'RGBA16Float attachments require a flat raster-only configuration.')
    if has_forward:
        validate_forward_passes(passes, is_clustered_forward, configuration)
        # A depth-only prepass has no lighting and never connects Baked Lighting.
        bake_modes = {operation.get('baked_lighting', False) for operation in plan['passes']
                      if operation['kind'] == 'Raster' and operation.get('configuration') != 'DepthOnly'}
        build.require(len(bake_modes) <= 1, 'Capability', configuration,
                      'Forward lighting passes must agree on Baked Lighting. Connect it to every forward lighting pass or disconnect it.')
        has_surface_charts = True in bake_modes
        for recipe in package['recipes']:
            if recipe['technique'] not in selected_techniques:
                continue
            for identity, key in recipe.get('forward_stages', {}).items():
                group, stage = identity.split(':')
                if group in forward.BAKED_LIGHTING_GROUPS and not has_surface_charts:
                    continue
                matches = [program for program in package['programs'] if program['key'] == key and program['profile'] == recipe['profile']]
                build.require(len(matches) == 1, 'Package', identity, 'missing forward support artifact')
                stages[(group, stage, recipe['profile'])] = matches[0]
    for color, depth in (('ColorAndDepth', 'DepthOnly'), ('MaskedColorAndDepth', 'MaskedDepthOnly')):
        if any(k[0] == color for k in stages) and any(k[0] == depth for k in stages):
            build.require(all(stages[(color, 'vertex', t)]['key'] == stages[(depth, 'vertex', t)]['key']
                              for t in package['profiles']), 'Configuration', configuration, 'geometry programs must match exactly')
    if any(k[0] == 'MaskedDepthOnly' for k in stages) and any(k[0] == 'DepthOnly' for k in stages):
        build.require(all(stages[('MaskedDepthOnly', 'fragment', t)]['key'] != stages[('DepthOnly', 'fragment', t)]['key']
                          for t in package['profiles']), 'Configuration', configuration,
                      'masked coverage requires a separately authored depth function')
    build.require(vertex_schemas and all(v == vertex_schemas[0] for v in vertex_schemas), 'Configuration', configuration,
                  'selected techniques must share one vertex interface')
    camera_targets = []
    for camera in cameras:
        choices = [c for c in plan['cameras'] if c['id'] == camera and c['active']]
        build.require(len(choices) == 1, 'Configuration', camera, 'active camera target required')
        camera_targets.append(lowered_resources(plan).index(choices[0]['target']))
    value_count, bindings, blocks, fields, uniform_interface = _lower_uniforms(package, stages)
    storage_buffers = buffers.lower_bindings(plan, stages, build)
    artifacts = {}
    for ordinal, (key, program) in enumerate(sorted(stages.items(), key=lambda x: (role(x[0][0], x[0][1]), TARGET_CODES[x[0][2]]))):
        program_name, stage, target = key
        descriptor = program['descriptor']
        is_ray = program_name in RAY_STAGE_PROGRAMS
        is_forward = (program_name, stage) in forward.ROLE_KEYS
        build.require(is_ray or is_forward or (all(e['kind'] == 'UniformBuffer' for e in descriptor['interface']['entries']) and
                      len(descriptor['interface']['entries']) == len(descriptor.get('layouts', []))),
                      'Configuration', program['id'], 'runtime profile admits only verified uniform bindings')
        expected = (ray.IMAGE_INPUTS
                    if is_ray and stage == 'vertex' else stage_inputs(program) if stage == 'vertex' else [])
        if stage == 'vertex' and any(p['Program'] == program_name and p.get('Selection') == 'Transparent' for p in passes):
            build.require(expected == STATIC_INPUTS, 'Configuration', program['id'],
                          'Use the flat RendererStatic vertex interface for Transparent draws.')
        build.require(stage != 'vertex' or is_ray or is_forward or expected in (STATIC_INPUTS, VISIBILITY_INPUTS),
                      'Configuration', program['id'], 'unsupported static/visibility vertex interface')
        build.require([{k: v for k, v in x.items() if k != 'name'} for x in descriptor['interface']['inputs']] == expected,
                      'Configuration', program['id'], 'static vertex/instance interface mismatch')
        artifact_name = Path(descriptor['artifact'])
        build.require(len(program['key']) == 64 and all(c in '0123456789abcdef' for c in program['key']) and
                      not artifact_name.is_absolute() and '..' not in artifact_name.parts,
                      'Package', 'PROGRAM_' + str(ordinal), 'invalid stage/artifact identity')
        artifact = build.read(path / 'programs' / program['key'] / artifact_name, 2 * 1024 * 1024)
        if target == 'spirv':
            build.require(len(artifact) % 4 == 0, 'Package', 'PROGRAM_' + str(ordinal), 'SPIR-V word size mismatch')
        elif target == 'dxil':
            build.require(artifact[:4] == b'DXBC', 'Package', 'PROGRAM_' + str(ordinal), 'DXIL artifact is not a container')
        else:
            artifact.decode('utf-8')
        entry = descriptor['entry']
        build.require(type(entry) is str and 0 < len(entry.encode()) <= MAX_ENTRY_BYTES and entry.isascii(),
                      'Package', program['id'], 'invalid stage entry name')
        names = _block_names(descriptor) if target == 'glsl' else []
        build.require(target != 'glsl' or is_forward or [n[0] for n in names] == sorted(b['slot'] for b in _stage_bindings(program_name, stage, bindings)),
                      'Package', program['id'], 'GLSL ES uniform blocks differ from the stage bindings')
        program_id = program['id']
        encoded_id = program_id.encode('utf-8')
        build.require(0 < len(encoded_id) <= MAX_PASS_NAME_BYTES and b'\0' not in encoded_id,
                      'Capacity', program_id, 'program debug name exceeds the runtime UTF-8 bound')
        artifacts[key] = {'ordinal': ordinal, 'program_id': program_id, 'descriptor': descriptor, 'bytes': artifact, 'entry': entry, 'blocks': names, 'textures': descriptor['interface'].get('textures', {}) if target == 'glsl' else {}}
    # CPU-visible interface: normalize only the renderer-supported visibility suffix
    # and repeated input contracts. Uniform schemas/bindings/layouts remain exact.
    reader_masks = {recipe.get('record_reader_mask', 0) for recipe in ray_recipes}
    build.require(len(reader_masks) <= 1, 'Package', configuration,
                  'native record reader dispatch differs between target artifacts')
    reader_mask = next(iter(reader_masks), 0)
    program_masks = {sum(1 << index for index, _ in recipe.get('program_computes', [])) for recipe in ray_recipes}
    build.require(len(program_masks) <= 1, 'Package', configuration,
                  'per-program kernels differ between target artifacts')
    program_compute_mask = next(iter(program_masks), 0)
    interface = {'version': 2, 'scene_shader': 'SceneShaderInputsV1',
                 **_cpu_vertex_interface(vertex_schemas[0], stages),
                 'uniform_schemas': uniform_interface}
    world_records = _world_records(plan, ray_recipes)
    # The runtime compares every publication with its input's layout digest, so a host need not be compiled for them.
    compiled_records = [record for record in world_records if
                        not buffers.is_external_input(plan['resources'][record['resource']]['shader_struct'])]
    if compiled_records:
        interface['world_records'] = compiled_records
    scene_versions = {r.get('scene_interface_version', 0) for r in ray_recipes}
    build.require(all(type(version) is int for version in scene_versions) and scene_versions <= {0, 1} and len(scene_versions) <= 1, 'Package', 'ray interface', 'inconsistent scene callback profile')
    warmup_profiles = [recipe.get('capture_warmup_samples', [0] * len(recipe.get('ray_programs', [None])))
                       for recipe in ray_recipes]
    build.require(all(type(counts) is list and len(counts) == len(recipe.get('ray_programs', [None])) and
                      len(counts) <= ray.MAX_RAY_PROGRAMS and
                      all(type(count) is int and 0 <= count <= settings.MAX_NUMERIC_VALUE for count in counts)
                      for recipe, counts in zip(ray_recipes, warmup_profiles)) and
                  all(counts == warmup_profiles[0] for counts in warmup_profiles),
                  'Package', 'capture warm-up', 'linked ray recipes must agree on bounded per-program warm-up counts')
    capture_warmup_samples = ((warmup_profiles[0] if warmup_profiles else []) + [0] * ray.MAX_RAY_PROGRAMS)[:ray.MAX_RAY_PROGRAMS]
    visibility_profiles = {r.get('visibility_buffer', False) for r in ray_recipes}
    ray_passes = [p for p in passes if p['Program'] == 'RayTracing']
    ray_pass_count = len(ray_passes)
    build.require(not has_visibility or all(p['Visibility'] != ABSENT for p in ray_passes), 'Capability', 'visibility',
                  'ordinary and visibility ray passes require separate configurations')
    has_ray = ray_pass_count != 0
    build.require(not has_ray or visibility_profiles == {has_visibility}, 'Configuration', 'visibility',
                  'ray visibility inputs must match scene_interface.visibility_buffer')
    persistent = ray.TECHNIQUE in selected_techniques and any(recipe.get('persistent_buffers', False) for recipe in ray_recipes)
    ray_path_capture = ray.TECHNIQUE in selected_techniques and any(recipe.get('ray_path_capture', False) for recipe in ray_recipes)
    capture_profile = ray.TECHNIQUE in selected_techniques and any(recipe.get('capture_profile', False) for recipe in ray_recipes)
    def uses_scene_slot(slot, name):
        # Both compute kernels share the optional scene tables. Each target must
        # agree on that union even when only the reader or writer refers to it.
        profiles = {key[2] for key in artifacts if key[:2] == ('RayTracing', 'compute')}
        used = {any(entry['binding'] == slot
                    for key, item in artifacts.items()
                    if key[0] in RAY_COMPUTE_PROGRAMS and key[1:] == ('compute', profile)
                    for entry in item['descriptor']['interface']['entries']) for profile in profiles}
        build.require(len(used) <= 1, 'ShaderInterface', name,
                      'target compute artifacts disagree on the optional scene binding')
        return used == {True}

    has_ltc_table = uses_scene_slot(ray.LTC_TABLE_SLOT, 'ltc_table')
    has_atmosphere_sky = uses_scene_slot(ray.ATMOSPHERE_SKY_SLOT, 'atmosphere_sky')
    has_aerial_perspective = uses_scene_slot(ray.AERIAL_PERSPECTIVE_SLOT, 'aerial_perspective')
    has_voxel_queries = ray.TECHNIQUE in selected_techniques and any(
        recipe.get('voxel_queries', False) for recipe in ray_recipes)
    has_field_queries = ray.TECHNIQUE in selected_techniques and any(
        recipe.get('field_queries', False) for recipe in ray_recipes)
    has_analytic_queries = ray.TECHNIQUE in selected_techniques and any(
        recipe.get('analytic_queries', False) for recipe in ray_recipes)
    failure_profiles = {any(entry['binding'] == ray.FAILURE_SLOT for entry in item['descriptor']['interface']['entries'])
                        for key, item in artifacts.items() if key[0] == 'RayTracing' and key[1] == 'compute'}
    build.require(len(failure_profiles) <= 1, 'ShaderInterface', 'failure_summary',
                  'targets of the linked ray kernel disagree whether they count failure reasons')
    has_light_transformer = any(operation['RayProgram'] in recipe.get('light_transformer_programs', [])
                                for operation in ray_passes for recipe in ray_recipes)
    build.require(not has_light_transformer or (persistent and ray_pass_count == 1 and
                  ray_passes[0]['Traversal'] == 'ComputeBvh' and ray_passes[0]['Buffer0'] != ABSENT),
                  'Capability', 'light_transformer', 'use one ComputeBvh scene compute pass wired to an embedding Buffer')
    recipe_keys = _routed_recipe_keys(package, configuration, stage_techniques, ray_recipes, roles)
    has_native_record = any('binding_slot' in use for operation in plan['passes']
                            for use in operation.get('persistent_buffers', []))
    record_strides = set()
    if has_native_record:
        for (name, stage, _), item in artifacts.items():
            if name not in RAY_STAGE_PROGRAMS or stage != 'compute':
                continue
            entries = [entry for entry in item['descriptor']['interface']['entries']
                       if entry['binding'] == buffers.FIRST_SLOT + buffers.NATIVE_RECORD_SLOT and 'fields' in entry]
            # A per-program kernel holds one program, which may leave the record untouched.
            is_program_kernel = name in RAY_PROGRAM_COMPUTES
            if is_program_kernel and not entries:
                continue
            is_reader = (name != 'RayTracing' if not is_program_kernel else
                         (reader_mask >> RAY_PROGRAM_COMPUTES.index(name)) & 1 == 1)
            build.require(len(entries) == 1 and entries[0]['kind'] == ('StorageRead' if is_reader else 'StorageReadWrite'),
                          'Package', configuration, 'native record access is missing from a cooked compute artifact')
            record_strides.add(entries[0]['size'])
        build.require(len(record_strides) == 1, 'Package', configuration,
                      'native record stride differs between target artifacts')
    deferred = [recipe for recipe in package['recipes'] if recipe['technique'] in selected_techniques
                and recipe.get('clustered_deferred', False)]
    can_refine = bool(deferred) and all(recipe.get('point_shadow_face_refinement', False) for recipe in deferred)
    lit = [recipe for recipe in package['recipes'] if recipe['technique'] in selected_techniques
           and 'forward_stages' in recipe]
    # A later package version also claims per-face point shadows, which a deferred resolve must understand.
    can_layer_terrain = bool(lit) and all(recipe.get('terrain_layers', False) for recipe in lit) and (
        can_refine or not deferred)
    return {'clustered_deferred': bool(deferred), 'point_shadow_face_refinement': can_refine, 'terrain_layers': can_layer_terrain,
            'recipe_keys': recipe_keys, 'capture_warmup_samples': capture_warmup_samples, 'light_transformer': has_light_transformer, 'ltc_table': has_ltc_table, 'atmosphere_sky': has_atmosphere_sky, 'aerial_perspective': has_aerial_perspective, 'analytic_queries': has_analytic_queries, 'voxel_queries': has_voxel_queries, 'field_queries': has_field_queries, 'failure_summary': failure_profiles == {True}, 'clustered_forward': is_clustered_forward, 'forward_lit': has_forward, 'persistent_buffers': persistent, 'ray_path_capture': ray_path_capture, 'capture_profile': capture_profile, 'visibility_buffer': has_visibility, 'scene_interface': scene_versions == {1}, 'path': path, 'package': package, 'plan': plan, 'resources': resources, 'passes': passes,
            'cameras': cameras, 'camera_targets': camera_targets, 'artifacts': artifacts,
            'uniform_values': value_count, 'bindings': bindings, 'blocks': blocks, 'fields': fields,
            'storage_buffers': storage_buffers, 'uniform_interface': uniform_interface,
            'native_record_stride': next(iter(record_strides), 0),
            'record_reader_mask': reader_mask,
            'program_compute_mask': program_compute_mask,
            'world_records': world_records,
            'external_inputs': _external_inputs(plan, world_records),
            'interface_identity': build.identity(interface),
            # The same interface without uniform schemas, for hosts that fill uniform values by name.
            'vertex_interface_identity': build.identity({**interface, 'uniform_schemas': []}),
            'generation': path.name}


def _routed_recipe_keys(package, configuration, selected_techniques, ray_recipes, roles):
    """Recipe keys of the selected techniques, one per (technique, profile) when it is unambiguous.

    The keys are the same digests as build-report.json inventory.recipes[].key, so the Renderer's device
    pipeline report can be joined with the offline cost inventory (#1253). Routes narrow a technique to
    the recipe IDs its raster nodes admit; a technique/profile with several remaining recipes emits no
    key rather than guessing which one the device prepared.
    """
    routed = {}
    for route in package.get('routes', []):
        if route['configuration'] == configuration:
            routed.setdefault(route['technique'], set()).update(route['recipe_ids'])
    keys = []
    for technique in sorted(selected_techniques):
        candidates = ray_recipes if technique == ray.TECHNIQUE else [r for r in package['recipes'] if r['technique'] == technique]
        if technique in routed:
            candidates = [r for r in candidates if r['state'].get('id') in routed[technique]]
        for profile in sorted({r['profile'] for r in candidates}, key=lambda target: TARGET_CODES[target]):
            unique = sorted({r['key'] for r in candidates if r['profile'] == profile})
            if len(unique) == 1:
                keys.append({'program': roles[technique], 'profile': profile, 'key': unique[0]})
    return keys


def _recipe_key_lines(contents):
    """Generated RECIPE_KEYS table; empty when no routed technique has an unambiguous key."""
    keys = contents.get('recipe_keys', [])
    if not keys:
        return []
    lines = [f'inline constexpr foundation::usize RECIPE_KEY_COUNT = {len(keys)};',
             '/// Pipeline recipe keys of the routed techniques; build-report.json inventory.recipes[].key in bytes.',
             'inline constexpr foundation::StaticArray<renderer::RenderGraphRecipeKey, RECIPE_KEY_COUNT> RECIPE_KEYS',
             '{', '    {']
    for entry in keys:
        code = PROGRAM_CODES[entry['program']]
        technique = ('static_cast<format::Technique>(' + str(code) + ')' if code >= LEGACY_PROGRAM_COUNT
                     else 'format::Technique::' + entry['program'])
        digest = bytes.fromhex(entry['key'])
        build.require(len(digest) == IDENTITY_BYTES, 'Package', entry['key'], 'recipe key is not a SHA-256 digest')
        lines.append('        {' + technique + ', format::ShaderTarget::' + TARGET_NAMES[entry['profile']] +
                     ', {{' + ', '.join(hex(b) for b in digest) + '}}},')
    lines += ['    },', '};']
    return lines


def _uniform_constants(contents):
    """Named logical value offsets for host code, one per schema field."""
    lines, names = [], set()
    for entry in contents['uniform_interface']:
        offset = entry['value_offset']
        for field in entry['schema']['fields']:
            name = 'UNIFORM_VALUE_' + entry['schema']['id'].upper() + '_' + field['id'].upper()
            build.require(name not in names, 'Schema', name, 'generated uniform value name collision; rename the field')
            names.add(name)
            lines += [f'/// First logical float32 value of {entry["schema"]["id"]}.{field["id"]} '
                      f'({build.SHAPES[field["type"]][1]} components) in RenderGraphItem::Uniforms.',
                      f'inline constexpr foundation::usize {name} = {offset};']
            offset += build.SHAPES[field['type']][1]
    return lines


def _format_plan_field(field, value, kinds):
    capacities = {'ShaderTextures': buffers.MAX_TEXTURES, 'ExternalInputs': len(buffers.EXTERNAL_INPUT_SLOTS),
                  'AdditionalSampledTextures': len(buffers.SAMPLED_TEXTURE_SLOTS) - 1}
    if field in capacities:
        capacity = capacities[field]
        slots = value + [ABSENT] * (capacity - len(value))
        return '{' + ', '.join('format::ABSENT' if slot == ABSENT else str(slot) for slot in slots) + '}'
    if field == 'Target':
        return 'format::ShaderTarget::' + TARGET_NAMES[value]
    if field == 'Program' and PROGRAM_CODES[value] >= LEGACY_PROGRAM_COUNT:
        return 'static_cast<format::Technique>(' + str(PROGRAM_CODES[value]) + ')'
    if field == 'ToneMappingExposure':
        return str(value) + 'F'
    if field == 'HasStorageTexture':
        return 'true'
    if isinstance(value, str):
        return 'format::' + kinds[field] + '::' + value
    return 'format::ABSENT' if value == ABSENT else str(value)


def _world_records(plan, recipes):
    """Bind the packed ABI to the targets that actually cook this configuration's named loads."""
    records = []
    targets = sorted({recipe['profile'] for recipe in recipes}, key=TARGET_CODES.get)
    for resource, value in sorted(plan['resources'].items()):
        record = value.get('shader_struct', {})
        if not record.get('world_data'):
            continue
        stride, count = record['stride'], record['count']
        build.require(targets and not buffers.is_native_record(record) and record['source'].endswith('.luslh'),
                      'Package', resource, 'Rebuild the World Data buffer with a shared PackedWords declaration.')
        buffers.validate_world_fields(value['world_fields'], stride, build, resource)
        word = ray.BUFFER_WORD_BYTES
        build.require(type(count) is int and 0 < count * stride <= ray.MAX_BUFFER_BYTES and
                      value['extent'][0] == (count * stride + word - 1) // word * word,
                      'Package', resource, 'Rebuild the World Data buffer with matching count and allocation.')
        layout = {'resource': resource, 'source': record['source'], 'type': record['type'],
                  'count': count, 'stride': stride, 'fields': value['world_fields']}
        if buffers.is_external_input(record):
            keys = {target: buffers.external_record_key(record['external_input'], record['type'], stride,
                                                        value['world_fields'], target, build) for target in targets}
        else:
            keys = {target: build.identity({'target': target, **layout}) for target in targets}
        records.append({**layout, 'keys': keys})
    return records


def _external_inputs(plan, world_records):
    """Runtime rows of the external inputs that a pass reads, in Pass::ExternalInputs index order."""
    layouts = {record['resource']: record for record in world_records}
    return [{'resource': resource, 'version': plan['resources'][resource]['shader_struct']['external_input']['version'],
             **{field: layouts[resource][field] for field in ('stride', 'count', 'keys')}}
            for resource in buffers.get_plan_external_inputs(plan)]


def _external_input_constants(inputs):
    if not inputs:
        return []
    lines = [f'inline constexpr foundation::usize EXTERNAL_INPUT_COUNT = {len(inputs)};',
             '/// Names, by index, that RenderGraph::SetExternalInput accepts.',
             'inline constexpr foundation::StaticArray<foundation::BorrowedView<const char>, EXTERNAL_INPUT_COUNT> '
             'EXTERNAL_INPUT_NAMES', '{', '    {']
    lines += ['        {' + json.dumps(row['resource']) + f', {len(row["resource"].encode())}' + '},' for row in inputs]
    lines += ['    },', '};',
              'inline constexpr foundation::StaticArray<format::ExternalInput, EXTERNAL_INPUT_COUNT> EXTERNAL_INPUTS',
              '{', '    {']
    for row in inputs:
        mask = sum(1 << TARGET_CODES[target] for target in row['keys'])
        digests = ', '.join('{' + ', '.join(map(str, bytes.fromhex(row['keys'][target]))) + '}' if target in row['keys']
                            else '{}' for target in sorted(TARGET_CODES, key=TARGET_CODES.get))
        lines.append(f'        {{{row["version"]}, {row["stride"]}, {row["count"]}, {mask}, {{{digests}}}}},')
    return lines + ['    },', '};']


def _world_record_constants(records):
    if not records:
        return []
    lines = ['namespace staging = runtime::render_script_staging;']
    scalars = {'float32': 'Float32', 'uint32': 'UInt32', 'int32': 'Int32'}
    layouts = []
    for index, record in enumerate(records):
        fields = f'WORLD_FIELDS_{index}'
        lines += [f'inline constexpr foundation::StaticArray<staging::WorldRecordField, {len(record["fields"])}> {fields}',
                  '{', '    {']
        for field in record['fields']:
            lines.append('        {' + json.dumps(field['name']) + ', staging::ValueType::' +
                         scalars[field['scalar']] + f', {field["lanes"]}, {field["offset"]}' + '},')
        lines += ['    },', '};']
        for target, digest in record['keys'].items():
            key = '{format::ShaderTarget::' + TARGET_NAMES[target] + ', {{' + ', '.join(map(str, bytes.fromhex(digest))) + '}}}'
            layouts.append('        {' + json.dumps(record['resource']) + ', ' + key +
                           f', {record["stride"]}, {record["count"]}, {fields}' + '},')
    return lines + [f'inline constexpr foundation::StaticArray<staging::WorldRecordLayout, {len(layouts)}> WORLD_RECORDS',
                    '{', '    {', *layouts, '    },', '};']


def _emit_runtime(path, destination, *, configuration='Default', name='DefaultGraph'):
    """Atomically emit a compiled header from a fully integrity-checked generation.

    The header has static artifact storage and neutral numeric plan records. It
    supports every admitted Metal/SPIR-V/WGSL/GLSL representation present in the
    package. Callers supply the installed renderer_composite recipe descriptions;
    no built-in source path/entry is guessed or duplicated. Existing destination
    is replaced only after the complete package and execution contract validate.
    """
    build.name(name, 'generated namespace')
    contents = _runtime_contents(path, configuration)
    plan, resources, passes, cameras = contents['plan'], contents['resources'], contents['passes'], contents['cameras']
    lines = ['#pragma once', '#include <ludus/foundation/base/compiler.h>',
             '#include <ludus/foundation/containers/static_array.hpp>',
             '#include <ludus/content/render_graph_format/runtime_package.h>',
             '#include <ludus/graphics/renderer/render_graph.hpp>', '', 'namespace ludus::render_graph_packages::' + name, '{',
             'namespace format = content::render_graph_format;', 'namespace renderer = graphics::renderer;', 'namespace rhi = graphics::rhi;',
             f'inline constexpr foundation::usize RESOURCE_COUNT = {len(resources)};',
             f'inline constexpr foundation::usize PASS_COUNT = {len(passes)};',
             f'inline constexpr foundation::usize CAMERA_COUNT = {len(cameras)};',
             '/// Logical float32 values each drawn RenderGraphItem supplies; zero when no technique binds uniforms.',
             f'inline constexpr foundation::usize UNIFORM_VALUE_COUNT = {contents["uniform_values"]};',
             f'inline constexpr foundation::usize UNIFORM_BINDING_COUNT = {len(contents["bindings"])};',
             f'inline constexpr foundation::usize UNIFORM_BLOCK_COUNT = {len(contents["blocks"])};',
             f'inline constexpr foundation::usize UNIFORM_FIELD_COUNT = {len(contents["fields"])};']
    if contents.get('world_records'):
        lines.insert(5, '#include <ludus/runtime/render_script_staging/world_record.hpp>')
        lines += _world_record_constants(contents['world_records'])
        lines += _external_input_constants(contents.get('external_inputs'))
    pass_names = [operation['id'] for operation in runtime_operations(plan)]
    for label in pass_names:
        build.require(0 < len(label.encode('utf-8')) <= MAX_PASS_NAME_BYTES and '\0' not in label,
                      'Capacity', label, 'pass debug name exceeds the runtime UTF-8 bound')
    lines += ['inline constexpr foundation::StaticArray<foundation::BorrowedView<const char>, PASS_COUNT> PASS_NAMES', '{', '    {']
    lines += ['        {' + json.dumps(label, ensure_ascii=True) + ', ' + str(len(label.encode('utf-8'))) + '},' for label in pass_names]
    lines += ['    },', '};']
    lines += [f'inline constexpr foundation::usize STORAGE_BUFFER_COUNT = {len(contents["storage_buffers"])};']
    lines += _uniform_constants(contents)
    kinds = {'Kind': 'Aspect', 'Program': 'Technique', 'ColorLoad': 'Load', 'DepthLoad': 'Load', 'ColorStore': 'Store',
             'DepthStore': 'Store', 'Stages': 'Visibility', 'Target': 'ShaderTarget', 'Traversal': 'RayTraversal',
             'ToneMappingCurve': 'DisplayCurve', 'Encoding': 'ColorEncoding', 'Selection': 'DrawSelection',
             'Antialiasing': 'SpatialAntialiasing'}
    tables = [('STORAGE_BUFFERS', contents['storage_buffers'], 'StorageBuffer', 'STORAGE_BUFFER_COUNT'), ('RESOURCES', resources, 'Resource', 'RESOURCE_COUNT'), ('PASSES', passes, 'Pass', 'PASS_COUNT'),
              ('UNIFORM_BINDINGS', contents['bindings'], 'UniformBinding', 'UNIFORM_BINDING_COUNT'),
              ('UNIFORM_BLOCKS', contents['blocks'], 'UniformBlock', 'UNIFORM_BLOCK_COUNT'),
              ('UNIFORM_FIELDS', contents['fields'], 'UniformField', 'UNIFORM_FIELD_COUNT')]
    for label, values, ty, count in tables:
        if not values:
            continue
        lines += [f'inline constexpr foundation::StaticArray<format::{ty}, {count}> {label}', '{', '    {']
        for value in values:
            cells = []
            for field, item in value.items():
                if field in ('schema', 'layouts'):
                    continue
                cell = _format_plan_field(field, item, kinds)
                cells.append(f'.{field} = {cell}' if label == 'PASSES' else cell)
            lines.append('        {' + ', '.join(cells) + '},')
        lines += ['    },', '};']
    lines += ['inline constexpr foundation::StaticArray<format::Camera, CAMERA_COUNT> CAMERAS', '{', '    {']
    lines += ['        {' + str(target) + '},' for target in contents['camera_targets']]
    view = lambda label, values: '{' + label + '.GetData(), ' + label + '.GetSize()}' if values else '{}'
    lines += ['    },', '};', '/// Return numeric plan and borrowed immutable record tables.',
              '[[nodiscard]] LUDUS_INLINE renderer::RenderGraphPlan MakePlan() noexcept', '{',
              '    return {{format::VERSION, RESOURCE_COUNT, PASS_COUNT, CAMERA_COUNT, UNIFORM_VALUE_COUNT,',
              '             UNIFORM_BINDING_COUNT, UNIFORM_BLOCK_COUNT, UNIFORM_FIELD_COUNT},',
              '        {RESOURCES.GetData(), RESOURCES.GetSize()}, {CAMERAS.GetData(), CAMERAS.GetSize()}, {PASSES.GetData(), PASSES.GetSize()},',
              '        ' + ', '.join(view(label, values) for label, values in
                                    [('UNIFORM_BINDINGS', contents['bindings']), ('UNIFORM_BLOCKS', contents['blocks']),
                                     ('UNIFORM_FIELDS', contents['fields'])]) + ', {PASS_NAMES.GetData(), PASS_NAMES.GetSize()}, ' + view('STORAGE_BUFFERS', contents['storage_buffers']) +
              (', {EXTERNAL_INPUTS.GetData(), EXTERNAL_INPUTS.GetSize()}, '
               '{EXTERNAL_INPUT_NAMES.GetData(), EXTERNAL_INPUT_NAMES.GetSize()}' if contents.get('external_inputs') else '') +
              '};', '}']
    identity = bytes.fromhex(contents['interface_identity'])
    lines += ['/// SHA-256 of the CPU-visible vertex/instance and uniform interface this host was compiled against (RG3).',
              '/// Runtime generations with another identity are rejected with RestartRequired.',
              'static_assert(renderer::SCENE_SHADER_INTERFACE_VERSION == 1);',
              'inline constexpr foundation::StaticArray<foundation::uint8, format::IDENTITY_BYTES> INTERFACE_IDENTITY', '{', '    {',
              '        ' + ', '.join(hex(b) for b in identity[:16]) + ',',
              '        ' + ', '.join(hex(b) for b in identity[16:]) + ',', '    },', '};']
    vertex_identity = bytes.fromhex(contents.get('vertex_interface_identity', contents['interface_identity']))
    lines += ['/// SHA-256 of the same interface without per-draw uniform schemas. A host that fills uniform values by',
              '/// name passes it to RenderGraphActivation::AdmitNamedUniforms to admit generations whose uniforms differ.',
              'inline constexpr foundation::StaticArray<foundation::uint8, format::IDENTITY_BYTES> VERTEX_INTERFACE_IDENTITY',
              '{', '    {',
              '        ' + ', '.join(hex(b) for b in vertex_identity[:16]) + ',',
              '        ' + ', '.join(hex(b) for b in vertex_identity[16:]) + ',', '    },', '};']
    artifact_labels = {}
    for key, item in sorted(contents['artifacts'].items(), key=lambda x: x[1]['ordinal']):
        ordinal = item['ordinal']
        label = 'PROGRAM_' + str(ordinal)
        artifact_labels[key] = (label, item)
        artifact = item['bytes']
        if key[2] == 'spirv':
            words = struct.unpack('<' + 'I' * (len(artifact) // 4), artifact)
            lines += [f'inline constexpr foundation::usize {label}_WORD_COUNT = {len(words)};',
                      f'inline constexpr foundation::StaticArray<foundation::uint32, {label}_WORD_COUNT> {label}', '{', '    {']
            for i in range(0, len(words), 8):
                lines.append('        ' + ', '.join(hex(w) for w in words[i:i + 8]) + ',')
            lines += ['    },', '};']
        elif key[2] == 'dxil':
            # A DXIL container is binary; emit its exact bytes like ludus_compile_shader's *_DXIL arrays.
            lines += [f'alignas(4) inline constexpr foundation::uint8 {label}[] = {{']
            for i in range(0, len(artifact), 16):
                lines.append('    ' + ', '.join(f'0x{b:02x}U' for b in artifact[i:i + 16]) + ',')
            lines += ['};']
        else:
            text = artifact.decode('utf-8')
            delimiter = 'RG' + str(ordinal)
            build.require(')' + delimiter + '"' not in text, 'Package', label, 'raw-string delimiter collision')
            if len(text.encode('utf-8')) > 65535:
                # Large linked ray programs exceed the portable C++ string-literal limit.
                # Character initializers preserve exact UTF-8 bytes without warning suppression.
                characters = ["'\\x%02x'" % byte for byte in text.encode('utf-8')] + ["'\\0'"]
                lines.append('inline constexpr char ' + label + '[] = {\n' +
                             '\n'.join(','.join(characters[start:start + 32]) + ','
                                       for start in range(0, len(characters), 32)) + '\n};')
            else:
                lines.append('inline constexpr char ' + label + '[] = R"' + delimiter + '(' + text + ')' + delimiter + '";')
    lines += _recipe_key_lines(contents)
    lines += ['/// Return cooked stage descriptions backed by immutable static storage.',
              '[[nodiscard]] LUDUS_INLINE renderer::RenderGraphPrograms MakePrograms(',
              '    const rhi::RasterShaderDescription& compositeVertex,',
              '    const rhi::RasterShaderDescription& compositeFragment) noexcept', '{', '    renderer::RenderGraphPrograms result;']
    for index, count in enumerate(contents.get('capture_warmup_samples', [])):
        if count:
            lines.append(f'    result.CaptureWarmupSamples[{index}] = {count};')
    if contents.get('recipe_keys'):
        lines.append('    result.RecipeKeys = {RECIPE_KEYS.GetData(), RECIPE_KEYS.GetSize()};')
    if contents.get('clustered_deferred', False):
        lines.extend(('    result.HasClusteredDeferred = true;', '    result.HasDirectionalNearCascades = true;'))
    if contents.get('point_shadow_face_refinement', False):
        lines.append('    result.HasPointShadowFaceRefinement = true;')
    if contents.get('terrain_layers', False):
        lines.append('    result.HasTerrainLayers = true;')
    if contents.get('clustered_forward', False):
        lines.append('    result.HasClusteredForward = true;')
    if contents.get('light_transformer', False):
        lines.append('    result.HasLightTransformer = true;')
    if contents.get('persistent_buffers', False):
        lines.append('    result.HasPersistentRayBuffers = true;')
    if contents.get('scene_interface', False):
        lines.append('    result.HasSceneShaderInterface = true;')
    if contents.get('visibility_buffer', False):
        lines.append('    result.HasVisibilityBuffer = true;')
    if contents.get('ray_path_capture', False):
        lines.append('    result.HasRayPathCapture = true;')
    if contents.get('ltc_table', False):
        lines.append('    result.HasLtcTable = true;')
    if contents.get('atmosphere_sky', False):
        lines.append('    result.HasAtmosphereSky = true;')
    if contents.get('aerial_perspective', False):
        lines.append('    result.HasAerialPerspective = true;')
    if contents.get('voxel_queries', False):
        lines.append('    result.HasVoxelQueries = true;')
    if contents.get('field_queries', False):
        lines.append('    result.HasFieldQueries = true;')
    if contents.get('analytic_queries', False):
        lines.append('    result.HasAnalyticQueries = true;')
        lines.append('    result.HasHalfPlaneQueries = true;')
        lines.append('    result.HasPlanarMaskQueries = true;')
        lines.append('    result.HasContourQueries = true;')
    # Generated headers always link the current ray kernel, which dispatches the uniform's tile region.
    if any(operation['kind'] == 'RayTracing' for operation in contents['plan']['passes']):
        lines.append('    result.HasRayTiles = true;')
    if contents.get('record_reader_mask'):
        lines.append(f"    result.RecordReaderMask = {contents['record_reader_mask']};")
    if contents.get('program_compute_mask'):
        lines.append(f"    result.ProgramComputeMask = {contents['program_compute_mask']};")
    for (program_name, stage, target), (label, item) in sorted(artifact_labels.items(), key=lambda pair: pair[1][1]['ordinal']):
        if program_name not in RAY_PROGRAM_COMPUTES:
            continue
        # The program's kernel shares the bindings, workgroup and interface of RayCompute, or of RecordReadCompute
        # when RecordReaderMask selects it; only the artifact differs.
        member = f'ProgramComputeArtifacts[{RAY_PROGRAM_COMPUTES.index(program_name)}]'
        field = TARGET_FIELDS[target]
        value = f'{{{label}.GetData(), {label}.GetSize()}};' if target == 'spirv' else label + ';'
        name = json.dumps(item['program_id'])
        lines += [f'    result.{member}.Stage = rhi::ShaderStage::Compute;',
                  f'    result.{member}.DebugName = {{{name}, sizeof({name}) - 1}};',
                  f'    result.{member}.{field} = ' + value,
                  f'    result.{member}.{field}Entry = ' + json.dumps(item['entry']) + ';']
    for program_name in (*PROGRAM_CODES, *forward.SUPPORT, *RAY_SUPPORT_PROGRAMS):
        stages_for_program = (forward.SUPPORT[program_name][1] if program_name in forward.SUPPORT else
                              ('compute',) if program_name in RAY_SUPPORT_PROGRAMS else
                              ('compute', 'vertex', 'fragment') if program_name == 'RayTracing' else ('vertex', 'fragment'))
        for stage in stages_for_program:
            member = program_name if program_name in RAY_SUPPORT_PROGRAMS else program_member(program_name, stage)
            declaration = member if program_name in forward.SUPPORT or program_name in RAY_SUPPORT_PROGRAMS or PROGRAM_CODES[program_name] < LEGACY_PROGRAM_COUNT else program_name + stage.title()
            keys = [key for key in artifact_labels if key[0] == program_name and key[1] == stage]
            if not keys:
                continue
            if program_name == 'NativeRayStages':
                lines.append('    result.NativeRayStages.Artifact.HasNativeRayStages = true;')
            lines.append('    result.' + member + '.Artifact.Stage = rhi::ShaderStage::' + stage.title() + ';')
            name = json.dumps(contents['artifacts'][keys[0]]['program_id'])
            lines.append(f'    result.{member}.Artifact.DebugName = {{{name}, sizeof({name}) - 1}};')
            if stage == 'vertex':
                input_values = ray.IMAGE_INPUTS if program_name in RAY_STAGE_PROGRAMS else stage_inputs(contents['artifacts'][keys[0]])
                constant = declaration.upper() + '_INPUT_COUNT'
                lines += [f'    static constexpr foundation::usize {constant} = {len(input_values)};',
                          f'    static constexpr foundation::StaticArray<rhi::RasterShaderInput, {constant}> {declaration}Inputs', '{', '        {']
                lines += ['            {' + str(value['location']) + ', rhi::RasterVertexFormat::' + value['format'] + '},' for value in input_values]
                lines += ['        },', '    };', f'    result.{member}.Inputs = {{{declaration}Inputs.GetData(), {declaration}Inputs.GetSize()}};']
            if program_name in RAY_STAGE_PROGRAMS:
                lines += ['    renderer::SetRenderGraphRayInterface(result.' + member + ', rhi::ShaderStage::' + stage.title() + ', result.HasPersistentRayBuffers, result.HasVisibilityBuffer, ' + ('true' if ray.requires_native_queries(contents['plan']) else 'false') + ');']
            if program_name in RAY_STAGE_PROGRAMS and stage == 'compute':
                shape = contents['artifacts'][keys[0]]['descriptor']['interface']['workgroup']
                for axis, dimension in enumerate(shape):
                    lines.append(f'    result.{member}.WorkgroupSize[{axis}] = {dimension};')
            if program_name in forward.SUPPORT:
                cluster_argument = 'true' if contents.get('clustered_forward', False) else 'false'
                interface = 'ForwardRealtimeFragment' if member == 'ForwardFragment' and cluster_argument == 'false' else member
                lines += [f'    renderer::SetRenderGraphForwardInterface(result.{member}, format::StageRole::{interface}, {cluster_argument});']
            stage_bindings = _stage_bindings(program_name, stage, contents['bindings'])
            if program_name in RAY_STAGE_PROGRAMS and stage == 'compute':
                # Slot order, as the runtime package decodes it; reflection order follows declaration order.
                entries = {entry['binding']: entry
                           for entry in contents['artifacts'][keys[0]]['descriptor']['interface']['entries']}
                if program_name in ('RayTracing', 'RecordReadCompute'):
                    # The writer and reader layouts differ at the record binding and share the union of scene tables.
                    # A per-program kernel uses its writer or reader layout, which must hold all of its bindings.
                    scene_slots = (ray.LTC_TABLE_SLOT, ray.ATMOSPHERE_SKY_SLOT, ray.AERIAL_PERSPECTIVE_SLOT)
                    is_reader_layout = program_name == 'RecordReadCompute'
                    for (other_name, other_stage, other_target), other in sorted(contents['artifacts'].items()):
                        if (other_name not in RAY_COMPUTE_PROGRAMS or other_name == program_name or
                                other_stage != stage or other_target != keys[0][2]):
                            continue
                        shares_layout = other_name in RAY_PROGRAM_COMPUTES and is_reader_layout == (
                            (contents['record_reader_mask'] >> RAY_PROGRAM_COMPUTES.index(other_name)) & 1 == 1)
                        for entry in other['descriptor']['interface']['entries']:
                            if entry['binding'] in scene_slots or shares_layout:
                                entries.setdefault(entry['binding'], entry)
                stage_bindings = [{'slot': slot, 'kind': entry['kind'], 'visibility': 'Compute', 'size': entry['size']}
                                  for slot, entry in sorted(entries.items())]
            if stage_bindings:
                constant = declaration.upper() + '_BINDING_COUNT'
                lines += [f'    static constexpr foundation::usize {constant} = {len(stage_bindings)};',
                          f'    static constexpr foundation::StaticArray<rhi::RasterBinding, {constant}> {declaration}Bindings', '{', '        {']
                lines += ['            {' + str(b['slot']) + ', rhi::RasterBindingKind::' + b.get('kind', 'UniformBuffer') + ', rhi::RasterVisibility::' +
                          b['visibility'] + ', ' + str(b['size']) + '},' for b in stage_bindings]
                lines += ['        },', '    };', f'    result.{member}.Bindings = {{{declaration}Bindings.GetData(), {declaration}Bindings.GetSize()}};']
            for key in sorted(keys, key=lambda k: TARGET_CODES[k[2]]):
                label, item = artifact_labels[key]
                field = TARGET_FIELDS[key[2]]
                value = f'{{{label}.GetData(), {label}.GetSize()}};' if key[2] == 'spirv' else label + ';'
                lines += [f'    result.{member}.Artifact.{field} = ' + value,
                          f'    result.{member}.Artifact.{field}Entry = ' + json.dumps(item['entry']) + ';']
                for slot, block in item['blocks']:
                    lines.append(f'    result.{member}.UniformBlocks[{slot}] = ' + json.dumps(block) + ';')
                for slot, texture in item.get('textures', {}).items():
                    lines.append(f'    result.{member}.TextureNames[{slot}] = ' + json.dumps(texture['name']) + ';')
                    lines.append(f'    result.{member}.TextureSamplers[{slot}] = ' + str(texture['sampler']) + ';')
    lines += ['    result.CompositeVertex = compositeVertex;', '    result.CompositeFragment = compositeFragment;', '    return result;', '}', '}']
    destination = Path(destination).absolute()
    destination.parent.mkdir(parents=True, exist_ok=True)
    build.atomic(destination, ('\n'.join(lines) + '\n').encode())
    return {'header': str(destination), 'stage': 'RG2', 'configuration': configuration,
            'resources': len(resources), 'passes': len(passes), 'cameras': cameras,
            'uniform_values': contents['uniform_values'], 'uniform_bindings': len(contents['bindings']),
            'interface_identity': contents['interface_identity'],
            'scene': next(p['scene'] for p in plan['passes'] if p['kind'] in ('Raster', 'RayTracing'))}


def encode_runtime_package(contents, *, magic=PACKAGE_MAGIC):
    """Serialize lowered contents field by field in little-endian order.

    magic is PACKAGE_MAGIC for runtime packages; cook_ray_path_capture passes
    RAY_PATH_CAPTURE_PACKAGE_MAGIC for its editor-only diagnostic generation.

    Layout (runtime_package.h): header of ten uint32 values (magic, version,
    resource/pass/camera counts, uniform value/binding/block/field counts and the
    stage count) plus interface and generation identities; resource, camera, pass,
    uniform binding, block and field records; then stage records with their static
    inputs, GLSL ES block names, entry name and artifact bytes, each byte string
    zero-padded to four bytes.
    """
    u32 = lambda *values: struct.pack('<' + 'I' * len(values), *values)
    aspects = {'Color': 0, 'Depth': 1, 'Buffer': 2}
    loads, stores = {'Clear': 0, 'Load': 1, 'Discard': 2}, {'Store': 0, 'Discard': 1}
    stages = sorted(contents['artifacts'].items(), key=lambda item: item[1]['ordinal'])
    record_stride = contents.get('native_record_stride', 0)
    reader_mask = contents.get('record_reader_mask', 0)
    program_compute_mask = contents.get('program_compute_mask', 0)
    has_named_textures = any(p.get('ShaderTextures') for p in contents['passes'])
    has_shader_texture_access = has_named_textures or any(p.get('HasStorageTexture') for p in contents['passes'])
    has_additional_sampled = any(p.get('AdditionalSampledTextures') for p in contents['passes'])
    has_shader_texture_clear = any(p.get('ShaderTextureClearMask') for p in contents['passes'])
    has_color_encodings = any('Encoding' in resource for resource in contents['resources'])
    has_program_names = any('program_id' in item for _, item in stages)
    has_selection = any('Selection' in record for record in contents['passes'])
    has_antialiasing = any('Antialiasing' in record for record in contents['passes'])
    has_scene_domains = any('SceneIntent' in record for record in contents['passes'])
    # Later versions imply every earlier capability, so a generation cooked before per-face shadow sizes cannot gain one.
    build.require(not has_antialiasing or contents.get('point_shadow_face_refinement', False), 'Package', 'Antialiasing',
                  'the generation predates per-face point shadows; build the graph again')
    build.require(not (has_scene_domains and contents.get('clustered_deferred', False)) or
                  contents.get('point_shadow_face_refinement', False), 'Package', 'Scene domains',
                  'the generation predates per-face point shadows; build the graph again')
    external_inputs = contents.get('external_inputs', [])
    build.require(not external_inputs or
                  (not contents.get('clustered_deferred', False) or contents.get('point_shadow_face_refinement', False)) and
                  (not contents.get('forward_lit', False) or contents.get('terrain_layers', False)),
                  'Package', 'External inputs', 'the generation predates layered terrain; build the graph again')
    has_atmosphere_lighting = any(key[0] == 'DeferredAtmosphereLighting' for key, _ in stages)
    version = (ATMOSPHERE_LIGHTING_PACKAGE_VERSION if has_atmosphere_lighting else
               EXTERNAL_INPUT_PACKAGE_VERSION if external_inputs else
               TERRAIN_LAYER_PACKAGE_VERSION if contents.get('terrain_layers', False) else
               SCENE_DOMAIN_PACKAGE_VERSION if has_scene_domains else
               SPATIAL_ANTIALIASING_PACKAGE_VERSION if has_antialiasing else
               POINT_SHADOW_FACE_PACKAGE_VERSION if contents.get('point_shadow_face_refinement', False) else
               DRAW_SELECTION_PACKAGE_VERSION if has_selection else
               COLOR_ENCODING_PACKAGE_VERSION if has_color_encodings else
               PROGRAM_NAME_PACKAGE_VERSION if has_program_names else
               PROGRAM_COMPUTE_PACKAGE_VERSION if program_compute_mask else
               NAMED_UNIFORM_PACKAGE_VERSION if contents['uniform_values'] else
               SHADER_TEXTURE_CLEAR_PACKAGE_VERSION if has_shader_texture_clear else
               SAMPLED_TEXTURES_PACKAGE_VERSION if has_additional_sampled else
               SHADER_TEXTURE_ACCESS_PACKAGE_VERSION if has_shader_texture_access else
               RECORD_READER_PACKAGE_VERSION if reader_mask else
               NATIVE_GRAPH_RECORD_PACKAGE_VERSION if record_stride else PACKAGE_VERSION)
    data = bytearray(u32(magic, version, len(contents['resources']), len(contents['passes']),
                         len(contents['camera_targets']), contents['uniform_values'], len(contents['bindings']),
                         len(contents['blocks']), len(contents['fields']), len(stages)))
    data += bytes.fromhex(contents['interface_identity']) + bytes.fromhex(contents['generation'])
    if version >= NAMED_UNIFORM_PACKAGE_VERSION:
        data += bytes.fromhex(contents.get('vertex_interface_identity', contents['interface_identity']))
    for r in contents['resources']:
        data += u32(r['Width'], r['Height'], aspects[r['Kind']], r['Backing'], r['IsSurface'], r['IsExported'],
                    r.get('ViewNumerator', 0), r.get('ViewDenominator', 1), r.get('BytesPerPixel', 0))
    for target in contents['camera_targets']:
        data += u32(target)
    for p in contents['passes']:
        data += u32(PROGRAM_CODES[p['Program']], p['Camera'], p['Color'], p['Depth'], loads[p['ColorLoad']],
                    stores[p['ColorStore']], loads[p['DepthLoad']], stores[p['DepthStore']], p['AllowsRepeatedCoverage'], p.get('SceneData', graph.scene_bundle.ALL_DATA), p['RayProgram'], p['Buffer0'], p['Buffer1'], p.get('Visibility', ABSENT), p.get('VisibilityDepth', ABSENT), p.get('AccumulationSamples', 0))
        data += struct.pack('<f', p.get('ToneMappingExposure', 0))
        data += u32(p.get('SourceColor', ABSENT))
        data += u32(p.get('DenoisingQuality', 0))
        data += u32(ray.TRAVERSAL_CODES.index(p.get('Traversal', 'NativeQuery')))
        data += u32(DISPLAY_CURVE_CODES.index(p.get('ToneMappingCurve', 'Reinhard')), p.get('WorkItemCount', 0))
        data += u32(int(p.get('HasStorageTexture', False)), 0)
        data += u32(p.get('ImageLaunchWidth', 0), p.get('ImageLaunchHeight', 0))
    for b in contents['bindings']:
        data += u32(PROGRAM_CODES[b['Program']], b['Slot'], VISIBILITY[b['Stages']], b['ValueOffset'], b['ValueCount'])
    for b in contents['blocks']:
        data += u32(b['Binding'], TARGET_CODES[b['Target']], b['Size'])
    for f in contents['fields']:
        data += u32(f['Binding'], TARGET_CODES[f['Target']], f['ValueOffset'], f['Components'], f['ByteOffset'])
    for (program_name, stage, target), item in stages:
        inputs = (ray.IMAGE_INPUTS
                  if program_name in RAY_STAGE_PROGRAMS and stage == 'vertex' else stage_inputs(item) if stage == 'vertex' else [])
        entry = item['entry'].encode()
        stage_role = (PERSISTENT_RAY_STAGE_ROLE if contents.get('persistent_buffers', False) else 11) if program_name == 'RayTracing' and stage == 'compute' and contents.get('scene_interface', False) else role(program_name, stage)
        if (program_name, stage) == ('ForwardLit', 'fragment'):
            stage_role = (CLUSTERED_FORWARD_FRAGMENT_ROLE if contents.get('clustered_forward', False)
                          else role('ForwardSurfaceChart', 'fragment') + 1)
        data += u32(stage_role, TARGET_CODES[target], len(inputs), len(entry), len(item['bytes']),
                    len(item['blocks']))
        if version >= PROGRAM_NAME_PACKAGE_VERSION:
            name = item['program_id'].encode('utf-8')
            data += u32(len(name)) + name + bytes(-len(name) % 4)
        if program_name in RAY_STAGE_PROGRAMS and stage == 'compute':
            workgroup = item['descriptor']['interface']['workgroup']
            build.require(workgroup in ray.SUPPORTED_WORKGROUP_SIZES, 'ShaderInterface', program_name,
                          'ray workgroup differs from the admitted compiler policy')
            data += u32(*workgroup)
        for value in inputs:
            data += u32(value['location'], FORMAT_CODES[value['format']])
        for slot, block in item['blocks']:
            encoded = block.encode()
            data += u32(slot, len(encoded)) + encoded + bytes(-len(encoded) % 4)
        if (program_name, stage) in forward.ROLE_KEYS:
            textures = item.get('textures', {})
            data += u32(len(textures))
            for slot, texture in sorted(textures.items(), key=lambda pair: int(pair[0])):
                text = texture['name'].encode()
                build.require(0 < len(text) <= MAX_ENTRY_BYTES, 'Package', texture['name'], 'combined sampler name exceeds runtime bounds')
                data += u32(int(slot), texture['sampler'], len(text)) + text + bytes(-len(text) % 4)
        for blob in (entry, item['bytes']):
            data += blob + bytes(-len(blob) % 4)
    if version >= NATIVE_GRAPH_RECORD_PACKAGE_VERSION:
        data += u32(record_stride)
    if version >= RECORD_READER_PACKAGE_VERSION:
        data += u32(reader_mask)
    storage = contents.get('storage_buffers', [])
    data += u32(len(storage))
    for buffer in storage:
        data += u32(buffer['Slot'], buffer['Stride'], buffer['Count'], buffer['IsReadOnly'])
    data += u32((SCENE_RESOURCE_LTC_TABLE if contents.get('ltc_table', False) else 0) |
                (SCENE_RESOURCE_FAILURE_SUMMARY if contents.get('failure_summary', False) else 0) |
                (SCENE_RESOURCE_LIGHT_TRANSFORMER if contents.get('light_transformer', False) else 0) |
                (SCENE_RESOURCE_ATMOSPHERE_SKY if contents.get('atmosphere_sky', False) else 0) |
                (SCENE_RESOURCE_AERIAL_PERSPECTIVE if contents.get('aerial_perspective', False) else 0) |
                (SCENE_RESOURCE_VOXEL_QUERIES if contents.get('voxel_queries', False) else 0) |
                (SCENE_RESOURCE_FIELD_QUERIES if contents.get('field_queries', False) else 0) |
                (SCENE_RESOURCE_ANALYTIC_QUERIES | SCENE_RESOURCE_HALF_PLANE_QUERIES | SCENE_RESOURCE_PLANAR_MASK_QUERIES
                 | SCENE_RESOURCE_CONTOUR_QUERIES
                 if contents.get('analytic_queries', False) else 0))
    data += u32(*contents.get('capture_warmup_samples', [0] * ray.MAX_RAY_PROGRAMS))
    keys = sorted(contents.get('recipe_keys', []),
                  key=lambda row: (PROGRAM_CODES[row['program']], TARGET_CODES[row['profile']]))
    data += u32(len(keys))
    for entry in keys:
        digest = bytes.fromhex(entry['key'])
        build.require(len(digest) == IDENTITY_BYTES, 'Package', entry['key'], 'recipe key is not a SHA-256 digest')
        data += u32(PROGRAM_CODES[entry['program']], TARGET_CODES[entry['profile']]) + digest
    for operation in runtime_operations(contents['plan']):
        label = operation['id'].encode('utf-8')
        build.require(0 < len(label) <= MAX_PASS_NAME_BYTES and b'\0' not in label,
                      'Capacity', operation['id'], 'pass debug name exceeds the runtime UTF-8 bound')
        data += u32(len(label)) + label + bytes(-len(label) % 4)
    # The decoder reads each trailing table from the version that introduced it, so a later version carries
    # every earlier table, empty when its feature is unused.
    if has_named_textures or version >= SAMPLED_TEXTURES_PACKAGE_VERSION:
        for p in contents['passes']:
            slots = p.get('ShaderTextures', [])
            data += u32(*slots, *([ABSENT] * (buffers.MAX_TEXTURES - len(slots))))
    if version >= SAMPLED_TEXTURES_PACKAGE_VERSION:
        for p in contents['passes']:
            slots = p.get('AdditionalSampledTextures', [])
            data += u32(*slots, *([ABSENT] * (len(buffers.SAMPLED_TEXTURE_SLOTS) - 1 - len(slots))))
    if version >= SHADER_TEXTURE_CLEAR_PACKAGE_VERSION:
        data += u32(*(p.get('ShaderTextureClearMask', 0) for p in contents['passes']))
    if version >= PROGRAM_COMPUTE_PACKAGE_VERSION:
        data += u32(program_compute_mask)
    if version >= COLOR_ENCODING_PACKAGE_VERSION:
        data += u32(*(int(resource.get('Encoding') == 'Rgba16Float') for resource in contents['resources']))
    if version >= DRAW_SELECTION_PACKAGE_VERSION:
        data += u32(*(DRAW_SELECTIONS.index(record.get('Selection', 'OpaqueAndMasked')) for record in contents['passes']))
    if version >= SPATIAL_ANTIALIASING_PACKAGE_VERSION:
        data += u32(*(graph.ANTIALIASING_MODES.index(record.get('Antialiasing', 'Off')) for record in contents['passes']))
    if version >= SCENE_DOMAIN_PACKAGE_VERSION:
        for record in contents['passes']:
            data += u32(record.get('SceneIntent', 0), record.get('SceneService', 0))
    if version >= EXTERNAL_INPUT_PACKAGE_VERSION:
        data += u32(len(external_inputs))
        for row in external_inputs:
            name = row['resource'].encode('utf-8')
            build.require(0 < len(name) <= MAX_PASS_NAME_BYTES and b'\0' not in name, 'Capacity', row['resource'],
                          f'the external input name exceeds {MAX_PASS_NAME_BYTES} UTF-8 bytes. Shorten its graph or node ID.')
            targets = sorted(row['keys'], key=TARGET_CODES.get)
            data += u32(row['version'], row['stride'], row['count'], sum(1 << TARGET_CODES[target] for target in targets))
            data += b''.join(bytes.fromhex(row['keys'][target]) for target in targets)
            data += u32(len(name)) + name + bytes(-len(name) % 4)
        for record in contents['passes']:
            slots = record.get('ExternalInputs', [])
            data += u32(*slots, *([ABSENT] * (len(buffers.EXTERNAL_INPUT_SLOTS) - len(slots))))
    build.require(len(data) <= MAX_RUNTIME_BYTES, 'Capacity', 'runtime package', 'runtime generation exceeds 16 MiB')
    return bytes(data)


RESOURCE_NAMES_SUFFIX = '.resources.json'
RESOURCE_NAMES_VERSION = 1


def resource_names_path(runtime_package):
    """Sidecar beside a runtime package naming its plan resources for editor inspection."""
    runtime_package = Path(runtime_package)
    return runtime_package.with_name(runtime_package.name + RESOURCE_NAMES_SUFFIX)


def _is_timing_stage(program, role, stage):
    # Forward and deferred recipes share their support table across the selected configuration.
    # The depth prepass binds the material vertex and depth fragment, without the color resolve.
    if program == role:
        return True
    if (role, stage) not in forward.ROLE_KEYS:
        return False
    if program == 'DepthOnly':
        return (role, stage) in (('ForwardLit', 'vertex'), ('ForwardDepth', 'fragment'))
    return program == 'ColorAndDepth' and role != 'ForwardDepth'


def _timing_context(contents):
    """Describe only the stage artifacts lowered for each mapped raster operation.

    Source paths and hashes come from the immutable build snapshot. A binding is
    navigation context, never evidence that a stage ran for a particular pixel.
    """
    package = contents['package']
    source_map = package.get('source_map', {})
    hashes = package.get('provenance', {})
    plan = contents['plan']
    contexts = {}
    for operation, record in zip(runtime_operations(plan), contents['passes'], strict=True):
        if operation['kind'] not in ('Raster', 'Upscale'):
            continue
        stages = []
        seen = set()
        for (role, stage, profile), artifact in sorted(contents['artifacts'].items()):
            if not _is_timing_stage(record['Program'], role, stage):
                continue
            program = artifact['program_id']
            binding = program, stage, profile
            if binding in seen:
                continue
            compiled = source_map.get('programs', {}).get(program, {})
            source = compiled.get('authored', compiled)
            path = source.get('source')
            if path in hashes and source.get('function'):
                seen.add(binding)
                stages.append({'stage': stage, 'profile': profile, 'program': program, 'path': path,
                               'function': source['function'], 'sha256': hashes[path]})
        path = operation['source']
        contexts[operation['id']] = {'path': path, 'sha256': hashes.get(path, ''),
                                     'configuration': operation.get('asset_configuration', ''), 'stages': stages}
    return {'configuration': plan['configuration'], 'manifest': source_map.get('build_manifest', ''),
            'contexts': contexts, 'omitted': [f"{item['instance']}/{node}" for item in plan.get('activity', [])
                                               for node in item.get('omitted_passes', [])]}


def encode_resource_names(contents, *, runtime_identity=""):
    """Name each plan resource in record order, for tools that inspect a generation.

    The runtime package carries numeric records only. Record i is the i-th authored
    resource in sorted expanded-ID order (`<graph id>/<node id>`, with subgraph
    instance IDs between them), matching lower_plan. The generation identity ties
    the names to exactly one package; runtime activation never reads this file.
    """
    plan = contents['plan']
    names = lowered_resources(plan)
    entries = [{'name': name, 'type': plan['resources'][name]['type'], 'format': plan['resources'][name]['format'],
                'extent': list(plan['resources'][name]['extent'])} for name in names]
    # Expanded operation IDs let a canvas node (Raster, Subgraph, Export, Present) find what it wrote or read.
    operations = []
    for operation in plan['passes']:
        if operation['kind'] in ('Raster', 'RayTracing', 'Upscale', 'Accumulate', 'ToneMap', 'Denoise', 'Antialias'):
            attachments = {aspect: {'resource': value['resource'], 'load': value['load'], 'store': value['store']}
                           for aspect, value in sorted(operation['attachments'].items())}
        else:
            attachments = {'texture': {'resource': operation['resource']}}
        operations.append({'id': operation['id'], 'kind': operation['kind'], 'source': operation['source'],
                           'attachments': attachments})
    cameras = [{'id': camera['id'], 'target': camera['target']} for camera in plan['cameras'] if camera['target']]
    # Per-draw uniform fields in logical value order, so a host can fill RenderGraphItem::Uniforms by name.
    uniforms = []
    for schema in contents.get('uniform_interface', []):
        offset = schema['value_offset']
        fields = []
        for field in schema['schema']['fields']:
            components = build.SHAPES[field['type']][1]
            fields.append({'id': field['id'], 'type': field['type'], 'value_offset': offset, 'components': components})
            offset += components
        uniforms.append({'schema': schema['schema']['id'], 'value_offset': schema['value_offset'], 'fields': fields})
    document = {'version': RESOURCE_NAMES_VERSION, 'generation': contents['generation'], 'resources': entries,
                'operations': operations, 'cameras': cameras, 'uniforms': uniforms}
    # What each pass serves per scene role, and the Scene that supplies it, for tools that explain participation.
    services = [{'operation': operation['id'], 'roles': operation['scene_service']}
                for operation in plan['passes'] if 'scene_service' in operation]
    collections = build.collections.for_execution(contents, build)
    if collections:
        document[build.collections.FIELD] = collections
    inventory = operation_plan.for_execution(contents, build)
    if inventory:
        document['operation_inventory'] = inventory
    if contents.get('external_inputs'):
        document['external_inputs'] = [
            {'name': row['resource'], 'type': plan['resources'][row['resource']]['shader_struct']['type'],
             'capacity': row['count'], 'stride': row['stride']} for row in contents['external_inputs']]
    if services:
        scene = next(operation['scene'] for operation in plan['passes'] if 'scene_service' in operation)
        document['scene'] = {'id': scene, 'services': services}
        if 'scene_domains' in plan:
            document['scene']['declaration'] = plan['scene_domains']
    vertex_identity = contents.get('vertex_interface_identity', contents.get('interface_identity'))
    if vertex_identity is not None:
        document['vertex_interface_identity'] = vertex_identity
    if contents.get('ray_path_capture'):
        # Keep the authored program IDs, not the merged kernel's generated entry point.
        document['ray_programs'] = {
            operation['id']: ray.callback_programs(ray.program_tuple(operation['pipeline']))
            for operation in runtime_operations(plan) if operation['kind'] == 'RayTracing'
        }
        if contents.get('source_generation'):
            document['source_generation'] = contents['source_generation']
    if runtime_identity:
        document['runtime_sha256'] = runtime_identity
        document['timing_context'] = _timing_context(contents)
        # RenderGraph scopes each cooked pass by its one-based ordinal. A scope
        # can contain several native measurements (each has a scope pass index).
        # Ray execution can encode other authored operations inside its leading scope.
        # This sidecar has no per-native-operation mapping for that ordered graph.
        document['gpu_scopes'] = [
            {'scope_identity': index, 'operations': [operation['id']]}
            for index, operation in enumerate(runtime_operations(plan), start=1)
            if operation['kind'] in ('Raster', 'Upscale')
        ]
    return (json.dumps(document, indent=2, sort_keys=True) + '\n').encode()


def _cook_runtime(path, destination, *, configuration='Default', is_raster_fallback=False, dropped_exports=(),
                  runtime_profile=None, available_capabilities=None):
    contents = _runtime_contents(path, configuration, dropped_exports, runtime_profile=runtime_profile)
    build.require(not contents['ray_path_capture'], 'Capability', 'ray path capture',
                  'diagnostic ray path capture builds are never cooked into runtime packages')
    build.require(not contents['capture_profile'], 'Capability', 'capture profile',
                  'capture profile builds are cooked with cook_capture_profile, never into runtime packages')
    build.require(not is_raster_fallback or all(operation['kind'] != 'RayTracing'
                  for operation in runtime_operations(contents['plan'])),
                  'Configuration', configuration, 'A browser raster fallback cannot contain a compute or ray pass.')
    if available_capabilities is not None:
        operation_plan.for_execution(contents, build, available_capabilities)
        build.collections.for_execution(contents, build, available_capabilities)
    data = encode_runtime_package(contents)
    destination = Path(destination).absolute()
    destination.parent.mkdir(parents=True, exist_ok=True)
    # Names first: a reader that sees the new package always finds its matching names.
    build.atomic(resource_names_path(destination), encode_resource_names(contents, runtime_identity=build.digest(data)))
    build.atomic(destination, data)
    return {'runtime_package': str(destination), 'resource_names': str(resource_names_path(destination)),
            'stage': 'RG3', 'configuration': configuration,
            'generation': contents['generation'], 'interface_identity': contents['interface_identity'],
            'sha256': build.digest(data), 'bytes': len(data), 'resources': len(contents['resources']), 'passes': len(contents['passes']),
            'uniform_values': contents['uniform_values'], 'uniform_bindings': len(contents['bindings']),
            'stages': len(contents['artifacts']), 'profiles': sorted({key[2] for key in contents['artifacts']}),
            'script_interface': script_interface(contents['plan'])}


def cook_runtime(path, destination, *, configuration='Default', is_raster_fallback=False, dropped_exports=(),
                 runtime_profile=None, available_capabilities=None):
    """Write a runtime-loadable generation for atomic activation (RG3).

    By default, contains the same plan records, uniform tables, stage artifacts and
    interface identity as emit_runtime's header. runtime_profile selects one player
    target before deriving its uniform tables and interface identity.
    The destination is replaced atomically only after full package
    verification. When supplied, available_capabilities checks scoped operation requirements
    against an explicit device inventory before publication. Actual device admission still
    runs at activation. dropped_exports names diagnostic exports a shipping cook removes with
    every pass that only they need (render_graph_strip).
    """
    try:
        return _cook_runtime(path, destination, configuration=configuration, is_raster_fallback=is_raster_fallback,
                             dropped_exports=dropped_exports, runtime_profile=runtime_profile,
                             available_capabilities=available_capabilities)
    except (KeyError, TypeError, ValueError, IndexError, UnicodeError, struct.error) as error:
        build.fail('Package', str(path), 'malformed execution metadata: ' + str(error))


def _cook_ray_path_capture(path, destination, *, configuration='Default', source_generation=None):
    contents = _runtime_contents(path, configuration)
    build.require(contents['ray_path_capture'], 'Capability', 'ray path capture',
                  'the build was not linked with the ray path capture variant')
    contents['source_generation'] = source_generation
    data = encode_runtime_package(contents, magic=RAY_PATH_CAPTURE_PACKAGE_MAGIC)
    destination = Path(destination).absolute()
    destination.parent.mkdir(parents=True, exist_ok=True)
    build.atomic(resource_names_path(destination), encode_resource_names(contents, runtime_identity=build.digest(data)))
    build.atomic(destination, data)
    return {'ray_path_capture_package': str(destination), 'resource_names': str(resource_names_path(destination)),
            'configuration': configuration, 'generation': contents['generation'],
            'interface_identity': contents['interface_identity'], 'bytes': len(data),
            'passes': len(contents['passes']), 'profiles': sorted({key[2] for key in contents['artifacts']})}


def _cook_capture_profile(path, destination, *, configuration='Default'):
    contents = _runtime_contents(path, configuration)
    build.require(contents['capture_profile'], 'Capability', 'capture profile',
                  'the build was not linked with the capture profile')
    data = encode_runtime_package(contents, magic=CAPTURE_PROFILE_PACKAGE_MAGIC)
    destination = Path(destination).absolute()
    destination.parent.mkdir(parents=True, exist_ok=True)
    build.atomic(resource_names_path(destination), encode_resource_names(contents, runtime_identity=build.digest(data)))
    build.atomic(destination, data)
    return {'capture_profile_package': str(destination), 'resource_names': str(resource_names_path(destination)),
            'configuration': configuration, 'generation': contents['generation'],
            'interface_identity': contents['interface_identity'], 'sha256': build.digest(data), 'bytes': len(data),
            'passes': len(contents['passes']), 'profiles': sorted({key[2] for key in contents['artifacts']})}


def cook_capture_profile(path, destination, *, configuration='Default'):
    """Write the frame capture generation of a capture profile build.

    The layout is cook_runtime's, with CAPTURE_PROFILE_PACKAGE_MAGIC in place of
    PACKAGE_MAGIC: RenderGraphPackage::Decode and every interactive host refuse it,
    and only RenderGraphPackage::DecodeCaptureProfile admits it, so its larger
    shadow-query budget never reaches a viewport. The build must have been linked
    with capture_profile=True. The destination is replaced atomically.
    """
    try:
        return _cook_capture_profile(path, destination, configuration=configuration)
    except (KeyError, TypeError, ValueError, IndexError, UnicodeError, struct.error) as error:
        build.fail('Package', str(path), 'malformed execution metadata: ' + str(error))


def cook_ray_path_capture(path, destination, *, configuration='Default', source_generation=None):
    """Write the editor-only diagnostic generation of a ray path capture build.

    The layout is cook_runtime's, with RAY_PATH_CAPTURE_PACKAGE_MAGIC in place of
    PACKAGE_MAGIC: RenderGraphPackage::Decode, and so every runtime host, refuses
    it, and only RenderGraphPackage::DecodeRayPathCapture admits it. The build must
    have been linked with ray_path_capture=True; a plain build is rejected, as
    cook_runtime rejects a capture build. The destination is replaced atomically.
    """
    try:
        return _cook_ray_path_capture(path, destination, configuration=configuration, source_generation=source_generation)
    except (KeyError, TypeError, ValueError, IndexError, UnicodeError, struct.error) as error:
        build.fail('Package', str(path), 'malformed execution metadata: ' + str(error))


def emit_runtime(path, destination, *, configuration='Default', name='DefaultGraph'):
    """Emit only a complete qualified plan; preserve destination on malformed input.

    See the shared numeric format and Renderer contract. No compiler/GPU calls.
    """
    try:
        return _emit_runtime(path, destination, configuration=configuration, name=name)
    except (KeyError, TypeError, ValueError, IndexError, UnicodeError, struct.error) as error:
        build.fail('Package', str(path), 'malformed execution metadata: ' + str(error))
