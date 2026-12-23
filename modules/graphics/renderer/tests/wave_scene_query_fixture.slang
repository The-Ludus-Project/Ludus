// Test-only adapter supplies exactly the immutable geometry API used by the production wave scene query.
// The CPU uploads its BVH and triangle records; all region traversal/intersection executes in the GPU kernel.
struct SceneContext
{
    uint Reserved;
};
struct GeometryHierarchyNode
{
    float3 MinimumWorld;
    float3 MaximumWorld;
    uint Left;
    uint Right;
    uint FirstTriangle;
    uint TriangleCount;
    bool IsValid;
};
struct TriangleData
{
    float3 Position0World;
    float3 Position1World;
    float3 Position2World;
    bool IsValid;
};
uint GetGeometryHierarchyNodeCount(SceneContext scene)
{
    return Cases[0].y;
}
GeometryHierarchyNode GetGeometryHierarchyNode(SceneContext scene, uint index)
{
    GeometryHierarchyNode node = (GeometryHierarchyNode)0;
    node.IsValid = index < Cases[0].y;
    if (node.IsValid == true)
    {
        uint base = Cases[0].x + index * 3;
        node.MinimumWorld = asfloat(Cases[base]).xyz;
        node.MaximumWorld = asfloat(Cases[base + 1]).xyz;
        node.Left = Cases[base].w;
        node.Right = Cases[base + 1].w;
        node.FirstTriangle = Cases[base + 2].x;
        node.TriangleCount = Cases[base + 2].y;
    }
    return node;
}
uint GetGeometryHierarchyTriangle(SceneContext scene, uint slot)
{
    return slot < Cases[1].y ? Cases[Cases[1].x + slot / 4][slot % 4] : 0xffffffff;
}
TriangleData GetTriangle(SceneContext scene, uint index)
{
    TriangleData triangle = (TriangleData)0;
    triangle.IsValid = index < Cases[1].y;
    if (triangle.IsValid == true)
    {
        uint base = Cases[0].z + index * 3;
        triangle.Position0World = asfloat(Cases[base]).xyz;
        triangle.Position1World = asfloat(Cases[base + 1]).xyz;
        triangle.Position2World = asfloat(Cases[base + 2]).xyz;
    }
    return triangle;
}
#include "wave_scene_queries.slang"
bool IsWaveTriangleCovered(SceneContext scene, uint triangleIndex, float2 barycentric)
{
    return true;
}
bool IsWaveTriangleConducting(SceneContext scene, uint triangleIndex)
{
    return false;
}
#include "wave_connection.slang"
void EvaluateWaveSceneQueryFixture(uint index)
{
    uint base = LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS;
    uint destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS;
    if (Cases[0].w == LUDUS_WAVE_PARITY_UTD_EDGE_TAG)
    {
        UtdEdge edge = (UtdEdge)0;
        edge.BeginWorld = asfloat(Cases[1]).xyz;
        edge.EndWorld = asfloat(Cases[2]).xyz;
        edge.FaceDirectionsWorld[0] = asfloat(Cases[3]).xyz;
        edge.FaceDirectionsWorld[1] = asfloat(Cases[0]).xyz;
        edge.FaceCount = Cases[1].w;
        bool isPlaneWave = Cases[3].w != 0;
        float3 incidence = asfloat(Cases[base]).xyz;
        UtdEdgeField diffracted = EvaluateUtdIncidentEdgeField(edge,
                                                               incidence,
                                                               incidence,
                                                               isPlaneWave,
                                                               asfloat(Cases[base + 1]).xyz,
                                                               asfloat(Cases[2].w));
        Results[destination] =
            uint4(asuint(diffracted.Field), diffracted.IsDiffracting == true ? 1u : 0u, uint(WaveQuery::Ready));
        // The same connection through the public authoring helpers, from triangle corners.
        float3 alongWorld =
            edge.BeginWorld + (edge.EndWorld - edge.BeginWorld) * LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_ALONG;
        UtdEdge rebuilt;
        bool isBuilt =
            TryMakeUtdEdge(edge.BeginWorld,
                           edge.EndWorld,
                           alongWorld + edge.FaceDirectionsWorld[0] * LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_OFFSET,
                           alongWorld + edge.FaceDirectionsWorld[1] * LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_OFFSET,
                           edge.FaceCount,
                           rebuilt);
        bool isVisible = Cases[base + 1].w != 0;
        WaveConnectionField connection =
            isPlaneWave == true
                ? BeginDistantWaveConnectionField(incidence,
                                                  asfloat(Cases[base + 1]).xyz,
                                                  asfloat(Cases[2].w),
                                                  isVisible)
                : BeginWaveConnectionField(incidence, asfloat(Cases[base + 1]).xyz, asfloat(Cases[2].w), isVisible);
        if (isBuilt == true)
            AddUtdEdgeToWaveConnectionField(connection, rebuilt);
        Results[destination + 1] = isBuilt == true ? uint4(asuint(connection.Field),
                                                           asuint(GetWaveConnectionPower(connection)),
                                                           connection.DiffractingEdgeCount)
                                                   : uint4(0);
        float2 freeSpace =
            isPlaneWave == true
                ? float2(0)
                : EvaluateWaveFreeSpaceField(incidence, asfloat(Cases[base + 1]).xyz, asfloat(Cases[2].w));
        float2 freeSpaceDoubleFloat =
            isPlaneWave == true
                ? float2(0)
                : EvaluateWaveFreeSpaceFieldDoubleFloat(incidence, asfloat(Cases[base + 1]).xyz, asfloat(Cases[2].w));
        Results[destination + 2] = uint4(asuint(freeSpace), asuint(freeSpaceDoubleFloat));
        return;
    }
    if (Cases[0].w == LUDUS_WAVE_PARITY_CHAIN_TAG)
    {
        uint4 settings = Cases[LUDUS_WAVE_PARITY_CHAIN_RECORD];
        WaveConnectionChain chain = (WaveConnectionChain)0;
        uint legCount = min(settings.z, LUDUS_WAVE_PARITY_REGION_CONE_RECORDS - 1);
        bool isValid = true;
        for (uint leg = 0; leg < legCount; ++leg)
            isValid = isValid && TryAppendWaveConnectionLeg(chain,
                                                            asfloat(Cases[base + leg]).xyz,
                                                            asfloat(Cases[base + leg + 1]).xyz,
                                                            asfloat(Cases[base + leg]).w,
                                                            (settings.w & (1u << leg)) != 0);
        float2 field = float2(0);
        WaveQuery status = isValid == true ? EvaluateWaveChain((SceneContext)0,
                                                               chain,
                                                               asfloat(settings.x),
                                                               WaveConnectionOperator(settings.y),
                                                               field)
                                           : WaveQuery::Invalid;
        Results[destination] = uint4(asuint(field), asuint(dot(field, field)), uint(status));
        Results[destination + 1] = uint4(0);
        return;
    }
    if (Cases[0].w == LUDUS_WAVE_PARITY_DISTANT_TAG)
    {
        uint4 settings = Cases[LUDUS_WAVE_PARITY_CHAIN_RECORD];
        float3 receiverWorld = asfloat(Cases[base]).xyz;
        float3 towardLightWorld = asfloat(Cases[base + 1]).xyz;
        float2 field = float2(0);
        WaveQuery status;
        if (settings.z != 0)
        {
            // A camera ray from the receiver reflects at a mirror event and escapes towards the light.
            WaveRelay relay = BeginWaveRelay(receiverWorld);
            AppendWaveRelayEvent(relay, false, 1.5, false, true, asfloat(Cases[base + 2]).xyz);
            bool isAdmitted;
            status = EvaluateDistantWaveRelay((SceneContext)0,
                                              relay,
                                              towardLightWorld,
                                              asfloat(settings.x),
                                              WaveConnectionOperator(settings.y),
                                              isAdmitted,
                                              field);
            if (isAdmitted == false)
                status = WaveQuery::Invalid;
        }
        else
            status = EvaluateDistantWaveConnection((SceneContext)0,
                                                   receiverWorld,
                                                   towardLightWorld,
                                                   asfloat(settings.x),
                                                   WaveConnectionOperator(settings.y),
                                                   field);
        Results[destination] = uint4(asuint(field), asuint(dot(field, field)), uint(status));
        Results[destination + 1] = uint4(0);
        return;
    }
    EllipticalCone cone;
    cone.OriginWorld = asfloat(Cases[base]).xyz;
    cone.RadiusWorld = asfloat(Cases[base]).w;
    cone.DirectionWorld = asfloat(Cases[base + 1]).xyz;
    cone.Slope = asfloat(Cases[base + 1]).w;
    cone.AxisXWorld = asfloat(Cases[base + 2]).xyz;
    float3 limits = asfloat(Cases[base + 3]).xyz;
    cone.MinorToMajor = limits.x;
    cone.NearWorld = limits.y;
    cone.FarWorld = limits.z;
    if (Cases[0].w == LUDUS_WAVE_PARITY_CONNECTION_TAG || Cases[0].w == LUDUS_WAVE_PARITY_UTD_CONNECTION_TAG ||
        Cases[0].w == LUDUS_WAVE_PARITY_FRAUNHOFER_CONNECTION_TAG)
    {
        float2 field = float2(0);
        float3 receiverWorld = cone.OriginWorld + cone.DirectionWorld * cone.FarWorld;
        float wavelengthWorld = asfloat(Cases[base + 3]).w;
        WaveQuery status;
        if (Cases[0].w == LUDUS_WAVE_PARITY_UTD_CONNECTION_TAG)
            status = EvaluateUtdConnectionToReceiver((SceneContext)0,
                                                     cone.OriginWorld,
                                                     receiverWorld,
                                                     cone.DirectionWorld,
                                                     cone.FarWorld,
                                                     wavelengthWorld,
                                                     field);
        else if (Cases[0].w == LUDUS_WAVE_PARITY_FRAUNHOFER_CONNECTION_TAG)
            status = EvaluateFraunhoferConnectionToReceiver((SceneContext)0,
                                                            cone.OriginWorld,
                                                            receiverWorld,
                                                            cone.DirectionWorld,
                                                            cone.FarWorld,
                                                            wavelengthWorld,
                                                            field);
        else
            status = EvaluateWaveConnection((SceneContext)0,
                                            cone.OriginWorld,
                                            cone.DirectionWorld,
                                            cone.FarWorld,
                                            wavelengthWorld,
                                            field);
        Results[destination] = uint4(asuint(field), asuint(dot(field, field)), uint(status));
        Results[destination + 1] = uint4(0);
        return;
    }
    WaveInteractionRegion region = (WaveInteractionRegion)0;
    WaveQuery status = FindWaveInteractionRegion((SceneContext)0, cone, region);
    uint hash = 0;
    for (uint slot = 0; slot < region.TriangleCount; ++slot)
        hash = hash * LUDUS_WAVE_PARITY_REGION_HASH_FACTOR + region.Triangles[slot];
    Results[destination] =
        uint4(asuint(region.Frustum.NearWorld), asuint(region.Frustum.FarWorld), region.TriangleCount, uint(status));
    Results[destination + 1] = uint4(hash, 0, 0, 0);
}
