#!/usr/bin/env python3
"""Compile the kernels that the CPU render-graph tests load and run.

By default this writes the kernels of ludus_render_graph_cpu_compiled_tests. The focused compute kernels below use
the CPU builder's own compile, reflection and layout steps. The bound package goes through the complete builder, so
the C++ executor also rasterizes stages that a render-graph author would ship. --package builds the programs of one
render-graph package instead, for the CPU/GPU raster comparison.
"""
import argparse
import json
from pathlib import Path
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
BOUND_PACKAGE = ROOT / 'tests/sdk_consumer/rg2/bound'

# Replaces the bound package's fragment program: the same material, with discarded fragments.
MASKED_COLOR = '''float4 PSMain(RasterVarying value)
{
    if (value.Color.r > 0.5)
        discard;
    return float4(material.Tint * material.Gain, 1);
}
'''
# Discards the right half instead of reading past the end of a one-element buffer.
GUARDED_COLOR = '''StructuredBuffer<float> gains;

float4 PSMain(RasterVarying value)
{
    uint count;
    uint stride;
    gains.GetDimensions(count, stride);
    const uint index = value.Color.r > 0.5 ? 7 : 0;
    if (index >= count)
        discard;
    return float4(material.Tint * gains[index], 1);
}
'''
# Discards the left half. The fragments after it still read past the end.
UNGUARDED_COLOR = '''StructuredBuffer<float> gains;

float4 PSMain(RasterVarying value)
{
    if (value.Color.r < 0.5)
        discard;
    return float4(material.Tint * gains[value.Color.r > 0.75 ? 7 : 0], 1);
}
'''

# Each source is one kernel library named after its key.
KERNELS = {
    'shade_rows': ([4, 2, 1], '''
struct Settings
{
    uint2 ExtentPixel;
    float Gain;
    uint Frame;
};
ConstantBuffer<Settings> settings;
StructuredBuffer<float4> sourceColors;
RWStructuredBuffer<float4> resultColors;

[numthreads(4, 2, 1)]
void rgEntry(uint3 index : SV_DispatchThreadID)
{
    if (any(index.xy >= settings.ExtentPixel))
        return;
    uint element = index.y * settings.ExtentPixel.x + index.x;
    resultColors[element] += sqrt(sourceColors[element]) * settings.Gain + float4(settings.Frame, index.x, index.y, 1);
}
'''),
    'reduce_groups': ([4, 2, 1], '''
groupshared uint partial[8];
groupshared Atomic<uint> active;
groupshared uint maximum;
RWStructuredBuffer<uint> totals;
RWStructuredBuffer<uint> values;

[numthreads(4, 2, 1)]
void rgEntry(uint lane : SV_GroupIndex, uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint index = group.x * 8 + local.y * 4 + local.x;
    uint value = index < 1003 ? index + 1 : 0;
    partial[lane] = value;
    values[index] = value;
    if (lane == 0)
    {
        active.store(0);
        maximum = 0;
    }
    AllMemoryBarrierWithGroupSync();
    uint neighbor = values[index ^ 1];
    if (value != 0)
        active.add(1);
    InterlockedMax(maximum, value);
    DeviceMemoryBarrierWithGroupSync();
    values[index] = neighbor + 2 * value;
    for (uint stride = 4; stride > 0; stride >>= 1)
    {
        if (lane < stride)
            partial[lane] += partial[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0)
        totals[group.x] = partial[0] + maximum + active.load();
}
'''),
    'divergent_group': ([4, 1, 1], '''
RWStructuredBuffer<uint> resultWords;

[numthreads(4, 1, 1)]
void rgEntry(uint lane : SV_GroupIndex)
{
    resultWords[lane] = 1;
    if (lane == 2)
        return;
    GroupMemoryBarrierWithGroupSync();
    resultWords[lane] = 2;
}
'''),
    'count_atomics': ([8, 1, 1], '''
RWByteAddressBuffer rawCounters;
RWStructuredBuffer<uint> extrema;
RWStructuredBuffer<Atomic<uint>> tickets;

[numthreads(8, 1, 1)]
void rgEntry(uint3 index : SV_DispatchThreadID)
{
    uint previous;
    rawCounters.InterlockedAdd((index.x % 4) * 4, index.x, previous);
    InterlockedMin(extrema[0], index.x + 5);
    InterlockedMax(extrema[1], index.x * 3);
    InterlockedXor(extrema[2], index.x);
    tickets[0].add(1);
}
'''),
    'resample_image': ([2, 2, 1], '''
Texture2D<float4> sourceImage;
Texture2D<float> sourceDepth;
SamplerState linearClamp;
[format("rgba8")] RWTexture2D<float4> resultImage;

[numthreads(2, 2, 1)]
void rgEntry(uint3 index : SV_DispatchThreadID)
{
    uint2 extentPixel;
    resultImage.GetDimensions(extentPixel.x, extentPixel.y);
    if (any(index.xy >= extentPixel))
        return;
    float2 uv = (float2(index.xy) + 0.5) / float2(extentPixel);
    float4 color = sourceImage.SampleLevel(linearClamp, uv, 0);
    color.a = sourceDepth.Load(int3(index.xy, 0));
    resultImage[index.xy] = color;
}
'''),
    'overrun_buffer': ([4, 1, 1], '''
StructuredBuffer<uint> sourceWords;
RWStructuredBuffer<uint> resultWords;

[numthreads(4, 1, 1)]
void rgEntry(uint3 index : SV_DispatchThreadID)
{
    resultWords[index.x] = sourceWords[sourceWords[index.x]];
}
'''),
    'overrun_raw_buffer': ([4, 1, 1], '''
ByteAddressBuffer sourceWords;
RWStructuredBuffer<uint> resultWords;

[numthreads(4, 1, 1)]
void rgEntry(uint3 index : SV_DispatchThreadID)
{
    resultWords[index.x] = sourceWords.Load(sourceWords.Load(index.x * 4));
}
'''),
}


