#pragma once
// Visibility between a checked mesh edge point and a light or a sensor hit (issue 3942). scene_shader.slang includes
// this file after scene_edge_hit.slang. The CPU twin is scene_edge_visibility.h.
// docs/architecture/shared-scene-shader-contract.md, "Edge visibility for diffraction", owns the contract.

/// One leg of a diffraction path, as its contact analysis reads it: a straight line that leaves the edge point.
struct EdgeVisibilityLeg
{
    /// Unit world direction from the edge point toward the other endpoint, along the traced line.
    float3 DirectionWorld;
    /// Length in metres of the traced interval.
    float DistanceWorld;
    /// Bound in metres on the traced line's distance from the edge point: zero for a ray that starts there.
    float LineErrorWorld;
    /// Bound in metres on the other endpoint's distance from the point that it stands for.
    float EndpointErrorWorld;
};

/// Bound in metres on the distance between a point of the triangle and the stored position it was rebuilt as
/// (SurfaceHit.PositionErrorWorld), which also covers OffsetPositionWorld's offset.
static float GetEdgeVisibilityTriangleError(uint triangleIndex)
{
    return length(
        SceneValue(triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + LUDUS_GPU_PREVIEW_POSITION_ERROR_WORD).xyz);
}
/// Bound in metres on how far from the edge point the leg's line can still touch the face that a triangle carries, or
/// a negative value when the leg grazes the face too closely to bound it (BoundEdgeFaceContact in the CPU twin).
/// contactRadiusWorld bounds the distance between the leg's line and the edge at the edge point.
///
/// The face lies in one half of its plane, bounded by the edge. A line whose direction makes a certified angle with
/// the plane leaves the plane, and a line that recedes from the edge within the plane leaves the half plane. Either
/// separates the line from the whole face beyond the bound.
static float BoundEdgeFaceContact(float3 beginWorld,
                                  float3 endWorld,
                                  float3 oppositeWorld,
                                  float3 directionWorld,
                                  float contactRadiusWorld)
{
    float3 edgeWorld = endWorld - beginWorld;
    float3 sideWorld = oppositeWorld - beginWorld;
    float3 normalWorld = cross(edgeWorld, sideWorld);
    float normalLength = length(normalWorld);
    float edgeLengthWorld = length(edgeWorld);
    // Relative rounding error of the unit normal, which cancellation in the cross product of a thin face enlarges, and
    // of the dot products below.
    float directionError = SCENE_EDGE_HIT_ERROR_FACTOR * (1 + edgeLengthWorld * length(sideWorld) / normalLength);
    normalWorld /= normalLength;
    float3 inwardWorld = cross(normalWorld, edgeWorld / edgeLengthWorld);
    float departure = max(abs(dot(normalWorld, directionWorld)), -dot(inwardWorld, directionWorld)) - directionError;
    // The comparison is false for NaN.
    return departure > 0 ? contactRadiusWorld / departure : -1;
}
/// Whether the leg can touch every face of the edge only around the edge point, clear of both edge vertices and of the
/// other endpoint, so that the faces may be excluded from the whole trace. edgeHit must be resolved in this scene.
static bool AreEdgeFaceContactsBounded(SceneContext scene, EdgeHit edgeHit, EdgeVisibilityLeg leg)
{
    TriangleData seed = GetTriangle(scene, edgeHit.SeedTriangleIndex);
    float3 beginWorld = GetUtdCorner(seed, edgeHit.BeginCorner);
    float3 endWorld = GetUtdCorner(seed, edgeHit.EndCorner);
    float contactRadiusWorld = length(edgeHit.PositionErrorWorld) + leg.LineErrorWorld;
    float vertexDistanceWorld =
        min(length(edgeHit.PositionWorld - beginWorld), length(edgeHit.PositionWorld - endWorld));
    float clearDistanceWorld = min(vertexDistanceWorld, leg.DistanceWorld - leg.EndpointErrorWorld);
    // Collapsed: the endpoints' error intervals overlap. The comparison also rejects NaN.
    if ((clearDistanceWorld > contactRadiusWorld) == false)
        return false;
    for (uint face = 0; face < edgeHit.FaceCount; ++face)
    {
        TriangleData triangle = GetTriangle(scene, edgeHit.TriangleIndices[face]);
        uint faceBegin = FindUtdCorner(triangle, beginWorld);
        uint faceEnd = FindUtdCorner(triangle, endWorld);
        float3 oppositeWorld = GetUtdCorner(triangle, WAVE_UTD_CORNER_INDEX_SUM - faceBegin - faceEnd);
        float contactWorld =
            BoundEdgeFaceContact(beginWorld, endWorld, oppositeWorld, leg.DirectionWorld, contactRadiusWorld);
        if (contactWorld < 0 || (contactWorld + contactRadiusWorld < clearDistanceWorld) == false)
            return false;
    }
    return true;
}
/// Check that an EdgeHit still describes its edge completely and that the leg can be traced from it without losing an
/// occluder, latching the reason otherwise. Spends no query.
static bool
TryAdmitEdgeVisibility(SceneContext scene, inout RayQueryContext queries, EdgeHit edgeHit, EdgeVisibilityLeg leg)
{
    // Resolving the edge again finds faces that the stored identities omit or invent.
    EdgeHit resolved;
    EdgeHitSearchCost unusedCost;
    bool hasNeighbor;
    WaveQuery status = ResolveEdgeHit(scene,
                                      edgeHit.SeedTriangleIndex,
                                      edgeHit.BeginCorner,
                                      edgeHit.EndCorner,
                                      edgeHit.PositionWorld,
                                      leg.LineErrorWorld,
                                      LUDUS_REFERENCE_STACK_SIZE,
                                      resolved,
                                      unusedCost,
                                      hasNeighbor);
    if (status == WaveQuery::Capacity)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return false;
    }
    if (status != WaveQuery::Ready || resolved.InstanceIndex != edgeHit.InstanceIndex ||
        resolved.FaceCount != edgeHit.FaceCount || all(resolved.TriangleIndices == edgeHit.TriangleIndices) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return false;
    }
    // Another surface within the error bounds may lie on either side of the point, so no trace can place it.
    if (hasNeighbor == true || AreEdgeFaceContactsBounded(scene, resolved, leg) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return false;
    }
    return true;
}
/// Whether an EdgeHit may be used in this scene generation, latching InvalidArgument for one that MakeEdgeHit never
/// published and HitRecord for one of another generation.
static bool TryAdmitEdgeHit(SceneContext scene, inout RayQueryContext queries, EdgeHit edgeHit)
{
    if (scene.Version != SCENE_INTERFACE_VERSION)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        return false;
    }
    if (edgeHit.IsValid == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return false;
    }
    if (all(edgeHit.Generation == scene.Generation) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return false;
    }
    return true;
}
/// Trace visibility from a diffraction point on a mesh edge to an incident light sample. The ray starts at
/// receiver.PositionWorld, which stays on the edge, and aims at the light as the other overloads do: at a point
/// light's position, at a mesh sample offset toward the edge point, or along an infinite light's direction. Only the
/// sampled endpoint is read from a finite light, so a sample drawn at another receiver can be reused.
///
/// The edge's own faces are excluded only after a bound proves that the ray can touch them nowhere else. Every other
/// triangle, including a coincident face of another instance, can occlude. Spends one visibility query per trace.
/// Returns Miss for a clear leg, Surface for an occluder, or Failure with queries.HasFailed latched: HitRecord for a
/// stale, edited or incomplete EdgeHit, InvalidArgument for one that MakeEdgeHit never published, and InvalidRay for a
/// leg that grazes a face, collapses, or starts where another surface touches the edge.
SceneQuery
TestVisibility(SceneContext scene, inout RayQueryContext queries, EdgeHit receiver, IncidentLightSample light)
{
    if (TryAdmitVisibilityQuery(scene, queries, light.HasSample) == false ||
        TryAdmitEdgeHit(scene, queries, receiver) == false)
        return SceneQuery::Failure;
    IncidentLightSample endpoint = light;
    EdgeVisibilityLeg leg;
    leg.LineErrorWorld = 0;
    leg.EndpointErrorWorld = 0;
    if (light.HasFiniteEndpoint == true)
    {
        // The sample's own direction belongs to the receiver that it was drawn at.
        endpoint.DirectionWorld = NormalizeOrZero(light.PositionWorld - receiver.PositionWorld);
        leg.EndpointErrorWorld = length(abs(light.PositionWorld) * SCENE_EDGE_HIT_ERROR_FACTOR);
        if (light.TriangleIndex != SCENE_INVALID_INDEX)
        {
            if (light.TriangleIndex >= Counts.x)
            {
                FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
                return SceneQuery::Failure;
            }
            leg.EndpointErrorWorld += GetEdgeVisibilityTriangleError(light.TriangleIndex);
        }
    }
    Ray shadow = MakeSceneShadowRay(receiver.PositionWorld, endpoint);
    if (IsSceneRayValid(shadow) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return SceneQuery::Failure;
    }
    leg.DirectionWorld = shadow.DirectionWorld;
    leg.DistanceWorld = shadow.MaxDistanceWorld;
    if (TryAdmitEdgeVisibility(scene, queries, receiver, leg) == false)
        return SceneQuery::Failure;
    return TestVisibilityExcludingTriangles(scene, queries, receiver.PositionWorld, endpoint, receiver.TriangleIndices);
}
/// Trace visibility from a diffraction point on a mesh edge to a legacy explicit-coordinate light sample.
/// Uses the same endpoint handling, query budget and result codes as the incident sample overload.
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext queries, EdgeHit receiver, LightSample light)
{
    return TestVisibility(scene, queries, receiver, MakeVisibilityLightSample(light));
}
/// Trace visibility from a sensor or other surface hit to a diffraction point on a mesh edge. The ray leaves the
/// receiver through SpawnSurfaceRay toward edge.PositionWorld, aims at that point and ends just before it. No light
/// sample or PDF is involved. Excludes the edge's faces, spends the budget and returns the result codes as the
/// EdgeHit overloads of TestVisibility do; InvalidArgument also reports a receiver that is not a valid hit.
SceneQuery TestVisibilityToEdge(SceneContext scene, inout RayQueryContext queries, SurfaceHit receiver, EdgeHit edge)
{
    if (TryAdmitVisibilityQuery(scene, queries, true) == false || TryAdmitEdgeHit(scene, queries, edge) == false)
        return SceneQuery::Failure;
    if (receiver.IsValid == false || receiver.TriangleIndex >= Counts.x)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SceneQuery::Failure;
    }
    float3 towardEdgeWorld = NormalizeOrZero(edge.PositionWorld - receiver.PositionWorld);
    float3 originWorld = SpawnSurfaceRay(receiver, towardEdgeWorld, 0).OriginWorld;
    // A free endpoint, which no triangle carries: the ray aims at the edge point itself.
    IncidentLightSample endpoint = (IncidentLightSample)0;
    endpoint.TriangleIndex = SCENE_INVALID_INDEX;
    endpoint.PositionWorld = edge.PositionWorld;
    endpoint.HasFiniteEndpoint = true;
    endpoint.HasSample = true;
    Ray shadow = MakeSceneShadowRay(originWorld, endpoint);
    if (IsSceneRayValid(shadow) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return SceneQuery::Failure;
    }
    EdgeVisibilityLeg leg;
    leg.DirectionWorld = -shadow.DirectionWorld;
    leg.DistanceWorld = shadow.MaxDistanceWorld;
    // Rounding the direction turns the line about its origin, so at the edge point it deviates with the length.
    leg.LineErrorWorld = shadow.MaxDistanceWorld * SCENE_EDGE_HIT_ERROR_FACTOR;
    leg.EndpointErrorWorld = GetEdgeVisibilityTriangleError(receiver.TriangleIndex);
    if (TryAdmitEdgeVisibility(scene, queries, edge, leg) == false)
        return SceneQuery::Failure;
    return TestVisibilityExcludingTriangles(scene, queries, originWorld, endpoint, edge.TriangleIndices);
}
