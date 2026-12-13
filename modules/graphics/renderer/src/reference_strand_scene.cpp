#include "internal/reference_strand_scene.h"

#include "internal/reference_data.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cstring>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace math = foundation::math;
namespace
{
constexpr usize STRAND_NODE_CAPACITY_PER_SPAN = 2;
constexpr usize STRAND_HOST_RESIDENT_BYTES_PER_SPAN = sizeof(ReferenceStrandSpan) + sizeof(math::Aabb3) +
                                                      STRAND_NODE_CAPACITY_PER_SPAN * sizeof(ReferenceBvhNode) +
                                                      sizeof(uint32);
constexpr usize STRAND_HOST_BUILD_BYTES_PER_SPAN = STRAND_HOST_RESIDENT_BYTES_PER_SPAN + sizeof(uint32);

[[nodiscard]] float32 PackStrandWord(uint32 bits) noexcept
{
    float32 value = 0;
    std::memcpy(&value, &bits, sizeof(bits));
    return value;
}

[[nodiscard]] math::Vector4 PackStrandVector(math::Vector3 value, uint32 bits) noexcept
{
    return {value.X, value.Y, value.Z, PackStrandWord(bits)};
}

[[nodiscard]] float32 SelectAxis(math::Vector3 value, uint32 axis) noexcept
{
    return axis == 0 ? value.X : axis == 1 ? value.Y : value.Z;
}

[[nodiscard]] bool IsInsideReferenceWorld(math::Vector3 positionWorld) noexcept
{
    return math::IsFinite(positionWorld) == true && math::Abs(positionWorld.X) <= MAX_WORLD_COORDINATE &&
           math::Abs(positionWorld.Y) <= MAX_WORLD_COORDINATE && math::Abs(positionWorld.Z) <= MAX_WORLD_COORDINATE;
}
} // namespace

bool TryBoundReferenceStrand(const ReferenceStrandSpan& span, math::Aabb3& outBounds) noexcept
{
    if (math::IsFinite(span.StartRadiusWorld) == false || math::IsFinite(span.EndRadiusWorld) == false ||
        span.StartRadiusWorld <= 0 || span.EndRadiusWorld <= 0 ||
        (span.Caps & ~(LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END)) != 0)
    {
        return false;
    }
    math::Aabb3 hull = math::EmptyAabb3();
    for (const math::Vector3 controlWorld : span.CurveWorld.Control)
    {
        if (IsInsideReferenceWorld(controlWorld) == false)
        {
            return false;
        }
        hull = math::Merge(hull, {controlWorld, controlWorld});
    }
    if (hull.Min == hull.Max)
    {
        return false;
    }
    // Bezier points are within the hull; every normal-plane disc lies within
    // the largest radius of its centre. Round outward before forming the box.
    const float32 radius = math::Max(span.StartRadiusWorld, span.EndRadiusWorld);
    const math::Vector3 lowerWorld{math::NextFloatDown(hull.Min.X - radius),
                                   math::NextFloatDown(hull.Min.Y - radius),
                                   math::NextFloatDown(hull.Min.Z - radius)};
    const math::Vector3 upperWorld{-math::NextFloatDown(-hull.Max.X - radius),
                                   -math::NextFloatDown(-hull.Max.Y - radius),
                                   -math::NextFloatDown(-hull.Max.Z - radius)};
    if (IsInsideReferenceWorld(lowerWorld) == false || IsInsideReferenceWorld(upperWorld) == false)
    {
        return false;
    }
    outBounds = {lowerWorld, upperWorld};
    return true;
}

