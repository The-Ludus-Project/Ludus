#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/playable_world/foliage_stream.h>

namespace ludus::gameplay::foliage::internal
{
struct Tile final
{
    foundation::Array<foundation::uint8> Bytes;
    content::foliage_pages::FoliagePageSetView Pages;
    bool IsOmitted = false;
};

using TerrainPages = foundation::BorrowedView<const content::terrain::TerrainPage* const>;

[[nodiscard]] bool HasContact(const content::terrain::TerrainTile& tile,
                              const content::foliage_pages::FoliagePageSetView& plants) noexcept;

enum class Preparation : foundation::uint8
{
    Empty,
    Meshes,
    View,
    Ready
};

// One immutable cut. The stream releases the renderer handles before discarding or reusing it.
struct FoliageFrame final
{
    foundation::Array<Tile> Tiles;
    FoliageCoverage Coverage;
    foundation::usize Required = 0;
    foundation::usize EncodedBytes = 0;
    graphics::rhi::SubmissionToken Completion;
    graphics::renderer::PreparedView View;
    Preparation Phase = Preparation::Empty;
    TreeVersion Version;

    [[nodiscard]] graphics::rhi::RasterStatus Prepare(graphics::renderer::Renderer& inoutRenderer,
                                                      TerrainPages terrainPages,
                                                      const FoliageStreamView& input,
                                                      const FoliageStreamBudget& budget) noexcept;
    void Release(graphics::renderer::Renderer& inoutRenderer) noexcept;

private:
    foundation::Array<graphics::renderer::SceneItem> mItems;
    foundation::usize mGroundMeshes = 0;

    [[nodiscard]] graphics::rhi::RasterStatus build(graphics::renderer::Renderer& inoutRenderer,
                                                    TerrainPages terrainPages,
                                                    const FoliageStreamView& input,
                                                    const FoliageStreamBudget& budget) noexcept;
    void releaseMeshes(graphics::renderer::Renderer& inoutRenderer) noexcept;
};
} // namespace ludus::gameplay::foliage::internal
