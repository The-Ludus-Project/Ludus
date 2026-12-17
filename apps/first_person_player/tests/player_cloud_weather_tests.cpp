// Play's climate-driven cloud layer: fixed-tick weather, deck resolution and wind displacement.
#include "player_cloud_weather.h"

#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/weather/climate.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus;
using namespace foundation;
namespace cook = content::weather;
namespace weather = gameplay::weather;
namespace rr = graphics::renderer;

constexpr uint32 TICKS_PER_SECOND = 10;
constexpr uint32 HOLD_TICKS = 10;
constexpr float64 WIND_METRES_PER_SECOND = 10;
constexpr float64 ANCHOR_DEPTH_METRES = 1000;

weather::Climate MakeReversingClimate(float64 domainMinimumMetres)
{
    const StaticArray<cook::WeatherPresetSource, 2> presets{{
        {
            .Id = 1,
            .TemperatureCelsius = 20,
            .RelativeHumidity = 0.5,
            .CloudWindWorld = {WIND_METRES_PER_SECOND, 0, 0},
            .CloudCoverage = 0.3,
            .CloudType = 0,
            .CloudDensityScale = 1,
        },
        {
            .Id = 2,
            .TemperatureCelsius = 20,
            .RelativeHumidity = 0.5,
            .CloudWindWorld = {-WIND_METRES_PER_SECOND, 0, 0},
            .CloudCoverage = 0.8,
            .CloudType = 1,
            .CloudDensityScale = 2,
        },
    }};
    const StaticArray<cook::WeatherScheduleEntrySource, 2> entries{{
        { .PresetId = 1, .HoldTicks = HOLD_TICKS, .BlendTicks = 0 },
        { .PresetId = 2, .HoldTicks = HOLD_TICKS, .BlendTicks = 0 },
    }};
    const cook::WeatherScheduleSource schedule{ .Id = 1, .Entries = {entries.GetData(), entries.GetSize()} };
    constexpr float64 DOMAIN_SIZE_METRES = 2000;
    const cook::ClimateSource source
    {
        .Id = 1,
        .Revision = 1,
        .TicksPerSecond = TICKS_PER_SECOND,
        .DomainWorld =
        {
            .MinimumX = domainMinimumMetres,
            .MinimumZ = domainMinimumMetres,
            .MaximumX = domainMinimumMetres + DOMAIN_SIZE_METRES,
            .MaximumZ = domainMinimumMetres + DOMAIN_SIZE_METRES,
        },
        .DefaultScheduleId = 1,
        .Presets = {presets.GetData(), presets.GetSize()},
        .Schedules = {&schedule, 1},
        .Regions = {},
    };
    Array<uint8> bytes;
    REQUIRE(cook::TryCookClimate(source, bytes).Status == cook::ClimateCookStatus::Success);
    weather::Climate climate;
    REQUIRE(weather::TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) ==
            content::weather_format::WeatherFormatStatus::Success);
    return climate;
}

weather::WeatherSimulation Mount(const weather::Climate& climate)
{
    weather::WeatherSimulation simulation;
    REQUIRE(weather::WeatherSimulation::TryMount(climate, TICKS_PER_SECOND, 0, simulation) ==
            weather::WeatherSimulationStatus::Success);
    return simulation;
}

rr::AtmosphereDescription MakeWeatherAtmosphere()
{
    rr::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.SurfaceAnchorWorld = {0, -static_cast<float32>(ANCHOR_DEPTH_METRES), 0};
    atmosphere.SurfaceUpWorld = {0, 1, 0};
    atmosphere.Clouds.IsEnabled = true;
    atmosphere.Clouds.AxisXWorld = {1, 0, 0};
    atmosphere.Clouds.Weather.IsEnabled = true;
    return atmosphere;
}
} // namespace

