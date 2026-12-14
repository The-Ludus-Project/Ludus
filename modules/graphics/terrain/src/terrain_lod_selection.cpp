#include <ludus/graphics/terrain/terrain_lod.h>

#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

namespace ludus::graphics::terrain
{
using namespace foundation;
namespace
{
constexpr usize TRANSLATION_COLUMN = 3;
constexpr usize INDICES_PER_TRIANGLE = 3;
constexpr float64 MINIMUM_CLIP_W = 0x1p-20;
constexpr float32 CULL_MARGIN_METRES = 0.015625F; // Four binary32 steps at the maximum allowed anchor displacement.

[[nodiscard]] float64 ComputeMinimumDepth(const math::Matrix4& anchorToClip, const math::Aabb3& bounds) noexcept
{
    const auto minimum = [](float32 coefficient, float32 lower, float32 upper) noexcept {
        return static_cast<float64>(coefficient) * static_cast<float64>(coefficient < 0 ? upper : lower);
    };
    return static_cast<float64>(anchorToClip.Columns[TRANSLATION_COLUMN].W) +
           minimum(anchorToClip.Columns[0].W, bounds.Min.X, bounds.Max.X) +
           minimum(anchorToClip.Columns[1].W, bounds.Min.Y, bounds.Max.Y) +
           minimum(anchorToClip.Columns[2].W, bounds.Min.Z, bounds.Max.Z);
}

template <typename Visitor>
void VisitNeighbours(usize index, usize width, usize count, const Visitor& visit) noexcept
{
    if (index >= width)
    {
        visit(index - width, TERRAIN_STITCH_NORTH);
    }
    if (index < count - width)
    {
        visit(index + width, TERRAIN_STITCH_SOUTH);
    }
    if (index % width != 0)
    {
        visit(index - 1, TERRAIN_STITCH_WEST);
    }
    if (index % width + 1 < width)
    {
        visit(index + 1, TERRAIN_STITCH_EAST);
    }
}
} // namespace

// Preorder with an escape index per node. A rectangular grid has no padded leaves.
bool TerrainLodHierarchy::appendNode(uint32 x, uint32 z, uint32 width, uint32 depth) noexcept
{
    const usize index = mNodes.GetSize();
    if (mNodes.TryAdd(Node{}) == false)
    {
        return false;
    }
    math::Aabb3 bounds = math::EmptyAabb3();
    if (width == 1 && depth == 1)
    {
        const usize patch = usize{z} * mWidth + x;
        mNodes[index].PatchIndex = patch;
        bounds = mPatches[patch].Surface.BoundsAnchor;
    }
    else
    {
        const uint32 left = width - width / 2;
        const uint32 top = depth - depth / 2;
        for (uint32 row = 0; row < depth; row += top)
        {
            for (uint32 column = 0; column < width; column += left)
            {
                const usize child = mNodes.GetSize();
                if (appendNode(x + column, z + row, math::Min(left, width - column), math::Min(top, depth - row)) ==
                    false)
                {
                    return false;
                }
                bounds = math::Merge(bounds, mNodes[child].BoundsAnchor);
            }
        }
    }
    mNodes[index].BoundsAnchor = bounds;
    mNodes[index].End = mNodes.GetSize();
    return true;
}

// Refinements only propagate toward coarser neighbours. Processing levels in ascending
// order reaches the minimum balanced closure in at most one pass per admitted stride.
usize TerrainLodHierarchy::balance(uint32 floorLevel, TerrainLodStatistics& inoutStatistics) noexcept
{
    for (const usize index : mVisible)
    {
        Patch& patch = mPatches[index];
        patch.Trial = math::Min(patch.Required, math::Max(floorLevel, patch.Desired));
    }
    // Pin neighbours first. A pinned patch may occur earlier in the traversal
    // than the opening that pinned it and must still propagate its level.
    for (const usize index : mVisible)
    {
        const Patch& patch = mPatches[index];
        if (patch.IsEdgePinRequired == true || (floorLevel == 0 && patch.ShouldPinEdges == true))
        {
            VisitNeighbours(index, mWidth, mPatches.GetSize(), [&](usize other, uint32) noexcept {
                ++inoutStatistics.NeighbourChecks;
                mPatches[other].Trial = 0;
            });
        }
    }
    for (uint32 level = 0; level < mLastLevel; ++level)
    {
        for (const usize index : mVisible)
        {
            const Patch& patch = mPatches[index];
            if (patch.Trial != level)
            {
                continue;
            }
            const uint32 limit = level + 1;
            VisitNeighbours(index, mWidth, mPatches.GetSize(), [&](usize other, uint32) noexcept {
                ++inoutStatistics.NeighbourChecks;
                Patch& neighbour = mPatches[other];
                if (neighbour.IsVisible == true)
                {
                    neighbour.Trial = math::Min(neighbour.Trial, limit);
                }
            });
        }
    }
    usize cost = 0;
    for (const usize index : mVisible)
    {
        cost += mLastLevel - mPatches[index].Trial;
    }
    return cost;
}

uint32 TerrainLodHierarchy::getMask(usize index, TerrainLodStatistics& inoutStatistics) const noexcept
{
    uint32 mask = 0;
    VisitNeighbours(index, mWidth, mPatches.GetSize(), [&](usize other, uint32 bit) noexcept {
        ++inoutStatistics.NeighbourChecks;
        const Patch& neighbour = mPatches[other];
        if (neighbour.IsVisible == true && neighbour.Level > mPatches[index].Level)
        {
            LUDUS_ASSERT(neighbour.Level == mPatches[index].Level + 1);
            mask |= bit;
        }
    });
    return mask;
}

TerrainRenderStatus TerrainLodHierarchy::TrySelect(const math::Matrix4& anchorToClip,
                                                   const TerrainLodView& view) noexcept
{
    math::Frustum frustum;
    if (mNodes.IsEmpty() == true || view.HeightPixels == 0 || math::IsFinite(view.RefinePixels) == false ||
        math::IsFinite(view.MergePixels) == false || view.MergePixels <= 0 || view.RefinePixels < view.MergePixels ||
        math::IsFinite(view.MaximumErrorMetres) == false || view.MaximumErrorMetres < 0 ||
        math::TryExtractFrustum(anchorToClip, view.Mode, frustum) != math::MathStatus::Success)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    const math::Vector3d vertical{static_cast<float64>(anchorToClip.Columns[0].Y),
                                  static_cast<float64>(anchorToClip.Columns[1].Y),
                                  static_cast<float64>(anchorToClip.Columns[2].Y)};
    const float64 focalPixels = math::Length(vertical) * view.HeightPixels * 0.5;
    // Thanks to James H. Clark, “Hierarchical Geometric Models for Visible Surface Algorithms”,
    // CACM 19(10), §3.2 (1976), https://doi.org/10.1145/360349.360354. Reject whole branches
    // before testing projected height error, with a fixed resident footprint per visible leaf.
    for (const usize index : mVisible)
    {
        mPatches[index].IsVisible = false;
    }
    mVisible.Clear();
    TerrainLodStatistics statistics;
    for (usize i = 0; i < mNodes.GetSize();)
    {
        const Node& node = mNodes[i];
        ++statistics.VisitedNodes;
        math::FrustumRelation relation{};
        if (math::TryClassifyAabb(frustum, node.BoundsAnchor, CULL_MARGIN_METRES, relation) ==
                math::MathStatus::Success &&
            relation == math::FrustumRelation::Outside)
        {
            i = node.End;
            continue;
        }
        ++i;
        if (node.End != i)
        {
            continue;
        }
        Patch& patch = mPatches[node.PatchIndex];
        if (patch.Surface.FinestErrorMetres > view.MaximumErrorMetres)
        {
            return TerrainRenderStatus::CapacityExceeded;
        }
        mVisible.Add(node.PatchIndex);
        patch.IsVisible = true;
        const float64 depth = ComputeMinimumDepth(anchorToClip, node.BoundsAnchor);
        patch.PixelsPerMetre = focalPixels / math::Max(depth, MINIMUM_CLIP_W);
        patch.Required = 0;
        patch.Desired = 0;
        patch.IsEdgePinRequired = patch.HasHoles == true || patch.Surface.ErrorsMetres[0] > view.MaximumErrorMetres;
        patch.ShouldPinEdges =
            depth <= MINIMUM_CLIP_W || patch.Surface.ErrorsMetres[0] * patch.PixelsPerMetre > view.RefinePixels;
        if (patch.IsEdgePinRequired == true)
        {
            continue;
        }
        for (uint32 level = 1; level <= mLastLevel; ++level)
        {
            const float64 error = patch.Surface.ErrorsMetres[level];
            if (error > view.MaximumErrorMetres)
            {
                break;
            }
            patch.Required = level;
            const float64 threshold =
                patch.WasVisible == true && patch.Level < level ? view.MergePixels : view.RefinePixels;
            if (patch.ShouldPinEdges == false && error * patch.PixelsPerMetre <= threshold)
            {
                patch.Desired = level;
            }
        }
    }

    // Try full quality first, then restrict optional detail by whole levels. Never accept
    // half a wave. The last trial is the mandatory closure for holes and physical limits.
    uint32 floorLevel = 0;
    for (;;)
    {
        statistics.Refinements = balance(floorLevel, statistics);
        if (statistics.Refinements <= view.MaximumRefinements)
        {
            break;
        }
        if (floorLevel == mLastLevel)
        {
            return TerrainRenderStatus::CapacityExceeded;
        }
        statistics.IsBudgetLimited = true;
        ++floorLevel;
    }

    // All storage was reserved on load. Only now commit hysteresis and replace the old draw list.
    for (const TerrainLodDraw& draw : mDraws)
    {
        mPatches[draw.Patch].WasVisible = false;
    }
    mDraws.Clear();
    for (const usize index : mVisible)
    {
        Patch& patch = mPatches[index];
        patch.Level = patch.Trial;
    }
    for (const usize index : mVisible)
    {
        Patch& patch = mPatches[index];
        const uint32 mask = getMask(index, statistics);
        const Range& range = patch.HasHoles == true ? patch.Opening : mPatterns[patch.Level][mask];
        if (range.Count == 0)
        {
            continue;
        }
        patch.WasVisible = true;
        const float64 error =
            patch.Level == 0 && mask == 0 ? patch.Surface.FinestErrorMetres : patch.Surface.ErrorsMetres[patch.Level];
        statistics.ErrorMetres = math::Max(statistics.ErrorMetres, error);
        statistics.ErrorPixels = math::Max(statistics.ErrorPixels, error * patch.PixelsPerMetre);
        statistics.Triangles += range.Count / INDICES_PER_TRIANGLE;
        mDraws.Add(TerrainLodDraw{index, range.First, range.Count, 1U << patch.Level, mask});
    }
    mStatistics = statistics;
    return TerrainRenderStatus::Success;
}
} // namespace ludus::graphics::terrain
