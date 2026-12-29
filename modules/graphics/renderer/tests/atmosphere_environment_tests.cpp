// CPU reference sky: the raster's clear-sky tables evaluated on the CPU (atmosphere_environment.cpp)
// against independent quadrature, analytic optical depth, and the public resolution contract.

#include "../shaders/renderer_atmosphere_layout.h"
#include "../src/internal/atmosphere_sky_tables.h"
#include "../src/internal/render_graph_atmosphere.h"
#include "earth_sky_quadrature.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <limits>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;

namespace
{
constexpr usize CHANNEL_COUNT = 3;
constexpr float64 METRES_PER_KILOMETRE = 1000;

float64 GetChannel(math::Vector3d value, usize channel)
{
    return channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z);
}

float32 GetChannel(math::Vector3 value, usize channel)
{
    return channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z);
}

renderer::AtmosphereDescription MakeAtmosphere(math::Vector3 directionToSunWorld)
{
    constexpr float32 SOLAR_ILLUMINANCE = 3;
    renderer::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.ShouldLightScene = true;
    atmosphere.DirectionToSunWorld = directionToSunWorld;
    atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    return atmosphere;
}
} // namespace

TEST_CASE("CPU reference sky matches independent single-scattering quadrature", "[atmosphere]")
{
    // The configurations of the GPU clear-sky pixel test, which checks the raster tables against the same quadrature.
    const float64 altitudeMetres = GENERATE(0.0, 2000.0);
    const float64 solarElevation = GENERATE(1.0, 0.10, -0.04);
    const float64 heightKilometres = altitudeMetres / METRES_PER_KILOMETRE;
    renderer::internal::AtmosphereSkyTables tables;
    REQUIRE(tables.TryBuild(heightKilometres, solarElevation, false) == true);
    const math::Vector3d upWorld{0, 1, 0};
    const math::Vector3d sunWorld{std::sqrt(1 - solarElevation * solarElevation), solarElevation, 0};
    constexpr float64 OBLIQUE_SINE = 0.5;
    const float64 obliqueCosine = std::sqrt(1 - OBLIQUE_SINE * OBLIQUE_SINE);
    for (const math::Vector3d directionWorld : {math::Vector3d{0, 0, -1},
                                                math::Vector3d{0, OBLIQUE_SINE, -obliqueCosine},
                                                math::Vector3d{-obliqueCosine, OBLIQUE_SINE, 0},
                                                math::Vector3d{0, 1, 0}})
    {
        const math::Vector3d actual = tables.SampleSky(directionWorld, upWorld, sunWorld);
        for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            const float64 expected = IntegrateEarthSky(heightKilometres, directionWorld, sunWorld, channel).Radiance;
            INFO("altitude " << altitudeMetres << " solar elevation " << solarElevation << " direction "
                             << directionWorld.X << ", " << directionWorld.Y << ", " << directionWorld.Z << " channel "
                             << channel);
            // Table parameterization, bilinear lookup and the 80-step ray march, as for the GPU tables.
            constexpr float64 RELATIVE_TOLERANCE = 0.08;
            constexpr float64 ABSOLUTE_TOLERANCE = 1e-6;
            CHECK(std::abs(GetChannel(actual, channel) - expected) <=
                  ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected);
        }
    }
}

TEST_CASE("CPU reference sky's multiple scattering matches independent higher orders", "[atmosphere]")
{
    renderer::internal::AtmosphereSkyTables single;
    renderer::internal::AtmosphereSkyTables multiple;
    REQUIRE(single.TryBuild(0, 1, false) == true);
    REQUIRE(multiple.TryBuild(0, 1, true) == true);
    const math::Vector3d horizontalWorld{0, 0, -1};
    const math::Vector3d upWorld{0, 1, 0};
    const float64 higherOrders =
        multiple.SampleSky(horizontalWorld, upWorld, upWorld).Z - single.SampleSky(horizontalWorld, upWorld, upWorld).Z;
    const float64 expected = IntegrateEarthBlueHigherOrders();
    CAPTURE(higherOrders, expected);
    CHECK(higherOrders > 0);
    // Hillaire's isotropic local closure, with the GPU pixel test's tolerance.
    constexpr float64 RELATIVE_TOLERANCE = 0.20;
    CHECK(std::abs(higherOrders - expected) <= RELATIVE_TOLERANCE * expected);
}

TEST_CASE("CPU reference Sun transmittance matches analytic zenith optical depth", "[atmosphere]")
{
    renderer::internal::AtmosphereSkyTables tables;
    REQUIRE(tables.TryBuild(0, 1, true) == true);
    const math::Vector3d transmittance = tables.SampleTransmittance(0, 1);
    constexpr StaticArray<float64, CHANNEL_COUNT> RAYLEIGH{{LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_RED,
                                                            LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_GREEN,
                                                            LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_BLUE}};
    constexpr StaticArray<float64, CHANNEL_COUNT> OZONE{{LUDUS_ATMOSPHERE_OZONE_ABSORPTION_RED,
                                                         LUDUS_ATMOSPHERE_OZONE_ABSORPTION_GREEN,
                                                         LUDUS_ATMOSPHERE_OZONE_ABSORPTION_BLUE}};
    constexpr float64 TOP = LUDUS_ATMOSPHERE_HEIGHT_KILOMETRES;
    constexpr float64 RAYLEIGH_HEIGHT = LUDUS_ATMOSPHERE_RAYLEIGH_SCALE_HEIGHT_KILOMETRES;
    constexpr float64 AEROSOL_HEIGHT = LUDUS_ATMOSPHERE_AEROSOL_SCALE_HEIGHT_KILOMETRES;
    // The ozone tent has unit peak and a base of twice its half width, so its area is the half width.
    constexpr float64 OZONE_COLUMN = LUDUS_ATMOSPHERE_OZONE_HALF_WIDTH_KILOMETRES;
    for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
    {
        const float64 depth =
            RAYLEIGH[channel] * RAYLEIGH_HEIGHT * (1 - std::exp(-TOP / RAYLEIGH_HEIGHT)) +
            LUDUS_ATMOSPHERE_AEROSOL_EXTINCTION * AEROSOL_HEIGHT * (1 - std::exp(-TOP / AEROSOL_HEIGHT)) +
            OZONE[channel] * OZONE_COLUMN;
        CAPTURE(channel, GetChannel(transmittance, channel), std::exp(-depth));
        constexpr float64 RELATIVE_TOLERANCE = 0.002;
        CHECK(std::abs(GetChannel(transmittance, channel) - std::exp(-depth)) <= RELATIVE_TOLERANCE * std::exp(-depth));
    }
}

