#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/transform.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
// Keep contiguous groups of original triangles. The same indices address repaired
// corners because normal repair changes neither positions nor triangle order.
constexpr usize CORNERS_PER_TRIANGLE = 3;
constexpr usize BLOCK_TRIANGLES = 128;
constexpr usize INDICES_PER_BLOCK = BLOCK_TRIANGLES * CORNERS_PER_TRIANGLE;
// Bound the CPU scan and the retained boxes. Smaller meshes draw in one packet.
constexpr usize MINIMUM_BLOCKS = 128;
constexpr usize MAXIMUM_BLOCKS = 16384;
constexpr usize MAXIMUM_RANGES = 64;

struct IndexRange final
{
    uint32 First = 0;
    uint32 End = 0;
};

struct VisibleRanges final
{
    StaticArray<IndexRange, MAXIMUM_RANGES> Ranges{};
    usize Count = 0;
};

struct BlockBudget final
{
    usize AvailableBytes;
};

struct RangeBudget final
{
    usize MaximumDraws;
};

/// Box of the block of indices that starts at `first`.
inline math::Aabb3
ComputeBlockBounds(const math::Vector3* positions, const uint32* indices, usize indexCount, usize first) noexcept
{
    const usize end = math::Min(first + INDICES_PER_BLOCK, indexCount);
    const math::Vector3 start = positions[indices[first]];
    math::Aabb3 bounds{start, start};
    for (usize i = first + 1; i < end; ++i)
    {
        const math::Vector3 point = positions[indices[i]];
        bounds = math::Merge(bounds, {point, point});
    }
    return bounds;
}

// Called once on validated mesh upload. Optional metadata must fit the remaining
// host budget. An empty table leaves the ordinary indexed draw intact.
inline void BuildBlockBounds(const math::Vector3* positions,
                             const uint32* indices,
                             usize indexCount,
                             BlockBudget budget,
                             Array<math::Aabb3>& outBlocks) noexcept
{
    if (indexCount == 0 || positions == nullptr || indices == nullptr)
    {
        return;
    }
    const usize count = (indexCount - 1) / INDICES_PER_BLOCK + 1;
    if (count < MINIMUM_BLOCKS || count > MAXIMUM_BLOCKS || count > budget.AvailableBytes / sizeof(math::Aabb3) ||
        outBlocks.TryResize(count) == false)
    {
        return;
    }
    for (usize block = 0; block < count; ++block)
    {
        outBlocks[block] = ComputeBlockBounds(positions, indices, indexCount, block * INDICES_PER_BLOCK);
    }
}

// A sparse split still costs a submit for each additional range. At 64 draws
// the 720k-triangle summit removed only ~1,500 triangles per extra draw and
// lost time. Require at least 16 blocks per extra draw on average.
inline bool ShouldSplitDraw(const VisibleRanges& visible, uint32 indexCount) noexcept
{
    if (visible.Count == 0)
    {
        return false;
    }
    constexpr usize MINIMUM_SKIPPED_BLOCKS = 16;
    usize submitted = 0;
    for (usize i = 0; i < visible.Count; ++i)
    {
        submitted += visible.Ranges[i].End - visible.Ranges[i].First;
    }
    return submitted < indexCount &&
           indexCount - submitted >= (visible.Count - 1) * MINIMUM_SKIPPED_BLOCKS * INDICES_PER_BLOCK;
}

inline void FindVisibleRanges(const Array<math::Aabb3>& blocks,
                              uint32 indexCount,
                              const math::Affine3& transform,
                              const math::Frustum& frustum,
                              float32 margin,
                              RangeBudget budget,
                              VisibleRanges& outResult) noexcept
{
    outResult.Count = 0;
    const usize limit = math::Min(budget.MaximumDraws, MAXIMUM_RANGES);
    if (limit == 0)
    {
        return;
    }
    for (usize i = 0; i < blocks.GetSize(); ++i)
    {
        math::Aabb3 world;
        math::FrustumRelation relation;
        if (math::TryTransformAabb(transform, blocks[i], world) == math::MathStatus::Success &&
            math::TryClassifyAabb(frustum, world, margin, relation) == math::MathStatus::Success &&
            relation == math::FrustumRelation::Outside)
        {
            continue;
        }
        const uint32 first = static_cast<uint32>(i * INDICES_PER_BLOCK);
        const uint32 end = math::Min(first + static_cast<uint32>(INDICES_PER_BLOCK), indexCount);
        if (outResult.Count != 0)
        {
            IndexRange& previous = outResult.Ranges[outResult.Count - 1];
            if (previous.End == first)
            {
                previous.End = end;
                continue;
            }
            // Spend the bounded draw allowance on the largest hidden runs. If the
            // next gap is larger, bridge the smallest existing gap in source order.
            if (outResult.Count == limit)
            {
                uint32 shortest = first - previous.End;
                usize merge = limit;
                for (usize j = 1; j < limit; ++j)
                {
                    const uint32 gap = outResult.Ranges[j].First - outResult.Ranges[j - 1].End;
                    if (gap < shortest)
                    {
                        shortest = gap;
                        merge = j;
                    }
                }
                if (merge == limit)
                {
                    previous.End = end;
                    continue;
                }
                outResult.Ranges[merge - 1].End = outResult.Ranges[merge].End;
                for (usize j = merge + 1; j < limit; ++j)
                {
                    outResult.Ranges[j - 1] = outResult.Ranges[j];
                }
                --outResult.Count;
            }
        }
        outResult.Ranges[outResult.Count++] = {first, end};
    }
}
} // namespace ludus::graphics::renderer::internal
