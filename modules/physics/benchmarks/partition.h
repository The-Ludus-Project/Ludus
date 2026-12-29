#pragma once

#include "../collision/src/internal/mesh_arithmetic.h"
#include "workload.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/geometry.hpp>

namespace ludus::physics::benchmark
{
// Thanks to Ytterlid and Shellshear, "BVH Split Strategies for Fast Distance Queries", JCGT 4(1),
// §§3.1–3.2, https://jcgt.org/published/0004/01/01/. Score AABB midpoint splits at four levels only.
// Strict improvement preserves X, Y, Z tie order. If none qualifies, run the original partition unchanged.
inline constexpr uint32 LEVELS = 4;

LUDUS_INLINE float64 GetHalfArea(const foundation::math::Aabb3& box) noexcept
{
    const foundation::math::Vector3d span = collision::internal::Widen(box.Max) - collision::internal::Widen(box.Min);
    return span.X * span.Y + span.Y * span.Z + span.Z * span.X;
}

template <typename Triangles, typename Include>
bool TryPartition(Triangles& inoutTriangles,
                  const foundation::math::Aabb3& boundsMesh,
                  uint32 first,
                  uint32 count,
                  uint32 depth,
                  uint32 minimum,
                  float64 weight,
                  Include include,
                  uint32& outMiddle) noexcept
{
    using collision::internal::GetComponent;
    using foundation::math::Aabb3;
    const bool hasGuide = Trial.QuadCentersMesh.GetSize() != 0;
    if (hasGuide == false && (Trial.ShouldScoreArea == false || depth > LEVELS))
    {
        return false;
    }
    ++Trial.PartitionCount;
    const auto goesLeft = [&](uint32 index, uint32 axis) {
        const float64 pivot = 0.5 * (GetComponent(boundsMesh.Min, axis) + GetComponent(boundsMesh.Max, axis));
        // Thanks to Tan, Chong and Low, "Computing Bounding Volume Hierarchies Using Model Simplification",
        // I3D '99 §§3–4, https://www.comp.nus.edu.sg/~lowkl/publications/tants_i3d1999.pdf.
        // Collapse each known pair of source triangles to a single guide point, never query the proxy.
        if (hasGuide == true)
        {
            return GetComponent(Trial.QuadCentersMesh[inoutTriangles[index].SourceIndex / 2], axis) < pivot;
        }
        return (GetComponent(inoutTriangles[index].FirstMesh, axis) +
                GetComponent(inoutTriangles[index].SecondMesh, axis) +
                GetComponent(inoutTriangles[index].ThirdMesh, axis)) *
                   weight <
               pivot;
    };
    uint32 bestAxis = collision::internal::AXIS_COUNT;
    float64 bestCost = 0;
    for (uint32 axis = 0; axis < collision::internal::AXIS_COUNT; ++axis)
    {
        Aabb3 left = foundation::math::EmptyAabb3();
        Aabb3 right = foundation::math::EmptyAabb3();
        uint32 leftCount = 0;
        for (uint32 i = first; i < first + count; ++i)
        {
            const bool isLeft = goesLeft(i, axis);
            if (isLeft == true)
            {
                ++leftCount;
            }
            Aabb3& child = isLeft == true ? left : right;
            include(child, inoutTriangles[i].FirstMesh);
            include(child, inoutTriangles[i].SecondMesh);
            include(child, inoutTriangles[i].ThirdMesh);
        }
        if (leftCount < minimum || count - leftCount < minimum)
        {
            continue;
        }
        const float64 cost = GetHalfArea(left) + GetHalfArea(right);
        if (bestAxis == collision::internal::AXIS_COUNT || cost < bestCost)
        {
            bestAxis = axis;
            bestCost = cost;
        }
    }
    if (bestAxis == collision::internal::AXIS_COUNT)
    {
        return false;
    }
    uint32 middle = first;
    for (uint32 i = first; i < first + count; ++i)
    {
        if (goesLeft(i, bestAxis) == true)
        {
            const typename Triangles::ValueType saved = inoutTriangles[i];
            inoutTriangles[i] = inoutTriangles[middle];
            inoutTriangles[middle++] = saved;
        }
    }
    outMiddle = middle;
    return true;
}
} // namespace ludus::physics::benchmark
