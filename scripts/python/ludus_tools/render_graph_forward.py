"""The opt-in forward material ABI reuses renderer-owned recipes and preparation.

A recipe whose source is LUSL (`.lusl`) is lowered once per build (render_graph_language.lower_engine_recipe), and
its wrappers include the generated module in place of the source.
"""
import re

from . import render_graph_language as language

PROFILE = {'version': 1, 'profile': 'ForwardLit'}
DEFERRED_PROFILE = {'version': 1, 'profile': 'ClusteredDeferred'}
CLUSTERED_PROFILE = {'version': 1, 'profile': 'ClusteredForward'}
# Appended roles preserve every historical raster/ray role and record width.
SUPPORT = {
    'ForwardLit': ('renderer_authored', ('vertex', 'fragment')),
    'ForwardSurfaceChart': ('renderer_authored', ('fragment',)),
    'ForwardShadow': ('renderer_authored_shadow', ('fragment',)),
    'ForwardOutput': ('renderer_output', ('vertex', 'fragment')),
    'ForwardFlatShadow': ('renderer_shadow', ('fragment',)),
    'ForwardDepth': ('renderer_clustered_authored_depth', ('fragment',)),
    'DeferredGBuffer': ('renderer_deferred_material', ('fragment',)),
    'DeferredLighting': ('renderer_deferred_lighting', ('vertex', 'fragment')),
    'DeferredAtmosphereLighting': ('renderer_atmosphere_deferred', ('fragment',)),
    'DeferredDepthCopy': ('renderer_deferred_depth', ('fragment',)),
    # Package version 31: the G-buffer fragment without the coverage discard, drawn for opaque materials.
    'DeferredOpaqueGBuffer': ('renderer_deferred_material', ('fragment',)),
    # Package version 36: the G-buffer fragment for GI Probe Receivers of a pass with Baked Lighting connected.
    'DeferredProbeGBuffer': ('renderer_deferred_material', ('fragment',)),
    # Package version 37: the G-buffer fragment for static surfaces with a ready chart in the same passes.
    'DeferredSurfaceChartGBuffer': ('renderer_deferred_material', ('fragment',)),
}
# The G-buffer groups wrap the authored material; the opaque one compiles it with LUDUS_OPAQUE_COVERAGE, the probe
# one adds the baked probe volume's diffuse bounce and the chart one adds the surface chart's baked diffuse.
GBUFFER_GROUPS = ('DeferredGBuffer', 'DeferredOpaqueGBuffer', 'DeferredProbeGBuffer', 'DeferredSurfaceChartGBuffer')
# Groups emitted only for passes with a connected SceneBakedLighting input.
BAKED_LIGHTING_GROUPS = ('ForwardSurfaceChart', 'DeferredProbeGBuffer', 'DeferredSurfaceChartGBuffer')
LIGHTING_GROUPS = ('DeferredLighting', 'DeferredAtmosphereLighting')
ROLE_KEYS = [('ForwardLit', 'vertex'), ('ForwardLit', 'fragment'), ('ForwardShadow', 'fragment'),
             ('ForwardOutput', 'vertex'), ('ForwardOutput', 'fragment'), ('ForwardFlatShadow', 'fragment'),
             ('ForwardDepth', 'fragment'), ('DeferredGBuffer', 'fragment'), ('DeferredLighting', 'vertex'),
             ('DeferredLighting', 'fragment'), ('DeferredDepthCopy', 'fragment'), ('DeferredOpaqueGBuffer', 'fragment'), ('ForwardSurfaceChart', 'fragment'),
             ('DeferredProbeGBuffer', 'fragment'), ('DeferredSurfaceChartGBuffer', 'fragment'), ('DeferredAtmosphereLighting', 'fragment')]
