#include "hit_record.slang"

// Pass 1 of 4 (scene compute): trace one jittered camera ray per pixel and record what it hit.
// The color written here is an intermediate; the MIS shade pass replaces it. One surface query.
float3 TracePrimaryHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    // A failed query is recorded too, so the passes reading the record show the error color for this sample.
    TraceAndStorePrimaryHit(GraphBuffer0, scene, launch, queries, PRIMARY_RANDOM_DIMENSION_FIRST);
    return float3(0);
}
