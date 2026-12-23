// Generated from scene_edge_visibility.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Visibility between a checked mesh edge point and a light or a sensor hit (issue 3942). scene_shader.slang includes
// this file after scene_edge_hit.slang. The CPU twin is scene_edge_visibility.h.
// docs/architecture/shared-scene-shader-contract.md, "Edge visibility for diffraction", owns the contract.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
IncidentLightSample LudusSceneEdgeVisibilityZero0()
{
    IncidentLightSample value;
    value.TriangleIndex = 0u;
    value.Barycentric = float2(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.IncidentCoefficient = float3(0.0f);
    value.ConditionalProbability = 0.0f;
    value.PositionWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.Measure = IncidentLightMeasure(0u);
    value.HasFiniteEndpoint = false;
    value.HasSample = false;
    return value;
}
#line 183 "scene_edge_visibility.lusl"
struct EdgeVisibilityLeg
{
#line 186 "scene_edge_visibility.lusl"
    float3 DirectionWorld;
#line 188 "scene_edge_visibility.lusl"
    float DistanceWorld;
#line 190 "scene_edge_visibility.lusl"
    float LineErrorWorld;
#line 192 "scene_edge_visibility.lusl"
    float EndpointErrorWorld;
};
#line 197 "scene_edge_visibility.lusl"
float GetEdgeVisibilityTriangleError(uint triangleIndex)
{
    return length(SceneValue((triangleIndex * 16u) + 9u).xyz);
}
#line 209 "scene_edge_visibility.lusl"
float BoundEdgeFaceContact(float3 beginWorld, float3 endWorld, float3 oppositeWorld, float3 directionWorld, float contactRadiusWorld)
{
#line 215 "scene_edge_visibility.lusl"
    float3 edgeWorld = endWorld - beginWorld;
    float3 sideWorld = oppositeWorld - beginWorld;
    float3 normalWorld = cross(edgeWorld, sideWorld);
    float normalLength = length(normalWorld);
    float edgeLengthWorld = length(edgeWorld);
#line 222 "scene_edge_visibility.lusl"
    float directionError = SCENE_EDGE_HIT_ERROR_FACTOR * (1.0f + ((edgeLengthWorld * length(sideWorld)) / normalLength));
    normalWorld /= normalLength;
    float3 inwardWorld = cross(normalWorld, edgeWorld / edgeLengthWorld);
    float departure = max(abs(dot(normalWorld, directionWorld)), -dot(inwardWorld, directionWorld)) - directionError;
#line 227 "scene_edge_visibility.lusl"
    return (departure > 0.0f) ? (contactRadiusWorld / departure) : (-1.0f);
}
#line 231 "scene_edge_visibility.lusl"
bool AreEdgeFaceContactsBounded(SceneContext scene, EdgeHit edgeHit, EdgeVisibilityLeg leg)
{
    TriangleData seed = GetTriangle(scene, edgeHit.SeedTriangleIndex);
    float3 beginWorld = GetUtdCorner(seed, edgeHit.BeginCorner);
    float3 endWorld = GetUtdCorner(seed, edgeHit.EndCorner);
    float contactRadiusWorld = length(edgeHit.PositionErrorWorld) + leg.LineErrorWorld;
    float vertexDistanceWorld = min(length(edgeHit.PositionWorld - beginWorld), length(edgeHit.PositionWorld - endWorld));
#line 239 "scene_edge_visibility.lusl"
    float clearDistanceWorld = min(vertexDistanceWorld, leg.DistanceWorld - leg.EndpointErrorWorld);
#line 241 "scene_edge_visibility.lusl"
    if ((clearDistanceWorld > contactRadiusWorld) == false)
    {
#line 242 "scene_edge_visibility.lusl"
        return false;
    }
#line 243 "scene_edge_visibility.lusl"
    for (uint face = 0u; face < edgeHit.FaceCount; face++)
    {
        TriangleData triangle = GetTriangle(scene, edgeHit.TriangleIndices[face]);
        uint faceBegin = FindUtdCorner(triangle, beginWorld);
        uint faceEnd = FindUtdCorner(triangle, endWorld);
        float3 oppositeWorld = GetUtdCorner(triangle, (WAVE_UTD_CORNER_INDEX_SUM - faceBegin) - faceEnd);
        float contactWorld = BoundEdgeFaceContact(beginWorld, endWorld, oppositeWorld, leg.DirectionWorld, contactRadiusWorld);
#line 251 "scene_edge_visibility.lusl"
        if ((contactWorld < 0.0f) || (((contactWorld + contactRadiusWorld) < clearDistanceWorld) == false))
        {
#line 252 "scene_edge_visibility.lusl"
            return false;
        }
    }
#line 254 "scene_edge_visibility.lusl"
    return true;
}
#line 258 "scene_edge_visibility.lusl"
bool TryAdmitEdgeVisibility(SceneContext scene, inout RayQueryContext inoutQueries, EdgeHit edgeHit, EdgeVisibilityLeg leg)
{
#line 262 "scene_edge_visibility.lusl"
    EdgeHit resolved;
    EdgeHitSearchCost unusedCost;
    bool hasNeighbor;
    WaveQuery status = ResolveEdgeHit(scene, edgeHit.SeedTriangleIndex, edgeHit.BeginCorner, edgeHit.EndCorner, edgeHit.PositionWorld, leg.LineErrorWorld, 64u, resolved, unusedCost, hasNeighbor);
#line 275 "scene_edge_visibility.lusl"
    if (status == WaveQuery::Capacity)
    {
        FailSceneQuery(inoutQueries, 7u);
        return false;
    }
    if ((((status != WaveQuery::Ready) || (resolved.InstanceIndex != edgeHit.InstanceIndex)) || (resolved.FaceCount != edgeHit.FaceCount)) || (all(resolved.TriangleIndices == edgeHit.TriangleIndices) == false))
    {
#line 283 "scene_edge_visibility.lusl"
        FailSceneQuery(inoutQueries, 31u);
        return false;
    }
#line 287 "scene_edge_visibility.lusl"
    if ((hasNeighbor == true) || (AreEdgeFaceContactsBounded(scene, resolved, leg) == false))
    {
        FailSceneQuery(inoutQueries, 6u);
        return false;
    }
    return true;
}
#line 296 "scene_edge_visibility.lusl"
bool TryAdmitEdgeHit(SceneContext scene, inout RayQueryContext inoutQueries, EdgeHit edgeHit)
{
    if (scene.Version != SCENE_INTERFACE_VERSION)
    {
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    if (edgeHit.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 9u);
        return false;
    }
    if (all(edgeHit.Generation == scene.Generation) == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return false;
    }
    return true;
}
#line 325 "scene_edge_visibility.lusl"
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, EdgeHit receiver, IncidentLightSample light)
{
#line 328 "scene_edge_visibility.lusl"
    if ((TryAdmitVisibilityQuery(scene, inoutQueries, light.HasSample) == false) || (TryAdmitEdgeHit(scene, inoutQueries, receiver) == false))
    {
        return SceneQuery::Failure;
    }
#line 331 "scene_edge_visibility.lusl"
    IncidentLightSample endpoint = light;
    EdgeVisibilityLeg leg;
    leg.LineErrorWorld = 0.0f;
    leg.EndpointErrorWorld = 0.0f;
    if (light.HasFiniteEndpoint == true)
    {
#line 338 "scene_edge_visibility.lusl"
        endpoint.DirectionWorld = NormalizeOrZero(light.PositionWorld - receiver.PositionWorld);
        leg.EndpointErrorWorld = length(abs(light.PositionWorld) * SCENE_EDGE_HIT_ERROR_FACTOR);
        if (light.TriangleIndex != SCENE_INVALID_INDEX)
        {
            if (light.TriangleIndex >= Counts.x)
            {
                FailSceneQuery(inoutQueries, 9u);
                return SceneQuery::Failure;
            }
            leg.EndpointErrorWorld += GetEdgeVisibilityTriangleError(light.TriangleIndex);
        }
    }
    Ray shadow = MakeSceneShadowRay(receiver.PositionWorld, endpoint);
    if (IsSceneRayValid(shadow) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    leg.DirectionWorld = shadow.DirectionWorld;
    leg.DistanceWorld = shadow.MaxDistanceWorld;
    if (TryAdmitEdgeVisibility(scene, inoutQueries, receiver, leg) == false)
    {
#line 359 "scene_edge_visibility.lusl"
        return SceneQuery::Failure;
    }
#line 360 "scene_edge_visibility.lusl"
    return TestVisibilityExcludingTriangles(scene, inoutQueries, receiver.PositionWorld, endpoint, receiver.TriangleIndices);
}
#line 365 "scene_edge_visibility.lusl"
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, EdgeHit receiver, LightSample light)
{
    return TestVisibility(scene, inoutQueries, receiver, MakeVisibilityLightSample(light));
}
#line 373 "scene_edge_visibility.lusl"
SceneQuery TestVisibilityToEdge(SceneContext scene, inout RayQueryContext inoutQueries, SurfaceHit receiver, EdgeHit edge)
{
    if ((TryAdmitVisibilityQuery(scene, inoutQueries, true) == false) || (TryAdmitEdgeHit(scene, inoutQueries, edge) == false))
    {
        return SceneQuery::Failure;
    }
#line 378 "scene_edge_visibility.lusl"
    if ((receiver.IsValid == false) || (receiver.TriangleIndex >= Counts.x))
    {
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    float3 towardEdgeWorld = NormalizeOrZero(edge.PositionWorld - receiver.PositionWorld);
    float3 originWorld = SpawnSurfaceRay(receiver, towardEdgeWorld, 0.0f).OriginWorld;
#line 386 "scene_edge_visibility.lusl"
    IncidentLightSample endpoint = LudusSceneEdgeVisibilityZero0();
    endpoint.TriangleIndex = SCENE_INVALID_INDEX;
    endpoint.PositionWorld = edge.PositionWorld;
    endpoint.HasFiniteEndpoint = true;
    endpoint.HasSample = true;
    Ray shadow = MakeSceneShadowRay(originWorld, endpoint);
    if (IsSceneRayValid(shadow) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    EdgeVisibilityLeg leg;
    leg.DirectionWorld = -shadow.DirectionWorld;
    leg.DistanceWorld = shadow.MaxDistanceWorld;
#line 401 "scene_edge_visibility.lusl"
    leg.LineErrorWorld = shadow.MaxDistanceWorld * SCENE_EDGE_HIT_ERROR_FACTOR;
    leg.EndpointErrorWorld = GetEdgeVisibilityTriangleError(receiver.TriangleIndex);
    if (TryAdmitEdgeVisibility(scene, inoutQueries, edge, leg) == false)
    {
#line 404 "scene_edge_visibility.lusl"
        return SceneQuery::Failure;
    }
#line 405 "scene_edge_visibility.lusl"
    return TestVisibilityExcludingTriangles(scene, inoutQueries, originWorld, endpoint, edge.TriangleIndices);
}
// clang-format on
