#include "edge_hit_case.slang"

// The edge construction cases with records stored as raw words, which Metal and Vulkan cook.

float3
RunEdgeHitCases(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, RunEdgeHitCasesResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index < EDGE_HIT_CASE_COUNT && index < resources.Records.GetCount())
        resources.Records.Store(index, EvaluateEdgeHitCase(scene, launch, queries, index));
    return float3(0);
}

// The C++ test reads the records; the export only shows that every case ran.
float3 ResolveEdgeHitCases(SceneContext scene,
                           RayLaunch launch,
                           inout RayQueryContext queries,
                           ResolveEdgeHitCasesResources resources)
{
    bool hasEveryCase = resources.Records.GetCount() >= EDGE_HIT_CASE_COUNT;
    for (uint index = 0; index < EDGE_HIT_CASE_COUNT && hasEveryCase == true; ++index)
        hasEveryCase = resources.Records.Load(index).Queries.w == index;
    return hasEveryCase == true ? float3(0, 1, 0) : float3(1, 0, 0);
}
