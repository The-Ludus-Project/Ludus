#pragma once

// Terrain response shared by zone derivation and preset generation, so both read one temperature model.
//
// The lapse term follows the constant tropospheric lapse rate of ISO 2533:1975, "Standard Atmosphere", which the
// shipped profiles use as their default coefficient (-6.5 degrees Celsius per kilometre). We thank its authors.
// Exposure is a relative, static measure of incidence, not a radiation model; its coefficient is a profile input.

#include <ludus/content/procedural/climate/climate_generation.h>

namespace ludus::content::procedural
{
inline constexpr float64 METRES_PER_KILOMETRE = 1000;

/// Temperature change of a height in degrees Celsius.
[[nodiscard]] constexpr float64 ComputeHeightTemperature(const ClimateProfile& profile, float64 heightMetres) noexcept
{
    return profile.TemperaturePerKilometre * ((heightMetres - profile.ReferenceHeightMetres) / METRES_PER_KILOMETRE);
}

/// Temperature change of an exposure departure in degrees Celsius.
[[nodiscard]] constexpr float64 ComputeExposureTemperature(const ClimateProfile& profile,
                                                           float64 exposureDeparture) noexcept
{
    return profile.TemperaturePerExposure * exposureDeparture;
}
} // namespace ludus::content::procedural
