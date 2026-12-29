#pragma once

// Validation of a region's authored inputs and their canonical stage parameters. See region_plan.h.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/architecture/region_plan.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural::internal
{
/// Usable interface IDs of each boundary in ascending order. A locked interface is the only one of its boundary.
using RegionBoundaryIds = foundation::StaticArray<RegionInterfaceIds, MAX_REGION_TILES>;

/// Index of a tile's road parameters among the encoded inputs. They lack the heights until TryAppendRegionGround.
[[nodiscard]] LUDUS_INLINE constexpr usize GetRoadParameters(usize tile) noexcept
{
    return tile;
}
/// Index of a tile's cook parameters.
[[nodiscard]] LUDUS_INLINE constexpr usize GetCookParameters(usize tileCount, usize tile) noexcept
{
    return tileCount + tile;
}
/// Index of the lot parameters.
[[nodiscard]] LUDUS_INLINE constexpr usize GetLotParameters(usize tileCount) noexcept
{
    return 2 * tileCount;
}
/// Index of the assignment parameters.
[[nodiscard]] LUDUS_INLINE constexpr usize GetAssignmentParameters(usize tileCount) noexcept
{
    return 2 * tileCount + 1;
}

/// @brief Check authored inputs and encode the parameters of every stage. Equal inputs in another order give equal
///        bytes.
[[nodiscard]] GenerationStatus TryEncodeRegion(const RegionInput& input,
                                               foundation::Array<foundation::Array<uint8>>& outParameters,
                                               RegionBoundaryIds& outInterfaces) noexcept;

/// The layout a tile must have to belong to the region. Its codec and spacing are not known yet.
[[nodiscard]] terrain::TerrainTileDescription GetExpectedTile(const RegionInput& input, usize tile) noexcept;

/// Whether a tile has the expected revision and edge. The address is the caller's concern.
[[nodiscard]] bool IsExpectedTile(const terrain::TerrainTileDescription& expected,
                                  const terrain::TerrainTileDescription& actual) noexcept;

/// Append a tile's height codes to its road parameters.
[[nodiscard]] bool TryAppendRegionGround(const terrain::TerrainTile& tile,
                                         foundation::Array<uint8>& inoutParameters) noexcept;

/// @brief Compare two neighboring tiles along their shared edge.
/// @param outRow The first sample row that differs, or zero when the codecs differ.
[[nodiscard]] bool AreRegionGroundsJoined(const terrain::TerrainTileDescription& west,
                                          foundation::BorrowedView<const uint8> westParameters,
                                          const terrain::TerrainTileDescription& east,
                                          foundation::BorrowedView<const uint8> eastParameters,
                                          uint16& outRow) noexcept;
} // namespace ludus::content::procedural::internal