MEMBERS = ['ForwardVertex', 'ForwardFragment', 'ForwardShadow', 'LightingVertex', 'LightingFragment', 'LightingShadow', 'ForwardDepth', 'DeferredGBufferFragment', 'DeferredLightingVertex', 'DeferredLightingFragment', 'DeferredDepthCopyFragment', 'DeferredOpaqueGBufferFragment', 'ForwardSurfaceChartFragment', 'DeferredProbeGBufferFragment', 'DeferredSurfaceChartGBufferFragment', 'DeferredAtmosphereLightingFragment']
# The layout headers material_layout derives the forward material layout from.
LAYOUT_OWNERS = ('lighting_layout.h', 'renderer_environment_layout.h')
INPUTS = [{'location': i, 'format': 'Float3' if i in (0, 7) else 'Float2' if i in (6, 13, 15) else 'Float4'} for i in range(16)]


def is_forward(technique):
    return technique.get('scene_interface') in (PROFILE, CLUSTERED_PROFILE, DEFERRED_PROFILE)


def is_clustered(technique):
    return technique.get('scene_interface') in (CLUSTERED_PROFILE, DEFERRED_PROFILE)


def is_deferred(technique):
    return technique.get('scene_interface') == DEFERRED_PROFILE


def support_program(techniques, group, stage):
    owner = next(item for item in techniques.values() if is_forward(item))
    if group == 'DeferredLighting' and stage == 'fragment':
        return 'DeferredLighting'
    if group == 'ForwardLit':
        return owner[stage]
    if group == 'ForwardDepth' and 'DefaultStaticOpaque.DepthOnly' in techniques:
        return techniques['DefaultStaticOpaque.DepthOnly']['fragment']
    return group + stage.title()


def material_layout(snapshot, build, is_clustered_profile=False):
    """Derive the fixed material layout from its existing host/shader owners."""
    lighting = snapshot.files['_ludus_forward/lighting_layout.h'].decode()
    environment = snapshot.files['_ludus_forward/renderer_environment_layout.h'].decode()
    def constant(text, name):
        match = re.search(r'\b' + name + r'(?:\s*=\s*|\s+)([0-9]+)', text)
        build.require(match is not None, 'Layout', name, 'missing owned forward layout constant')
        return int(match[1])
    word = 16
    light_count = 'CLUSTERED_LIGHT_COUNT' if is_clustered_profile else 'FORWARD_LIGHT_COUNT'
    shadow_offset = (constant(lighting, 'FORWARD_HEADER_WORDS') + constant(lighting, light_count) * constant(lighting, 'FORWARD_LIGHT_WORDS')) * word
    surface_offset = shadow_offset + constant(lighting, 'SHADOW_REGION_CAPACITY') * constant(lighting, 'SHADOW_REGION_WORDS') * word
    grid_offset = surface_offset
    if is_clustered_profile:
        surface_offset += (constant(lighting, 'CLUSTERED_GRID_ROWS') + 2) * word
    names = ('Tint', 'UvTransform', 'Options', 'Pbr', 'Emission', 'EnvironmentIrradiance', 'EnvironmentRadiance', 'BakeScale', 'BakeUv', 'Lights')
    offsets = {name: index * word for index, name in enumerate(names)}
    coefficients = constant(environment, 'LUDUS_ENVIRONMENT_SH_COEFFICIENTS')
    hair_words = constant(environment, 'LUDUS_HAIR_CARD_PARAMETER_WORDS')
    skin_words = constant(environment, 'LUDUS_SKIN_PARAMETER_WORDS')
    offsets.update(ShadowData=shadow_offset, SurfaceMap=surface_offset, Authored=surface_offset + word, IrradianceSh=surface_offset + 2 * word,
                   HairStrand=surface_offset + (2 + coefficients) * word, HairHighlights=surface_offset + (3 + coefficients) * word,
                   SkinScattering=surface_offset + (2 + coefficients + hair_words) * word)
    if is_clustered_profile:
        offsets.update(GridRows=grid_offset, GridMinimum=grid_offset + 3 * word, GridScale=grid_offset + 4 * word)
    shapes = {name: 'Float4Array' if name in ('Lights', 'ShadowData', 'IrradianceSh', 'GridRows') else 'Float4' for name in offsets}
    return {'offsets': offsets, 'shapes': shapes, 'size': surface_offset + (2 + coefficients + hair_words + skin_words) * word}


