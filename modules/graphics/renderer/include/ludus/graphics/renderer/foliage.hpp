#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::content::foliage_pages
{
class FoliagePageSetView;
}

namespace ludus::graphics::renderer
{
/// Immutable page runs for one World species variant. Mesh parts can share the same runs.
class FoliageStand;

/// World extraction of one species from a validated LUFOL generation.
struct FoliageExtraction final
{
    foundation::uint64 SpeciesKey = 0;       ///< Persistent species asset key.
    foundation::uint16 Variant = 0;          ///< Zero-based mesh variant.
    foundation::float32 SampleMetres = 1;    ///< Horizontal terrain sample spacing in metres.
    foundation::math::Vector3 OriginWorld{}; ///< Position of the page set's lattice origin at height zero.
    foundation::usize MaximumBytes = 0;      ///< Required ceiling for resident page and placement arrays.
    foundation::uint32 MaximumPages = 0;     ///< Maximum nonempty runs for this species variant.
    bool IsCosmetic = false;                 ///< Permit camera density thinning. Light views always retain all casters.
};

/// Extracted placement identity, independent of page order, density, mesh part and LOD.
struct FoliageKey final
{
    foundation::uint64 Domain = 0; ///< Persistent terrain domain.
    foundation::int32 CellX = 0;   ///< Signed lattice column.
    foundation::int32 CellZ = 0;   ///< Signed lattice row.
    foundation::uint16 Layer = 0;  ///< Authored lattice layer.
    foundation::uint16 Slot = 0;   ///< Candidate ordinal in the cell.
    /// Compare every component of the cooked key.
    [[nodiscard]] constexpr bool operator==(const FoliageKey&) const noexcept = default;
};

/// Counts of the immutable arrays allocated by ExtractFoliage.
struct FoliageResidency final
{
    foundation::usize Bytes = 0;       ///< Requested CPU array bytes, excluding allocator metadata.
    foundation::uint32 Pages = 0;      ///< Nonempty page runs.
    foundation::uint32 Placements = 0; ///< Roots in those runs.
};

/// Copy a validated generation into bounded World render data. Inputs are borrowed only for this call.
/// Ready replaces both outputs together, including an empty variant. Failure preserves both.
/// Retain the owner across mesh parts and camera updates. Change the World geometry revision on replacement.
[[nodiscard]] rhi::RasterStatus ExtractFoliage(const content::foliage_pages::FoliagePageSetView& pages,
                                               const FoliageExtraction& extraction,
                                               foundation::SharedPtr<const FoliageStand>& inoutStand,
                                               FoliageResidency& outResidency) noexcept;
} // namespace ludus::graphics::renderer
