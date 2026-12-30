#pragma once

#include "terrain_test_fixtures.h"

#include <ludus/gameplay/playable_world/foliage_stream.h>
#include <ludus/gameplay/world/tick_driver.h>

namespace ludus::gameplay::foliage::sample
{
inline constexpr foundation::uint32 CELLS = 2;
inline constexpr foundation::uint64 TREE_DOMAIN = 11;
inline constexpr foundation::uint64 SPECIES = 7;
inline constexpr foundation::usize LIMIT = 16384;
inline constexpr FoliageStreamBudget BUDGET{LIMIT, LIMIT, LIMIT, LIMIT};
inline constexpr foundation::usize TILES = 4;
using Pair = foundation::StaticArray<foundation::usize, 2>;
inline constexpr Pair BORDER{0, 1};
inline constexpr Pair AWAY{2, 3};

struct RidgeEdit final
{
    foundation::uint64 Revision = 0;
    foundation::int32 ElevationMetres = 0;
};

struct FieldRevision
{
    graphics::terrain::testing::CookedFixture Field;
    foundation::StaticArray<foundation::Array<foundation::uint8>, TILES> Plants;

    [[nodiscard]] bool TryCook(RidgeEdit edit) noexcept;
    [[nodiscard]] bool TrySupplyTerrain(FoliageStream& inoutStream) const noexcept;
};

struct TileRoot final
{
    foundation::int32 Column = 0;
    foundation::int32 Height = 0;
};

[[nodiscard]] bool
TryEncodeTile(foundation::uint64 revision, TileRoot placement, foundation::Array<foundation::uint8>& outBytes) noexcept;

[[nodiscard]] bool TryCreateView(graphics::rhi::DeviceHandle device,
                                 graphics::renderer::Renderer& outRenderer,
                                 FoliagePart& outPart,
                                 FoliageStreamView& outView) noexcept;

// Each explicit step advances gameplay once. Streaming can remain pending across successful ticks.
struct FoliagePlayer final
{
    FoliageStream& Stream;
    FoliageStreamView View;
    InteractiveTree* TreeOrNull = nullptr;
    TreeAction Action = TreeAction::UpdateDemand;
    graphics::rhi::RasterStatus Publication = graphics::rhi::RasterStatus::NotReady;

    static world::Status Commit(void* contextOrNull, world::TickInput input) noexcept;
};

[[nodiscard]] bool TryDrain(FoliageStream& inoutStream) noexcept;
[[nodiscard]] bool TryPlayBorder(graphics::rhi::DeviceHandle device, graphics::rhi::SurfaceHandle surface) noexcept;
} // namespace ludus::gameplay::foliage::sample