TEST_CASE("Atmosphere environment resolution rejects inputs and preserves outputs", "[atmosphere]")
{
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = WIDTH / 2;
    constexpr usize PIXEL_COUNT = static_cast<usize>(WIDTH) * HEIGHT;
    constexpr float32 SENTINEL = -7;
    StaticArray<math::Vector4, PIXEL_COUNT> pixels{};
    for (math::Vector4& pixel : pixels)
    {
        pixel = {SENTINEL, SENTINEL, SENTINEL, SENTINEL};
    }
    math::Vector3 sun{SENTINEL, SENTINEL, SENTINEL};
    const renderer::AtmosphereDescription valid = MakeAtmosphere({0, 1, 0});
    const auto resolve =
        [&](const renderer::AtmosphereDescription& atmosphere, math::Vector3 eyeWorld, uint32 width, usize count) {
            return renderer::ResolveAtmosphereEnvironment(atmosphere,
                                                          eyeWorld,
                                                          width,
                                                          HEIGHT,
                                                          {pixels.GetData(), count},
                                                          sun);
        };
    using Status = renderer::AtmosphereEnvironmentStatus;
    renderer::AtmosphereDescription disabled = valid;
    disabled.IsEnabled = false;
    CHECK(resolve(disabled, {}, WIDTH, PIXEL_COUNT) == Status::NotLit);
    renderer::AtmosphereDescription unlit = valid;
    unlit.ShouldLightScene = false;
    CHECK(resolve(unlit, {}, WIDTH, PIXEL_COUNT) == Status::NotLit);
    // The raster applies no atmosphere surface lighting below the ground or above the shell.
    constexpr float32 BELOW_GROUND_METRES = -1;
    CHECK(resolve(valid, {0, BELOW_GROUND_METRES, 0}, WIDTH, PIXEL_COUNT) == Status::NotLit);
    constexpr float32 ORBIT_METRES = 200'000;
    CHECK(resolve(valid, {0, ORBIT_METRES, 0}, WIDTH, PIXEL_COUNT) == Status::NotLit);
    CHECK(resolve(valid, {}, 0, 0) == Status::InvalidDescription);
    CHECK(resolve(valid, {}, WIDTH, PIXEL_COUNT - 1) == Status::InvalidDescription);
    CHECK(resolve(valid, {}, renderer::MAX_ATMOSPHERE_ENVIRONMENT_SIDE + 1, PIXEL_COUNT) == Status::InvalidDescription);
    renderer::AtmosphereDescription noUp = valid;
    noUp.SurfaceUpWorld = {};
    CHECK(resolve(noUp, {}, WIDTH, PIXEL_COUNT) == Status::InvalidDescription);
    renderer::AtmosphereDescription noSun = valid;
    noSun.DirectionToSunWorld = {};
    CHECK(resolve(noSun, {}, WIDTH, PIXEL_COUNT) == Status::InvalidDescription);
    renderer::AtmosphereDescription negative = valid;
    negative.SolarIlluminance.Y = -1;
    CHECK(resolve(negative, {}, WIDTH, PIXEL_COUNT) == Status::InvalidDescription);
    for (const math::Vector4& pixel : pixels)
    {
        CHECK(pixel.X == SENTINEL);
        CHECK(pixel.W == SENTINEL);
    }
    CHECK(sun.X == SENTINEL);
}

