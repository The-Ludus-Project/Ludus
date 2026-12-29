#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/foliage_pages/foliage_pages.h>

namespace ludus::content::foliage_pages
{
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

/// Copy the identity of a cooked placement in its persistent domain.
[[nodiscard]] constexpr FoliageKey GetFoliageKey(uint64 domain, const FoliagePlacement& placement) noexcept
{
    return {domain, placement.CellX, placement.CellZ, placement.Layer, placement.Slot};
}

/// Build the shared mesh-to-World transform from a validated placement and its layer.
/// The origin is the lattice origin at zero height in metres. Sample spacing must be positive.
/// Reject mismatched layers and nonfinite positions without changing the output.
[[nodiscard]] bool TryGetFoliageTransform(const FoliagePlacement& placement,
                                          const FoliageLayer& layer,
                                          foundation::math::Vector3 originWorld,
                                          foundation::float32 sampleMetres,
                                          foundation::math::Affine3& outRootToWorld) noexcept;
} // namespace ludus::content::foliage_pages