rhi::RasterStatus BuildReferenceStrandScene(BorrowedView<const ReferenceStrandSpan> spans,
                                            usize byteBudget,
                                            ReferenceStrandScene& inoutScene) noexcept
{
    if (spans.IsValid() == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const usize count = spans.GetSize();
    if (count > (~uint32{0}) / STRAND_NODE_CAPACITY_PER_SPAN || inoutScene.ResidentBytes > byteBudget ||
        count > (byteBudget - inoutScene.ResidentBytes) / STRAND_HOST_BUILD_BYTES_PER_SPAN)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    ReferenceStrandScene candidate;
    if (candidate.Spans.TryEnsureCapacity(count) == false ||
        candidate.PrimitiveBounds.TryEnsureCapacity(count) == false)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    for (const ReferenceStrandSpan& span : spans)
    {
        math::Aabb3 bounds;
        if (TryBoundReferenceStrand(span, bounds) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        if (candidate.Spans.TryAdd(span) == false || candidate.PrimitiveBounds.TryAdd(bounds) == false)
        {
            return rhi::RasterStatus::OutOfMemory;
        }
    }
    const rhi::RasterStatus status = BuildReferenceStrandBvh(candidate);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    candidate.ResidentBytes = count * STRAND_HOST_RESIDENT_BYTES_PER_SPAN;
    candidate.PeakBuildBytes = inoutScene.ResidentBytes + count * STRAND_HOST_BUILD_BYTES_PER_SPAN;
    inoutScene = core::Move(candidate);
    return rhi::RasterStatus::Ready;
}

usize GetReferenceStrandSceneWordCount(const ReferenceStrandScene& scene) noexcept
{
    return LUDUS_REFERENCE_STRAND_HEADER_WORDS + scene.Spans.GetSize() * LUDUS_REFERENCE_STRAND_SPAN_WORDS +
           scene.Nodes.GetSize() * LUDUS_REFERENCE_STRAND_NODE_WORDS + scene.Order.GetSize();
}

bool PackReferenceStrandScene(const ReferenceStrandScene& scene, BorrowedView<math::Vector4> outWords) noexcept
{
    if (outWords.IsValid() == false || outWords.GetSize() != GetReferenceStrandSceneWordCount(scene) ||
        outWords.GetSize() > ~uint32{0})
    {
        return false;
    }
    const usize nodesOffset =
        LUDUS_REFERENCE_STRAND_HEADER_WORDS + scene.Spans.GetSize() * LUDUS_REFERENCE_STRAND_SPAN_WORDS;
    const usize orderOffset = nodesOffset + scene.Nodes.GetSize() * LUDUS_REFERENCE_STRAND_NODE_WORDS;
    outWords[0] = {
        PackStrandWord(static_cast<uint32>(scene.Spans.GetSize())),
        PackStrandWord(static_cast<uint32>(scene.Nodes.GetSize())),
        PackStrandWord(static_cast<uint32>(nodesOffset)),
        PackStrandWord(static_cast<uint32>(orderOffset)),
    };
    usize word = LUDUS_REFERENCE_STRAND_HEADER_WORDS;
    constexpr usize LAST_CONTROL = LUDUS_REFERENCE_STRAND_SPAN_WORDS - 1;
    for (const ReferenceStrandSpan& span : scene.Spans)
    {
        const math::Vector3 firstWorld = span.CurveWorld.Control[0];
        const math::Vector3 secondWorld = span.CurveWorld.Control[1];
        outWords[word++] = {firstWorld.X, firstWorld.Y, firstWorld.Z, span.StartRadiusWorld};
        outWords[word++] = {secondWorld.X, secondWorld.Y, secondWorld.Z, span.EndRadiusWorld};
        outWords[word++] = PackStrandVector(span.CurveWorld.Control[2], span.Strand);
        outWords[word++] = PackStrandVector(span.CurveWorld.Control[LAST_CONTROL], span.Caps);
    }
    for (const ReferenceBvhNode& node : scene.Nodes)
    {
        outWords[word++] = PackStrandVector(node.Bounds.Min, node.Left);
        outWords[word++] = PackStrandVector(node.Bounds.Max, node.Right);
        outWords[word++] = {PackStrandWord(node.First), PackStrandWord(node.Count), PackStrandWord(node.SplitAxis), 0};
    }
    for (const uint32 index : scene.Order)
    {
        outWords[word++] = {PackStrandWord(index), 0, 0, 0};
    }
    return true;
}

ReferenceStrandIntersection TraceReferenceStrandScene(const ReferenceStrandScene& scene,
                                                      const ReferenceStrandRay& ray,
                                                      ReferenceStrandHit& outHit,
                                                      foundation::uint32 excludedPrimitive) noexcept
{
    if (scene.Nodes.IsEmpty() == true)
    {
        return ReferenceStrandIntersection::Miss;
    }
    constexpr usize STACK_SIZE = REFERENCE_BVH_MAX_DEPTH + 1;
    StaticArray<uint32, STACK_SIZE> stack;
    stack[0] = 0;
    usize pending = 1;
    ReferenceStrandRay closest = ray;
    ReferenceStrandHit accepted;
    uint32 chosen = ~uint32{0};
    float64 unresolvedNear = float64(ray.MaximumDistanceWorld);
    bool hasUnresolved = false;
    while (pending != 0)
    {
        const ReferenceBvhNode& node = scene.Nodes[stack[--pending]];
        math::RayHit nodeInterval;
        const math::RayInterval clip{float64(ray.MinimumDistanceWorld), float64(closest.MaximumDistanceWorld)};
        if (math::TryRayAabb(ray.RayWorld, node.Bounds, clip, nodeInterval) != math::MathStatus::Success)
        {
            return ReferenceStrandIntersection::Unresolved;
        }
        if (nodeInterval.Result == math::HitResult::Miss)
        {
            continue;
        }
        if (node.Count == 0)
        {
            if (pending + 2 > STACK_SIZE)
            {
                return ReferenceStrandIntersection::Unresolved;
            }
            const bool isReversed = SelectAxis(ray.RayWorld.Direction, node.SplitAxis) < 0;
            stack[pending++] = isReversed == true ? node.Left : node.Right;
            stack[pending++] = isReversed == true ? node.Right : node.Left;
            continue;
        }
        for (usize i = node.First; i < usize(node.First) + node.Count; ++i)
        {
            const uint32 index = scene.Order[i];
            if (index == excludedPrimitive)
            {
                continue;
            }
            math::RayHit primitiveInterval;
            if (math::TryRayAabb(ray.RayWorld,
                                 scene.PrimitiveBounds[index],
                                 {float64(ray.MinimumDistanceWorld), float64(closest.MaximumDistanceWorld)},
                                 primitiveInterval) != math::MathStatus::Success)
            {
                return ReferenceStrandIntersection::Unresolved;
            }
            if (primitiveInterval.Result == math::HitResult::Miss)
            {
                continue;
            }
            ReferenceStrandHit hit;
            const ReferenceStrandIntersection status = IntersectReferenceStrand(scene.Spans[index], closest, hit);
            if (status == ReferenceStrandIntersection::Unresolved)
            {
                hasUnresolved = true;
                unresolvedNear = math::Min(unresolvedNear, primitiveInterval.EntryT);
            }
            else if (status == ReferenceStrandIntersection::Hit &&
                     (hit.DistanceWorld < closest.MaximumDistanceWorld || index < chosen))
            {
                accepted = hit;
                accepted.Primitive = index;
                closest.MaximumDistanceWorld = hit.DistanceWorld;
                chosen = index;
            }
        }
    }
    if (hasUnresolved == true && unresolvedNear <= float64(closest.MaximumDistanceWorld))
    {
        return ReferenceStrandIntersection::Unresolved;
    }
    if (chosen == ~uint32{0})
    {
        return ReferenceStrandIntersection::Miss;
    }
    outHit = accepted;
    return ReferenceStrandIntersection::Hit;
}
} // namespace ludus::graphics::renderer::internal
