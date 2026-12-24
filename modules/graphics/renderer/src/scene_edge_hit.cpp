#include "internal/scene_edge_hit.h"

#include "internal/wave_edge_diffraction.h"
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/ray_triangle.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/materials.hpp>

namespace ludus::graphics::renderer::internal
{
namespace
{
/// 0 + 1 + 2: subtracting two corner indices from it gives the third.
constexpr uint32 CORNER_INDEX_SUM = 3;
/// Stack entries one inner node pushes.
constexpr uint32 NODE_CHILDREN = 2;

math::Vector3d WidenEdgeHitPosition(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
math::Vector3d AbsoluteEdgeHitPosition(math::Vector3 value) noexcept
{
    return {math::Abs(static_cast<float64>(value.X)),
            math::Abs(static_cast<float64>(value.Y)),
            math::Abs(static_cast<float64>(value.Z))};
}
bool IsEdgeHitFaceMasked(const ReferenceSceneData& scene, const ReferenceTriangle& triangle) noexcept
{
    return triangle.Instance < scene.Instances.GetSize() && scene.Instances[triangle.Instance].Surface != nullptr &&
           scene.Instances[triangle.Instance].Surface->Alpha == MaterialAlpha::Masked;
}
/// The shader's IsBoxNearEdgeHit: whether bounds come within radiusWorld of centerWorld along every axis. False for a
/// negative radius.
bool IsBoxNearEdgeHit(math::Vector3 centerWorld, float64 radiusWorld, const math::Aabb3& bounds) noexcept
{
    const math::Vector3d center = WidenEdgeHitPosition(centerWorld);
    const math::Vector3d below = WidenEdgeHitPosition(bounds.Min) - center;
    const math::Vector3d above = center - WidenEdgeHitPosition(bounds.Max);
    return radiusWorld >= 0 && math::Max(below.X, above.X) <= radiusWorld &&
           math::Max(below.Y, above.Y) <= radiusWorld && math::Max(below.Z, above.Z) <= radiusWorld;
}
/// The shader's IsTriangleNearEdgeHit: whether a triangle may come within radiusWorld of centerWorld, with the shared
/// distance's rounding error added to the radius.
bool IsTriangleNearEdgeHit(math::Vector3 centerWorld, float64 radiusWorld, const ReferenceTriangle& candidate) noexcept
{
    math::Aabb3 bounds = math::EmptyAabb3();
    float64 extentWorld = 0;
    for (const math::Vector3 position : candidate.Positions)
    {
        bounds = math::Merge(bounds, {position, position});
        extentWorld =
            math::Max(extentWorld, math::Length(WidenEdgeHitPosition(position) - WidenEdgeHitPosition(centerWorld)));
    }
    if (IsBoxNearEdgeHit(centerWorld, radiusWorld, bounds) == false)
    {
        return false;
    }
    const math::Vector3 offsetWorld = math::ComputeTriangleOffset(centerWorld,
                                                                  candidate.Positions[0],
                                                                  candidate.Positions[1],
                                                                  candidate.Positions[2]);
    return math::Length(WidenEdgeHitPosition(offsetWorld)) <= radiusWorld + extentWorld * EDGE_HIT_ERROR_FACTOR;
}
/// The edge that FindEdgeHitFaces searches for.
struct EdgeHitSearch final
{
    math::Vector3 BeginWorld{};
    math::Vector3 EndWorld{};
    uint32 Instance = 0;
    /// Radius in metres around the request's point in which other triangles are reported; negative reports none.
    float64 NeighborRadiusWorld = -1;
};
/// What FindEdgeHitFaces found: every triangle of the instance with both ends as corners, in traversal order, and
/// whether another triangle comes within the neighbor radius.
struct EdgeHitOwners final
{
    EdgeHitFaces Faces{{EDGE_HIT_NO_TRIANGLE, EDGE_HIT_NO_TRIANGLE}};
    uint32 FaceCount = 0;
    bool HasNeighbor = false;
};
/// The shader's FindEdgeHitFaces, with request.StackCapacity traversal stack entries.
EdgeHitStatus FindEdgeHitFaces(const ReferenceSceneData& scene,
                               const EdgeHitRequest& request,
                               const EdgeHitSearch& search,
                               EdgeHitSearchCost& inoutCost,
                               EdgeHitOwners& inoutOwners) noexcept
{
    const usize nodeCount = scene.Nodes.GetSize();
    if (nodeCount == 0)
    {
        return EdgeHitStatus::Unsupported;
    }
    StaticArray<uint32, EDGE_HIT_STACK_CAPACITY> stack{};
    uint32 stackCount = 1;
    stack[0] = 0;
    inoutCost.StackPeak = 1;
    while (stackCount > 0)
    {
        const uint32 nodeIndex = stack[--stackCount];
        if (inoutCost.NodeVisits >= nodeCount)
        {
            return EdgeHitStatus::Invalid;
        }
        ++inoutCost.NodeVisits;
        if (nodeIndex >= nodeCount)
        {
            return EdgeHitStatus::Invalid;
        }
        const ReferenceBvhNode& node = scene.Nodes[nodeIndex];
        if (IsWaveEdgeInsideBounds(node.Bounds, search.BeginWorld, search.EndWorld) == false &&
            IsBoxNearEdgeHit(request.PointWorld, search.NeighborRadiusWorld, node.Bounds) == false)
        {
            continue;
        }
        if (node.Count == 0)
        {
            if (stackCount + NODE_CHILDREN > request.StackCapacity)
            {
                return EdgeHitStatus::Capacity;
            }
            stack[stackCount++] = node.Right;
            stack[stackCount++] = node.Left;
            inoutCost.StackPeak = math::Max(inoutCost.StackPeak, stackCount);
            continue;
        }
        for (uint32 slot = 0; slot < node.Count; ++slot)
        {
            const usize orderIndex = usize{node.First} + slot;
            if (orderIndex >= scene.Order.GetSize() || scene.Order[orderIndex] >= scene.Triangles.GetSize())
            {
                return EdgeHitStatus::Invalid;
            }
            const uint32 triangleIndex = scene.Order[orderIndex];
            const ReferenceTriangle& candidate = scene.Triangles[triangleIndex];
            // Coincident faces of other instances remain occluders, not faces of this edge.
            if (FindWaveTriangleCorner(candidate, search.BeginWorld) == WAVE_NO_TRIANGLE_CORNER ||
                FindWaveTriangleCorner(candidate, search.EndWorld) == WAVE_NO_TRIANGLE_CORNER ||
                candidate.ShaderInstance != search.Instance)
            {
                if (inoutOwners.HasNeighbor == false &&
                    IsTriangleNearEdgeHit(request.PointWorld, search.NeighborRadiusWorld, candidate) == true)
                {
                    inoutOwners.HasNeighbor = true;
                }
                continue;
            }
            if (inoutOwners.FaceCount == EDGE_HIT_MAX_FACES)
            {
                return EdgeHitStatus::Unsupported;
            }
            inoutOwners.Faces[inoutOwners.FaceCount++] = triangleIndex;
        }
    }
    return EdgeHitStatus::Ready;
}
} // namespace

EdgeHitStatus CheckEdgeHitPlacement(math::Vector3 beginWorld,
                                    math::Vector3 endWorld,
                                    math::Vector3 pointWorld,
                                    math::Vector3d& outErrorWorld) noexcept
{
    const math::Vector3d begin = WidenEdgeHitPosition(beginWorld);
    const math::Vector3d edgeWorld = WidenEdgeHitPosition(endWorld) - begin;
    const math::Vector3d offsetWorld = WidenEdgeHitPosition(pointWorld) - begin;
    const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
    const float64 alongWorld = math::Dot(offsetWorld, edgeWorld) / lengthWorld;
    const math::Vector3d residualWorld = offsetWorld - edgeWorld * (alongWorld / lengthWorld);
    const math::Vector3d errorWorld = (AbsoluteEdgeHitPosition(beginWorld) + AbsoluteEdgeHitPosition(endWorld) +
                                       AbsoluteEdgeHitPosition(pointWorld)) *
                                      EDGE_HIT_ERROR_FACTOR;
    const float64 uncertaintyWorld = math::Length(errorWorld);
    if (math::IsFinite(lengthWorld) == false || math::IsFinite(alongWorld) == false ||
        math::IsFinite(residualWorld) == false || math::IsFinite(uncertaintyWorld) == false)
    {
        return EdgeHitStatus::Invalid;
    }
    if (math::Length(residualWorld) > uncertaintyWorld || alongWorld + uncertaintyWorld < 0 ||
        alongWorld - uncertaintyWorld > lengthWorld)
    {
        return EdgeHitStatus::Invalid;
    }
    if (alongWorld - uncertaintyWorld <= 0 || alongWorld + uncertaintyWorld >= lengthWorld)
    {
        return EdgeHitStatus::Unsupported;
    }
    outErrorWorld = errorWorld;
    return EdgeHitStatus::Ready;
}

EdgeHitStatus ResolveEdgeHit(const ReferenceSceneData& scene,
                             const EdgeHitRequest& request,
                             float64 lineErrorWorld,
                             EdgeHit& outEdgeHit,
                             EdgeHitSearchCost& outCost,
                             bool& outHasNeighbor) noexcept
{
    outEdgeHit = {};
    outCost = {};
    outHasNeighbor = false;
    if (request.StackCapacity == 0 || request.StackCapacity > EDGE_HIT_STACK_CAPACITY)
    {
        return EdgeHitStatus::Invalid;
    }
    if (request.TriangleIndex >= scene.Triangles.GetSize() || request.BeginCorner >= WAVE_TRIANGLE_CORNERS ||
        request.EndCorner >= WAVE_TRIANGLE_CORNERS || request.BeginCorner == request.EndCorner)
    {
        return EdgeHitStatus::Invalid;
    }
    const ReferenceTriangle& seed = scene.Triangles[request.TriangleIndex];
    const math::Vector3 beginWorld = seed.Positions[request.BeginCorner];
    const math::Vector3 endWorld = seed.Positions[request.EndCorner];
    const math::Vector3 seedOppositeWorld = seed.Positions[CORNER_INDEX_SUM - request.BeginCorner - request.EndCorner];
    UtdEdge edge;
    if (math::IsFinite(beginWorld) == false || math::IsFinite(endWorld) == false ||
        math::IsFinite(seedOppositeWorld) == false || math::IsFinite(request.PointWorld) == false ||
        TryMakeUtdEdge(WidenEdgeHitPosition(beginWorld),
                       WidenEdgeHitPosition(endWorld),
                       WidenEdgeHitPosition(seedOppositeWorld),
                       WidenEdgeHitPosition(seedOppositeWorld),
                       1,
                       edge) == false)
    {
        return EdgeHitStatus::Invalid;
    }
    math::Vector3d errorWorld{};
    const EdgeHitStatus placement = CheckEdgeHitPlacement(beginWorld, endWorld, request.PointWorld, errorWorld);
    if (placement != EdgeHitStatus::Ready)
    {
        return placement;
    }
    const uint32 instance = seed.ShaderInstance;
    const EdgeHitSearch search
    {
        .BeginWorld = beginWorld,
        .EndWorld = endWorld,
        .Instance = instance,
        .NeighborRadiusWorld = lineErrorWorld < 0 ? -1 : math::Length(errorWorld) + lineErrorWorld,
    };
    EdgeHitOwners owners;
    const EdgeHitStatus searchStatus = FindEdgeHitFaces(scene, request, search, outCost, owners);
    outHasNeighbor = owners.HasNeighbor;
    if (searchStatus != EdgeHitStatus::Ready)
    {
        return searchStatus;
    }
    const EdgeHitFaces& faces = owners.Faces;
    const uint32 faceCount = owners.FaceCount;
    // The hierarchy must reach the seed itself.
    if (faces[0] != request.TriangleIndex && faces[1] != request.TriangleIndex)
    {
        return EdgeHitStatus::Invalid;
    }
    for (uint32 face = 0; face < faceCount; ++face)
    {
        if (IsEdgeHitFaceMasked(scene, scene.Triangles[faces[face]]) == true)
        {
            return EdgeHitStatus::Unsupported;
        }
    }
    if (faceCount == EDGE_HIT_MAX_FACES)
    {
        const ReferenceTriangle& other = scene.Triangles[faces[0] == request.TriangleIndex ? faces[1] : faces[0]];
        const uint32 otherBegin = FindWaveTriangleCorner(other, beginWorld);
        const uint32 otherEnd = FindWaveTriangleCorner(other, endWorld);
        const math::Vector3 otherOppositeWorld = other.Positions[CORNER_INDEX_SUM - otherBegin - otherEnd];
        if (math::IsFinite(otherOppositeWorld) == false || TryMakeUtdEdge(WidenEdgeHitPosition(beginWorld),
                                                                          WidenEdgeHitPosition(endWorld),
                                                                          WidenEdgeHitPosition(seedOppositeWorld),
                                                                          WidenEdgeHitPosition(otherOppositeWorld),
                                                                          faceCount,
                                                                          edge) == false)
        {
            return EdgeHitStatus::Invalid;
        }
        // A repeated face, a zero-angle fin or a flat edge has no wedge to diffract.
        const float64 cosine = math::Dot(edge.FaceDirectionsWorld[0], edge.FaceDirectionsWorld[1]);
        const bool isRepeated = otherOppositeWorld.X == seedOppositeWorld.X &&
                                otherOppositeWorld.Y == seedOppositeWorld.Y &&
                                otherOppositeWorld.Z == seedOppositeWorld.Z;
        if (isRepeated == true || cosine > 1 - LUDUS_WAVE_UTD_FLAT_EDGE_COSINE ||
            cosine < LUDUS_WAVE_UTD_FLAT_EDGE_COSINE - 1)
        {
            return EdgeHitStatus::Unsupported;
        }
    }
    EdgeHit result;
    result.PositionWorld = request.PointWorld;
    result.PositionErrorWorld = errorWorld;
    result.Generation = request.Generation;
    result.InstanceIndex = instance;
    result.SeedTriangleIndex = request.TriangleIndex;
    result.BeginCorner = request.BeginCorner;
    result.EndCorner = request.EndCorner;
    result.TriangleIndices = faceCount == 1
                                 ? EdgeHitFaces{{faces[0], EDGE_HIT_NO_TRIANGLE}}
                                 : EdgeHitFaces{{math::Min(faces[0], faces[1]), math::Max(faces[0], faces[1])}};
    result.FaceCount = faceCount;
    result.IsValid = true;
    outEdgeHit = result;
    return EdgeHitStatus::Ready;
}

EdgeHitStatus MakeEdgeHit(const ReferenceSceneData& scene,
                          const EdgeHitRequest& request,
                          EdgeHit& outEdgeHit,
                          EdgeHitSearchCost& outCost) noexcept
{
    bool hasUnusedNeighbor = false;
    return ResolveEdgeHit(scene, request, -1, outEdgeHit, outCost, hasUnusedNeighbor);
}

bool IsEdgeHitCurrent(const ReferenceSceneData& scene,
                      const EdgeHitGeneration& generation,
                      const EdgeHit& edgeHit) noexcept
{
    const usize triangleCount = scene.Triangles.GetSize();
    if (edgeHit.IsValid == false || edgeHit.Generation[0] != generation[0] || edgeHit.Generation[1] != generation[1] ||
        edgeHit.FaceCount == 0 || edgeHit.FaceCount > EDGE_HIT_MAX_FACES ||
        edgeHit.SeedTriangleIndex >= triangleCount || edgeHit.BeginCorner >= WAVE_TRIANGLE_CORNERS ||
        edgeHit.EndCorner >= WAVE_TRIANGLE_CORNERS || edgeHit.BeginCorner == edgeHit.EndCorner)
    {
        return false;
    }
    const bool isKnifeEdge = edgeHit.FaceCount == 1;
    const EdgeHitFaces& faces = edgeHit.TriangleIndices;
    if (faces[0] >= triangleCount || (isKnifeEdge == true && faces[1] != EDGE_HIT_NO_TRIANGLE) ||
        (isKnifeEdge == false && (faces[1] >= triangleCount || faces[0] >= faces[1])) ||
        (faces[0] != edgeHit.SeedTriangleIndex && faces[1] != edgeHit.SeedTriangleIndex))
    {
        return false;
    }
    const ReferenceTriangle& seed = scene.Triangles[edgeHit.SeedTriangleIndex];
    const math::Vector3 beginWorld = seed.Positions[edgeHit.BeginCorner];
    const math::Vector3 endWorld = seed.Positions[edgeHit.EndCorner];
    for (uint32 face = 0; face < edgeHit.FaceCount; ++face)
    {
        const ReferenceTriangle& triangle = scene.Triangles[faces[face]];
        if (triangle.ShaderInstance != edgeHit.InstanceIndex ||
            FindWaveTriangleCorner(triangle, beginWorld) == WAVE_NO_TRIANGLE_CORNER ||
            FindWaveTriangleCorner(triangle, endWorld) == WAVE_NO_TRIANGLE_CORNER)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::graphics::renderer::internal
