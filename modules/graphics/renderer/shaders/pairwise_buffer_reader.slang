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