TEST_CASE("Atmosphere environment holds the observer's sky and transmitted Sun", "[atmosphere]")
{
    constexpr uint32 WIDTH = 32;
    constexpr uint32 HEIGHT = WIDTH / 2;
    StaticArray<math::Vector4, static_cast<usize>(WIDTH) * HEIGHT> pixels{};
    // The Sun is thirty degrees up toward +X; the image's longitude zero faces it.
    constexpr float32 SOLAR_SINE = 0.5F;
    const float32 solarCosine = std::sqrt(1 - SOLAR_SINE * SOLAR_SINE);
    const renderer::AtmosphereDescription atmosphere = MakeAtmosphere({solarCosine, SOLAR_SINE, 0});
    math::Vector3 sun{};
    REQUIRE(renderer::ResolveAtmosphereEnvironment(atmosphere,
                                                   {},
                                                   WIDTH,
                                                   HEIGHT,
                                                   {pixels.GetData(), pixels.GetSize()},
                                                   sun) == renderer::AtmosphereEnvironmentStatus::Ready);
    for (const math::Vector4& pixel : pixels)
    {
        REQUIRE(math::IsFinite(pixel) == true);
        CHECK(pixel.X >= 0);
        CHECK(pixel.Y >= 0);
        CHECK(pixel.Z >= 0);
        CHECK(pixel.W == 1);
    }
    renderer::internal::AtmosphereSkyTables tables;
    REQUIRE(tables.TryBuild(0, static_cast<float64>(SOLAR_SINE), true) == true);
    const math::Vector3d transmittance = tables.SampleTransmittance(0, static_cast<float64>(SOLAR_SINE));
    for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
    {
        const float64 expected =
            static_cast<float64>(GetChannel(atmosphere.SolarIlluminance, channel)) * GetChannel(transmittance, channel);
        constexpr float64 RELATIVE_TOLERANCE = 1e-5;
        CHECK(std::abs(static_cast<float64>(GetChannel(sun, channel)) - expected) <= RELATIVE_TOLERANCE * expected);
    }
    // Red is attenuated least along the slant path.
    CHECK(sun.X > sun.Z);
    // The sky is symmetric about the Sun's vertical plane, the XY plane: longitude u mirrors to 1 - u.
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const math::Vector4 pixel = pixels[static_cast<usize>(y) * WIDTH + x];
            const math::Vector4 mirror = pixels[static_cast<usize>(y) * WIDTH + (WIDTH - 1 - x)];
            constexpr float32 MIRROR_TOLERANCE = 1e-4F;
            CHECK(math::Abs(pixel.Z - mirror.Z) <= MIRROR_TOLERANCE * math::Max(pixel.Z, mirror.Z));
        }
    }
    // Aerosol forward scattering brightens the sky toward the Sun at its elevation.
    constexpr uint32 SUN_ROW = HEIGHT / 3;
    CHECK(pixels[static_cast<usize>(SUN_ROW) * WIDTH].X > pixels[static_cast<usize>(SUN_ROW) * WIDTH + WIDTH / 2].X);
    // Clear daylight is blue overhead.
    CHECK(pixels[0].Z > pixels[0].X);

    // Twilight: the Sun is below the horizon and supplies no direct light, while the sky still scatters.
    constexpr float32 TWILIGHT_SINE = -0.05F;
    const renderer::AtmosphereDescription twilight =
        MakeAtmosphere({std::sqrt(1 - TWILIGHT_SINE * TWILIGHT_SINE), TWILIGHT_SINE, 0});
    REQUIRE(renderer::ResolveAtmosphereEnvironment(twilight,
                                                   {},
                                                   WIDTH,
                                                   HEIGHT,
                                                   {pixels.GetData(), pixels.GetSize()},
                                                   sun) == renderer::AtmosphereEnvironmentStatus::Ready);
    CHECK(sun == math::Vector3{});
    CHECK(pixels[0].Z > 0);
}

TEST_CASE("Atmosphere Moon arrives through the same air as the Sun", "[atmosphere]")
{
    // The Sun is up at thirty degrees; the Moon, a second light, shares that elevation on the other side.
    constexpr float32 ELEVATION_SINE = 0.5F;
    const float32 elevationCosine = std::sqrt(1 - ELEVATION_SINE * ELEVATION_SINE);
    renderer::AtmosphereDescription atmosphere = MakeAtmosphere({elevationCosine, ELEVATION_SINE, 0});
    atmosphere.SunSourceId = 1;
    atmosphere.MoonSourceId = 2;
    atmosphere.Celestial.DirectionToMoonWorld = {-elevationCosine, ELEVATION_SINE, 0};
    atmosphere.LunarIlluminance = atmosphere.SolarIlluminance;
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = WIDTH / 2;
    StaticArray<math::Vector4, static_cast<usize>(WIDTH) * HEIGHT> pixels{};
    math::Vector3 sun{};
    REQUIRE(renderer::ResolveAtmosphereEnvironment(atmosphere,
                                                   {},
                                                   WIDTH,
                                                   HEIGHT,
                                                   {pixels.GetData(), pixels.GetSize()},
                                                   sun) == renderer::AtmosphereEnvironmentStatus::Ready);
    math::Vector3 moon{};
    REQUIRE(renderer::ResolveAtmosphereMoonIlluminance(atmosphere, {}, moon) ==
            renderer::AtmosphereEnvironmentStatus::Ready);
    // Equal illuminance at equal elevation is transmitted identically: the Moon reads the Sun's table.
    CHECK(moon == sun);
    CHECK(moon.X < atmosphere.LunarIlluminance.X);

    // Below the horizon the Moon supplies no direct light.
    atmosphere.Celestial.DirectionToMoonWorld = {elevationCosine, -ELEVATION_SINE, 0};
    REQUIRE(renderer::ResolveAtmosphereMoonIlluminance(atmosphere, {}, moon) ==
            renderer::AtmosphereEnvironmentStatus::Ready);
    CHECK(moon == math::Vector3{});

    // Without a Moon, or with invalid Moon fields, the output is preserved.
    const math::Vector3 sentinel{-1, -1, -1};
    moon = sentinel;
    renderer::AtmosphereDescription moonless = atmosphere;
    moonless.MoonSourceId = 0;
    CHECK(renderer::ResolveAtmosphereMoonIlluminance(moonless, {}, moon) ==
          renderer::AtmosphereEnvironmentStatus::NotLit);
    renderer::AtmosphereDescription shared = atmosphere;
    shared.MoonSourceId = shared.SunSourceId;
    CHECK(renderer::ResolveAtmosphereMoonIlluminance(shared, {}, moon) ==
          renderer::AtmosphereEnvironmentStatus::InvalidDescription);
    renderer::AtmosphereDescription undirected = atmosphere;
    undirected.Celestial.DirectionToMoonWorld = {};
    CHECK(renderer::ResolveAtmosphereMoonIlluminance(undirected, {}, moon) ==
          renderer::AtmosphereEnvironmentStatus::InvalidDescription);
    renderer::AtmosphereDescription negative = atmosphere;
    negative.LunarIlluminance.Y = -1;
    CHECK(renderer::ResolveAtmosphereMoonIlluminance(negative, {}, moon) ==
          renderer::AtmosphereEnvironmentStatus::InvalidDescription);
    CHECK(moon == sentinel);
}

