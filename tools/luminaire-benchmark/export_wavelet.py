#!/usr/bin/env python3
"""Cook the frozen structured luminaire comparison into ordinary graph sources."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil

import numpy as np

from benchmark import Panel
from emission_comparison import (AreaProposal, HOT_INTENSITY, HOT_POSITION, HOT_POSITION_WIDTH, HOT_SLOPE,
                                 HOT_SLOPE_WIDTH, HOT_TINT, SLOPE_LIMIT, WarpedWaveletGrid, decode_wavelet,
                                 grid_points)
from export_compute import CHUNK_WORDS, SHADERS, emit_array
from qualify_room import validate_room

GUIDE_SIZE = 16
ROUTES = dict(output='waveletUniformOutput', sliceSamplingOutput='waveletGuidedOutput',
              uniformAreaOutput='structuredReferenceOutput')


def make_area_cdf(wavelet):
    """Integrate the sampled outgoing slope distribution into a defensive area marginal."""
    positions, slopes = np.split(grid_points((GUIDE_SIZE,) * 4), [2], axis=1)
    radiance = wavelet(2 * positions - 1, (2 * slopes - 1) * SLOPE_LIMIT)
    weights = radiance.mean(axis=1).reshape(GUIDE_SIZE, GUIDE_SIZE, -1).sum(axis=2)
    cdf = np.cumsum(AreaProposal(weights).mass).astype('<f4')
    cdf[-1] = 1
    if not np.all(np.diff(cdf, prepend=0) > 0):
        raise ValueError('The binary32 wavelet area CDF lost defensive support.')
    return cdf


def write_shader_data(root, model, cdf):
    half_values = model.values.astype('<f2').ravel()
    if not np.all(np.isfinite(half_values)):
        raise ValueError('The decoded lattice exceeds the binary16 runtime representation.')
    bits = half_values.view('<u4')
    lines = ['#pragma once', '// Generated from the exact wavelet payload named in comparison-wavelet.json.']
    for chunk, begin in enumerate(range(0, len(bits), CHUNK_WORDS)):
        name = f'STRUCTURED_WORDS_{chunk}'
        filename = f'structured_wavelet_lattice_{chunk}.slang'
        (root / filename).write_text(emit_array(name, bits[begin:begin + CHUNK_WORDS]))
        lines.append(f'#include "{filename}"')

    lines.append(emit_array('STRUCTURED_GUIDE_CDF', cdf.view('<u4')).removeprefix('#pragma once\n').rstrip())
    lines.extend((f'static const uint STRUCTURED_CHUNK_WORDS = {CHUNK_WORDS};',
                  'uint LoadStructuredWaveletWord(uint wordIndex)', '{',
                  '    switch (wordIndex / STRUCTURED_CHUNK_WORDS)', '    {'))
    lines.extend(f'    case {index}: return STRUCTURED_WORDS_{index}[wordIndex % STRUCTURED_CHUNK_WORDS];'
                 for index in range(chunk + 1))
    lines.extend(('    default: return 0;', '    }', '}',
                  'float LoadStructuredWaveletChannel(uint channelIndex)', '{',
                  '    static const uint HALF_WORD_BITS = 16;',
                  '    static const uint HALF_WORD_MASK = 0xffffu;',
                  '    static const uint CHANNELS_PER_WORD = 2;',
                  '    uint word = LoadStructuredWaveletWord(channelIndex / CHANNELS_PER_WORD);',
                  '    return f16tof32((word >> ((channelIndex % CHANNELS_PER_WORD) * HALF_WORD_BITS)) & HALF_WORD_MASK);',
                  '}', 'float LoadStructuredGuideCdf(uint cellIndex)', '{',
                  '    return asfloat(STRUCTURED_GUIDE_CDF[cellIndex]);', '}'))
    (root / 'structured_wavelet_data.slang').write_text('\n'.join(lines) + '\n')
    constants = ['#pragma once', 'extern slang "structured_wavelet_data.slang"', '{',
                 '    float32 LoadStructuredWaveletChannel(in uint32 channelIndex);',
                 '    float32 LoadStructuredGuideCdf(in uint32 cellIndex);', '};']

    def scalar(kind, name, value):
        constants.append(f'static const {kind} STRUCTURED_{name} = {value};')

    def vector(kind, values):
        return f'{kind}(' + ', '.join(f'{float(value):.9g}' for value in values) + ')'

    for name, value in dict(SLOPE_SPAN=model.warp['span'], SLOPE_LIMIT=SLOPE_LIMIT,
                            DARK_SLOPE=model.warp['cutoff'], HOT_INTENSITY=HOT_INTENSITY).items():
        scalar('float32', name, f'{float(value):.9g}')
    for name, value in dict(HOT_POSITION=HOT_POSITION, HOT_POSITION_WIDTH=HOT_POSITION_WIDTH,
                            HOT_SLOPE=HOT_SLOPE, HOT_SLOPE_WIDTH=HOT_SLOPE_WIDTH, HOT_TINT=HOT_TINT).items():
        kind = f'float32x{len(value)}'
        scalar(kind, name, vector(kind, value))
    scalar('uint32x4', 'SHAPE', vector('uint32x4', model.shape))
    scalar('uint32', 'GUIDE_SIZE', GUIDE_SIZE)
    scalar('uint32', 'GUIDE_CDF_COUNT', cdf.size)
    scalar('float32x2x2', 'AFFINE', vector('float32x2x2', model.warp['affine'].ravel()))
    constants.extend(('float32x2 GetStructuredOffset(in uint32 tile)', '{', '    switch (tile)', '    {'))
    constants.extend(f'    case {index}: return {vector("float32x2", offset)};'
                     for index, offset in enumerate(model.warp['offset']))
    constants.extend(('    default: return float32x2(0);', '    }', '}'))
    (root / 'structured_wavelet_data.luslh').write_text('\n'.join(constants) + '\n')
    return half_values.nbytes


def specialize_room_shader(path):
    shade = path.read_text()
    # Keep the template's primary hit, random dimensions and exact shadow visibility.
    begin = shade.index('// Passes 1 to 3')
    end = shade.index("/// The template's view of a scene panel luminaire")
    shade = shade[:begin] + '#include "structured_wavelet.luslh"\n\n' + shade[end:]
    begin = shade.index('    float32x2 seedSample =')
    end = shade.index('    if (light.HasSample == false', begin)
    shade = shade[:begin] + '''    float32x2 areaSample = float32x2(SampleUniformFloat01(launch, PANEL_AREA_DIMENSION_FIRST),
                                   SampleUniformFloat01(launch, PANEL_AREA_DIMENSION_FIRST + 1));
    float32 guideSample = SampleUniformFloat01(launch, MIXTURE_COMPONENT_DIMENSION);
    LuminaireLightSample light = SampleStructuredLuminaire(luminaire, receiver, areaSample, guideSample,
                                                          estimator == SliceSamplingEstimator::Slice,
                                                          estimator == SliceSamplingEstimator::UniformArea);
''' + shade[end:]
    for original, replacement in (('DefensiveSlice = 0, ///< Slice sampling mixed with uniform panel-area sampling (section 6.2).',
                                   'DefensiveSlice = 0, ///< Uniform sampling of the reconstructed field and primary hit.'),
                                  ('Slice = 1, ///< Slice sampling alone.',
                                   'Slice = 1, ///< Wavelet-derived area sampling of the same field.'),
                                  ('UniformArea = 2, ///< Uniform panel-area sampling alone, the baseline of section 6.4.',
                                   'UniformArea = 2, ///< Uniform sampling of authored structured radiance.')):
        if shade.count(original) != 1:
            raise ValueError('The controlled room shader changed. Update the structured wavelet integration.')
        shade = shade.replace(original, replacement)
    begin = shade.index('    float32x3 bsdfValue =')
    end = shade.index('    if (cosSurface <= 0', begin)
    shade = shade[:begin] + '    float32x3 bsdfValue = float32x3(1 / PI);\n' + shade[end:]
    for original, replacement in (('ShadeDefensiveSliceSampling', 'ShadeWaveletUniform'),
                                  ('ShadeSliceSampling', 'ShadeWaveletGuided'),
                                  ('ShadeUniformArea', 'ShadeStructuredReference')):
        shade = shade.replace(original, replacement)
    path.write_text(shade)


def export(room, payload, destination):
    panel = Panel()
    validate_room(room, panel)
    content = payload.read_bytes()
    decoded = decode_wavelet(content)
    # Quantize once before deriving the guide. Both GPU routes evaluate exactly these same texels.
    model = WarpedWaveletGrid(decoded.values.astype('<f2').astype('<f4'), decoded.warp)
    if not np.all(np.isfinite(model.values)):
        raise ValueError('The decoded lattice exceeds the binary16 runtime representation.')
    cdf = make_area_cdf(model)
    shutil.copytree(room / 'graph', destination)
    shaders = destination / 'main_shaders'
    packed_bytes = write_shader_data(shaders, model, cdf)
    shutil.copyfile(SHADERS / 'structured_wavelet.luslh', shaders / 'structured_wavelet.luslh')
    specialize_room_shader(shaders / 'shade.lusl')
    for name in ('main.lurender.json', 'library.lurender.json', 'main.lushader.json'):
        path = destination / name
        text = path.read_text()
        for original, replacement in (('ShadeDefensiveSliceSampling', 'ShadeWaveletUniform'),
                                      ('ShadeSliceSampling', 'ShadeWaveletGuided'),
                                      ('ShadeUniformArea', 'ShadeStructuredReference')):
            text = text.replace(original, replacement)
        document = json.loads(text)
        if name == 'main.lurender.json':
            for node in document['configurations'][0]['nodes']:
                if node['kind'] == 'Export':
                    node['id'] = ROUTES[node['id']]
            for edge in document['configurations'][0]['edges']:
                node, port = edge['to'].split('.')
                if node in ROUTES:
                    edge['to'] = ROUTES[node] + '.' + port
        if name == 'main.lushader.json':
            document['profiles'] = ['metal']
        path.write_text(json.dumps(document, indent=2) + '\n')
    metadata = dict(fixture_sha256=panel.identity(), wavelet_sha256=hashlib.sha256(content).hexdigest(),
                    source_payload_bytes=len(content), packed_lattice_bytes=packed_bytes, guide_bytes=cdf.nbytes,
                    backend='metal', views={name: f'SliceSamplingLuminaire/{route}' for name, route in ROUTES.items()})
    (destination / 'comparison-wavelet.json').write_text(json.dumps(metadata, indent=2) + '\n')
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--room', required=True, type=Path)
    parser.add_argument('--wavelet', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    arguments = parser.parse_args()
    print(json.dumps(export(arguments.room, arguments.wavelet, arguments.output), indent=2))


if __name__ == '__main__':
    main()
