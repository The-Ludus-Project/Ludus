#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/content/foliage_pages/foliage_transform.h>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
/// Immutable page runs for one World species variant. Mesh parts can share the same runs.
class FoliageStand;

/// Persistent identity shared with simulation and cooked placement extraction.
using FoliageKey = content::foliage_pages::FoliageKey;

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
    FoliageKey SuppressedKey{}; ///< Omit this harvested plant from every mesh part and view. Domain zero keeps all.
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
