#pragma once

// Sample positions shared by the waterway solver (terrain_waterways.cpp) and the route solver (terrain_routes.cpp).

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain::internal
{
/// Position of a sample in metres from the grid's first sample.
[[nodiscard]] inline foundation::math::Vector2 GetSamplePosition(const TerrainFieldGrid& grid, uint32 sample) noexcept
{
    const uint32 row = sample / grid.Columns;
    return {static_cast<float32>(sample % grid.Columns) * grid.SpacingXMetres,
            static_cast<float32>(row) * grid.SpacingZMetres};
}

/// Whether a position is finite and inside the grid, including its border.
[[nodiscard]] inline bool IsInsideGrid(const TerrainFieldGrid& grid, foundation::math::Vector2 positionMetres) noexcept
{
    namespace math = foundation::math;
    return math::IsFinite(positionMetres.X) == true && math::IsFinite(positionMetres.Y) == true &&
           positionMetres.X >= 0 && positionMetres.Y >= 0 &&
           positionMetres.X <= static_cast<float32>(grid.Columns - 1) * grid.SpacingXMetres &&
           positionMetres.Y <= static_cast<float32>(grid.Rows - 1) * grid.SpacingZMetres;
}

/// Nearest index along one axis for a coordinate; halves round up.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a coordinate and the spacing it is measured in.
[[nodiscard]] inline uint32 GetNearestAxisSample(float32 positionMetres, float32 spacingMetres, uint32 count) noexcept
{
    namespace math = foundation::math;
    const float64 index = math::Clamp(static_cast<float64>(positionMetres) / static_cast<float64>(spacingMetres),
                                      0.0,
                                      static_cast<float64>(count - 1));
    return math::Min(static_cast<uint32>(math::Floor(index + 0.5)), count - 1);
}

/// Nearest sample to a position; positions outside the grid clamp to it.
[[nodiscard]] inline uint32 GetNearestSample(const TerrainFieldGrid& grid,
                                             foundation::math::Vector2 positionMetres) noexcept
{
    return GetNearestAxisSample(positionMetres.Y, grid.SpacingZMetres, grid.Rows) * grid.Columns +
           GetNearestAxisSample(positionMetres.X, grid.SpacingXMetres, grid.Columns);
}
} // namespace ludus::content::terrain::internal