def expand(programs, techniques, snapshot, helper, build, has_surface_charts=False, *, luslc=None, lusl_style='strict'):
    selected = [technique for technique in techniques.values() if is_forward(technique)]
    if not selected:
        return programs
    build.require(len(selected) == 1 and selected[0]['id'] == 'DefaultStaticOpaque.ColorAndDepth',
                  'Capability', 'ForwardLit', 'assign the forward scene profile to one opaque ColorAndDepth technique')
    is_deferred_profile = is_deferred(selected[0])
    is_clustered_profile = is_clustered(selected[0])
    recipes = build.document(build.read(helper / 'recipes.json'), 'renderer recipes')
    # Capture the renderer manifest and its literal shader closure; consumers never guess paths/entries.
    build.require('_ludus_forward/recipes.json' not in snapshot.files, 'Source', 'ForwardLit', 'reserved engine forward helper path')
    captured = set()
    snapshot.capture('_ludus_forward/recipes.json', build.read(helper / 'recipes.json', build.MAX_HELPER_FILE),
                     external=helper / 'recipes.json')
    def capture(filename):
        relative = '_ludus_forward/' + filename
        if relative in captured:
            return
        build.require(relative not in snapshot.files, 'Source', relative, 'reserved engine forward helper path')
        captured.add(relative)
        data = build.read(helper / filename, build.MAX_HELPER_FILE)
        snapshot.capture(relative, data, external=helper / filename)
        # LUSL names Slang libraries with `extern slang "path"` as well as headers with `#include`.
        pattern = language.NAMED_PATH if filename.endswith(language.LANGUAGE_FILES) else re.compile(
            r'^\s*#\s*include\s+"([^"\n]+)"', re.M)
        for child in pattern.findall(data.decode()):
            capture(child)

    def include(recipe_name, recipe, selected=None):
        """Capture a recipe and return the snapshot path its wrappers include and the prefix they write before it:
        the source after a `#define` of each `selected` macro, or a LUSL source's generated module for its manifest
        `defines` with the `selected` macros set to one."""
        selected = selected or ()
        capture(recipe['source'])
        relative = '_ludus_forward/' + recipe['source']
        if language.is_language_source(recipe['source']) is False:
            return relative, ''.join('#define ' + macro + ' 1\n' for macro in selected)
        configuration = {**recipe.get('defines', {}), **{macro: 1 for macro in selected}}
        suffix = 'Forward' + ''.join(part.title() for part in recipe_name.split('_'))
        return language.lower_engine_recipe(snapshot, helper, build, relative, luslc=luslc, style=lusl_style,
                                            suffix=suffix, configuration=configuration), ''
    # material_layout reads the host/shader layout owners, which the LUSL lit recipe reaches only through their
    # generated LUSL views.
    for owner in LAYOUT_OWNERS:
        capture(owner)
    technique = selected[0]
    depth = techniques.get('DefaultStaticOpaque.DepthOnly')
    build.require(depth is None or (is_clustered_profile and depth['vertex'] == technique['vertex']), 'Capability', 'ClusteredForward',
                  'use a clustered profile and the same authored geometry program for the depth prepass and color')
    build.require(is_deferred_profile is False or programs.get('DeferredLighting', {}).get('stage') == 'fragment',
                  'Capability', 'ClusteredDeferred', 'an authored DeferredLighting fragment callback is required')
    result = dict(programs)
    for group, (recipe_name, stages) in SUPPORT.items():
        if group in BAKED_LIGHTING_GROUPS and not has_surface_charts:
            continue
        # Clustered profiles consume the bake through the deferred G-buffer groups, not the forward chart fragment.
        if group == 'ForwardSurfaceChart' and is_clustered_profile:
            continue
        if group.startswith('Deferred') and not is_deferred_profile:
            continue
        if group == 'ForwardDepth' and not is_clustered_profile:
            continue
        if is_clustered_profile and group in ('ForwardLit', 'ForwardShadow'):
            recipe_name = 'renderer_clustered_authored' + ('_shadow' if group == 'ForwardShadow' else '')
        recipe = recipes[recipe_name]
        for stage in stages:
            identity = support_program(techniques, group, stage)
            if group in BAKED_LIGHTING_GROUPS or group == 'DeferredAtmosphereLighting':
                build.require(identity not in programs, 'Source', identity,
                              'The renderer reserves this support program ID. Rename the authored program and update its assignments.')
            callback = technique['fragment'] if group in (*GBUFFER_GROUPS, 'ForwardSurfaceChart') else identity
            if group == 'DeferredAtmosphereLighting':
                callback = 'DeferredLighting'
            original = programs.get(callback)
            selected = ('LUDUS_OPAQUE_COVERAGE',) if group == 'DeferredOpaqueGBuffer' else ()
            if group in ('ForwardSurfaceChart', 'DeferredSurfaceChartGBuffer'):
                selected = ('LUDUS_GRAPH_SURFACE_CHART',)
            elif group == 'DeferredProbeGBuffer':
                selected = ('LUDUS_GRAPH_PROBE_GI',)
            elif group == 'ForwardLit' and stage == 'fragment' and not is_clustered_profile:
                selected = ('LUDUS_GRAPH_REALTIME',)
            recipe_path, source = include(recipe_name, recipe, selected)
            source += '#include "' + recipe_path + '"\n'
            if original is not None:
                source += '#include "' + original['source'] + '"\n'
            function = original['function'] if original is not None else recipe[stage]
            argument = ('DeferredInput' if stage == 'vertex' else 'DeferredVarying') if group in (*LIGHTING_GROUPS, 'DeferredDepthCopy') else 'Input' if stage == 'vertex' else 'Varying'
            output = ('DeferredVarying' if group == 'DeferredLighting' else 'Varying') if stage == 'vertex' else 'void' if group == 'ForwardDepth' else 'GBufferOutput' if group in GBUFFER_GROUPS else 'DeferredLightingOutput' if group in LIGHTING_GROUPS else 'DeferredDepthOutput' if group == 'DeferredDepthCopy' else 'float4'
            expression = function + '(value)'
            if is_deferred_profile and group == 'ForwardLit' and stage == 'fragment':
                expression = 'ShadeMaterial(' + expression + ', value)'
            elif group == 'DeferredProbeGBuffer':
                expression = 'PackDeferredProbeMaterial(' + expression + ', value)'
            elif group == 'DeferredSurfaceChartGBuffer':
                expression = 'PackDeferredSurfaceChartMaterial(' + expression + ', value)'
            elif group in GBUFFER_GROUPS:
                expression = 'PackDeferredMaterial(' + expression + ')'
            semantic = ' : SV_Target0' if stage == 'fragment' and output == 'float4' else ''
            source += '[shader("' + stage + '")]\n' + output + ' rgEntry(' + argument + ' value)' + semantic + '\n{\n    ' + ('' if group == 'ForwardDepth' else 'return ') + expression + ';\n}\n'
            result[identity] = {'id': identity, 'stage': stage, 'source': original['source'] if original else recipe_path,
                                'function': 'rgEntry', 'input': '', 'output': '', 'bindings': [],
                                'forward_wrapper': source, 'forward_group': group,
                                'fragment_storage': group in LIGHTING_GROUPS and stage == 'fragment',
                                'forward_layout': material_layout(snapshot, build, is_clustered_profile) if group in ('ForwardLit', 'ForwardSurfaceChart', 'ForwardShadow', *GBUFFER_GROUPS, *LIGHTING_GROUPS) else None}
            if group == 'DeferredAtmosphereLighting':
                layout = snapshot.files['_ludus_forward/renderer_atmosphere_layout.h'].decode()
                result[identity]['atmosphere_rows'] = atmosphere_rows(layout, build)
    # The existing flat pair initializes the renderer's shared mesh/view services.
    recipe = recipes['renderer_flat']
    recipe_path, _ = include('renderer_flat', recipe)
    for stage in ('vertex', 'fragment'):
        identity = 'ForwardSetup' + stage.title()
        output, argument = ('Varying', 'Input') if stage == 'vertex' else ('float4', 'Varying')
        code = '#include "' + recipe_path + '"\n'
        code += '[shader("' + stage + '")]\n' + output + ' rgEntry(' + argument + ' value)' + (' : SV_Target0' if stage == 'fragment' else '') + '\n{\n    return ' + recipe[stage] + '(value);\n}\n'
        result[identity] = {'id': identity, 'stage': stage, 'source': recipe_path,
                            'function': 'rgEntry', 'input': '', 'output': '', 'bindings': [], 'forward_wrapper': code,
                            'forward_group': 'ForwardSetup'}
    # A regular raster technique needs its own authored entries. The forward profile wraps its
    # callbacks with a different vertex interface and binding layout.
    for sibling in techniques.values():
        if sibling is technique or sibling is depth:
            continue
        for stage in ('vertex', 'fragment'):
            identity = sibling.get(stage)
            if identity is not None:
                build.require('forward_wrapper' not in result[identity], 'ShaderInterface', sibling['id'],
                              f'{identity} belongs to the forward scene profile. Assign a separate {stage} program.')
    return result


