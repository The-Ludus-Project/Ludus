#include "internal/foliage.h"
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/foliage_pages/foliage_transform.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
using namespace content::foliage_pages;
namespace format = content::foliage_format;
using Status = rhi::RasterStatus;
namespace
{
constexpr uint32 CELL_BITS = sizeof(uint32) * 8;
constexpr uint32 SLOT_BITS = sizeof(uint16) * 8;

float32 GetRank(uint64 domain, const FoliagePlacement& placement) noexcept
{
    const uint64 scope =
        (uint64{static_cast<uint32>(placement.CellZ)} << CELL_BITS) | static_cast<uint32>(placement.CellX);
    const uint32 event = (uint32{placement.Layer} << SLOT_BITS) | placement.Slot;
    return math::SampleFloat01({domain}, {scope, event, 0});
}

} // namespace

Status ExtractFoliage(const FoliagePageSetView& pages,
                      const FoliageExtraction& extraction,
                      SharedPtr<const FoliageStand>& inoutStand,
                      FoliageResidency& outResidency) noexcept
{
    if (pages.IsValid() == false || math::IsFinite(extraction.OriginWorld) == false ||
        math::IsFinite(extraction.SampleMetres) == false || extraction.SampleMetres <= 0)
    {
        return Status::InvalidDescription;
    }
    uint32 species = 0;
    for (; species < pages.GetSpeciesCount(); ++species)
    {
        FoliageSpecies record;
        if (pages.TryGetSpecies(species, record) != FoliagePageStatus::Ok)
        {
            return Status::InvalidDescription;
        }
        if (record.Key == extraction.SpeciesKey && extraction.Variant < record.VariantCount)
        {
            break;
        }
    }
    if (species == pages.GetSpeciesCount())
    {
        return Status::InvalidDescription;
    }
    StaticArray<FoliageLayer, format::MAX_LAYERS> layers{};
    for (uint32 index = 0; index < pages.GetLayerCount(); ++index)
    {
        if (pages.TryGetLayer(index, layers[index]) != FoliagePageStatus::Ok)
        {
            return Status::InvalidDescription;
        }
    }
    SharedPtr<FoliageStand> candidate;
    if (TryMakeShared(GetSystemAllocationDomain(), candidate) != OwnershipStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    candidate->Domain = pages.GetHeader().DomainId;
    candidate->IsCosmetic = extraction.IsCosmetic;
    FoliageResidency residency;
    // Count before allocating. A sparse variant pays only for its own roots and nonempty runs.
    const auto visit = [&](bool shouldWrite) noexcept -> Status {
        uint32 rootIndex = 0;
        uint32 runIndex = 0;
        for (uint32 index = 0; index < pages.GetPageCount(); ++index)
        {
            FoliagePage page;
            if (pages.TryGetPage(index, page) != FoliagePageStatus::Ok)
            {
                return Status::InvalidDescription;
            }
            FoliageStand::Run run{math::EmptyAabb3(), 0, rootIndex, 0};
            uint32 layer = 0;
            for (uint32 offset = 0; offset < page.PlacementCount; ++offset)
            {
                FoliagePlacement placement;
                if (pages.TryGetPlacement(page.FirstPlacement + offset, placement) != FoliagePageStatus::Ok)
                {
                    return Status::InvalidDescription;
                }
                if (placement.Species != species || placement.Variant != extraction.Variant ||
                    GetFoliageKey(candidate->Domain, placement) == extraction.SuppressedKey)
                {
                    continue;
                }
                if (shouldWrite == true)
                {
                    while (layer < pages.GetLayerCount() && layers[layer].Id < placement.Layer)
                    {
                        ++layer;
                    }
                    if (layer >= pages.GetLayerCount() || layers[layer].Id != placement.Layer)
                    {
                        return Status::InvalidDescription;
                    }
                    math::Affine3 rootToWorld;
                    if (TryGetFoliageTransform(placement,
                                               layers[layer],
                                               extraction.OriginWorld,
                                               extraction.SampleMetres,
                                               rootToWorld) == false)
                    {
                        return Status::InvalidDescription;
                    }
                    const math::Vector3 positionWorld = rootToWorld.Translation;
                    const float32 scale = static_cast<float32>(placement.Scale) / format::SCALE_UNITS_PER_ONE;
                    candidate->Roots[rootIndex] = {rootToWorld,
                                                   GetRank(candidate->Domain, placement),
                                                   placement.CellX,
                                                   placement.CellZ,
                                                   placement.Layer,
                                                   placement.Slot};
                    run.Roots = math::Merge(run.Roots, {positionWorld, positionWorld});
                    run.MaximumScale = math::Max(run.MaximumScale, scale);
                }
                ++rootIndex;
                ++run.Count;
            }
            if (run.Count != 0)
            {
                if (shouldWrite == true)
                {
                    candidate->Runs[runIndex] = run;
                }
                ++runIndex;
            }
        }
        residency.Pages = runIndex;
        residency.Placements = rootIndex;
        return Status::Ready;
    };
    const Status counted = visit(false);
    if (counted != Status::Ready)
    {
        return counted;
    }
    usize runBytes = 0;
    usize rootBytes = 0;
    if (residency.Pages > extraction.MaximumPages ||
        TryMultiply(usize{residency.Pages}, sizeof(FoliageStand::Run), runBytes) == false ||
        TryMultiply(usize{residency.Placements}, sizeof(FoliageStand::Root), rootBytes) == false ||
        TryAdd(runBytes, rootBytes, residency.Bytes) == false || residency.Bytes > extraction.MaximumBytes)
    {
        return Status::CapacityExceeded;
    }
    if (candidate->Runs.TryEnsureCapacity(residency.Pages) == false ||
        candidate->Runs.TryResize(residency.Pages) == false ||
        candidate->Roots.TryEnsureCapacity(residency.Placements) == false ||
        candidate->Roots.TryResize(residency.Placements) == false)
    {
        return Status::OutOfMemory;
    }
    const Status decoded = visit(true);
    if (decoded != Status::Ready)
    {
        return decoded;
    }
    inoutStand = Move(candidate);
    outResidency = residency;
    return Status::Ready;
}

namespace internal
{
float32 GetFoliageRadius(const math::Aabb3& boundsMesh) noexcept
{
    return math::Length(math::Vector3{math::Max(math::Abs(boundsMesh.Min.X), math::Abs(boundsMesh.Max.X)),
                                      math::Max(math::Abs(boundsMesh.Min.Y), math::Abs(boundsMesh.Max.Y)),
                                      math::Max(math::Abs(boundsMesh.Min.Z), math::Abs(boundsMesh.Max.Z))});
}
math::Aabb3 GetRunBounds(const FoliageStand::Run& run, float32 radius) noexcept
{
    const float32 extent = radius * run.MaximumScale;
    const math::Vector3 margin{extent, extent, extent};
    return {run.Roots.Min - margin, run.Roots.Max + margin};
}
math::Aabb3 GetStandBounds(const FoliageStand& stand, float32 radius) noexcept
{
    math::Aabb3 bounds = math::EmptyAabb3();
    for (const FoliageStand::Run& run : stand.Runs)
    {
        bounds = math::Merge(bounds, GetRunBounds(run, radius));
    }
    return bounds;
}
} // namespace internal
} // namespace ludus::graphics::renderer