TEST_CASE("Atmosphere meter matches an independent integral of the resolved sky", "[atmosphere]")
{
    // The resolved latitude/longitude sky with +Y up, integrated by its texels' cosine-weighted solid angles.
    constexpr uint32 WIDTH = 256;
    constexpr uint32 HEIGHT = WIDTH / 2;
    Array<math::Vector4> pixels;
    REQUIRE(pixels.TryResize(static_cast<usize>(WIDTH) * HEIGHT) == true);
    const float32 solarSine = GENERATE(1.0F, 0.5F, 0.1F, -0.05F);
    const renderer::AtmosphereDescription atmosphere =
        MakeAtmosphere({std::sqrt(1 - solarSine * solarSine), solarSine, 0});
    math::Vector3 sun{};
    REQUIRE(renderer::ResolveAtmosphereEnvironment(atmosphere,
                                                   {},
                                                   WIDTH,
                                                   HEIGHT,
                                                   {pixels.GetData(), pixels.GetSize()},
                                                   sun) == renderer::AtmosphereEnvironmentStatus::Ready);
    const float64 texelAngle = math::kPi / HEIGHT;
    math::Vector3d expected{};
    for (uint32 y = 0; y < HEIGHT / 2; ++y)
    {
        const float64 polar = (static_cast<float64>(y) + 0.5) * texelAngle;
        const float64 weight = std::cos(polar) * std::sin(polar) * texelAngle * (2 * math::kPi / WIDTH);
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const math::Vector4 pixel = pixels[static_cast<usize>(y) * WIDTH + x];
            expected = expected + math::Vector3d{static_cast<float64>(pixel.X),
                                                 static_cast<float64>(pixel.Y),
                                                 static_cast<float64>(pixel.Z)} *
                                      weight;
        }
    }
    const float64 sunCosine = math::Max(static_cast<float64>(solarSine), 0.0);
    expected = expected +
               math::Vector3d{static_cast<float64>(sun.X), static_cast<float64>(sun.Y), static_cast<float64>(sun.Z)} *
                   sunCosine;
    const float64 expectedLux = 0.2126 * expected.X + 0.7152 * expected.Y + 0.0722 * expected.Z;
    float64 actualLux = -1;
    REQUIRE(renderer::MeterAtmosphereIlluminance(atmosphere, actualLux) ==
            renderer::AtmosphereEnvironmentStatus::Ready);
    INFO("solar sine " << solarSine << " expected " << expectedLux << " actual " << actualLux);
    // Both are midpoint rules over the same tables; they differ in where they sample the horizon band.
    constexpr float64 RELATIVE_TOLERANCE = 0.03;
    CHECK(std::abs(actualLux - expectedLux) <= RELATIVE_TOLERANCE * expectedLux);
}

TEST_CASE("Atmosphere meter reads daylight, darkness and invalid inputs", "[atmosphere]")
{
    constexpr float32 EARTH_SUN_LUX = 133'800;
    constexpr float64 WIDE_EARTH_SUN_LUX = static_cast<float64>(EARTH_SUN_LUX);
    renderer::AtmosphereDescription noon = MakeAtmosphere({0, 1, 0});
    noon.SolarIlluminance = {EARTH_SUN_LUX, EARTH_SUN_LUX, EARTH_SUN_LUX};
    float64 noonLux = 0;
    REQUIRE(renderer::MeterAtmosphereIlluminance(noon, noonLux) == renderer::AtmosphereEnvironmentStatus::Ready);
    renderer::internal::AtmosphereSkyTables tables;
    REQUIRE(tables.TryBuild(0, 1, true) == true);
    const math::Vector3d transmittance = tables.SampleTransmittance(0, 1);
    const float64 directLux =
        WIDE_EARTH_SUN_LUX * (0.2126 * transmittance.X + 0.7152 * transmittance.Y + 0.0722 * transmittance.Z);
    INFO("noon " << noonLux << " direct " << directLux);
    // The clear sky adds diffuse light to the transmitted Sun: global horizontal illuminance at a zenith Sun is
    // on the order of 100 klx, so the meter reads about EV100 15.
    CHECK(noonLux > directLux);
    CHECK(noonLux < WIDE_EARTH_SUN_LUX);
    CHECK(renderer::ComputeIncidentExposureValue100(noonLux) > 14);
    CHECK(renderer::ComputeIncidentExposureValue100(noonLux) < 16);

    // Far below the horizon the clear sky delivers nothing, so the natural night sky sets the exposure.
    constexpr float32 NIGHT_SINE = -0.5F;
    renderer::AtmosphereDescription night = MakeAtmosphere({std::sqrt(1 - NIGHT_SINE * NIGHT_SINE), NIGHT_SINE, 0});
    night.SolarIlluminance = noon.SolarIlluminance;
    float64 nightLux = -1;
    REQUIRE(renderer::MeterAtmosphereIlluminance(night, nightLux) == renderer::AtmosphereEnvironmentStatus::Ready);
    CHECK(nightLux >= 0);
    CHECK(nightLux < renderer::NATURAL_NIGHT_SKY_ILLUMINANCE_LUX);

    // The displayed sky without multiple scattering is still metered.
    renderer::AtmosphereDescription unlit = noon;
    unlit.ShouldLightScene = false;
    float64 unlitLux = 0;
    REQUIRE(renderer::MeterAtmosphereIlluminance(unlit, unlitLux) == renderer::AtmosphereEnvironmentStatus::Ready);
    CHECK(unlitLux > directLux);
    CHECK(unlitLux < noonLux);

    constexpr float64 SENTINEL = 7;
    float64 preserved = SENTINEL;
    renderer::AtmosphereDescription disabled = noon;
    disabled.IsEnabled = false;
    CHECK(renderer::MeterAtmosphereIlluminance(disabled, preserved) == renderer::AtmosphereEnvironmentStatus::NotLit);
    renderer::AtmosphereDescription invalid = noon;
    invalid.DirectionToSunWorld = {};
    CHECK(renderer::MeterAtmosphereIlluminance(invalid, preserved) ==
          renderer::AtmosphereEnvironmentStatus::InvalidDescription);
    invalid = noon;
    invalid.SolarIlluminance = {-1, 0, 0};
    CHECK(renderer::MeterAtmosphereIlluminance(invalid, preserved) ==
          renderer::AtmosphereEnvironmentStatus::InvalidDescription);
    invalid = noon;
    invalid.SurfaceUpWorld = {};
    CHECK(renderer::MeterAtmosphereIlluminance(invalid, preserved) ==
          renderer::AtmosphereEnvironmentStatus::InvalidDescription);
    CHECK(preserved == SENTINEL);
}

