#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>

/// @file
/// Cloud deck geometry resolved from presentation weather conditions (Ludus::GameplayWeather).
///
/// A World climate states temperature, humidity and cloud channels; it does not state where the cloud sits. This
/// header derives the deck's base, thickness and extinction from those channels so every consumer (the Editor viewport,
/// Play and SDK apps) draws the same layer. It is presentation only: gameplay compares weather codes, never these
/// heights. See the "Weather-driven cloud layer" section of docs/architecture/world-environment.md.
namespace ludus::gameplay::weather
{
/// Cloud layer inputs in natural units, in the order a renderer's weather-driven cloud layer takes them.
struct CloudDeck final
{
    /// Height of the deck's flat base above the climate's reference height, in metres. Finite, in
    /// [0, MAXIMUM_CLOUD_BASE_METRES].
    float64 BaseAboveReferenceMetres = 0;
    /// Distance from the base to the top, in metres. Finite and positive.
    float64 ThicknessMetres = 0;
    /// Fraction of the sky covered by cloud, in [0, 1].
    float64 Coverage = 0;
    /// Stratiform (0) to cumuliform (1).
    float64 Type = 0;
    /// Dimensionless multiplier of ExtinctionPerMetre, finite and nonnegative.
    float64 DensityScale = 0;
    /// Extinction of the deck's cloud at unit density, in inverse metres: finite and positive, from
    /// ComputeCloudExtinctionPerMetre with the type's liquid water content.
    float64 ExtinctionPerMetre = 0;

    /// Decks compare equal field by field.
    [[nodiscard]] friend constexpr bool operator==(const CloudDeck&, const CloudDeck&) noexcept = default;
};

/// Metres of lifting condensation level per kelvin of dew-point depression (Lawrence 2005; see cloud_deck.cpp).
inline constexpr float64 CLOUD_BASE_METRES_PER_KELVIN = 125;
/// Highest resolved cloud base above the reference, in metres. Drier air yields this cap instead of a deck in the
/// stratosphere.
inline constexpr float64 MAXIMUM_CLOUD_BASE_METRES = 8000;
/// Deck thickness of stratiform cloud (Type 0), in metres: a stratocumulus sheet.
inline constexpr float64 STRATIFORM_CLOUD_THICKNESS_METRES = 800;
/// Deck thickness of cumuliform cloud (Type 1), in metres: moderate cumulus congestus.
inline constexpr float64 CUMULIFORM_CLOUD_THICKNESS_METRES = 2400;
/// Liquid water content of stratiform cloud (Type 0), in kilograms per cubic metre: a stratocumulus sheet.
inline constexpr float64 STRATIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE = 0.00025;
/// Liquid water content of cumuliform cloud (Type 1), in kilograms per cubic metre: the core of a cumulus.
inline constexpr float64 CUMULIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE = 0.0005;
/// Effective radius of cloud droplets of either type, in metres.
inline constexpr float64 CLOUD_DROPLET_EFFECTIVE_RADIUS_METRES = 0.00001;
/// Density of liquid water, in kilograms per cubic metre.
inline constexpr float64 LIQUID_WATER_DENSITY_KILOGRAMS_PER_CUBIC_METRE = 1000;
/// Smallest relative humidity used for the dew point. Drier air is treated as this dry, which already places the
/// base at MAXIMUM_CLOUD_BASE_METRES.
inline constexpr float64 MINIMUM_CLOUD_RELATIVE_HUMIDITY = 0.01;

/// Dew point of air at a temperature and relative humidity, from the Magnus formula with Alduchov and Eskridge's
/// coefficients over water.
/// @param temperatureCelsius Air temperature in degrees Celsius; finite.
/// @param relativeHumidity Fraction in [0, 1]; values below MINIMUM_CLOUD_RELATIVE_HUMIDITY use that minimum.
/// @return Dew point in degrees Celsius, at most temperatureCelsius.
[[nodiscard]] float64 ComputeDewPointCelsius(float64 temperatureCelsius, float64 relativeHumidity) noexcept;

/// Visible extinction of water cloud: 3 LWC / (2 rho_w r_e), the per-metre form of Stephens's optical depth for
/// droplets much larger than the wavelength (extinction efficiency 2).
/// @param liquidWaterKilogramsPerCubicMetre Liquid water content; finite and nonnegative.
/// @param effectiveRadiusMetres Droplet effective radius; finite and positive.
/// @return Extinction in inverse metres. A stratiform deck (0.25 g/m^3, 10 um) gives 0.0375, an optical depth of 30
/// through STRATIFORM_CLOUD_THICKNESS_METRES, which hides the Sun's disk.
[[nodiscard]] float64 ComputeCloudExtinctionPerMetre(float64 liquidWaterKilogramsPerCubicMetre,
                                                     float64 effectiveRadiusMetres) noexcept;

/// Resolve the cloud deck for weather conditions sampled at the climate's reference height. The base is the
/// lifting condensation level 125 m per kelvin of dew-point depression above that height, clamped to
/// [0, MAXIMUM_CLOUD_BASE_METRES]; saturated air puts the base at the reference. The thickness grows linearly with
/// CloudType from STRATIFORM_CLOUD_THICKNESS_METRES to CUMULIFORM_CLOUD_THICKNESS_METRES, and so does the liquid water
/// content whose extinction (ComputeCloudExtinctionPerMetre) the deck carries. Coverage, type and density pass
/// through, clamped to their ranges.
/// @param conditions Conditions from ConvertWeatherChannels; nonfinite channels resolve to an empty deck.
[[nodiscard]] CloudDeck ResolveCloudDeck(const WeatherConditions& conditions) noexcept;

/// Height of a deck's base above an atmosphere's tangent plane, in metres: the World origin's height over the plane
/// through anchorWorld normal to upWorld (the climate's reference height), plus the deck's base above that
/// reference. A World origin below the plane counts as height zero, so the result is never negative.
/// @param anchorWorld Finite surface anchor in World metres, such as a renderer's Atmosphere anchor.
/// @param upWorld Finite anchor up; normalized here. A zero vector makes the reference height zero.
/// @param deck Deck from ResolveCloudDeck.
[[nodiscard]] float64 ComputeCloudBaseAboveAnchorMetres(foundation::math::Vector3 anchorWorld,
                                                        foundation::math::Vector3 upWorld,
                                                        const CloudDeck& deck) noexcept;

/// World XZ position, in metres, where a single cloud layer takes its weather: the World origin when the climate's
/// domain contains it, otherwise the domain's centre. Every consumer samples the same point, so the Editor and Play
/// resolve the same deck at the same tick.
/// @param climate Loaded, nonempty climate.
/// @param outXWorld World X in metres.
/// @param outZWorld World Z in metres.
void GetCloudDeckSamplePosition(const Climate& climate, float64& outXWorld, float64& outZWorld) noexcept;
} // namespace ludus::gameplay::weather
