#include "internal/foliage.h"
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using Status = rhi::RasterStatus;
namespace
{
// A negative size marks a near-plane crossing. It always requires full detail.
float32 GetProjectedPixels(const math::Aabb3& bounds, const ViewDescription& view) noexcept
{
    math::Vector2 minimum{};
    math::Vector2 maximum{};
    constexpr uint32 CORNERS = 8;
    constexpr uint32 Z_BIT = 4;
    for (uint32 corner = 0; corner < CORNERS; ++corner)
    {
        const math::Vector4 clip = view.WorldToClip * math::Vector4{(corner & 1U) == 0 ? bounds.Min.X : bounds.Max.X,
                                                                    (corner & 2U) == 0 ? bounds.Min.Y : bounds.Max.Y,
                                                                    (corner & Z_BIT) == 0 ? bounds.Min.Z : bounds.Max.Z,
                                                                    1};
        if (clip.W <= 0 || (view.Depth == DepthConvention::ReverseZ ? clip.Z >= clip.W : clip.Z <= 0))
        {
            return -1;
        }
        const float32 x = clip.X / clip.W;
        const float32 y = clip.Y / clip.W;
        minimum = {corner == 0 ? x : math::Min(minimum.X, x), corner == 0 ? y : math::Min(minimum.Y, y)};
        maximum = {corner == 0 ? x : math::Max(maximum.X, x), corner == 0 ? y : math::Max(maximum.Y, y)};
    }
    return 0.5F * math::Max((maximum.X - minimum.X) * static_cast<float32>(view.LodWidth),
                            (maximum.Y - minimum.Y) * static_cast<float32>(view.LodHeight));
}
} // namespace
Status SelectFoliage(const FoliageStand& stand,
                     const math::Aabb3& boundsMesh,
                     float32 threshold,
                     const math::Frustum& frustum,
                     const ViewDescription& view,
                     BorrowedView<const FoliageChoice> previous,
                     BorrowedView<FoliageChoice> choices,
                     FoliageSelection& outSelection,
                     float32 windMargin) noexcept
{
    const bool isCamera = view.Reference == false && view.ShadowCasters == false;
    const bool canThin = isCamera == true && stand.IsCosmetic == true;
    const bool hasLod = isCamera == true && view.EnableLod == true && threshold > 0;
    const bool shouldProject = hasLod == true || (canThin == true && view.FoliageDensityPixels > 0);
    if (choices.IsValid() == false || choices.GetSize() != stand.Roots.GetSize() || previous.IsValid() == false ||
        (previous.IsEmpty() == false && previous.GetSize() != choices.GetSize()) ||
        math::IsFinite(view.FoliageDensity) == false || view.FoliageDensity < 0 || view.FoliageDensity > 1 ||
        math::IsFinite(view.FoliageDensityPixels) == false || view.FoliageDensityPixels < 0 ||
        math::IsFinite(windMargin) == false || windMargin < 0 ||
        (shouldProject == true && (view.LodWidth == 0 || view.LodHeight == 0)))
    {
        return Status::InvalidDescription;
    }
    FoliageSelection selection;
    const float32 radius = GetFoliageRadius(boundsMesh) + windMargin;
    const math::Vector3 cullPadding{windMargin, windMargin, windMargin};
    const math::Aabb3 cullBoundsMesh{boundsMesh.Min - cullPadding, boundsMesh.Max + cullPadding};
    for (const FoliageStand::Run& run : stand.Runs)
    {
        math::FrustumRelation relation = math::FrustumRelation::Inside;
        if (view.Reference == false &&
            math::TryClassifyAabb(frustum, GetRunBounds(run, radius), view.CullMargin, relation) !=
                math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        if (relation == math::FrustumRelation::Outside)
        {
            ++selection.CulledPages;
        }
        for (usize index = run.First; index < run.First + run.Count; ++index)
        {
            const bool wasCoarse = previous.IsEmpty() == false && (previous[index] == FoliageChoice::Coarse ||
                                                                   previous[index] == FoliageChoice::HiddenCoarse);
            choices[index] = wasCoarse == true ? FoliageChoice::HiddenCoarse : FoliageChoice::HiddenFine;
            if (relation == math::FrustumRelation::Outside)
            {
                continue;
            }
            const FoliageStand::Root& root = stand.Roots[index];
            const bool shouldTest =
                relation == math::FrustumRelation::Intersecting && view.ShouldSubmitWholePages == false;
            math::Aabb3 bounds;
            if ((shouldProject == true || shouldTest == true) &&
                math::TryTransformAabb(root.Transform, boundsMesh, bounds) != math::MathStatus::Success)
            {
                return Status::InvalidDescription;
            }
            if (shouldTest == true)
            {
                math::Aabb3 cullBounds;
                if (math::TryTransformAabb(root.Transform, cullBoundsMesh, cullBounds) != math::MathStatus::Success)
                {
                    return Status::InvalidDescription;
                }
                math::FrustumRelation test;
                if (math::TryClassifyAabb(frustum, cullBounds, view.CullMargin, test) != math::MathStatus::Success)
                {
                    return Status::InvalidDescription;
                }
                if (test == math::FrustumRelation::Outside)
                {
                    continue;
                }
            }
            const float32 pixels = shouldProject == true ? GetProjectedPixels(bounds, view) : -1;
            const float32 density = pixels >= 0 && view.FoliageDensityPixels > 0
                                        ? math::Min(view.FoliageDensity, pixels / view.FoliageDensityPixels)
                                        : view.FoliageDensity;
            if (canThin == true && root.Rank >= density)
            {
                continue;
            }
            const float32 band = wasCoarse == true ? 1 + view.LodHysteresis : 1 - view.LodHysteresis;
            if (hasLod == true && pixels >= 0 && pixels < threshold * band)
            {
                choices[index] = FoliageChoice::Coarse;
                ++selection.Coarse;
            }
            else
            {
                choices[index] = FoliageChoice::Fine;
                ++selection.Fine;
            }
        }
    }
    outSelection = selection;
    return Status::Ready;
}
} // namespace ludus::graphics::renderer::internal
