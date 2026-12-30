#include "internal/foliage_frame.h"

#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/foliage.hpp>

namespace ludus::gameplay::foliage::internal
{
using namespace foundation;
namespace render = graphics::renderer;
namespace surface = content::terrain;
namespace pages = content::foliage_pages;
namespace format = content::foliage_format;
using Status = graphics::rhi::RasterStatus;

bool HasContact(const surface::TerrainTile& tile, const pages::FoliagePageSetView& plants) noexcept
{
    const surface::TerrainTileDescription description = tile.GetDescription();
    const pages::FoliagePageSetHeader header = plants.GetHeader();
    pages::FoliagePage page;
    if (plants.TryGetPage(0, page) != pages::FoliagePageStatus::Ok || page.PageX != description.Address.X ||
        page.PageZ != description.Address.Z || header.OriginX != 0 || header.OriginZ != 0 ||
        header.PageSize != uint64{description.CellsPerSide} * format::LATTICE_UNITS_PER_TERRAIN_SAMPLE)
    {
        return false;
    }
    constexpr float64 LATTICE = format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
    constexpr float64 HEIGHT_UNIT_METRES = 1.0 / format::ROOT_HEIGHT_UNITS_PER_METRE;
    pages::FoliageLayer layer;
    uint32 nextLayer = 0;
    for (uint32 index = 0; index < page.PlacementCount; ++index)
    {
        pages::FoliagePlacement placement;
        if (plants.TryGetPlacement(index, placement) != pages::FoliagePageStatus::Ok)
        {
            return false;
        }
        while (nextLayer == 0 || layer.Id != placement.Layer)
        {
            if (plants.TryGetLayer(nextLayer++, layer) != pages::FoliagePageStatus::Ok)
            {
                return false;
            }
        }
        const pages::FoliageRoot root = pages::ComputeFoliageRoot(layer.CellSize, placement);
        const float64 x = static_cast<float64>(root.X - int64{page.PageX} * header.PageSize) / LATTICE;
        const float64 z = static_cast<float64>(root.Z - int64{page.PageZ} * header.PageSize) / LATTICE;
        surface::TerrainSurfaceSample sample;
        if (surface::TrySampleTerrainTile(tile, x, z, sample) != surface::TerrainTileStatus::Success ||
            math::Abs(sample.HeightMetres - placement.Height * HEIGHT_UNIT_METRES) > HEIGHT_UNIT_METRES)
        {
            return false;
        }
    }
    return true;
}

namespace
{
bool HasMeshParts(const pages::FoliagePageSetView& plants, BorrowedView<const FoliagePart> parts) noexcept
{
    for (uint32 index = 0; index < plants.GetPlacementCount(); ++index)
    {
        pages::FoliagePlacement placement;
        pages::FoliageSpecies species;
        if (plants.TryGetPlacement(index, placement) != pages::FoliagePageStatus::Ok ||
            plants.TryGetSpecies(placement.Species, species) != pages::FoliagePageStatus::Ok)
        {
            return false;
        }
        bool hasPart = false;
        for (const FoliagePart& part : parts)
        {
            if (part.SpeciesKey == species.Key && part.Variant == placement.Variant)
            {
                hasPart = true;
                break;
            }
        }
        if (hasPart == false)
        {
            return false;
        }
    }
    return true;
}

Status CreateGround(render::Renderer& inoutRenderer, const surface::TerrainTile& tile, render::Mesh& outMesh) noexcept
{
    const surface::TerrainTileMeshCounts counts = surface::GetTerrainTileMeshCounts(tile);
    Array<math::Vector3d> precise;
    Array<math::Vector3> positions;
    Array<uint32> indices;
    if (precise.TryResize(counts.Positions) == false || positions.TryResize(counts.Positions) == false ||
        indices.TryResize(counts.Indices) == false)
    {
        return Status::OutOfMemory;
    }
    if (surface::TryExportTerrainTileMesh(tile, {}, precise.AsView(), indices.AsView()) !=
        surface::TerrainTileStatus::Success)
    {
        return Status::InvalidDescription;
    }
    for (usize index = 0; index < counts.Positions; ++index)
    {
        const math::Vector3d positionWorld = precise[index];
        positions[index] = {static_cast<float32>(positionWorld.X),
                            static_cast<float32>(positionWorld.Y),
                            static_cast<float32>(positionWorld.Z)};
    }
    return inoutRenderer.CreateMesh({positions.GetData(), counts.Positions, indices.GetData(), counts.Indices},
                                    outMesh);
}

bool TryCharge(usize count, usize stride, usize limit, usize& inoutBytes) noexcept
{
    if (count > (limit - inoutBytes) / stride)
    {
        return false;
    }
    inoutBytes += count * stride;
    return true;
}
} // namespace

Status FoliageFrame::build(render::Renderer& inoutRenderer,
                           TerrainPages terrainPages,
                           const FoliageStreamView& input,
                           const FoliageStreamBudget& budget) noexcept
{
    if (input.Parts.IsValid() == false || input.Camera.ShouldPrepareMotion == true)
    {
        return Status::InvalidDescription;
    }
    const usize limit = math::Min(budget.ActiveBytes, budget.CandidateBytes);
    if (EncodedBytes > limit)
    {
        return Status::CapacityExceeded;
    }
    const usize count = terrainPages.GetSize();
    if (mItems.TryResize(count) == false)
    {
        return Status::OutOfMemory;
    }
    usize upload = 0;
    Version = input.Tree.Version;
    for (usize i = 0; i < count; ++i)
    {
        const surface::TerrainTile& tile = terrainPages[i]->GetTile();
        const surface::TerrainTileMeshCounts mesh = surface::GetTerrainTileMeshCounts(tile);
        if (TryCharge(mesh.Positions, render::GetRigidVertexBytes(), budget.UploadBytes, upload) == false ||
            TryCharge(mesh.Indices, sizeof(uint32), budget.UploadBytes, upload) == false)
        {
            return Status::CapacityExceeded;
        }
        if (Tiles[i].IsOmitted == true)
        {
            continue;
        }
        const pages::FoliagePageSetView& plants = Tiles[i].Pages;
        if (HasContact(tile, plants) == false || HasMeshParts(plants, input.Parts) == false)
        {
            return Status::InvalidDescription;
        }
        for (const FoliagePart& part : input.Parts)
        {
            render::SceneItem item = part.Item;
            render::FoliageResidency residency;
            const render::FoliageExtraction extraction
            {
                .SpeciesKey = part.SpeciesKey,
                .Variant = part.Variant,
                .SampleMetres = tile.GetDescription().SpacingMetres,
                .MaximumBytes = limit - Coverage.Bytes,
                .MaximumPages = 1,
                .IsCosmetic = part.IsCosmetic,
                .SuppressedKey = input.Tree.SuppressedKey,
            };
            const Status extracted = render::ExtractFoliage(plants, extraction, item.FoliageOrNull, residency);
            if (extracted != Status::Ready)
            {
                return extracted;
            }
            if (residency.Placements != 0)
            {
                item.SourceId = mItems.GetSize() + 1;
                if (mItems.TryAdd(Move(item)) == false)
                {
                    return Status::OutOfMemory;
                }
                Coverage.Bytes += residency.Bytes;
                Coverage.Placements += residency.Placements;
            }
        }
    }
    // Admit the fully visible cut before issuing even the first allocation on the device.
    usize maximumUpload = upload;
    if (TryCharge(count, render::GetViewInstanceBytes(), budget.UploadBytes, maximumUpload) == false ||
        TryCharge(Coverage.Placements, render::GetViewInstanceBytes(), budget.UploadBytes, maximumUpload) == false ||
        maximumUpload > limit - Coverage.Bytes)
    {
        return Status::CapacityExceeded;
    }
    Coverage.UploadBytes = upload;
    Coverage.Bytes += upload;
    for (usize i = 0; i < count; ++i)
    {
        render::SceneItem& item = mItems[i];
        item.SourceId = i + 1;
        item.Material = input.Ground;
        const Status created = CreateGround(inoutRenderer, terrainPages[i]->GetTile(), item.Geometry);
        if (created != Status::Ready && created != Status::Pending)
        {
            return created;
        }
        ++mGroundMeshes;
    }
    Phase = Preparation::Meshes;
    return Status::Ready;
}

Status FoliageFrame::Prepare(render::Renderer& inoutRenderer,
                             TerrainPages terrainPages,
                             const FoliageStreamView& input,
                             const FoliageStreamBudget& budget) noexcept
{
    if (Phase == Preparation::Empty)
    {
        const Status built = build(inoutRenderer, terrainPages, input, budget);
        if (built != Status::Ready)
        {
            return built;
        }
    }
    if (Version != input.Tree.Version)
    {
        return Status::InvalidHandle;
    }
    if (Phase == Preparation::Meshes)
    {
        for (usize i = 0; i < mGroundMeshes; ++i)
        {
            const Status mesh = inoutRenderer.GetStatus(mItems[i].Geometry);
            if (mesh != Status::Ready)
            {
                return mesh;
            }
        }
        render::Snapshot snapshot;
        const Status created = inoutRenderer.CreateSnapshot(mItems.GetData(), mItems.GetSize(), snapshot);
        if (created != Status::Ready)
        {
            return created;
        }
        releaseMeshes(inoutRenderer);
        render::ViewReport report;
        const Status prepared = inoutRenderer.PrepareView(snapshot, input.Camera, View, report);
        static_cast<void>(inoutRenderer.Release(snapshot));
        if (prepared != Status::Ready && prepared != Status::Pending)
        {
            return prepared;
        }
        Coverage.UploadBytes += report.InstanceBytes;
        Coverage.Bytes += report.InstanceBytes;
        Phase = Preparation::View;
        if (prepared == Status::Pending)
        {
            return prepared;
        }
    }
    const Status ready = inoutRenderer.GetStatus(View);
    if (ready == Status::Ready)
    {
        Phase = Preparation::Ready;
    }
    return ready;
}

void FoliageFrame::releaseMeshes(render::Renderer& inoutRenderer) noexcept
{
    for (usize i = 0; i < mGroundMeshes; ++i)
    {
        static_cast<void>(inoutRenderer.Release(mItems[i].Geometry));
    }
    mGroundMeshes = 0;
    mItems = {};
}

void FoliageFrame::Release(render::Renderer& inoutRenderer) noexcept
{
    releaseMeshes(inoutRenderer);
    if (Phase == Preparation::View || Phase == Preparation::Ready)
    {
        static_cast<void>(inoutRenderer.Release(View));
    }
    View = {};
    Phase = Preparation::Empty;
    Completion = {};
    Coverage.Bytes = EncodedBytes;
    Coverage.Placements = 0;
    Coverage.UploadBytes = 0;
}
} // namespace ludus::gameplay::foliage::internal
