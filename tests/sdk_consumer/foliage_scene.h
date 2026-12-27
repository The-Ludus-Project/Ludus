#pragma once

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/foliage.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

namespace ludus::qa
{
inline constexpr foundation::uint32 FOLIAGE_FINE_WIDTH = 120;
inline constexpr foundation::uint32 FOLIAGE_COARSE_WIDTH = 80;
inline constexpr foundation::float32 FOLIAGE_LOD_PIXELS = 20;

/// Shared negative-cell seam and off-camera root for the World viewport and installed players.
inline graphics::rhi::RasterStatus
ExtractFoliageFixture(foundation::SharedPtr<const graphics::renderer::FoliageStand>& outStand) noexcept
{
    using namespace foundation;
    using namespace content::foliage_pages;
    namespace renderer = graphics::renderer;
    using Status = graphics::rhi::RasterStatus;
    constexpr usize COUNT = 4;
    constexpr FoliageLayer LAYERS[]{{1, 1, 128}};
    constexpr FoliageSpecies SPECIES[]{{7, 1, 1}};
    constexpr FoliagePage PAGES[]{{-1, 0, 0, 1, {-128, 0, -128, 0, 0, 0}}, {0, 0, 1, 3, {0, 0, 512, 0, 0, 0}}};
    constexpr FoliagePlacement ROOTS[COUNT]{{ .Layer = 1, .CellX = -1, .Scale = 4096 },
                                            { .Layer = 1, .CellX = 0, .Scale = 4096 },
                                            { .Layer = 1, .CellX = 1, .Scale = 4096 },
                                            { .Layer = 1, .CellX = 4, .Scale = 4096 }};
    FoliagePageSetDescription description;
    description.Header = { .GeneratorVersion = 1, .PageSize = 1024, .DomainId = 11 };
    description.Layers = LAYERS;
    description.Species = SPECIES;
    description.Pages = PAGES;
    description.Placements = ROOTS;
    constexpr usize CAPACITY = 1024;
    uint8 bytes[CAPACITY]{};
    usize written = 0;
    FoliagePageDiagnostic diagnostic;
    FoliagePageSetView pages;
    if (WriteFoliagePageSet(description, {}, BorrowedView<uint8>(bytes), written, diagnostic) !=
            FoliagePageStatus::Ok ||
        ReadFoliagePageSet({bytes, written}, {11, 0}, {}, pages, diagnostic) != FoliagePageStatus::Ok)
    {
        return Status::Failed;
    }
    renderer::FoliageResidency residency;
    const renderer::FoliageExtraction extraction
    {
        .SpeciesKey = 7,
        .OriginWorld = {0, 0, 0.5F},
        .MaximumBytes = CAPACITY,
        .MaximumPages = 2,
        .IsCosmetic = true,
    };
    return renderer::ExtractFoliage(pages, extraction, outStand, residency);
}

/// Flat direct-instancing control shared by the installed native and browser players.
inline graphics::rhi::RasterStatus BuildFoliageScene(graphics::renderer::Renderer& inoutRenderer,
                                                     graphics::renderer::Mesh mesh,
                                                     graphics::renderer::Mesh coarseMesh,
                                                     bool isReference,
                                                     bool isCoarse,
                                                     graphics::renderer::Snapshot& outSnapshot,
                                                     graphics::renderer::PreparedView& outView,
                                                     graphics::renderer::ViewReport& outReport) noexcept
{
    using namespace foundation;
    namespace renderer = graphics::renderer;
    using Status = graphics::rhi::RasterStatus;
    constexpr usize COUNT = 4;
    constexpr float32 CENTERS[COUNT]{-0.5F, 0, 0.5F, 2};
    renderer::SceneItem items[COUNT];
    for (usize i = 0; i < COUNT; ++i)
    {
        items[i].Geometry = isReference == true && isCoarse == true ? coarseMesh : mesh;
        items[i].SourceId = i + 1;
        items[i].Material.Color = {0, 1, 0, 1};
        items[i].Transform.Translation = {CENTERS[i], 0, 0.5F};
    }
    if (isReference == false)
    {
        items[0].Transform = {};
        items[0].LodGeometry = coarseMesh;
        items[0].LodPixels = FOLIAGE_LOD_PIXELS;
        const Status extracted = ExtractFoliageFixture(items[0].FoliageOrNull);
        if (extracted != Status::Ready)
        {
            return extracted;
        }
    }
    const Status created = inoutRenderer.CreateSnapshot(items, isReference == true ? COUNT : 1, outSnapshot);
    if (created != Status::Ready)
    {
        return created;
    }
    renderer::ViewDescription camera;
    camera.Reference = isReference;
    camera.EnableLod = isReference == false;
    camera.LodHeight = 64;
    camera.LodWidth = isCoarse == true ? FOLIAGE_COARSE_WIDTH : FOLIAGE_FINE_WIDTH;
    return inoutRenderer.PrepareView(outSnapshot, camera, outView, outReport);
}

/// Re-enter the hysteresis band from the coarse or fine side after the previous upload completes.
inline graphics::rhi::RasterStatus PrepareFoliageTransition(graphics::renderer::Renderer& inoutRenderer,
                                                            graphics::renderer::Snapshot snapshot,
                                                            graphics::renderer::PreparedView previous,
                                                            bool isCoarse,
                                                            graphics::renderer::PreparedView& outView,
                                                            graphics::renderer::ViewReport& outReport) noexcept
{
    using namespace foundation;
    namespace renderer = graphics::renderer;
    using Status = graphics::rhi::RasterStatus;
    constexpr usize COUNT = 3;
    renderer::ViewDescription camera;
    camera.EnableLod = true;
    camera.LodWidth = 96;
    camera.LodHeight = 64;
    camera.PreviousFoliageView = previous;
    renderer::FoliageKey keys[COUNT]{};
    renderer::ViewReport report;
    report.DetailCapacity = COUNT;
    report.FoliageKeysOrNull = keys;
    const Status prepared = inoutRenderer.PrepareView(snapshot, camera, outView, report);
    if (prepared != Status::Ready && prepared != Status::Pending)
    {
        return prepared;
    }
    if (report.Visible != COUNT || report.Draws != 1 || report.LodObjects != (isCoarse == true ? COUNT : 0))
    {
        return Status::Failed;
    }
    for (usize i = 0; i < report.Visible; ++i)
    {
        if (keys[i] != renderer::FoliageKey{11, static_cast<int32>(i) - 1, 0, 1, 0})
        {
            return Status::Failed;
        }
    }
    report.FoliageKeysOrNull = nullptr;
    outReport = report;
    return prepared;
}
} // namespace ludus::qa
