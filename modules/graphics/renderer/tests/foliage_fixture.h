#pragma once
#include <catch2/catch_test_macros.hpp>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/foliage.hpp>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace rr = ludus::graphics::renderer;
namespace pages = ludus::content::foliage_pages;
using RasterResult = rhi::RasterStatus;

inline SharedPtr<const rr::FoliageStand> MakeFoliageStand(const pages::FoliagePageSetDescription& description,
                                                          rr::FoliageExtraction extraction)
{
    pages::FoliagePageDiagnostic diagnostic;
    usize size = 0;
    REQUIRE(pages::GetFoliagePageSetBytes(description, {}, size, diagnostic) == pages::FoliagePageStatus::Ok);
    Array<uint8> encoded;
    REQUIRE(encoded.TryResize(size) == true);
    usize written = 0;
    REQUIRE(pages::WriteFoliagePageSet(description, {}, encoded.AsView(), written, diagnostic) ==
            pages::FoliagePageStatus::Ok);
    pages::FoliagePageSetView view;
    REQUIRE(pages::ReadFoliagePageSet(encoded.AsView(),
                                      {description.Header.DomainId, description.Header.TerrainRevision},
                                      {},
                                      view,
                                      diagnostic) == pages::FoliagePageStatus::Ok);
    SharedPtr<const rr::FoliageStand> stand;
    rr::FoliageResidency residency;
    REQUIRE(rr::ExtractFoliage(view, extraction, stand, residency) == RasterResult::Ready);
    usize expected = 0;
    for (const pages::FoliagePlacement& root : description.Placements)
    {
        if (description.Species[root.Species].Key == extraction.SpeciesKey && root.Variant == extraction.Variant)
        {
            ++expected;
        }
    }
    REQUIRE(residency.Placements == expected);
    REQUIRE(residency.Pages == description.Pages.GetSize());
    const rr::FoliageStand* accepted = stand.Get();
    extraction.MaximumBytes = residency.Bytes - 1;
    CHECK(rr::ExtractFoliage(view, extraction, stand, residency) == RasterResult::CapacityExceeded);
    CHECK(accepted == stand.Get());
    extraction.MaximumBytes = residency.Bytes;
    extraction.MaximumPages = residency.Pages - 1;
    CHECK(rr::ExtractFoliage(view, extraction, stand, residency) == RasterResult::CapacityExceeded);
    CHECK(accepted == stand.Get());
    return stand;
}

/// World X of each MakeSeamStand root in placement order, for drawing the same stand as individual items.
inline constexpr usize SEAM_ROOT_COUNT = 5;
inline constexpr StaticArray<float32, SEAM_ROOT_COUNT> SEAM_ROOT_CENTERS_WORLD{{-1, -0.5F, 0, 0.5F, 2}};

inline pages::FoliagePageSetDescription MakeSeamScene()
{
    static constexpr pages::FoliageLayer LAYERS[]{{1, 1, 128}};
    static constexpr pages::FoliageSpecies SPECIES[]{{7, 1, 1}};
    static constexpr pages::FoliagePage PAGES[]{{-1, 0, 0, 2, {-256, 0, -128, 0, 0, 0}},
                                                {0, 0, 2, 3, {0, 0, 512, 0, 0, 0}}};
    static constexpr pages::FoliagePlacement ROOTS[]{{ .Layer = 1, .CellX = -2, .Scale = 4096 },
                                                     { .Layer = 1, .CellX = -1, .Scale = 4096 },
                                                     { .Layer = 1, .CellX = 0, .Scale = 4096 },
                                                     { .Layer = 1, .CellX = 1, .Scale = 4096 },
                                                     { .Layer = 1, .CellX = 4, .Scale = 4096 }};
    pages::FoliagePageSetDescription scene;
    scene.Header = { .GeneratorVersion = 1, .PageSize = 1024, .DomainId = 11 };
    scene.Layers = LAYERS;
    scene.Species = SPECIES;
    scene.Pages = PAGES;
    scene.Placements = ROOTS;
    return scene;
}

inline SharedPtr<const rr::FoliageStand> MakeSeamStand()
{
    return MakeFoliageStand(MakeSeamScene(),
                            { .SpeciesKey = 7, .MaximumBytes = 1024, .MaximumPages = 2, .IsCosmetic = true });
}
} // namespace ludus::graphics::renderer::testing
