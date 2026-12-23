// Generated from stochastic_reuse.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Renderer-owned tile geometry and bounded CDF sampling. Math weights and UCW
// contracts live in FoundationMath's stochastic_pairwise_mis.slang. The caller
// supplies immutable inclusive CDF prefixes and owns all resource bindings,
// layout, lifetime, target evaluation and cell construction. One logical cell
// is an 8x8 tile clipped to the launch extent; slots are row-major in that cell.
// Thanks to Hedstrom et al., CGF 45(2), 2026, section 5 and Algorithm 2:
// https://doi.org/10.1111/cgf.70391 . Fixed tiles replace the paper's classified
// cell lookup; the with-replacement probability correction is unchanged.
// A uniform mixture preserves positive selection probability even when a tiny
// positive mass disappears during floating-point prefix accumulation.
// Draws with replacement; the canonical pixel is excluded from both proposals.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
/// Reader backed by a caller-owned uint4 structured buffer whose `.x` word stores the float prefix.
struct BufferPairwiseCellReader : IPairwiseCellReader
{
    RWStructuredBuffer<uint4> Records;
    uint Offset;
    float ReadPrefix(uint pixel)
    {
        return asfloat(Records[Offset + pixel].x);
    }
};

/// Non-generic wrapper around ComputeReuseCellMass for uint4 graph storage buffers.
float ComputeBufferReuseCellMass(RayLaunch launch, RWStructuredBuffer<uint4> records, uint offset, uint slot)
{
    BufferPairwiseCellReader reader = {records, offset};
    return ComputeReuseCellMass(launch, reader, slot);
}

/// Non-generic wrapper around SampleReuseCellNeighbor for uint4 graph storage buffers.
uint SampleBufferReuseCellNeighbor(RayLaunch launch,
                                   RWStructuredBuffer<uint4> records,
                                   uint offset,
                                   uint scope,
                                   uint dimension,
                                   uint canonicalSlot,
                                   float totalMass,
                                   out float outProbability,
                                   inout RayQueryContext queries)
{
    BufferPairwiseCellReader reader = {records, offset};
    return SampleReuseCellNeighbor(launch, reader, scope, dimension, canonicalSlot, totalMass, outProbability, queries);
}
#line 59 "stochastic_reuse.lusl"
interface IPairwiseCellReader
{
#line 62 "stochastic_reuse.lusl"
    float ReadPrefix(uint pixel);
};
#line 66 "stochastic_reuse.lusl"
float SampleReuseCellRandom(RayLaunch launch, uint scope, uint dimension)
{
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    RandomAddress address = MakeRandomAddress(uint2(pixel, scope), launch.SampleIndex, dimension);
    return SampleRandomFloat01(launch.Seed, address);
}
#line 73 "stochastic_reuse.lusl"
static const uint REUSE_CELL_WIDTH = 8u;
#line 77 "stochastic_reuse.lusl"
static const float REUSE_CELL_UNIFORM_PROBABILITY = 0.05f;
#line 81 "stochastic_reuse.lusl"
uint2 GetReuseCellExtent(RayLaunch launch)
{
    uint2 originPixel = (launch.PositionPixel / REUSE_CELL_WIDTH) * REUSE_CELL_WIDTH;
    return min(uint2(REUSE_CELL_WIDTH), launch.ExtentPixel - originPixel);
}
#line 89 "stochastic_reuse.lusl"
uint GetReuseCellPixel(RayLaunch launch, uint slot)
{
    uint2 originPixel = (launch.PositionPixel / REUSE_CELL_WIDTH) * REUSE_CELL_WIDTH;
    uint2 extentPixel = GetReuseCellExtent(launch);
    uint2 positionPixel = originPixel + uint2(slot % extentPixel.x, slot / extentPixel.x);
    return (positionPixel.y * launch.ExtentPixel.x) + positionPixel.x;
}
#line 99 "stochastic_reuse.lusl"
uint GetReuseCanonicalSlot(RayLaunch launch)
{
    uint2 extentPixel = GetReuseCellExtent(launch);
    uint2 localPixel = launch.PositionPixel % REUSE_CELL_WIDTH;
    return (localPixel.y * extentPixel.x) + localPixel.x;
}
#line 109 "stochastic_reuse.lusl"
float ComputeReuseCellMass<T : IPairwiseCellReader>(RayLaunch launch, T reader, uint slot)
{
    float prefix = reader.ReadPrefix(GetReuseCellPixel(launch, slot));
    float previous = (slot == 0u) ? 0.0f : reader.ReadPrefix(GetReuseCellPixel(launch, slot - 1u));
    return max(prefix - previous, 0.0f);
}
#line 119 "stochastic_reuse.lusl"
uint SampleReuseCellIndex(RayLaunch launch, uint scope, uint dimension, uint bound, inout RayQueryContext inoutQueries)
{
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    RandomAddress address = MakeRandomAddress(uint2(pixel, scope), launch.SampleIndex, dimension);
    uint result = 0u;
    if (TrySampleRandomBounded(launch.Seed, address, bound, result) == false)
    {
#line 125 "stochastic_reuse.lusl"
        FailSceneQuery(inoutQueries, 8u);
    }
#line 126 "stochastic_reuse.lusl"
    return result;
}
#line 137 "stochastic_reuse.lusl"
uint SampleReuseCellNeighbor<T : IPairwiseCellReader>(RayLaunch launch, T reader, uint scope, uint dimension, uint canonicalSlot, float totalMass, out float outProbability, inout RayQueryContext inoutQueries)
{
#line 146 "stochastic_reuse.lusl"
    uint2 extentPixel = GetReuseCellExtent(launch);
    uint count = (extentPixel.x * extentPixel.y) - 1u;
    float uniformProbability = (totalMass > 0.0f) ? REUSE_CELL_UNIFORM_PROBABILITY : 1.0f;
    uint slot = SampleReuseCellIndex(launch, scope, dimension + 1u, count, inoutQueries);
    slot += (slot >= canonicalSlot) ? 1u : 0u;
    if (SampleReuseCellRandom(launch, scope, dimension) >= uniformProbability)
    {
        float position = SampleReuseCellRandom(launch, scope, dimension + 2u) * totalMass;
#line 155 "stochastic_reuse.lusl"
        [loop]
        for (uint candidate = 0u; candidate <= count; candidate++)
        {
#line 157 "stochastic_reuse.lusl"
            if (candidate == canonicalSlot)
            {
#line 158 "stochastic_reuse.lusl"
                continue;
            }
#line 159 "stochastic_reuse.lusl"
            float mass = ComputeReuseCellMass<T>(launch, reader, candidate);
            if (mass > 0.0f)
            {
                slot = candidate;
                if (position < mass)
                {
#line 164 "stochastic_reuse.lusl"
                    break;
                }
#line 165 "stochastic_reuse.lusl"
                position -= mass;
            }
        }
    }
    outProbability = uniformProbability / float(count);
    if (totalMass > 0.0f)
    {
#line 171 "stochastic_reuse.lusl"
        outProbability += ((1.0f - uniformProbability) * ComputeReuseCellMass<T>(launch, reader, slot)) / totalMass;
    }
#line 172 "stochastic_reuse.lusl"
    return slot;
}
// clang-format on
