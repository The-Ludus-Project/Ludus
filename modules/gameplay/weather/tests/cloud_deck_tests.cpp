// Cloud deck geometry resolved from weather conditions (Ludus::GameplayWeather cloud_deck.h).
#include <ludus/gameplay/weather/cloud_deck.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

namespace
{
using namespace ludus::gameplay::weather;
using ludus::foundation::float64;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): temperature then humidity, as ComputeDewPointCelsius.
WeatherConditions MakeConditions(float64 temperatureCelsius, float64 relativeHumidity)
{
    WeatherConditions conditions;
    conditions.TemperatureCelsius = temperatureCelsius;
    conditions.RelativeHumidity = relativeHumidity;
    conditions.CloudCoverage = 0.5;
    conditions.CloudType = 0.5;
    conditions.CloudDensityScale = 1;
    return conditions;
}
} // namespace

TEST_CASE("Dew point follows the Magnus formula and never exceeds the temperature", "[weather][clouds]")
{
    // Hand evaluation of Lawrence's eq. with A = 17.625 and B = 243.04 C at 20 C and 50 %:
    // gamma = ln 0.5 + 17.625 * 20 / 263.04 = 0.646953, Td = 243.04 * gamma / (17.625 - gamma) = 9.2611 C.
    constexpr float64 EXPECTED_DEW_POINT_CELSIUS = 9.2611;
    constexpr float64 DEW_POINT_TOLERANCE_CELSIUS = 0.0005;
    CHECK(ComputeDewPointCelsius(20, 0.5) ==
          Catch::Approx(EXPECTED_DEW_POINT_CELSIUS).margin(DEW_POINT_TOLERANCE_CELSIUS));
    CHECK(ComputeDewPointCelsius(-10, 1) == Catch::Approx(-10).margin(1e-12));
    CHECK(ComputeDewPointCelsius(30, 1) <= 30);
    // Humidity below the floor uses the floor instead of the logarithm of zero.
    CHECK(ComputeDewPointCelsius(20, 0) == ComputeDewPointCelsius(20, MINIMUM_CLOUD_RELATIVE_HUMIDITY));
}

TEST_CASE("Cloud deck base is the lifting condensation level above the reference height", "[weather][clouds]")
{
    const CloudDeck temperate = ResolveCloudDeck(MakeConditions(20, 0.5));
    CHECK(temperate.BaseAboveReferenceMetres ==
          Catch::Approx(CLOUD_BASE_METRES_PER_KELVIN * (20 - ComputeDewPointCelsius(20, 0.5))));
    constexpr float64 EXPECTED_TEMPERATE_BASE_METRES = 1342.4;
    constexpr float64 BASE_TOLERANCE_METRES = 0.1;
    CHECK(temperate.BaseAboveReferenceMetres ==
          Catch::Approx(EXPECTED_TEMPERATE_BASE_METRES).margin(BASE_TOLERANCE_METRES));

    // Saturated air puts the base at the reference; drier air raises it, up to the cap.
    constexpr float64 SATURATED_BASE_TOLERANCE_METRES = 1e-6;
    CHECK(ResolveCloudDeck(MakeConditions(5, 1)).BaseAboveReferenceMetres ==
          Catch::Approx(0).margin(SATURATED_BASE_TOLERANCE_METRES));
    CHECK(ResolveCloudDeck(MakeConditions(20, 0.8)).BaseAboveReferenceMetres < temperate.BaseAboveReferenceMetres);
    CHECK(ResolveCloudDeck(MakeConditions(40, 0)).BaseAboveReferenceMetres == MAXIMUM_CLOUD_BASE_METRES);
}

