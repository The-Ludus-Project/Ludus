#include "edge_hit_cases.h"
#include "edge_hit_record.slang"

// Checked edge construction fixture (issue 3941): one buffer work item per case of edge_hit_cases.h. Each case finds
// its seed triangle by corners, builds a MakeEdgeHit request, records the result, the hierarchy cost and the
// IsEdgeHitCurrent checks, and leaves the CPU twin to repeat the request on the same scene. MakeEdgeHit,
// MakeEdgeHitWithCost and IsEdgeHitCurrent each have one call site.

static const uint EDGE_HIT_NAN_BITS = 0x7fc00000U;
static const uint EDGE_HIT_INVALID_CORNER = 3;
static const uint EDGE_HIT_ISOLATED_STACK_CAPACITY = 1;
static const uint EDGE_HIT_CURRENT_CHECKS = 4;

// The ordinal-th packed triangle, in packed order, whose corners equal a, b and c bit for bit in any order.
uint FindEdgeHitCaseTriangle(SceneContext scene, float3 a, float3 b, float3 c, uint ordinal)
{
    uint remaining = ordinal;
    for (uint triangleIndex = 0; triangleIndex < EDGE_HIT_TRIANGLE_SCAN_LIMIT; ++triangleIndex)
    {
        TriangleData triangle = GetTriangle(scene, triangleIndex);
        if (triangle.IsValid == false)
            break;
        if (FindUtdCorner(triangle, a) == WAVE_UTD_NO_CORNER || FindUtdCorner(triangle, b) == WAVE_UTD_NO_CORNER ||
            FindUtdCorner(triangle, c) == WAVE_UTD_NO_CORNER)
            continue;
        if (remaining == 0)
            return triangleIndex;
        --remaining;
    }
    return EDGE_HIT_NO_SEED;
}
uint CountEdgeHitCaseTriangles(SceneContext scene)
{
    uint count = 0;
    while (count < EDGE_HIT_TRIANGLE_SCAN_LIMIT && GetTriangle(scene, count).IsValid == true)
        ++count;
    return count;
}
bool IsEdgeHitCleared(EdgeHit edgeHit)
{
    return edgeHit.IsValid == false && edgeHit.FaceCount == 0 && all(edgeHit.TriangleIndices == SCENE_INVALID_INDEX) &&
           all(asuint(edgeHit.PositionWorld) == 0) && all(asuint(edgeHit.PositionErrorWorld) == 0) &&
           all(edgeHit.Generation == 0) && edgeHit.InstanceIndex == 0 && edgeHit.SeedTriangleIndex == 0 &&
           edgeHit.BeginCorner == 0 && edgeHit.EndCorner == 0;
}

