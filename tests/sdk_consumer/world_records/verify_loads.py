"""Run the installed graph's generated named views on the SDK consumer's actual packed bytes."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess


def extract(source, name):
    matches = re.findall(r'^struct ' + name + r'\s*\{.*?^\};', source, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError(f'Expected one generated {name}, got {len(matches)}')
    return matches[0]


def make_probe(output, entry):
    package = output / 'ludus-graphs/ludus_sdk_world_records/World/package'
    generation = package / 'generations' / json.loads((package / 'current.json').read_text())['generation']
    programs = json.loads((generation / 'package.json').read_text())['programs']
    keys = {p['key'] for p in programs if p['descriptor']['stage'] == 'compute' and
            p['descriptor']['source_map']['function'] == 'main_shaders/shade.lusl.slang'}
    if len(keys) != 1:
        raise RuntimeError(f'Expected one cooked scene compute reader, got {len(keys)}')
    wrapper = (generation / 'programs' / keys.pop() / 'wrapper.slang').read_text()
    declarations = (generation / 'sources/main_shaders/records.luslh.slang').read_text()
    views = [extract(wrapper, name) for name in ('GraphReadOnlyKnifeEdgeDataView', 'GraphReadOnlyMeasurementView',
                                                'ShadeRecordedHitResources')]
    probe = output / 'loads.slang'
    probe.write_text('\n'.join([declarations, *views, """
RWStructuredBuffer<uint4> Edges;
RWStructuredBuffer<uint4> Samples;
RWStructuredBuffer<uint> Result;
[numthreads(1, 1, 1)]
void main()
{
    ShadeRecordedHitResources resources = {GraphReadOnlyKnifeEdgeDataView(Edges, 2),
                                          GraphReadOnlyMeasurementView(Samples, 2)};
    KnifeEdgeData edge = resources.Hits.Load(1);
    Measurement measurement = resources.Samples.Load(0);
    Result[0] = asuint(edge.OriginWorld.x);
    Result[1] = asuint(edge.OriginWorld.y);
    Result[2] = asuint(edge.OriginWorld.z);
    Result[3] = asuint(edge.DirectionWorld.x);
    Result[4] = asuint(edge.DirectionWorld.y);
    Result[5] = asuint(edge.DirectionWorld.z);
    Result[6] = asuint(edge.CoveredDirectionWorld.x);
    Result[7] = asuint(edge.CoveredDirectionWorld.y);
    Result[8] = asuint(edge.CoveredDirectionWorld.z);
    Result[9] = asuint(measurement.SampleUv.x);
    Result[10] = asuint(measurement.SampleUv.y);
    Result[11] = measurement.Index;
    Result[12] = asuint(measurement.Sign);
}
""".replace("void main()", f"void {entry}()")]))
    return probe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('slangc', type=Path)
    parser.add_argument('--target', choices=['metal', 'wgsl'], required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    packed = subprocess.check_output([output / 'ludus_sdk_world_records', '--bytes'])
    entry = 'main' if args.target == 'wgsl' else 'ReadSentinels'
    probe = make_probe(output, entry)
    shader = probe.with_suffix('.' + args.target)
    subprocess.run([args.slangc, probe, '-target', args.target, '-entry', entry,
                    '-stage', 'compute', '-o', shader], check=True)
    expected = struct.pack('<11fIi', *range(10, 19), 0.5, -2, 0xfedcba98, -7)
    if args.target == 'wgsl':
        import wgpu
        from wgpu.utils.compute import compute_with_buffers
        result = compute_with_buffers({0: packed[:96], 1: packed[96:]}, {0: 96, 1: 16, 2: len(expected)}, shader.read_text(),
                                      n=1)
        actual = bytes(result[2])
        print(wgpu.utils.get_default_device().adapter.info)
    else:
        actual = subprocess.check_output(['swift', Path(__file__).with_name('read.swift'), shader], input=packed)
    if actual != expected:
        raise RuntimeError(f'{args.target} load mismatch: {actual.hex()} vs {expected.hex()}')
    print(args.target, 'named loads matched all 13 sentinel words')


if __name__ == '__main__':
    main()