TEST_CASE("Cloud deck thickness follows the cloud type and the channels pass through clamped", "[weather][clouds]")
{
    WeatherConditions conditions = MakeConditions(10, 0.7);
    conditions.CloudType = 0;
    CHECK(ResolveCloudDeck(conditions).ThicknessMetres == STRATIFORM_CLOUD_THICKNESS_METRES);
    conditions.CloudType = 1;
    CHECK(ResolveCloudDeck(conditions).ThicknessMetres == CUMULIFORM_CLOUD_THICKNESS_METRES);
    conditions.CloudType = 0.5;
    const CloudDeck middle = ResolveCloudDeck(conditions);
    CHECK(middle.ThicknessMetres ==
          Catch::Approx((STRATIFORM_CLOUD_THICKNESS_METRES + CUMULIFORM_CLOUD_THICKNESS_METRES) / 2));
    CHECK(middle.Coverage == 0.5);
    CHECK(middle.Type == 0.5);
    CHECK(middle.DensityScale == 1);

    conditions.CloudCoverage = 2;
    conditions.CloudType = -1;
    conditions.CloudDensityScale = -3;
    const CloudDeck clamped = ResolveCloudDeck(conditions);
    CHECK(clamped.Coverage == 1);
    CHECK(clamped.Type == 0);
    CHECK(clamped.ThicknessMetres == STRATIFORM_CLOUD_THICKNESS_METRES);
    CHECK(clamped.DensityScale == 0);

    conditions.CloudCoverage = std::numeric_limits<float64>::quiet_NaN();
    const CloudDeck empty = ResolveCloudDeck(conditions);
    CHECK(empty.Coverage == 0);
    CHECK(empty.ThicknessMetres > 0);
    CHECK(empty.ExtinctionPerMetre > 0);
}

TEST_CASE("Cloud deck extinction follows the liquid water content of its type", "[weather][clouds]")
{
    // 3 LWC / (2 rho_w r_e) by hand: 1.5 * 0.00025 / (1000 * 0.00001) = 0.0375 per metre, and twice that for
    // the cumuliform water content.
    constexpr float64 STRATIFORM_EXTINCTION_PER_METRE = 0.0375;
    constexpr float64 CUMULIFORM_EXTINCTION_PER_METRE = 0.075;
    constexpr float64 EXTINCTION_TOLERANCE_PER_METRE = 1e-12;
    WeatherConditions conditions = MakeConditions(10, 0.7);
    conditions.CloudType = 0;
    CHECK(ResolveCloudDeck(conditions).ExtinctionPerMetre ==
          Catch::Approx(STRATIFORM_EXTINCTION_PER_METRE).margin(EXTINCTION_TOLERANCE_PER_METRE));
    conditions.CloudType = 1;
    CHECK(ResolveCloudDeck(conditions).ExtinctionPerMetre ==
          Catch::Approx(CUMULIFORM_EXTINCTION_PER_METRE).margin(EXTINCTION_TOLERANCE_PER_METRE));
    conditions.CloudType = 0.5;
    CHECK(ResolveCloudDeck(conditions).ExtinctionPerMetre ==
          Catch::Approx((STRATIFORM_EXTINCTION_PER_METRE + CUMULIFORM_EXTINCTION_PER_METRE) / 2)
              .margin(EXTINCTION_TOLERANCE_PER_METRE));
}

TEST_CASE("A full cloud deck hides the Sun's disk behind its own base radiance", "[weather][clouds]")
{
    // Regression: the deck once used an optical depth of four, so the Sun's disk, about 1.5e4 times its
    // illuminance per steradian, still outshone the cloud around it. Compare the disk's radiance after the
    // deck's direct transmittance at a vertical Sun with the slab's two-stream base radiance,
    // E / (2 pi (1 + (1 - g) tau)), for the renderer's default asymmetry g = 0.6 and solar radius 0.004675 rad.
    constexpr float64 SOLAR_RADIUS_RADIANS = 0.004675;
    constexpr float64 PHASE_ASYMMETRY = 0.6;
    constexpr float64 PI = 3.14159265358979323846;
    // The disk must be dimmer than a hundredth of the cloud beside it: invisible after display mapping.
    constexpr float64 VISIBLE_DISK_FRACTION = 0.01;
    const float64 diskSolidAngle = PI * SOLAR_RADIUS_RADIANS * SOLAR_RADIUS_RADIANS;
    for (const float64 type : {0.0, 0.5, 1.0})
    {
        WeatherConditions conditions = MakeConditions(10, 0.7);
        conditions.CloudType = type;
        const CloudDeck deck = ResolveCloudDeck(conditions);
        const float64 opticalDepth = deck.ExtinctionPerMetre * deck.ThicknessMetres;
        const float64 diskRadiance = std::exp(-opticalDepth) / diskSolidAngle;
        const float64 baseRadiance = 1 / (2 * PI * (1 + (1 - PHASE_ASYMMETRY) * opticalDepth));
        CAPTURE(type, opticalDepth, diskRadiance, baseRadiance);
        CHECK(diskRadiance < VISIBLE_DISK_FRACTION * baseRadiance);
    }
}