TEST_CASE("Fog packing tracks the eye and rejects invalid boxes without replacing a clear deck", "[atmosphere][fog]")
{
    renderer::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.Fog =
    {
        .HeightExtinctionPerMetre = 0.01F,
        .LocalExtinctionPerMetre = 0.2F,
        .Volume = {{10, 2, 3}, {5, 1, 2}},
        .Shelter = {{8, 2, 6}, {1, 1, 1}},
        .LightPositionWorld = {10, 1, 0},
        .LightIntensity = {1, 2, 3},
        .LightRangeMetres = 10,
    };
    renderer::ViewDescription camera;
    camera.CameraPosition = {8, 1, 4};
    renderer::internal::CloudLayerUniform uniform;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.FogCenterWorld == math::Vector4{2, 1, -1, 0});
    CHECK(uniform.ShelterCenterWorld == math::Vector4{0, 1, 2, 0});
    CHECK(uniform.FogLightWorld == math::Vector4{2, 0, -4, 10});
    atmosphere.Clouds.IsEnabled = true;
    atmosphere.Clouds.Weather.IsEnabled = true;
    atmosphere.Clouds.Weather.Coverage = 0;
    camera.CameraPosition.Z = 0;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.AxisXWorld.W == 0);
    CHECK(uniform.FogCenterWorld.Z == 3);
    CHECK(uniform.FogMedium.Z == 0.2F);
    const auto reject = [&](renderer::FogDescription invalid) {
        renderer::AtmosphereDescription candidate = atmosphere;
        candidate.Fog = invalid;
        renderer::internal::CloudLayerUniform previous = uniform;
        REQUIRE(renderer::internal::TryPackCloudLayer(candidate, camera, previous) == false);
        CHECK(previous.FogMedium == uniform.FogMedium);
        CHECK(previous.FogCenterWorld == uniform.FogCenterWorld);
    };
    renderer::FogDescription invalid = atmosphere.Fog;
    invalid.Volume.HalfSizeWorld.Y = 0;
    reject(invalid);
    invalid = atmosphere.Fog;
    invalid.ScaleHeightMetres = 0;
    reject(invalid);
    invalid = atmosphere.Fog;
    invalid.Albedo = 2;
    reject(invalid);
    invalid = atmosphere.Fog;
    invalid.MinimumLocalStepMetres = -1;
    reject(invalid);
    atmosphere.Fog = {};
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.FogMedium == math::Vector4{});
}

