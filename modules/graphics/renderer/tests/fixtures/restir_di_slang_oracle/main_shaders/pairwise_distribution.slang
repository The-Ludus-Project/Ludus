#pragma once

// DI adapter: immutable CDF tail follows four history words per pixel.
static const uint PAIRWISE_TILE_WIDTH = REUSE_CELL_WIDTH;
bool HasPairwiseCellCapacity(RWStructuredBuffer<uint4> inputWords, RayLaunch launch)
{
    uint words;
    uint stride;
    inputWords.GetDimensions(words, stride);
    const uint WORDS_PER_PIXEL = RESERVOIR_WORD_COUNT + 1;
    return launch.ExtentPixel.y > 0 && launch.ExtentPixel.x <= words / WORDS_PER_PIXEL / launch.ExtentPixel.y;
}

// Cell records follow the packed 64-byte history region. Reuse only writes
// that history region; the CDF tail stays immutable throughout the shade pass.
uint4 LoadPairwiseCell(RWStructuredBuffer<uint4> inputWords, RayLaunch launch, uint pixel)
{
    uint offset = launch.ExtentPixel.x * launch.ExtentPixel.y * RESERVOIR_WORD_COUNT;
    return inputWords[offset + pixel];
}

void StorePairwiseCell(RWStructuredBuffer<uint4> inputWords, RayLaunch launch, uint pixel, uint4 record)
{
    uint offset = launch.ExtentPixel.x * launch.ExtentPixel.y * RESERVOIR_WORD_COUNT;
    inputWords[offset + pixel] = record;
}

struct DiPairwiseCellReader : IPairwiseCellReader
{
    RWStructuredBuffer<uint4> Cells;
    uint Offset;
    float ReadPrefix(uint pixel)
    {
        return asfloat(Cells[Offset + pixel].x);
    }
};
DiPairwiseCellReader MakeDiPairwiseCellReader(RWStructuredBuffer<uint4> inputWords, RayLaunch launch)
{
    DiPairwiseCellReader reader;
    reader.Cells = inputWords;
    reader.Offset = launch.ExtentPixel.x * launch.ExtentPixel.y * RESERVOIR_WORD_COUNT;
    return reader;
}
uint2 GetPairwiseTileExtent(RayLaunch launch)
{
    return GetReuseCellExtent(launch);
}
uint GetPairwisePixel(RayLaunch launch, uint slot)
{
    return GetReuseCellPixel(launch, slot);
}
uint GetPairwiseCanonicalSlot(RayLaunch launch)
{
    return GetReuseCanonicalSlot(launch);
}
float GetPairwiseMass(RWStructuredBuffer<uint4> inputWords, RayLaunch launch, uint slot)
{
    return ComputeReuseCellMass(launch, MakeDiPairwiseCellReader(inputWords, launch), slot);
}
uint SamplePairwiseIndex(RayLaunch launch, uint dimension, uint bound, inout RayQueryContext queries)
{
    return SampleReuseCellIndex(launch, GetGraphPassIndex(), dimension, bound, queries);
}
uint SamplePairwiseNeighbor(RWStructuredBuffer<uint4> inputWords,
                            RayLaunch launch,
                            uint dimension,
                            uint canonicalSlot,
                            float totalMass,
                            out float outProbability,
                            inout RayQueryContext queries)
{
    return SampleReuseCellNeighbor(launch,
                                   MakeDiPairwiseCellReader(inputWords, launch),
                                   GetGraphPassIndex(),
                                   dimension,
                                   canonicalSlot,
                                   totalMass,
                                   outProbability,
                                   queries);
}
