#include "edge_visibility_case.slang"

// The edge visibility cases with records in an ordered structured buffer: one writer and one read-only reader. WebGPU
// and Direct3D 12 cook scene compute only in this form (issue 3960).

float3 RunEdgeVisibilityCaseRecords(SceneContext scene,
                                    RayLaunch launch,
                                    inout RayQueryContext queries,
                                    RunEdgeVisibilityCaseRecordsResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index < EDGE_VISIBILITY_CASE_CAPACITY)
        resources.Records[index] = EvaluateEdgeVisibilityCase(scene, queries, index);
    return float3(0);
}
// The C++ test reads the records; the export only shows that the first case ran.
float3 ResolveEdgeVisibilityCaseRecords(SceneContext scene,
                                        RayLaunch launch,
                                        inout RayQueryContext queries,
                                        ResolveEdgeVisibilityCaseRecordsResources resources)
{
    return resources.Records[0].Queries.z == 1 ? float3(0, 1, 0) : float3(1, 0, 0);
}
