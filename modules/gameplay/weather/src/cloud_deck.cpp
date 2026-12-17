#include <ludus/gameplay/weather/cloud_deck.h>

#include <ludus/foundation/math/scalar.hpp>

// Thanks to Mark G. Lawrence, The Relationship between Relative Humidity and the Dewpoint Temperature in Moist Air:
// A Simple Conversion and Applications, Bulletin of the American Meteorological Society 86(2), 2005, pp. 225-233,
// for the Magnus dew point with Alduchov and Eskridge's coefficients and the rule that the lifting condensation level
// lies about 125 m above the surface per kelvin of dew-point depression. https://doi.org/10.1175/BAMS-86-2-225
// Thanks to Oleg A. Alduchov and Robert E. Eskridge, Improved Magnus Form Approximation of Saturation Vapor Pressure,
// Journal of Applied Meteorology 35(4), 1996, pp. 601-609, for the coefficients.
// https://doi.org/10.1175/1520-0450(1996)035%3C0601:IMFAOS%3E2.0.CO;2
// Thanks to Graeme L. Stephens, Radiation Profiles in Extended Water Clouds. II: Parameterization Schemes, Journal of
// the Atmospheric Sciences 35(11), 1978, pp. 2123-2132, for the visible optical depth of water cloud,
// tau = 3 LWP / (2 rho_w r_e), applied here per metre to the deck's liquid water content. The droplet radius and the
// two liquid water contents are representative values chosen for Ludus, not a cited survey.
// https://doi.org/10.1175/1520-0469(1978)035%3C2123:RPIEWC%3E2.0.CO;2
namespace ludus::gameplay::weather
{
namespace
{
/// Magnus coefficients over water (Alduchov and Eskridge): dimensionless and degrees Celsius.
constexpr float64 MAGNUS_COEFFICIENT = 17.625;
constexpr float64 MAGNUS_OFFSET_CELSIUS = 243.04;
/// Factor of Stephens's optical depth for droplets whose extinction efficiency is 2.
constexpr float64 CLOUD_OPTICAL_DEPTH_FACTOR = 1.5;
} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): water content then droplet radius, as in Stephens's formula.
float64 ComputeCloudExtinctionPerMetre(float64 liquidWaterKilogramsPerCubicMetre,
                                       float64 effectiveRadiusMetres) noexcept
{
    return CLOUD_OPTICAL_DEPTH_FACTOR * liquidWaterKilogramsPerCubicMetre /
           (LIQUID_WATER_DENSITY_KILOGRAMS_PER_CUBIC_METRE * effectiveRadiusMetres);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): air temperature then humidity, as in the dew-point formula.
float64 ComputeDewPointCelsius(float64 temperatureCelsius, float64 relativeHumidity) noexcept
{
    const float64 humidity = foundation::math::Clamp(relativeHumidity, MINIMUM_CLOUD_RELATIVE_HUMIDITY, 1.0);
    const float64 gamma = foundation::math::Log(humidity) +
                          MAGNUS_COEFFICIENT * temperatureCelsius / (MAGNUS_OFFSET_CELSIUS + temperatureCelsius);
    const float64 dewPoint = MAGNUS_OFFSET_CELSIUS * gamma / (MAGNUS_COEFFICIENT - gamma);
    return foundation::math::Min(dewPoint, temperatureCelsius);
}

CloudDeck ResolveCloudDeck(const WeatherConditions& conditions) noexcept
{
    namespace math = foundation::math;
    if (math::IsFinite(conditions.TemperatureCelsius) == false ||
        math::IsFinite(conditions.RelativeHumidity) == false || math::IsFinite(conditions.CloudCoverage) == false ||
        math::IsFinite(conditions.CloudType) == false || math::IsFinite(conditions.CloudDensityScale) == false)
    {
        return
        {
            .BaseAboveReferenceMetres = 0,
            .ThicknessMetres = STRATIFORM_CLOUD_THICKNESS_METRES,
            .ExtinctionPerMetre =
                ComputeCloudExtinctionPerMetre(STRATIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE,
                                               CLOUD_DROPLET_EFFECTIVE_RADIUS_METRES),
        };
    }
    const float64 depression = conditions.TemperatureCelsius -
                               ComputeDewPointCelsius(conditions.TemperatureCelsius, conditions.RelativeHumidity);
    const float64 type = math::Clamp(conditions.CloudType, 0.0, 1.0);
    return
    {
        .BaseAboveReferenceMetres =
            math::Clamp(CLOUD_BASE_METRES_PER_KELVIN * depression, 0.0, MAXIMUM_CLOUD_BASE_METRES),
        .ThicknessMetres = STRATIFORM_CLOUD_THICKNESS_METRES +
                           type * (CUMULIFORM_CLOUD_THICKNESS_METRES - STRATIFORM_CLOUD_THICKNESS_METRES),
        .Coverage = math::Clamp(conditions.CloudCoverage, 0.0, 1.0),
        .Type = type,
        .DensityScale = math::Max(conditions.CloudDensityScale, 0.0),
        .ExtinctionPerMetre =
            ComputeCloudExtinctionPerMetre(math::Lerp(STRATIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE,
                                                      CUMULIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE,
                                                      type),
                                           CLOUD_DROPLET_EFFECTIVE_RADIUS_METRES),
    };
}

float64 ComputeCloudBaseAboveAnchorMetres(foundation::math::Vector3 anchorWorld,
                                          foundation::math::Vector3 upWorld,
                                          const CloudDeck& deck) noexcept
{
    namespace math = foundation::math;
    const math::Vector3d anchor{static_cast<float64>(anchorWorld.X),
                                static_cast<float64>(anchorWorld.Y),
                                static_cast<float64>(anchorWorld.Z)};
    const math::Vector3d up{static_cast<float64>(upWorld.X),
                            static_cast<float64>(upWorld.Y),
                            static_cast<float64>(upWorld.Z)};
    const float64 length = math::Length(up);
    const float64 reference = length > 0 ? math::Max(-math::Dot(anchor, up) / length, 0.0) : 0.0;
    return reference + deck.BaseAboveReferenceMetres;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): X then Z is the World axes' order.
void GetCloudDeckSamplePosition(const Climate& climate, float64& outXWorld, float64& outZWorld) noexcept
{
    const weather_format::WeatherBoundsWorld& domain = climate.GetHeader().DomainWorld;
    const bool isOriginInside =
        domain.MinimumX <= 0 && domain.MaximumX >= 0 && domain.MinimumZ <= 0 && domain.MaximumZ >= 0;
    if (isOriginInside == true)
    {
        outXWorld = 0;
        outZWorld = 0;
        return;
    }
    constexpr float64 CODES_PER_METRE = weather_format::LENGTH_CODES_PER_METRE;
    outXWorld = (static_cast<float64>(domain.MinimumX) + static_cast<float64>(domain.MaximumX)) / (2 * CODES_PER_METRE);
    outZWorld = (static_cast<float64>(domain.MinimumZ) + static_cast<float64>(domain.MaximumZ)) / (2 * CODES_PER_METRE);
}
} // namespace ludus::gameplay::weather
