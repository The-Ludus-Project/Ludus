#pragma once

// Ranges of the values a suitability curve may hold in each authored unit; shared by validation and the schema-1
// upgrade.

#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
/// Slope angle of a vertical face, the largest slope_degrees value.
inline constexpr float64 BIOME_MAX_SLOPE_DEGREES = 90.0;
/// A full turn in degrees, the largest compass value in degrees.
inline constexpr float64 BIOME_FULL_TURN_DEGREES = 360.0;
/// Percent of a whole, the largest percent value.
inline constexpr float64 BIOME_WHOLE_PERCENT = 100.0;

/// Range of point values a curve unit admits.
struct ValueDomain final
{
    float64 Minimum = 0;
    float64 Maximum = 0;
    bool HasMinimum = false;
    bool HasMaximum = false;
};

[[nodiscard]] inline ValueDomain GetValueDomain(BiomeCurveUnits units) noexcept
{
    switch (units)
    {
        case BiomeCurveUnits::RiseOverRun:
        case BiomeCurveUnits::MillimetresPerHour:
            return { .Minimum = 0, .Maximum = 0, .HasMinimum = true, .HasMaximum = false };
        case BiomeCurveUnits::SlopeDegrees:
            return { .Minimum = 0, .Maximum = BIOME_MAX_SLOPE_DEGREES, .HasMinimum = true, .HasMaximum = true };
        case BiomeCurveUnits::RadiansClockwiseFromNorth:
            return { .Minimum = 0, .Maximum = 2 * foundation::math::kPi, .HasMinimum = true, .HasMaximum = true };
        case BiomeCurveUnits::DegreesClockwiseFromNorth:
            return { .Minimum = 0, .Maximum = BIOME_FULL_TURN_DEGREES, .HasMinimum = true, .HasMaximum = true };
        case BiomeCurveUnits::UnitFraction:
            return { .Minimum = 0, .Maximum = 1, .HasMinimum = true, .HasMaximum = true };
        case BiomeCurveUnits::Percent:
            return { .Minimum = 0, .Maximum = BIOME_WHOLE_PERCENT, .HasMinimum = true, .HasMaximum = true };
        case BiomeCurveUnits::SampleCount:
            return { .Minimum = 1, .Maximum = 0, .HasMinimum = true, .HasMaximum = false };
        default:
            return {};
    }
}

[[nodiscard]] inline bool IsInDomain(const ValueDomain& domain, float64 value) noexcept
{
    return (domain.HasMinimum == false || value >= domain.Minimum) &&
           (domain.HasMaximum == false || value <= domain.Maximum);
}

[[nodiscard]] inline float64 ClampToDomain(const ValueDomain& domain, float64 value) noexcept
{
    float64 clamped =
        foundation::math::IsFinite(value) == true ? value : (domain.HasMinimum == true ? domain.Minimum : 0.0);
    if (domain.HasMinimum == true && clamped < domain.Minimum)
    {
        clamped = domain.Minimum;
    }
    if (domain.HasMaximum == true && clamped > domain.Maximum)
    {
        clamped = domain.Maximum;
    }
    return clamped;
}

} // namespace ludus::content::procedural
