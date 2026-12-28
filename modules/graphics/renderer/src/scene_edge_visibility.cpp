#include "internal/scene_edge_visibility.h"

#include "internal/wave_edge_diffraction.h"
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

namespace ludus::graphics::renderer::internal
{
namespace
{
/// Corners of the scene's bounds, one bit per axis.
constexpr uint32 BOUNDS_CORNER_COUNT = 8;
constexpr uint32 BOUNDS_X_BIT = 1;
constexpr uint32 BOUNDS_Y_BIT = 2;
constexpr uint32 BOUNDS_Z_BIT = 4;
/// MakeSceneShadowRay's infinite range: a relative margin past the farthest corner, then one metre.
constexpr float64 SHADOW_RANGE_MARGIN = 1.000001;
/// Fraction of the length at which MakeSceneShadowRay ends a segment toward a free point, which no triangle carries:
/// one binary32 ulp early at most.
constexpr float64 POINT_ENDPOINT_FRACTION = 1 - 2 * LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF;
/// The same fraction toward a point on a triangle.
constexpr float64 SURFACE_ENDPOINT_FRACTION = static_cast<float64>(LUDUS_REFERENCE_SURFACE_ENDPOINT_FRACTION);
/// Squared unit-direction tolerance of the scene ray interface (SCENE_UNIT_TOLERANCE).
constexpr float64 UNIT_TOLERANCE = 1e-5;
/// 0 + 1 + 2: subtracting two corner indices from it gives the third.
constexpr uint32 CORNER_INDEX_SUM = 3;

/// The shader's EdgeVisibilityLeg: a straight line that leaves the edge point.
struct EdgeVisibilityLeg final
{
    math::Vector3d DirectionWorld{};
    float64 DistanceWorld = 0;
    float64 LineErrorWorld = 0;
    float64 EndpointErrorWorld = 0;
};

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
/// Offset a point off its triangle toward unit directionWorld, as the shader's OffsetPositionWorld.
bool TryOffsetPosition(math::Vector3 positionWorld,
                       const ReferenceTriangle& triangle,
                       math::Vector3d directionWorld,
                       math::Vector3& outPositionWorld) noexcept
{
    const math::Vector3 direction{static_cast<float32>(directionWorld.X),
                                  static_cast<float32>(directionWorld.Y),
                                  static_cast<float32>(directionWorld.Z)};
    return math::TryOffsetRayOrigin({positionWorld, triangle.Error, triangle.GeometricNormal, direction},
                                    outPositionWorld) == math::MathStatus::Success;
}
/// Aim inoutSegment from its origin at a finite endpoint and end it at endpointFraction of the length, which excludes
/// the endpoint itself. False for coincident or nonfinite endpoints.
bool TryAimSegment(math::Vector3 endpointWorld, float64 endpointFraction, EdgeVisibilitySegment& inoutSegment) noexcept
{
    const math::Vector3d offsetWorld = Widen(endpointWorld) - Widen(inoutSegment.OriginWorld);
    const float64 distanceWorld = math::Length(offsetWorld);
    if (math::IsFinite(distanceWorld) == false || distanceWorld <= 0)
    {
        return false;
    }
    inoutSegment.DirectionWorld = offsetWorld * (1 / distanceWorld);
    inoutSegment.MaximumDistanceWorld = distanceWorld * endpointFraction;
    return true;
}
/// The shadow range of an infinite light from originWorld, as MakeSceneShadowRay's.
float64 ComputeInfiniteRange(const ReferenceSceneData& scene, math::Vector3 originWorld) noexcept
{
    const math::Vector3 minimumWorld = scene.Bounds.Min;
    const math::Vector3 maximumWorld = scene.Bounds.Max;
    float64 rangeWorld = 0;
    for (uint32 corner = 0; corner < BOUNDS_CORNER_COUNT; ++corner)
    {
        const math::Vector3 cornerWorld{(corner & BOUNDS_X_BIT) != 0 ? maximumWorld.X : minimumWorld.X,
                                        (corner & BOUNDS_Y_BIT) != 0 ? maximumWorld.Y : minimumWorld.Y,
                                        (corner & BOUNDS_Z_BIT) != 0 ? maximumWorld.Z : minimumWorld.Z};
        rangeWorld = math::Max(rangeWorld, math::Length(Widen(cornerWorld) - Widen(originWorld)));
    }
    return rangeWorld * SHADOW_RANGE_MARGIN + 1;
}
/// The shader's AreEdgeFaceContactsBounded. edgeHit must be resolved in scene.
bool AreFaceContactsBounded(const ReferenceSceneData& scene,
                            const EdgeHit& edgeHit,
                            const EdgeVisibilityLeg& leg) noexcept
{
    const ReferenceTriangle& seed = scene.Triangles[edgeHit.SeedTriangleIndex];
    const math::Vector3 beginWorld = seed.Positions[edgeHit.BeginCorner];
    const math::Vector3 endWorld = seed.Positions[edgeHit.EndCorner];
    const math::Vector3d pointWorld = Widen(edgeHit.PositionWorld);
    const float64 contactRadiusWorld = math::Length(edgeHit.PositionErrorWorld) + leg.LineErrorWorld;
    const float64 vertexDistanceWorld =
        math::Min(math::Length(pointWorld - Widen(beginWorld)), math::Length(pointWorld - Widen(endWorld)));
    const float64 clearDistanceWorld = math::Min(vertexDistanceWorld, leg.DistanceWorld - leg.EndpointErrorWorld);
    if (clearDistanceWorld <= contactRadiusWorld)
    {
        return false;
    }
    for (uint32 face = 0; face < edgeHit.FaceCount; ++face)
    {
        const ReferenceTriangle& triangle = scene.Triangles[edgeHit.TriangleIndices[face]];
        const uint32 faceBegin = FindWaveTriangleCorner(triangle, beginWorld);
        const uint32 faceEnd = FindWaveTriangleCorner(triangle, endWorld);
        const EdgeFaceCorners corners
        {
            .BeginWorld = beginWorld,
            .EndWorld = endWorld,
            .OppositeWorld = triangle.Positions[CORNER_INDEX_SUM - faceBegin - faceEnd],
        };
        const float64 contactWorld = BoundEdgeFaceContact(corners, leg.DirectionWorld, contactRadiusWorld);
        if (contactWorld < 0 || contactWorld + contactRadiusWorld >= clearDistanceWorld)
        {
            return false;
        }
    }
    return true;
}
/// The shader's TryAdmitEdgeHit for the input's own fields.
EdgeVisibilityStatus CheckEdgeHit(const EdgeHitGeneration& generation, const EdgeHit& edgeHit) noexcept
{
    if (edgeHit.IsValid == false)
    {
        return EdgeVisibilityStatus::InvalidArgument;
    }
    if (edgeHit.Generation[0] != generation[0] || edgeHit.Generation[1] != generation[1])
    {
        return EdgeVisibilityStatus::HitRecord;
    }
    return EdgeVisibilityStatus::Ready;
}
/// The shader's TryAdmitEdgeVisibility: resolve the edge again, compare its identities and bound the face contacts.
EdgeVisibilityStatus
CheckEdgeLeg(const ReferenceSceneData& scene, const EdgeHit& edgeHit, const EdgeVisibilityLeg& leg) noexcept
{
    const EdgeHitRequest request
    {
        .Generation = edgeHit.Generation,
        .TriangleIndex = edgeHit.SeedTriangleIndex,
        .BeginCorner = edgeHit.BeginCorner,
        .EndCorner = edgeHit.EndCorner,
        .PointWorld = edgeHit.PositionWorld,
    };
    EdgeHit resolved;
    EdgeHitSearchCost unusedCost;
    bool hasNeighbor = false;
    const EdgeHitStatus status = ResolveEdgeHit(scene, request, leg.LineErrorWorld, resolved, unusedCost, hasNeighbor);
    if (status == EdgeHitStatus::Capacity)
    {
        return EdgeVisibilityStatus::Traversal;
    }
    if (status != EdgeHitStatus::Ready || resolved.InstanceIndex != edgeHit.InstanceIndex ||
        resolved.FaceCount != edgeHit.FaceCount || resolved.TriangleIndices[0] != edgeHit.TriangleIndices[0] ||
        resolved.TriangleIndices[1] != edgeHit.TriangleIndices[1])
    {
        return EdgeVisibilityStatus::HitRecord;
    }
    if (hasNeighbor == true || AreFaceContactsBounded(scene, resolved, leg) == false)
    {
        return EdgeVisibilityStatus::InvalidRay;
    }
    return EdgeVisibilityStatus::Ready;
}
} // namespace

float64
BoundEdgeFaceContact(const EdgeFaceCorners& face, math::Vector3d directionWorld, float64 contactRadiusWorld) noexcept
{
    const math::Vector3d edgeWorld = Widen(face.EndWorld) - Widen(face.BeginWorld);
    const math::Vector3d sideWorld = Widen(face.OppositeWorld) - Widen(face.BeginWorld);
    const math::Vector3d areaNormalWorld = math::Cross(edgeWorld, sideWorld);
    const float64 normalLength = math::Length(areaNormalWorld);
    const float64 edgeLengthWorld = math::Length(edgeWorld);
    // The shader's allowance for its binary32 normal and dot products, so that both reject the same legs.
    const float64 directionError =
        EDGE_HIT_ERROR_FACTOR * (1 + edgeLengthWorld * math::Length(sideWorld) / normalLength);
    const math::Vector3d normalWorld = areaNormalWorld * (1 / normalLength);
    const math::Vector3d inwardWorld = math::Cross(normalWorld, edgeWorld * (1 / edgeLengthWorld));
    const float64 departure =
        math::Max(math::Abs(math::Dot(normalWorld, directionWorld)), -math::Dot(inwardWorld, directionWorld)) -
        directionError;
    return departure > 0 ? contactRadiusWorld / departure : -1;
}

EdgeVisibilityStatus MakeEdgeLightSegment(const ReferenceSceneData& scene,
                                          const EdgeHitGeneration& generation,
                                          const EdgeHit& receiver,
                                          const EdgeVisibilityLight& light,
                                          EdgeVisibilitySegment& outSegment) noexcept
{
    const EdgeVisibilityStatus edgeStatus = CheckEdgeHit(generation, receiver);
    if (edgeStatus != EdgeVisibilityStatus::Ready)
    {
        return edgeStatus;
    }
    EdgeVisibilitySegment segment;
    segment.OriginWorld = receiver.PositionWorld;
    EdgeVisibilityLeg leg;
    if (light.HasFiniteEndpoint == true)
    {
        const math::Vector3d positionWorld = Widen(light.PositionWorld);
        const math::Vector3d offsetWorld = positionWorld - Widen(receiver.PositionWorld);
        const float64 distanceWorld = math::Length(offsetWorld);
        math::Vector3 endpointWorld = light.PositionWorld;
        leg.EndpointErrorWorld = math::Length(positionWorld) * EDGE_HIT_ERROR_FACTOR;
        if (light.TriangleIndex != EDGE_HIT_NO_TRIANGLE)
        {
            if (light.TriangleIndex >= scene.Triangles.GetSize())
            {
                return EdgeVisibilityStatus::InvalidArgument;
            }
            const ReferenceTriangle& triangle = scene.Triangles[light.TriangleIndex];
            leg.EndpointErrorWorld += math::Length(Widen(triangle.Error));
            if (distanceWorld <= 0 ||
                TryOffsetPosition(light.PositionWorld, triangle, offsetWorld * (-1 / distanceWorld), endpointWorld) ==
                    false)
            {
                return EdgeVisibilityStatus::InvalidRay;
            }
        }
        const float64 endpointFraction =
            light.TriangleIndex != EDGE_HIT_NO_TRIANGLE ? SURFACE_ENDPOINT_FRACTION : POINT_ENDPOINT_FRACTION;
        if (TryAimSegment(endpointWorld, endpointFraction, segment) == false)
        {
            return EdgeVisibilityStatus::InvalidRay;
        }
    }
    else
    {
        const math::Vector3d directionWorld = Widen(light.DirectionWorld);
        const float64 length = math::Length(directionWorld);
        if (math::IsFinite(length) == false || math::Abs(length * length - 1) > UNIT_TOLERANCE)
        {
            return EdgeVisibilityStatus::InvalidRay;
        }
        segment.DirectionWorld = directionWorld * (1 / length);
        segment.MaximumDistanceWorld = ComputeInfiniteRange(scene, receiver.PositionWorld);
    }
    leg.DirectionWorld = segment.DirectionWorld;
    leg.DistanceWorld = segment.MaximumDistanceWorld;
    const EdgeVisibilityStatus legStatus = CheckEdgeLeg(scene, receiver, leg);
    if (legStatus != EdgeVisibilityStatus::Ready)
    {
        return legStatus;
    }
    segment.ExcludedTriangles = receiver.TriangleIndices;
    outSegment = segment;
    return EdgeVisibilityStatus::Ready;
}

EdgeVisibilityStatus MakeEdgeReceiverSegment(const ReferenceSceneData& scene,
                                             const EdgeHitGeneration& generation,
                                             const EdgeVisibilityReceiver& receiver,
                                             const EdgeHit& edge,
                                             EdgeVisibilitySegment& outSegment) noexcept
{
    const EdgeVisibilityStatus edgeStatus = CheckEdgeHit(generation, edge);
    if (edgeStatus != EdgeVisibilityStatus::Ready)
    {
        return edgeStatus;
    }
    if (receiver.TriangleIndex >= scene.Triangles.GetSize())
    {
        return EdgeVisibilityStatus::InvalidArgument;
    }
    const ReferenceTriangle& triangle = scene.Triangles[receiver.TriangleIndex];
    const math::Vector3d towardEdgeWorld = Widen(edge.PositionWorld) - Widen(receiver.PositionWorld);
    const float64 towardEdgeLength = math::Length(towardEdgeWorld);
    EdgeVisibilitySegment segment;
    if (math::IsFinite(towardEdgeLength) == false || towardEdgeLength <= 0 ||
        TryOffsetPosition(receiver.PositionWorld,
                          triangle,
                          towardEdgeWorld * (1 / towardEdgeLength),
                          segment.OriginWorld) == false ||
        TryAimSegment(edge.PositionWorld, POINT_ENDPOINT_FRACTION, segment) == false)
    {
        return EdgeVisibilityStatus::InvalidRay;
    }
    const EdgeVisibilityLeg leg
    {
        .DirectionWorld = segment.DirectionWorld * -1.0,
        .DistanceWorld = segment.MaximumDistanceWorld,
        .LineErrorWorld = segment.MaximumDistanceWorld * EDGE_HIT_ERROR_FACTOR,
        .EndpointErrorWorld = math::Length(Widen(triangle.Error)),
    };
    const EdgeVisibilityStatus legStatus = CheckEdgeLeg(scene, edge, leg);
    if (legStatus != EdgeVisibilityStatus::Ready)
    {
        return legStatus;
    }
    segment.ExcludedTriangles = edge.TriangleIndices;
    outSegment = segment;
    return EdgeVisibilityStatus::Ready;
}
} // namespace ludus::graphics::renderer::internal