def build_focused_kernels(cpu, output, compiler, prelude):
    host = cpu.host_profile()
    for name, (workgroup_size, source) in KERNELS.items():
        program = {'id': name, 'stage': 'compute', 'source': f'{name}.slang', 'input': 'RayDispatch', 'output': 'Color'}
        with tempfile.TemporaryDirectory(dir=output) as work:
            artifacts, artifact, reflection = cpu._compile_cpu_stage(
                program, cpu.cpu_atomic_source() + source, 'rgEntry', workgroup_size, (), None,
                Path(work) / 'compile', compiler, host, None, prelude)
            layout, digest = cpu.verify_host_reflection(
                json.loads(reflection.read_text(encoding='utf-8')), entry='rgEntry', workgroup_size=workgroup_size,
                schemas={}, program=program, host=host)
            kernel = output / name
            kernel.mkdir()
            shutil.copy(artifacts / artifact, kernel / ('stage' + cpu.library_suffix(host['os'])))
            (kernel / cpu.LAYOUT_FILE_NAME).write_bytes(cpu.encode_cpu_layout(layout, digest))


def build_package_kernels(cpu, manifest, output, prefix, tools):
    """Build a package with the complete CPU builder and copy each program to <prefix><program id>."""
    with tempfile.TemporaryDirectory(dir=output) as work:
        report = cpu.build_cpu_package(manifest, Path(work) / 'package', **tools)
        for program, key in report['artifact_keys'].items():
            shutil.copytree(Path(report['package']) / 'programs' / key, output / f'{prefix}{program}')


def build_bound_kernels(cpu, output, tools):
    """Build the bound package as authored, and once with each fragment program that discards."""
    for prefix, color_source in (('bound_', None), ('masked_', MASKED_COLOR), ('guarded_', GUARDED_COLOR),
                                 ('unguarded_', UNGUARDED_COLOR)):
        with tempfile.TemporaryDirectory(dir=output) as work:
            package = Path(work) / 'bound'
            shutil.copytree(BOUND_PACKAGE, package)
            manifest = package / 'main.lushader.json'
            manifest.write_text((package / 'main.lushader.json.in').read_text(encoding='utf-8').replace(
                '@RG2_TEST_PROFILES@', '["wgsl"]'), encoding='utf-8')
            if color_source is not None:
                (package / 'main_shaders/color.slang').write_text(color_source, encoding='utf-8')
            build_package_kernels(cpu, manifest, output, prefix, tools)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', type=Path, required=True)
    parser.add_argument('--helper', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--luslc', type=Path, help='LUSL compiler for a package with LUSL sources')
    parser.add_argument('--package', type=Path,
                        help='build only the programs of this package manifest, each into its program ID')
    options = parser.parse_args()
    sys.path.insert(0, str(ROOT / 'scripts/python'))
    from ludus_tools import render_graph_cpu
    if options.output.exists():
        shutil.rmtree(options.output)
    options.output.mkdir(parents=True)
    tools = {'helper': options.helper, 'compiler': options.compiler, 'luslc': options.luslc}
    if options.package is not None:
        build_package_kernels(render_graph_cpu, options.package, options.output, '', tools)
        return
    build_focused_kernels(render_graph_cpu, options.output, options.compiler,
                          options.helper / render_graph_cpu.KERNEL_PRELUDE_NAME)
    build_bound_kernels(render_graph_cpu, options.output, tools)


if __name__ == '__main__':
    main()
