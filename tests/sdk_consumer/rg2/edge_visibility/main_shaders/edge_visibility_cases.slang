#include "edge_visibility_case.slang"

// The edge visibility cases with records stored as raw words, which Metal and Vulkan cook.

float3 RunEdgeVisibilityCases(SceneContext scene,
                              RayLaunch launch,
                              inout RayQueryContext queries,
                              RunEdgeVisibilityCasesResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index < EDGE_VISIBILITY_CASE_CAPACITY)
        resources.Records.Store(index, EvaluateEdgeVisibilityCase(scene, queries, index));
    return float3(0);
}
// The C++ test reads the records; the export only gives the graph an image to present.
float3 ResolveEdgeVisibilityCases(SceneContext scene,
                                  RayLaunch launch,
                                  inout RayQueryContext queries,
                                  ResolveEdgeVisibilityCasesResources resources)
{
    bool hasBothPasses = resources.Records.GetCount() >= EDGE_VISIBILITY_CASE_CAPACITY &&
                         resources.NamedRecords.GetCount() >= EDGE_VISIBILITY_CASE_CAPACITY;
    return hasBothPasses == true ? float3(0, 1, 0) : float3(1, 0, 0);
}
