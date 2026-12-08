#pragma once

// Cooked terrain fixtures shared by the T2 CPU and GPU tests: the Lagazuoi 600 m DEM patch and a
// helper that cooks any elevation field into a revision and reads its pages back.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::terrain::testing
{
/// Samples per axis of the Lagazuoi crop.
inline constexpr foundation::uint32 LAGAZUOI_SAMPLES_PER_AXIS = 61;
/// Total Lagazuoi samples.
inline constexpr foundation::usize LAGAZUOI_SAMPLE_COUNT =
    foundation::usize{LAGAZUOI_SAMPLES_PER_AXIS} * LAGAZUOI_SAMPLES_PER_AXIS;
/// TINITALY cell size.
inline constexpr foundation::float32 LAGAZUOI_SPACING_METRES = 10;
/// Elevation of code zero.
inline constexpr foundation::float64 LAGAZUOI_BASE_METRES = 2282;
/// Elevation span from code zero to the largest code.
inline constexpr foundation::float64 LAGAZUOI_SPAN_METRES = 485;
/// Largest stored code.
inline constexpr foundation::float64 LAGAZUOI_CODE_MAXIMUM = 65535;
/// Cook quantum: 1/64 m, the terrain architecture's starting 16-bit profile.
inline constexpr foundation::float32 LAGAZUOI_QUANTUM_METRES = 0.015625F;
/// Stored elevation codes, row-major from the north-west sample (lagazuoi_600m.cpp).
extern const foundation::StaticArray<foundation::uint16, LAGAZUOI_SAMPLE_COUNT> LAGAZUOI_CODES;

/// A cooked revision with its validated manifest and the source field.
struct CookedFixture final
{
    content::terrain::TerrainCookedRevision Revision;
    content::terrain::TerrainManifest Manifest;
    content::terrain::TerrainFieldGrid Grid{};
    foundation::Array<foundation::float32> FieldMetres;
};

/// Cook a field of (pagesX * cellsPerPage + 1) by (pagesZ * cellsPerPage + 1) elevations.
[[nodiscard]] bool TryCookField(const content::terrain::TerrainRevisionLayout& layout,
                                foundation::BorrowedView<const foundation::float32> fieldMetres,
                                CookedFixture& outFixture) noexcept;

/// Cook the Lagazuoi crop into square pages of @p cellsPerPage cells (a divisor of 60) with @p firstPage.
[[nodiscard]] bool TryCookLagazuoi(foundation::uint32 cellsPerPage,
                                   content::terrain::TerrainTileAddress firstPage,
                                   CookedFixture& outFixture) noexcept;

/// Decode page @p index of a fixture from its own byte range.
[[nodiscard]] bool TryReadFixturePage(const CookedFixture& fixture,
                                      foundation::usize index,
                                      content::terrain::TerrainPage& outPage) noexcept;
} // namespace ludus::graphics::terrain::testing
