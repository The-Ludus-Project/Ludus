#pragma once

// One path sample: raw linear radiance and its vertex count, the primitive of each vertex, and the random stream the CPU
// oracle replays: seed words, sample index, failure reason or MIXED_QUERY_NO_FAILURE.
struct MixedPathRecord
{
    float4 RadianceAndCount;
    float4 DirectLight; ///< The next-event part of the radiance and, in w, the number of unoccluded light samples.
    uint4 Vertices;
    uint4 Stream;
};