TEST_CASE("Cloud layer packing validates its fields and places the eye in the layer frame", "[atmosphere][cloud-layer]")
{
    renderer::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.SurfaceAnchorWorld = {100, 0, -50};
    atmosphere.Clouds.IsEnabled = true;
    // A quarter turn about up: the layer's +X is world -Z, so its +Z (X cross Y) is world +X.
    atmosphere.Clouds.AxisXWorld = {0, 0.25F, -2};
    renderer::ViewDescription camera;
    camera.CameraPosition = {130, 2, -70};
    renderer::internal::CloudLayerUniform uniform;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.AxisXWorld.Z == -1);
    CHECK(uniform.AxisXWorld.W == 1);
    CHECK(uniform.AxisZWorld.X == 1);
    CHECK(uniform.CameraLocal.X == 20);
    CHECK(uniform.CameraLocal.Y == 2);
    CHECK(uniform.CameraLocal.Z == 30);
    const renderer::CloudLayerDescription& clouds = atmosphere.Clouds;
    CHECK(uniform.UpWorld.W == clouds.BaseHeightMetres);
    CHECK(uniform.AxisZWorld.W == clouds.BaseHeightMetres + clouds.ThicknessMetres);
    CHECK(uniform.CameraLocal.W == clouds.EdgeFadeMetres);
    CHECK(uniform.Medium.X == clouds.SizeXMetres / 2);
    CHECK(uniform.Medium.Z == clouds.ExtinctionPerMetre);
    CHECK(uniform.Medium.W == clouds.ExtinctionPerMetre * clouds.SingleScatteringAlbedo);
    CHECK(uniform.Phase.X == clouds.PhaseAsymmetry);

    // An edge fade wider than half the footprint is limited to it.
    atmosphere.Clouds.EdgeFadeMetres = renderer::CloudLayerDescription::MAX_SIZE_METRES;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.CameraLocal.W == clouds.SizeXMetres / 2);

    // Orthographic views, a disabled layer and an eye above the shell omit the layer without failing.
    renderer::internal::CloudLayerUniform omitted;
    omitted.AxisXWorld.W = 1;
    camera.OrthographicCamera = true;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, omitted) == true);
    CHECK(omitted.AxisXWorld.W == 0);
    camera.OrthographicCamera = false;
    omitted.AxisXWorld.W = 1;
    camera.CameraPosition.Y = static_cast<float32>(renderer::GetAtmosphereTopAltitude() * 2);
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, omitted) == true);
    CHECK(omitted.AxisXWorld.W == 0);

    // Invalid fields fail and keep the previous uniform.
    const renderer::internal::CloudLayerUniform previous = uniform;
    const auto reject = [&](renderer::CloudLayerDescription invalid) {
        renderer::AtmosphereDescription candidate = atmosphere;
        candidate.Clouds = invalid;
        renderer::internal::CloudLayerUniform output = previous;
        CHECK(renderer::internal::TryPackCloudLayer(candidate, camera, output) == false);
        CHECK(output.AxisXWorld == previous.AxisXWorld);
        CHECK(output.Medium == previous.Medium);
        CHECK(output.Validation == previous.Validation);
        CHECK(output.IncidentSky == previous.IncidentSky);
    };
    renderer::CloudLayerDescription invalid = atmosphere.Clouds;
    invalid.ThicknessMetres = 0;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.BaseHeightMetres = static_cast<float32>(renderer::GetAtmosphereTopAltitude());
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.SizeZMetres = renderer::CloudLayerDescription::MAX_SIZE_METRES * 2;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.Density = -1;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.SingleScatteringAlbedo = 2;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.PhaseAsymmetry = 1;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.AxisXWorld = {0, 3, 0};
    reject(invalid);

    invalid = atmosphere.Clouds;
    invalid.Validation.ViewSteps = renderer::CloudLayerValidation::MAXIMUM_VIEW_STEPS + 1;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.Validation.ConstantSkyRadiance.Y = -1;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.Validation.AtmosphereSkyStrength = 2;
    reject(invalid);
    invalid = atmosphere.Clouds;
    invalid.Validation.ShouldUseSmoothDensity = true;
    invalid.TestField.IsEnabled = true;
    reject(invalid);

    camera.CameraPosition.Y = 2;
    renderer::AtmosphereDescription controlled = atmosphere;
    controlled.Clouds.Validation =
    {
        .ViewSteps = 64,
        .ShouldUseSmoothDensity = true,
        .ShouldSkipEmptySpace = true,
        .ShouldUseSingleScatteringOnly = true,
        .ConstantSkyRadiance = {0.125F, 0.25F, 0.5F},
        .AtmosphereSkyStrength = 0.75F,
    };
    renderer::internal::CloudLayerUniform validationUniform;
    REQUIRE(renderer::internal::TryPackCloudLayer(controlled, camera, validationUniform) == true);
    CHECK(validationUniform.Validation == math::Vector4{64, 1, 1, 1});
    CHECK(validationUniform.IncidentSky == math::Vector4{0.125F, 0.25F, 0.5F, 0.75F});
    CHECK(uniform.Validation == math::Vector4{});
    CHECK(uniform.IncidentSky == math::Vector4{});

    // A homogeneous layer packs no test field.
    CHECK(uniform.Phase.Y == 0);
    CHECK(uniform.Phase.Z == clouds.SingleScatteringAlbedo);
    CHECK(uniform.TestSplit == math::Vector4{});

    // The two-region fixture packs a unit normal, the offset and each region with the density applied.
    camera.CameraPosition = {130, 2, -70};
    atmosphere.Clouds.Density = 2;
    renderer::CloudLayerTestField& field = atmosphere.Clouds.TestField;
    field.IsEnabled = true;
    field.SplitNormalLocal = {0, 0, -4};
    field.SplitOffsetMetres = -250;
    field.Regions[0] = { .ExtinctionPerMetre = 0.001F, .SourceRadiance = {0.5F, 0.25F, 0} };
    field.Regions[1] = { .ExtinctionPerMetre = 0.003F, .SourceRadiance = {0, 0, 1} };
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.Phase.Y == 1);
    CHECK(uniform.TestSplit == math::Vector4{0, 0, -1, -250});
    CHECK(uniform.TestRegions[0] == math::Vector4{0.5F, 0.25F, 0, 0.002F});
    CHECK(uniform.TestRegions[1] == math::Vector4{0, 0, 1, 0.006F});
    const renderer::CloudLayerDescription valid = atmosphere.Clouds;
    invalid = valid;
    invalid.TestField.SplitNormalLocal = {};
    reject(invalid);
    invalid = valid;
    invalid.TestField.SplitOffsetMetres = std::nanf("");
    reject(invalid);
    invalid = valid;
    invalid.TestField.Regions[1].ExtinctionPerMetre = -1;
    reject(invalid);
    invalid = valid;
    invalid.TestField.Regions[0].SourceRadiance.Y = -1;
    reject(invalid);
    // A disabled field ignores its values.
    invalid.TestField.IsEnabled = false;
    atmosphere.Clouds = invalid;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.Phase.Y == 0);
}