def capture_closure(program, snapshot):
    roots = re.findall(r'^#include "([^"\n]+)"', program['forward_wrapper'], re.M)
    closure = {path for path in snapshot.files if path.startswith('_ludus_forward/')}
    for root in roots:
        if not root.startswith('_ludus_forward/'):
            closure.update(snapshot.shader_closure(root))
    return sorted(closure)


def atmosphere_rows(layout, build):
    rows = {}
    for name, macro in (('AtmosphereCloudLayer', 'CLOUD_LAYER'), ('AtmosphereAuroraLayer', 'AURORA_LAYER'),
                        ('AtmosphereVoxelCloud', 'VOXEL_CLOUD')):
        match = re.search(r'^#define LUDUS_' + macro + r'_UNIFORM_ROWS\s+(\d+)', layout, re.M)
        build.require(match is not None, 'Layout', name, 'missing Atmosphere view row count')
        rows[name] = int(match[1])
    return rows


def check_interface(program, result, build):
    group, stage = program['forward_group'], program['stage']
    inputs = INPUTS if group == 'ForwardLit' and stage == 'vertex' else [
        {'location': i, 'format': 'Float3' if i == 0 else 'Float4'} for i in range(6)
    ] if group == 'ForwardSetup' and stage == 'vertex' else [{'location': 0, 'format': 'Float4'}] if group in ('ForwardOutput', 'DeferredLighting') and stage == 'vertex' else []
    actual = [{k: v for k, v in entry.items() if k != 'name'} for entry in result['interface']['inputs']]
    build.require(actual == inputs, 'Layout', program['id'], 'forward recipe vertex interface mismatch')
    entries = result['interface']['entries']
    is_clustered_profile = program.get('forward_layout') is not None and 'GridRows' in program['forward_layout']['offsets']
    if group.startswith('Deferred'):
        kinds = ('UniformBuffer', 'Texture2D', 'Sampler', 'Texture2D', 'Texture2D', 'Sampler', 'Texture2D', 'Texture2D', 'Texture2D', 'Sampler', 'Texture2D', 'Texture2D', 'Texture2D', 'Texture2D', 'TextureDepth2D', 'UniformBuffer')
        if group in LIGHTING_GROUPS:
            kinds = kinds[:3] + ('StorageRead', 'StorageRead') + kinds[5:]
        if group == 'DeferredAtmosphereLighting':
            # Reduced-resolution sky visibility replaces the ordinary sampler in slot 9.
            kinds = kinds[:9] + ('Texture2D',) + kinds[10:]
        allowed = {0: 'TextureDepth2D'} if group == 'DeferredDepthCopy' else dict(enumerate(kinds[:11] if group in GBUFFER_GROUPS else kinds))
        build.require(all(allowed.get(entry['binding']) == entry['kind'] for entry in entries),
                      'Layout', program['id'], 'deferred resources differ from the owned ABI')
        if stage == 'fragment' and group != 'DeferredDepthCopy':
            uniform = next((entry for entry in entries if entry['binding'] == 0), {})
            build.require(all(uniform.get(field) == value for field, value in program['forward_layout'].items()),
                          'Layout', program['id'], 'deferred material layout differs from the owned ABI')
        if group in LIGHTING_GROUPS and stage == 'fragment':
            view = next((entry for entry in entries if entry['binding'] == 15), {})
            # Keep the reflection contract in lockstep with render_graph_forward.cpp. The matrix is four
            # float4 rows and every following member occupies one full word.
            members = ('EyeWorld', 'TargetSizePixel', 'Options', 'LightingView', 'RainFilm', 'RoofBoundsWorld',
                       'ReceiverMinimumWorld', 'ReceiverMaximumWorld', 'GroundResponse', 'ReceiverResponse')
            if group == 'DeferredAtmosphereLighting':
                members += ('AtmosphereRadialUpWorld', 'AtmosphereSunWorld', 'AtmosphereIlluminance',
                            'AtmosphereCameraWorld', 'AtmosphereMoonWorld', 'AtmosphereLunarIlluminance')
            rows, word_bytes = 4, 16
            layout = {
                'size': (rows + len(members)) * word_bytes,
                'offsets': {'ClipToWorldRows': 0, **{name: i * word_bytes for i, name in enumerate(members, rows)}},
                'shapes': {'ClipToWorldRows': 'Float4Array', **dict.fromkeys(members, 'Float4')},
            }
            for name, count in program.get('atmosphere_rows', {}).items():
                layout['offsets'][name] = layout['size']
                layout['shapes'][name] = 'Float4Array'
                layout['size'] += count * word_bytes
            build.require(all(view.get(field) == value for field, value in layout.items()),
                          'Layout', program['id'], 'deferred view layout differs from the owned ABI')
        return []
    is_realtime = group == 'ForwardLit' and stage == 'fragment' and not is_clustered_profile
    expected = (11 if is_clustered_profile else 10) if group in ('ForwardLit', 'ForwardSurfaceChart') and stage == 'fragment' else 3 if stage == 'fragment' and group in ('ForwardShadow', 'ForwardOutput') else 0
    build.require(len(entries) == expected - int(is_realtime), 'Layout', program['id'], 'forward recipe binding interface mismatch')
    if expected:
        kinds = ('UniformBuffer', 'Texture2D', 'Sampler', 'Texture2D', 'Texture2D', 'Sampler', 'Texture2D', 'Texture2D', 'Sampler', 'Texture2D')
        if is_clustered_profile:
            kinds = kinds[:8] + ('Texture2D', 'Sampler', 'Texture2D')
        slots = [(slot, kind) for slot, kind in enumerate(kinds[:expected]) if not is_realtime or slot != 3]
        # The ABI fixes slots, not declaration order: renderer_lit.lusl declares its constant buffer after the
        # manual texture slots of renderer_lit_bindings.slang.
        build.require(sorted((entry['binding'], entry['kind']) for entry in entries) == slots,
                      'Layout', program['id'], 'forward resource slots/kinds differ from the owned ABI')
        uniform = next(entry for entry in entries if entry['binding'] == 0)
        layout = program.get('forward_layout') or {'size': 16, 'offsets': {'Output': 0}, 'shapes': {'Output': 'Float4'}}
        build.require(all(uniform.get(field) == value for field, value in layout.items()),
                      'Layout', program['id'], 'forward uniform layout differs from the host/shader owner')

    return []
