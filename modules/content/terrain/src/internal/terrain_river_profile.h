#pragma once

// Channel rule, D8 stepping and cross-section shared by the river kernels (terrain_rivers.cpp) and the waterway
// solver (terrain_waterways.cpp), so both cut the same shape for the same contributing area. See terrain_rivers.h
// for the hydraulic geometry reference.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_rivers.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::terrain::internal
{
/// Whether a view holds exactly one element per sample.
template <typename ElementType>
[[nodiscard]] bool HoldsOnePerSample(foundation::BorrowedView<ElementType> view, usize samples) noexcept
{
    return view.IsValid() == true && view.GetSize() == samples;
}

/// Whether every elevation is finite.
[[nodiscard]] inline bool AreElevationsFinite(foundation::BorrowedView<const float32> values) noexcept
{
    for (usize index = 0; index < values.GetSize(); ++index)
    {
        if (foundation::math::IsFinite(values[index]) == false)
        {
            return false;
        }
    }
    return true;
}

/// Contributing area of a sample in square metres.
[[nodiscard]] inline float64 GetCatchmentSquareMetres(const TerrainFieldGrid& grid, uint32 accumulation) noexcept
{
    return static_cast<float64>(accumulation) * static_cast<float64>(GetTerrainSampleAreaSquareMetres(grid));
}

/// Whether a contributing sample count reaches the channel threshold.
[[nodiscard]] inline bool
IsRiverChannel(const TerrainFieldGrid& grid, const TerrainRiverParameters& parameters, uint32 accumulation) noexcept
{
    return GetCatchmentSquareMetres(grid, accumulation) >=
           static_cast<float64>(parameters.MinimumCatchmentSquareMetres);
}

/// Downstream sample of a routed sample; false for an outlet or a direction that leaves the grid.
[[nodiscard]] inline bool TryGetDownstream(const TerrainFieldGrid& grid,
                                           uint32 sample,
                                           TerrainFlowDirection direction,
                                           uint32& outTarget) noexcept
{
    if (direction == TerrainFlowDirection::Outlet)
    {
        return false;
    }
    const TerrainFlowOffset offset = GetTerrainFlowOffset(direction);
    const int32 x = static_cast<int32>(sample % grid.Columns) + offset.X;
    const int32 z = static_cast<int32>(sample / grid.Columns) + offset.Z;
    if (x < 0 || z < 0 || static_cast<uint32>(x) >= grid.Columns || static_cast<uint32>(z) >= grid.Rows)
    {
        return false;
    }
    outTarget = static_cast<uint32>(z) * grid.Columns + static_cast<uint32>(x);
    return true;
}

/// Cross-section of a channel, clamped to MAX_TERRAIN_RIVER_STENCIL_SAMPLES of the finer axis.
struct RiverSection final
{
    /// Depth of the bed below the bank line, in metres; not clamped.
    float64 DepthMetres = 0;
    /// Half-width of the flat bed.
    float32 HalfWidthMetres = 0;
    /// Width of the bank beyond the half-width.
    float32 BankWidthMetres = 0;
    /// Reach in columns.
    uint32 RadiusXSamples = 0;
    /// Reach in rows.
    uint32 RadiusZSamples = 0;
    /// Whether the stencil limit narrowed the section.
    bool IsClamped = false;
};

/// Section of a channel that drains the given number of samples.
[[nodiscard]] inline RiverSection ComputeRiverSection(const TerrainFieldGrid& grid,
                                                      const TerrainRiverParameters& parameters,
                                                      uint32 accumulation) noexcept
{
    namespace math = foundation::math;
    const float64 area = GetCatchmentSquareMetres(grid, accumulation);
    RiverSection section;
    section.DepthMetres = static_cast<float64>(parameters.DepthCoefficientMetres) *
                          math::Pow(area, static_cast<float64>(parameters.DepthExponent));
    float64 halfWidth = static_cast<float64>(parameters.WidthCoefficientMetres) *
                        math::Pow(area, static_cast<float64>(parameters.WidthExponent));
    float64 bankWidth = section.DepthMetres / static_cast<float64>(parameters.BankSlope);
    const float64 spacingX = static_cast<float64>(grid.SpacingXMetres);
    const float64 spacingZ = static_cast<float64>(grid.SpacingZMetres);
    // The reach fits the stencil on the finer axis, so neither axis exceeds it.
    const float64 limit = static_cast<float64>(MAX_TERRAIN_RIVER_STENCIL_SAMPLES) * math::Min(spacingX, spacingZ);
    if (halfWidth + bankWidth > limit)
    {
        section.IsClamped = true;
        halfWidth = math::Min(halfWidth, limit);
        bankWidth = limit - halfWidth;
    }
    section.HalfWidthMetres = static_cast<float32>(halfWidth);
    section.BankWidthMetres = static_cast<float32>(bankWidth);
    const float64 reach = halfWidth + bankWidth;
    section.RadiusXSamples =
        math::Min(static_cast<uint32>(math::Ceil(reach / spacingX)), MAX_TERRAIN_RIVER_STENCIL_SAMPLES);
    section.RadiusZSamples =
        math::Min(static_cast<uint32>(math::Ceil(reach / spacingZ)), MAX_TERRAIN_RIVER_STENCIL_SAMPLES);
    return section;
}

/// Inclusive sample window a section reaches around its centre, clipped to the grid.
struct RiverWindow final
{
    uint32 FirstX = 0;
    uint32 LastX = 0;
    uint32 FirstZ = 0;
    uint32 LastZ = 0;
};

/// Window of a section centred on one sample.
[[nodiscard]] inline RiverWindow
GetRiverWindow(const TerrainFieldGrid& grid, const RiverSection& section, uint32 centre) noexcept
{
    namespace math = foundation::math;
    const uint32 x = centre % grid.Columns;
    const uint32 z = centre / grid.Columns;
    return
    {
        .FirstX = x - math::Min(x, section.RadiusXSamples),
        .LastX = math::Min(x + section.RadiusXSamples, grid.Columns - 1),
        .FirstZ = z - math::Min(z, section.RadiusZSamples),
        .LastZ = math::Min(z + section.RadiusZSamples, grid.Rows - 1),
    };
}

/// Horizontal metres between two samples.
[[nodiscard]] inline float32
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the distance is symmetric in both samples.
GetSampleDistanceMetres(const TerrainFieldGrid& grid, uint32 first, uint32 second) noexcept
{
    const int32 columns = static_cast<int32>(first % grid.Columns) - static_cast<int32>(second % grid.Columns);
    const int32 rows = static_cast<int32>(first / grid.Columns) - static_cast<int32>(second / grid.Columns);
    const float32 stepX = static_cast<float32>(columns) * grid.SpacingXMetres;
    const float32 stepZ = static_cast<float32>(rows) * grid.SpacingZMetres;
    return foundation::math::Sqrt(stepX * stepX + stepZ * stepZ);
}

/// Elevation a section allows at a distance from its centre: the bed inside the half-width, a smooth bank blending
/// to the original beyond it.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): a bed, a horizontal distance and an elevation are distinct.
[[nodiscard]] inline float32 ComputeRiverSectionTarget(const RiverSection& section,
                                                       float32 bedMetres,
                                                       float32 distanceMetres,
                                                       float32 originalMetres) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    if (distanceMetres <= section.HalfWidthMetres)
    {
        return bedMetres;
    }
    if (section.BankWidthMetres <= 0)
    {
        return originalMetres;
    }
    const float32 blend =
        foundation::math::SmoothStep01((distanceMetres - section.HalfWidthMetres) / section.BankWidthMetres);
    return foundation::math::Lerp(bedMetres, originalMetres, blend);
}
} // namespace ludus::content::terrain::internal