TEST_CASE("Cloud layer packing admits the Atmosphere's Moon as a second light only at night",
          "[atmosphere][cloud-layer]")
{
    renderer::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.Clouds.IsEnabled = true;
    atmosphere.SunSourceId = 1;
    atmosphere.MoonSourceId = 2;
    atmosphere.LunarIlluminance = {0.25F, 0.5F, 0.75F};
    atmosphere.Celestial.DirectionToMoonWorld = {0, 3, 4};
    renderer::ViewDescription camera;
    camera.CameraPosition = {0, 2, 0};
    math::Vector3 moonWorld;
    REQUIRE(math::TryNormalize(atmosphere.Celestial.DirectionToMoonWorld, moonWorld) == math::MathStatus::Success);
    const math::Vector4 moonRow{moonWorld.X, moonWorld.Y, moonWorld.Z, 1};
    const math::Vector4 lunarRow{0.25F, 0.5F, 0.75F, 0};
    const auto pack = [&]() {
        renderer::internal::CloudLayerUniform uniform;
        REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
        return uniform;
    };

    // At night the layer takes the Moon's direction and its illuminance above the air.
    atmosphere.DirectionToSunWorld = {0, -1, 0};
    renderer::internal::CloudLayerUniform night = pack();
    CHECK(night.MoonWorld == moonRow);
    CHECK(night.LunarIlluminance == lunarRow);
    // A Moon below the camera's horizon still lights high cloud; the shaders test each sample's horizon.
    atmosphere.Celestial.DirectionToMoonWorld = {0, -3, 4};
    night = pack();
    CHECK(night.MoonWorld == math::Vector4{moonWorld.X, -moonWorld.Y, moonWorld.Z, 1});
    atmosphere.Celestial.DirectionToMoonWorld = {0, 3, 4};

    // By day, without an Atmosphere Moon, or with a dark Moon, the rows stay zero.
    atmosphere.DirectionToSunWorld = {0, 1, 0};
    renderer::internal::CloudLayerUniform omitted = pack();
    CHECK(omitted.MoonWorld == math::Vector4{});
    CHECK(omitted.LunarIlluminance == math::Vector4{});
    atmosphere.DirectionToSunWorld = {0, -1, 0};
    atmosphere.MoonSourceId = 0;
    omitted = pack();
    CHECK(omitted.MoonWorld == math::Vector4{});
    CHECK(omitted.LunarIlluminance == math::Vector4{});
    atmosphere.MoonSourceId = 2;
    atmosphere.LunarIlluminance = {};
    omitted = pack();
    CHECK(omitted.MoonWorld == math::Vector4{});
    CHECK(omitted.LunarIlluminance == math::Vector4{});

    // Just below the camera's geometric horizon, the Sun still lights high cloud and the Moon joins it.
    atmosphere.LunarIlluminance = {0.25F, 0.5F, 0.75F};
    constexpr float32 TWILIGHT_SINE = -0.01F;
    atmosphere.DirectionToSunWorld = {std::sqrt(1 - TWILIGHT_SINE * TWILIGHT_SINE), TWILIGHT_SINE, 0};
    CHECK(pack().MoonWorld == moonRow);

    // Clear air uses the same gate. At altitude the geometric horizon is below the horizontal plane.
    atmosphere.Clouds.IsEnabled = false;
    const renderer::internal::CloudLayerUniform clear = pack();
    CHECK(clear.AxisXWorld.W == 0);
    CHECK(clear.MoonWorld == moonRow);
    CHECK(clear.LunarIlluminance == lunarRow);
    constexpr float32 HIGH_EYE_METRES = 2000;
    camera.CameraPosition.Y = HIGH_EYE_METRES;
    CHECK(pack().MoonWorld == math::Vector4{});
}

