#include "edge_hit_case.slang"

// The edge construction cases with records in an ordered structured buffer: one writer and one read-only reader. WebGPU
// and Direct3D 12 cook scene compute only in this form (issue 3960).

float3 RunEdgeHitCaseRecords(SceneContext scene,
                             RayLaunch launch,
                             inout RayQueryContext queries,
                             RunEdgeHitCaseRecordsResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index < EDGE_HIT_CASE_COUNT)
        resources.Records[index] = EvaluateEdgeHitCase(scene, launch, queries, index);
    return float3(0);
}

// The C++ test reads the records; the export only shows that every case ran.
float3 ResolveEdgeHitCaseRecords(SceneContext scene,
                                 RayLaunch launch,
                                 inout RayQueryContext queries,
                                 ResolveEdgeHitCaseRecordsResources resources)
{
    bool hasEveryCase = true;
    for (uint index = 0; index < EDGE_HIT_CASE_COUNT && hasEveryCase == true; ++index)
        hasEveryCase = resources.Records[index].Queries.w == index;
    return hasEveryCase == true ? float3(0, 1, 0) : float3(1, 0, 0);
}