float3 RunEdgeHitCases(SceneContext scene,
                       RayLaunch launch,
                       inout RayQueryContext invocationQueries,
                       RunEdgeHitCasesResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index >= EDGE_HIT_CASE_COUNT || index >= resources.Records.GetCount())
        return float3(0);
    RayQueryContext queries = invocationQueries;
    uint4 flags = uint4(0);

    // The tested edge AB, the seed's third corner C and the seed's ordinal among identical triangles.
    float3 offsetWorld = float3(0);
    if (index == EDGE_HIT_CASE_FLAT)
        offsetWorld.y = EDGE_HIT_FLAT_OFFSET_Y;
    else if (index == EDGE_HIT_CASE_FIN)
        offsetWorld.y = EDGE_HIT_FIN_OFFSET_Y;
    else if (index == EDGE_HIT_CASE_DUPLICATE)
        offsetWorld.y = EDGE_HIT_DUPLICATE_OFFSET_Y;
    else if (index == EDGE_HIT_CASE_NONMANIFOLD)
        offsetWorld.y = EDGE_HIT_NONMANIFOLD_OFFSET_Y;
    else if (index == EDGE_HIT_CASE_MASKED)
        offsetWorld.y = EDGE_HIT_MASKED_OFFSET_Y;
    else if (index == EDGE_HIT_CASE_FAR || index == EDGE_HIT_CASE_FAR_NEAR_LINE)
        offsetWorld.x = EDGE_HIT_FAR_OFFSET_X;
    float3 aWorld = offsetWorld + float3(-EDGE_HIT_EDGE_HALF_LENGTH, 0, 0);
    float3 bWorld = offsetWorld + float3(EDGE_HIT_EDGE_HALF_LENGTH, 0, 0);
    float3 cWorld = offsetWorld + float3(0, EDGE_HIT_OPPOSITE_DISTANCE, 0);
    float3 dWorld = offsetWorld + float3(0, 0, EDGE_HIT_OPPOSITE_DISTANCE);
    float3 beginWorld = aWorld;
    float3 endWorld = bWorld;
    float3 thirdWorld = cWorld;
    uint ordinal = index == EDGE_HIT_CASE_COINCIDENT ? 1 : 0;
    if (index == EDGE_HIT_CASE_OTHER_SEED)
        thirdWorld = dWorld;
    if (index == EDGE_HIT_CASE_KNIFE)
    {
        beginWorld = bWorld;
        endWorld = cWorld;
        thirdWorld = aWorld;
    }
    uint triangleIndex = FindEdgeHitCaseTriangle(scene, beginWorld, endWorld, thirdWorld, ordinal);
    TriangleData seed = GetTriangle(scene, triangleIndex);
    uint beginCorner = FindUtdCorner(seed, beginWorld);
    uint endCorner = FindUtdCorner(seed, endWorld);
    if (index == EDGE_HIT_CASE_REVERSED)
    {
        uint swapped = beginCorner;
        beginCorner = endCorner;
        endCorner = swapped;
    }

    // The point, along AB unless the case says otherwise.
    float alongX = EDGE_HIT_INTERIOR_X;
    float acrossY = 0;
    if (index == EDGE_HIT_CASE_NEAR_LINE)
        acrossY = EDGE_HIT_NEAR_LINE_OFFSET;
    else if (index == EDGE_HIT_CASE_OFF_LINE)
        acrossY = EDGE_HIT_OFF_LINE_OFFSET;
    else if (index == EDGE_HIT_CASE_NEAR_OFF_LINE || index == EDGE_HIT_CASE_FAR_NEAR_LINE)
        acrossY = EDGE_HIT_NEAR_OFF_LINE_OFFSET;
    else if (index == EDGE_HIT_CASE_AT_BEGIN)
        alongX = -EDGE_HIT_EDGE_HALF_LENGTH;
    else if (index == EDGE_HIT_CASE_NEAR_BEGIN)
        alongX = EDGE_HIT_NEAR_BEGIN_X;
    else if (index == EDGE_HIT_CASE_NEAR_END)
        alongX = EDGE_HIT_NEAR_END_X;
    else if (index == EDGE_HIT_CASE_PAST_END)
        alongX = EDGE_HIT_PAST_END_X;
    else if (index == EDGE_HIT_CASE_BEFORE_BEGIN)
        alongX = EDGE_HIT_BEFORE_BEGIN_X;
    float3 pointWorld = offsetWorld + float3(alongX, acrossY, 0);
    if (index == EDGE_HIT_CASE_KNIFE)
        pointWorld = (bWorld + cWorld) * 0.5;
    if (index == EDGE_HIT_CASE_NAN_POINT)
        pointWorld.x = asfloat(EDGE_HIT_NAN_BITS);
    if (index == EDGE_HIT_CASE_UTD_POINT)
    {
        UtdEdge edge;
        float3 sourceWorld = float3(EDGE_HIT_UTD_SOURCE_X, EDGE_HIT_UTD_SOURCE_Y, EDGE_HIT_UTD_SOURCE_Z);
        float3 receiverWorld = float3(EDGE_HIT_UTD_RECEIVER_X, EDGE_HIT_UTD_RECEIVER_Y, EDGE_HIT_UTD_RECEIVER_Z);
        if (TryMakeUtdEdge(aWorld, bWorld, cWorld, dWorld, WAVE_UTD_MAX_EDGE_FACES, edge) == true)
        {
            UtdEdgeField field = EvaluateUtdEdgeField(edge, sourceWorld, receiverWorld, EDGE_HIT_UTD_WAVELENGTH);
            pointWorld = field.PointWorld;
            flags.x |= field.IsDiffracting == true ? EDGE_HIT_FLAG_UTD_DIFFRACTING : 0;
        }
    }

    uint stackCapacity = LUDUS_REFERENCE_STACK_SIZE;
    if (index == EDGE_HIT_CASE_CAPACITY)
        stackCapacity = EDGE_HIT_ISOLATED_STACK_CAPACITY;
    else if (index == EDGE_HIT_CASE_ZERO_CAPACITY)
        stackCapacity = 0;
    uint triangleCount = CountEdgeHitCaseTriangles(scene);
    if (index == EDGE_HIT_CASE_BAD_TRIANGLE)
        triangleIndex = triangleCount;
    else if (index == EDGE_HIT_CASE_BAD_CORNER)
        endCorner = EDGE_HIT_INVALID_CORNER;
    else if (index == EDGE_HIT_CASE_SAME_CORNER)
        endCorner = beginCorner;

    EdgeHit edgeHit;
    EdgeHitSearchCost cost = (EdgeHitSearchCost)0;
    WaveQuery status;
    if (index == EDGE_HIT_CASE_DEFAULT_STACK)
        status = MakeEdgeHit(scene, triangleIndex, beginCorner, endCorner, pointWorld, edgeHit);
    else
        status =
            MakeEdgeHitWithCost(scene, triangleIndex, beginCorner, endCorner, pointWorld, stackCapacity, edgeHit, cost);
    if (status == WaveQuery::Ready)
        flags.x |= all(asuint(edgeHit.PositionWorld) == asuint(pointWorld)) == true ? EDGE_HIT_FLAG_POINT_UNCHANGED : 0;
    else
        flags.x |= IsEdgeHitCleared(edgeHit) == true ? EDGE_HIT_FLAG_OUTPUT_CLEARED : 0;

    // The result, then copies with another generation, another instance and a face of another mesh.
    EdgeHit checks[EDGE_HIT_CURRENT_CHECKS];
    checks[0] = edgeHit;
    checks[1] = edgeHit;
    checks[1].Generation.x ^= 1;
    checks[2] = edgeHit;
    checks[2].InstanceIndex += 1;
    checks[3] = edgeHit;
    uint forged = FindEdgeHitCaseTriangle(scene,
                                          float3(-EDGE_HIT_EDGE_HALF_LENGTH, EDGE_HIT_FLAT_OFFSET_Y, 0),
                                          float3(EDGE_HIT_EDGE_HALF_LENGTH, EDGE_HIT_FLAT_OFFSET_Y, 0),
                                          float3(0, EDGE_HIT_FLAT_OFFSET_Y + EDGE_HIT_OPPOSITE_DISTANCE, 0),
                                          0);
    uint seedFace = edgeHit.SeedTriangleIndex;
    checks[3].TriangleIndices = uint2(min(seedFace, forged), max(seedFace, forged));
    checks[3].FaceCount = WAVE_UTD_MAX_EDGE_FACES;
    static const uint CHECK_FLAGS[EDGE_HIT_CURRENT_CHECKS] = {EDGE_HIT_FLAG_CURRENT,
                                                              EDGE_HIT_FLAG_STALE_GENERATION,
                                                              EDGE_HIT_FLAG_FORGED_INSTANCE,
                                                              EDGE_HIT_FLAG_FORGED_TRIANGLE};
    for (uint check = 0; check < EDGE_HIT_CURRENT_CHECKS; ++check)
        flags.x |= IsEdgeHitCurrent(scene, checks[check]) == true ? CHECK_FLAGS[check] : 0;

    EdgeHitCaseRecord result;
    result.Result = uint4(uint(status), edgeHit.FaceCount, cost.NodeVisits, cost.StackPeak);
    result.Identity = uint4(edgeHit.InstanceIndex, edgeHit.SeedTriangleIndex, edgeHit.BeginCorner, edgeHit.EndCorner);
    result.Faces = uint4(edgeHit.TriangleIndices, edgeHit.Generation);
    result.Point = uint4(asuint(pointWorld), flags.x);
    result.Error = uint4(asuint(edgeHit.PositionErrorWorld), edgeHit.IsValid == true ? 1 : 0);
    result.Request = uint4(triangleIndex, beginCorner, endCorner, stackCapacity);
    result.Queries = uint4(queries.SurfaceQueries, queries.VisibilityQueries, launch.SampleIndex, index);
    resources.Records.Store(index, result);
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
