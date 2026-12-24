#include "edge_visibility_cases.luslh"
#include "edge_visibility_record.slang"

// Edge visibility parity fixture (scene_edge_visibility.slang, issue 3942). Each work item reads one case that the C++
// test encoded (edge_visibility_cases.luslh), builds its EdgeHit, applies the case's edit and tests one leg by
// position. named_calls.lusl repeats every case through the reflected LUSL interface by name.

// The first packed triangle of the case data's instance, or the triangle count.
uint FindCaseData(SceneContext scene)
{
    uint count = GetSceneInfo(scene).TriangleCount;
    for (uint index = 0; index < count; ++index)
    {
        if (all(GetSurfaceHit(scene, index, float2(0)).SourceId == uint2(EDGE_VISIBILITY_DATA_SOURCE, 0)) == true)
            return index;
    }
    return count;
}
struct EdgeVisibilityCaseData
{
    float Values[EDGE_VISIBILITY_CASE_FLOATS];
    uint GetInteger(uint word)
    {
        return Values[word] < 0 ? SCENE_INVALID_INDEX : uint(Values[word]);
    }
    float3 GetVector(uint word)
    {
        return float3(Values[word], Values[word + 1], Values[word + 2]);
    }
};
EdgeVisibilityCaseData LoadCase(SceneContext scene, uint index)
{
    EdgeVisibilityCaseData result;
    uint first = FindCaseData(scene) + index * EDGE_VISIBILITY_CASE_TRIANGLES;
    for (uint slot = 0; slot < EDGE_VISIBILITY_CASE_TRIANGLES; ++slot)
    {
        TriangleData triangle = GetTriangle(scene, first + slot);
        uint base = slot * EDGE_VISIBILITY_TRIANGLE_FLOATS;
        result.Values[base] = triangle.Texcoord0Uv.x;
        result.Values[base + 1] = triangle.Texcoord0Uv.y;
        result.Values[base + 2] = triangle.Texcoord1Uv.x;
        result.Values[base + 3] = triangle.Texcoord1Uv.y;
        result.Values[base + 4] = triangle.Texcoord2Uv.x;
        result.Values[base + 5] = triangle.Texcoord2Uv.y;
    }
    return result;
}
void EditEdgeHit(uint edit, float operand, uint operandTriangle, inout EdgeHit inoutEdgeHit)
{
    uint other = inoutEdgeHit.TriangleIndices.x == inoutEdgeHit.SeedTriangleIndex ? inoutEdgeHit.TriangleIndices.y
                                                                                  : inoutEdgeHit.TriangleIndices.x;
    if (edit == EDGE_VISIBILITY_EDIT_CLEARED)
        inoutEdgeHit = (EdgeHit)0;
    else if (edit == EDGE_VISIBILITY_EDIT_GENERATION)
        inoutEdgeHit.Generation.x ^= 1;
    else if (edit == EDGE_VISIBILITY_EDIT_INSTANCE)
        inoutEdgeHit.InstanceIndex += 1;
    else if (edit == EDGE_VISIBILITY_EDIT_OTHER_FACE)
    {
        inoutEdgeHit.TriangleIndices = uint2(min(inoutEdgeHit.SeedTriangleIndex, operandTriangle),
                                             max(inoutEdgeHit.SeedTriangleIndex, operandTriangle));
        inoutEdgeHit.FaceCount = WAVE_UTD_MAX_EDGE_FACES;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_DROPPED_FACE)
    {
        inoutEdgeHit.TriangleIndices = uint2(inoutEdgeHit.SeedTriangleIndex, SCENE_INVALID_INDEX);
        inoutEdgeHit.FaceCount = 1;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_SWAPPED_FACES)
        inoutEdgeHit.TriangleIndices = inoutEdgeHit.TriangleIndices.yx;
    else if (edit == EDGE_VISIBILITY_EDIT_CORNER)
        inoutEdgeHit.EndCorner = WAVE_UTD_CORNER_INDEX_SUM - inoutEdgeHit.BeginCorner - inoutEdgeHit.EndCorner;
    else if (edit == EDGE_VISIBILITY_EDIT_POINT)
        inoutEdgeHit.PositionWorld.y += operand;
    else if (edit == EDGE_VISIBILITY_EDIT_ERROR)
        inoutEdgeHit.PositionErrorWorld = float3(0);
}
float3 RunEdgeVisibilityCases(SceneContext scene,
                              RayLaunch launch,
                              inout RayQueryContext queries,
                              RunEdgeVisibilityCasesResources resources)
{
    uint index = launch.WorkItemIndex;
    EdgeVisibilityCaseRecord record = (EdgeVisibilityCaseRecord)0;
    if (index >= EDGE_VISIBILITY_CASE_CAPACITY)
        return float3(0);
    EdgeVisibilityCaseData data = LoadCase(scene, index);
    if (data.GetInteger(EDGE_VISIBILITY_WORD_USED) != 1)
    {
        resources.Records.Store(index, record);
        return float3(0);
    }
    EdgeHit edgeHit;
    WaveQuery status = MakeEdgeHit(scene,
                                   data.GetInteger(EDGE_VISIBILITY_WORD_SEED),
                                   data.GetInteger(EDGE_VISIBILITY_WORD_BEGIN_CORNER),
                                   data.GetInteger(EDGE_VISIBILITY_WORD_END_CORNER),
                                   data.GetVector(EDGE_VISIBILITY_WORD_POINT),
                                   edgeHit);
    EditEdgeHit(data.GetInteger(EDGE_VISIBILITY_WORD_EDIT),
                data.Values[EDGE_VISIBILITY_WORD_OPERAND],
                data.GetInteger(EDGE_VISIBILITY_WORD_OPERAND),
                edgeHit);
    // Failures belong to the case, not to the invocation, so the graph itself reports none.
    RayQueryContext caseQueries = queries;
    uint state = data.GetInteger(EDGE_VISIBILITY_WORD_STATE);
    if (state == EDGE_VISIBILITY_STATE_SPENT)
        caseQueries.VisibilityQueries = caseQueries.MaximumVisibilityQueries;
    else if (state == EDGE_VISIBILITY_STATE_FAILED)
        FailSceneQuery(caseQueries, EDGE_VISIBILITY_AUTHORED_REASON);
    uint visibilityBefore = caseQueries.VisibilityQueries;
    uint surfaceBefore = caseQueries.SurfaceQueries;

    float2 barycentric = float2(data.Values[EDGE_VISIBILITY_WORD_RECEIVER_BARYCENTRIC],
                                data.Values[EDGE_VISIBILITY_WORD_RECEIVER_BARYCENTRIC + 1]);
    SurfaceHit receiver = GetSurfaceHit(scene, data.GetInteger(EDGE_VISIBILITY_WORD_RECEIVER_TRIANGLE), barycentric);
    uint leg = data.GetInteger(EDGE_VISIBILITY_WORD_LEG);
    SceneQuery query = SceneQuery::Failure;
    if (leg == EDGE_VISIBILITY_LEG_INCIDENT)
    {
        IncidentLightSample light = (IncidentLightSample)0;
        light.PositionWorld = data.GetVector(EDGE_VISIBILITY_WORD_LIGHT_POSITION);
        light.DirectionWorld = data.GetVector(EDGE_VISIBILITY_WORD_LIGHT_DIRECTION);
        light.TriangleIndex = data.GetInteger(EDGE_VISIBILITY_WORD_LIGHT_TRIANGLE);
        light.HasFiniteEndpoint = data.GetInteger(EDGE_VISIBILITY_WORD_IS_FINITE) == 1;
        light.HasSample = data.GetInteger(EDGE_VISIBILITY_WORD_HAS_SAMPLE) == 1;
        query = TestVisibility(scene, caseQueries, edgeHit, light);
    }
    else if (leg == EDGE_VISIBILITY_LEG_LEGACY)
    {
        LightSample light = (LightSample)0;
        light.PositionWorld = data.GetVector(EDGE_VISIBILITY_WORD_LIGHT_POSITION);
        light.DirectionWorld = data.GetVector(EDGE_VISIBILITY_WORD_LIGHT_DIRECTION);
        light.TriangleIndex = data.GetInteger(EDGE_VISIBILITY_WORD_LIGHT_TRIANGLE);
        light.HasFiniteEndpoint = data.GetInteger(EDGE_VISIBILITY_WORD_IS_FINITE) == 1;
        light.HasSample = data.GetInteger(EDGE_VISIBILITY_WORD_HAS_SAMPLE) == 1;
        query = TestVisibility(scene, caseQueries, edgeHit, light);
    }
    else
        query = TestVisibilityToEdge(scene, caseQueries, receiver, edgeHit);

    record.Result = uint4(uint(status), uint(query), caseQueries.FailureReason, caseQueries.HasFailed == true ? 1 : 0);
    record.Queries = uint4(caseQueries.VisibilityQueries - visibilityBefore,
                           caseQueries.SurfaceQueries - surfaceBefore,
                           index + 1,
                           edgeHit.FaceCount);
    record.Point = uint4(asuint(edgeHit.PositionWorld), 0);
    record.Receiver = uint4(asuint(receiver.PositionWorld), receiver.IsValid == true ? 1 : 0);
    resources.Records.Store(index, record);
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