TEST_CASE("Play's cloud weather follows the climate's schedule and carries the map with the cloud wind",
          "[player][weather][clouds]")
{
    const weather::Climate climate = MakeReversingClimate(-1000);
    weather::WeatherSimulation simulation = Mount(climate);
    first_person::PlayerCloudWeather clouds;
    REQUIRE(clouds.Start(MakeWeatherAtmosphere(), simulation) == true);

    rr::AtmosphereDescription atmosphere = MakeWeatherAtmosphere();
    clouds.Apply(atmosphere);
    const float64 expectedBase =
        ANCHOR_DEPTH_METRES + weather::CLOUD_BASE_METRES_PER_KELVIN * (20 - weather::ComputeDewPointCelsius(20, 0.5));
    CHECK(atmosphere.Clouds.BaseHeightMetres == Catch::Approx(expectedBase).epsilon(1e-6));
    CHECK(atmosphere.Clouds.ThicknessMetres == Catch::Approx(weather::STRATIFORM_CLOUD_THICKNESS_METRES));
    const float64 stratiformExtinction =
        weather::ComputeCloudExtinctionPerMetre(weather::STRATIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE,
                                                weather::CLOUD_DROPLET_EFFECTIVE_RADIUS_METRES);
    CHECK(atmosphere.Clouds.ExtinctionPerMetre == Catch::Approx(stratiformExtinction).epsilon(1e-6));
    CHECK(atmosphere.Clouds.Weather.Coverage == Catch::Approx(0.3));
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres == 0);

    // One second of the first preset's wind, then the schedule reaches the second preset.
    REQUIRE(clouds.Advance(1) == true);
    CHECK(simulation.GetTick() == TICKS_PER_SECOND);
    clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres == Catch::Approx(WIND_METRES_PER_SECOND));
    CHECK(atmosphere.Clouds.Weather.DisplacementZMetres == 0);
    CHECK(atmosphere.Clouds.Weather.Coverage == Catch::Approx(0.8));
    CHECK(atmosphere.Clouds.Weather.Type == Catch::Approx(1));
    CHECK(atmosphere.Clouds.Density == Catch::Approx(2));
    CHECK(atmosphere.Clouds.ThicknessMetres == Catch::Approx(weather::CUMULIFORM_CLOUD_THICKNESS_METRES));
    // Each tick carries the new type's water-cloud extinction, not the extinction the layer started with.
    const float64 cumuliformExtinction =
        weather::ComputeCloudExtinctionPerMetre(weather::CUMULIFORM_CLOUD_LIQUID_WATER_KILOGRAMS_PER_CUBIC_METRE,
                                                weather::CLOUD_DROPLET_EFFECTIVE_RADIUS_METRES);
    CHECK(atmosphere.Clouds.ExtinctionPerMetre == Catch::Approx(cumuliformExtinction).epsilon(1e-6));

    // The reversed wind carries the map back without a jump.
    REQUIRE(clouds.Advance(0.5) == true);
    clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres == Catch::Approx(WIND_METRES_PER_SECOND / 2));
    REQUIRE(clouds.Advance(0.5) == true);
    clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres == Catch::Approx(0).margin(1e-9));

    // Partial ticks accumulate until a whole tick has elapsed.
    const uint64 tick = simulation.GetTick();
    constexpr float64 HALF_TICK_SECONDS = 0.5 / TICKS_PER_SECOND;
    REQUIRE(clouds.Advance(HALF_TICK_SECONDS) == true);
    CHECK(simulation.GetTick() == tick);
    REQUIRE(clouds.Advance(HALF_TICK_SECONDS * 1.01) == true);
    CHECK(simulation.GetTick() == tick + 1);
    CHECK(clouds.Advance(-1) == false);
}

TEST_CASE("Play's cloud weather drives only a weather layer with a mounted climate", "[player][weather][clouds]")
{
    const weather::Climate climate = MakeReversingClimate(-1000);
    weather::WeatherSimulation simulation = Mount(climate);
    first_person::PlayerCloudWeather clouds;

    rr::AtmosphereDescription manual = MakeWeatherAtmosphere();
    manual.Clouds.Weather.IsEnabled = false;
    CHECK(clouds.Start(manual, simulation) == false);
    CHECK(clouds.IsActive() == false);
    rr::AtmosphereDescription unchanged = manual;
    clouds.Apply(unchanged);
    CHECK(unchanged.Clouds.BaseHeightMetres == manual.Clouds.BaseHeightMetres);

    weather::WeatherSimulation unmounted;
    CHECK(clouds.Start(MakeWeatherAtmosphere(), unmounted) == false);
    CHECK(clouds.Advance(1) == false);

    // A domain away from the World origin is sampled at its centre instead of failing.
    const weather::Climate distant = MakeReversingClimate(5000);
    weather::WeatherSimulation distantSimulation = Mount(distant);
    CHECK(clouds.Start(MakeWeatherAtmosphere(), distantSimulation) == true);
}