TEST_CASE("Cloud layer weather packs its coverage threshold and reduces the wind displacement in binary64",
          "[atmosphere][cloud-layer]")
{
    renderer::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.Clouds.IsEnabled = true;
    renderer::CloudLayerWeather& weather = atmosphere.Clouds.Weather;
    weather.IsEnabled = true;
    weather.Coverage = 0.5F;
    weather.Type = 0.25F;
    constexpr float64 FEATURE_METRES = 2000;
    weather.FeatureSizeMetres = static_cast<float32>(FEATURE_METRES);
    constexpr float64 PERIOD_METRES = renderer::CloudLayerWeather::NOISE_PERIOD_CELLS * FEATURE_METRES;
    // Thousands of periods of wind travel, plus a quarter cell, and a negative displacement of half a cell.
    constexpr float64 PERIODS_TRAVELLED = 4096;
    weather.DisplacementXMetres = PERIODS_TRAVELLED * PERIOD_METRES + FEATURE_METRES / 4.0;
    weather.DisplacementZMetres = -FEATURE_METRES / 2.0;
    renderer::ViewDescription camera;
    camera.CameraPosition = {0, 2, 0};
    renderer::internal::CloudLayerUniform uniform;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.Phase.W == 1 / static_cast<float32>(FEATURE_METRES));
    // The threshold is 1 - c (1 + edge) for the shaders' coverage transition width.
    constexpr float64 COVERAGE_EDGE = LUDUS_CLOUD_WEATHER_COVERAGE_EDGE;
    CHECK(uniform.Weather.X == static_cast<float32>(1 - 0.5 * (1 + COVERAGE_EDGE)));
    CHECK(uniform.Weather.Y == 0.25F);
    CHECK(uniform.Weather.Z == 0.25F);
    CHECK(uniform.Weather.W == renderer::CloudLayerWeather::NOISE_PERIOD_CELLS - 0.5F);

    // Full coverage packs a threshold at or below -edge, so every point of the map is fully dense.
    weather.Coverage = 1;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.Weather.X <= -static_cast<float32>(COVERAGE_EDGE));
    CHECK(uniform.AxisXWorld.W == 1);

    // No coverage omits the layer, so it draws exactly the clear sky.
    weather.Coverage = 0;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.AxisXWorld.W == 0);

    // A homogeneous layer packs no weather.
    weather.IsEnabled = false;
    REQUIRE(renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform) == true);
    CHECK(uniform.Phase.W == 0);
    CHECK(uniform.Weather == math::Vector4{});

    const renderer::CloudLayerDescription valid = [&]() {
        renderer::CloudLayerDescription clouds = atmosphere.Clouds;
        clouds.Weather.IsEnabled = true;
        clouds.Weather.Coverage = 0.5F;
        return clouds;
    }();
    const auto reject = [&](renderer::CloudLayerDescription invalid) {
        renderer::AtmosphereDescription candidate = atmosphere;
        candidate.Clouds = invalid;
        renderer::internal::CloudLayerUniform output;
        output.Medium.X = 1;
        CHECK(renderer::internal::TryPackCloudLayer(candidate, camera, output) == false);
        CHECK(output.Medium.X == 1);
    };
    renderer::CloudLayerDescription invalid = valid;
    invalid.Weather.Coverage = 1.5F;
    reject(invalid);
    invalid = valid;
    invalid.Weather.Type = -0.5F;
    reject(invalid);
    invalid = valid;
    invalid.Weather.FeatureSizeMetres = renderer::CloudLayerWeather::MINIMUM_FEATURE_SIZE_METRES / 2;
    reject(invalid);
    invalid = valid;
    invalid.Weather.DisplacementZMetres = std::numeric_limits<float64>::infinity();
    reject(invalid);
    // The weather map and the two-region validation fixture are exclusive.
    invalid = valid;
    invalid.TestField.IsEnabled = true;
    invalid.TestField.SplitNormalLocal = {0, 0, 1};
    reject(invalid);

    // A curved weather layer may span past the flat slab's limit up to its own; a flat slab may not.
    renderer::CloudLayerDescription wide = valid;
    wide.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    wide.SizeZMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    renderer::AtmosphereDescription wideAtmosphere = atmosphere;
    wideAtmosphere.Clouds = wide;
    renderer::internal::CloudLayerUniform wideUniform;
    CHECK(renderer::internal::TryPackCloudLayer(wideAtmosphere, camera, wideUniform) == true);
    invalid = wide;
    invalid.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES * 2;
    reject(invalid);
    invalid = wide;
    invalid.Weather.IsEnabled = false;
    reject(invalid);
}

TEST_CASE("Weather packing respects the whole map and rejects a malformed cell before publication",
          "[atmosphere][cloud-layer]")
{
    renderer::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.SurfaceAnchorWorld = {100, 0, -250};
    atmosphere.Clouds.IsEnabled = true;
    renderer::CloudLayerWeather& weather = atmosphere.Clouds.Weather;
    weather.IsEnabled = true;
    weather.Erosion = 0.125F;
    renderer::CloudWeatherMap& map = weather.Map;
    map.IsEnabled = true;
    map.CenterWorld = {160, -210};
    map.SpacingMetres = {1000, 500};
    renderer::ViewDescription camera;
    camera.CameraPosition = {100, 2, -250};
    renderer::internal::CloudLayerUniform uniform;
    const auto pack = [&]() { return renderer::internal::TryPackCloudLayer(atmosphere, camera, uniform); };

    // Scalar coverage cannot fill a cleared grid, and a clear reference column cannot hide another cell.
    weather.Coverage = 1;
    REQUIRE(pack() == true);
    CHECK(uniform.AxisXWorld.W == 0);
    weather.Coverage = 0;
    constexpr usize LAST = renderer::CloudWeatherMap::CELL_COUNT - 1;
    map.Cells[LAST] = { .Coverage = 1, .Type = 0.5F, .Density = 2 };
    REQUIRE(pack() == true);
    REQUIRE(uniform.AxisXWorld.W == 1);
    CHECK(uniform.Detail.X == weather.Erosion);
    CHECK(uniform.MapTransform == math::Vector4{60, 40, 0.001F, 0.002F});
    CHECK(uniform.MapCells[LAST].X < 0);
    CHECK(uniform.MapCells[LAST].Y == 0.5F);
    CHECK(uniform.MapCells[LAST].Z == 1);
    CHECK(uniform.MapCells[0].Z == 0.5F);
    CHECK(uniform.Medium.Z == 2 * atmosphere.Clouds.ExtinctionPerMetre);

    const renderer::internal::CloudLayerUniform accepted = uniform;
    map.Cells[LAST].Type = 2;
    CHECK(pack() == false);
    map.Cells[LAST].Type = 1;
    map.SpacingMetres.Y = 0;
    CHECK(pack() == false);
    camera.OrthographicCamera = true;
    CHECK(pack() == false);
    camera.OrthographicCamera = false;
    map.SpacingMetres.Y = 1;
    weather.Erosion = -1;
    CHECK(pack() == false);
    CHECK(uniform.MapCells == accepted.MapCells);
    CHECK(uniform.MapTransform == accepted.MapTransform);
    CHECK(uniform.Detail == accepted.Detail);
}
