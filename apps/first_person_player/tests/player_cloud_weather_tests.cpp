// Play's climate-driven cloud layer: fixed-tick weather, deck resolution and wind displacement.
#include "player_cloud_weather.h"
#include "player_simulation.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/rain.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus;
using namespace foundation;
namespace cook = content::weather;
namespace weather = gameplay::weather;
namespace rr = graphics::renderer;

constexpr uint32 TICKS_PER_SECOND = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr uint32 HOLD_TICKS = TICKS_PER_SECOND;
constexpr float64 WIND_METRES_PER_SECOND = 10;
constexpr float64 ANCHOR_DEPTH_METRES = 1000;

weather::Climate
MakeReversingClimate(float64 domainMinimumMetres, bool hasEasternRegion = false, float64 startCelsius = 20)
{
    const StaticArray<cook::WeatherPresetSource, 2> presets{{
        {
            .Id = 1,
            .TemperatureCelsius = startCelsius,
            .RelativeHumidity = 0.5,
            .CloudWindWorld = {WIND_METRES_PER_SECOND, 0, 0},
            .CloudCoverage = 0.3,
            .CloudType = 0,
            .CloudDensityScale = 1,
            .PrecipitationMillimetresPerHour = 25,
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
    const StaticArray<cook::WeatherScheduleSource, 2> schedules{{
        { .Id = 1, .Entries = {entries.GetData(), entries.GetSize()} },
        { .Id = 2, .Entries = {&entries[1], 1} },
    }};
    constexpr float64 DOMAIN_SIZE_METRES = 2000;
    const cook::WeatherRegionSource east
    {
        .Id = 1,
        .ScheduleId = 2,
        .BoundsWorld =
        {
            .MinimumX = domainMinimumMetres + DOMAIN_SIZE_METRES * 0.75,
            .MinimumZ = domainMinimumMetres,
            .MaximumX = domainMinimumMetres + DOMAIN_SIZE_METRES,
            .MaximumZ = domainMinimumMetres + DOMAIN_SIZE_METRES,
        },
    };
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
        .Schedules = {schedules.GetData(), hasEasternRegion == true ? schedules.GetSize() : usize{1}},
        .Regions = {&east, hasEasternRegion == true ? usize{1} : usize{0}},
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
    first_person::PlayerSimulation session;
    session.Weather = Mount(climate);
    REQUIRE(session.Start(MakeWeatherAtmosphere()) == true);
    const first_person::PlayerCloudWeather& clouds = session.Clouds;
    REQUIRE(clouds.IsActive() == true);
    REQUIRE(session.Advance({}, true) == true);
    const auto advanceTo = [&](uint64 start, uint64 end) {
        constexpr uint64 FRAME_MILLISECONDS = 50;
        for (uint64 frame = start + FRAME_MILLISECONDS; frame <= end; frame += FRAME_MILLISECONDS)
        {
            REQUIRE(session.Advance({time::Milliseconds(frame).Nanoseconds}, true) == true);
        }
    };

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
    advanceTo(0, 1000);
    CHECK(session.Weather.GetTick() == TICKS_PER_SECOND);
    CHECK(session.Weather.GetState().Wetness == weather::SATURATED_WETNESS);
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
    advanceTo(1000, 1500);
    clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres == Catch::Approx(WIND_METRES_PER_SECOND / 2));
    advanceTo(1500, 2000);
    CHECK(session.Weather.GetState().Wetness ==
          weather::AdvanceWetness(weather::SATURATED_WETNESS, 0, TICKS_PER_SECOND, TICKS_PER_SECOND));
    clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres == Catch::Approx(0).margin(1e-9));

    // Partial ticks accumulate until a whole tick has elapsed.
    const uint64 tick = session.GetTick();
    REQUIRE(session.Advance({time::Milliseconds(2010).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == tick);
    REQUIRE(session.Advance({time::Milliseconds(2020).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == tick + 1);
    session.SetPaused(true);
    REQUIRE(session.Advance({time::Seconds(30).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == tick + 1);
    REQUIRE(session.Step() == true);
    CHECK(session.Weather.GetTick() == tick + 2);
    clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres ==
          Catch::Approx(2 * WIND_METRES_PER_SECOND / TICKS_PER_SECOND));
}

TEST_CASE("Play runs a climate without clouds and excludes paused and hidden time", "[player][weather]")
{
    first_person::PlayerSimulation session;
    session.Weather = Mount(MakeReversingClimate(-1000));
    REQUIRE(session.Start({}) == true);
    CHECK(session.Clouds.IsActive() == false);
    REQUIRE(session.Advance({}, true) == true);
    REQUIRE(session.Advance({time::Milliseconds(50).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == 3);
    const uint32 film = session.Weather.GetState().Wetness;
    REQUIRE(film > 0);
    session.SetPaused(true);
    REQUIRE(session.Advance({time::Seconds(1).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == 3);
    CHECK(session.Weather.GetState().Wetness == film);
    CHECK(session.AdvanceScriptedTick() == false);
    REQUIRE(session.Step() == true);
    session.SetPaused(false);
    REQUIRE(session.Advance({time::Seconds(2).Nanoseconds}, true) == true);
    REQUIRE(session.Advance({time::Seconds(3).Nanoseconds}, false) == true);
    REQUIRE(session.Advance({time::Seconds(4).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == 4);
    CHECK(session.Weather.GetState().Wetness > film);
    REQUIRE(session.Advance({time::Milliseconds(4050).Nanoseconds}, true) == true);
    CHECK(session.Weather.GetTick() == 7);
    CHECK(session.GetTick() == session.Weather.GetTick());
    CHECK(session.Fluids.GetRevision() == 1);
    REQUIRE(session.AdvanceScriptedTick() == true);
    CHECK(session.Weather.GetTick() == 8);
}

TEST_CASE("Play measures its time from the weather it starts in", "[player][weather]")
{
    const weather::Climate climate = MakeReversingClimate(-1000);
    constexpr uint64 START_TICK = 90;
    first_person::PlayerSimulation session;
    REQUIRE(
        weather::WeatherSimulation::TryMountAt(climate, TICKS_PER_SECOND, 0, { .Tick = START_TICK }, session.Weather) ==
        weather::WeatherSimulationStatus::Success);
    REQUIRE(session.Start(MakeWeatherAtmosphere()) == true);
    CHECK(session.GetTick() == START_TICK);
    CHECK(session.GetElapsedTicks() == 0);
    // The first frame already shows the clouds where the starting weather carried them.
    rr::AtmosphereDescription atmosphere = MakeWeatherAtmosphere();
    session.Clouds.Apply(atmosphere);
    CHECK(atmosphere.Clouds.Weather.DisplacementXMetres != 0);
    REQUIRE(session.Advance({}, true) == true);
    REQUIRE(session.Advance({time::Milliseconds(50).Nanoseconds}, true) == true);
    CHECK(session.GetTick() == START_TICK + 3);
    CHECK(session.GetElapsedTicks() == 3);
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
    CHECK(clouds.AdvanceTick(unmounted) == false);

    // A domain away from the World origin is sampled at its centre instead of failing.
    const weather::Climate distant = MakeReversingClimate(5000);
    weather::WeatherSimulation distantSimulation = Mount(distant);
    CHECK(clouds.Start(MakeWeatherAtmosphere(), distantSimulation) == true);
}

TEST_CASE("Play publishes regional clouds and retains the accepted map when a replacement fails",
          "[player][weather][clouds]")
{
    const weather::Climate climate = MakeReversingClimate(-1000, true);
    weather::WeatherSimulation simulation = Mount(climate);
    first_person::PlayerCloudWeather clouds;
    rr::AtmosphereDescription view = MakeWeatherAtmosphere();
    REQUIRE(clouds.Start(view, simulation) == true);
    clouds.Apply(view);
    const rr::CloudWeatherMap accepted = view.Clouds.Weather.Map;
    REQUIRE(accepted.IsEnabled == true);
    CHECK(accepted.CenterWorld == math::Vector2d{});
    CHECK(accepted.SpacingMetres.X == Catch::Approx(2000.0 / 3));
    CHECK(view.Clouds.Weather.Erosion > 0);
    for (usize row = 0; row < rr::CloudWeatherMap::SIDE; ++row)
    {
        const usize west = row * rr::CloudWeatherMap::SIDE;
        CHECK(accepted.Cells[west].Coverage == Catch::Approx(0.3));
        CHECK(accepted.Cells[west].Type == 0);
        CHECK(accepted.Cells[west + 1] == accepted.Cells[west]);
        CHECK(accepted.Cells[west + 2].Coverage == Catch::Approx(0.8));
        CHECK(accepted.Cells[west + 2].Type == 1);
        CHECK(accepted.Cells[west + 2].Density == 2);
    }
    weather::WeatherSimulation unmounted;
    CHECK(clouds.AdvanceTick(unmounted) == false);
    rr::AtmosphereDescription invalid = view;
    invalid.SurfaceUpWorld = invalid.Clouds.AxisXWorld;
    CHECK(clouds.Start(invalid, simulation) == false);
    REQUIRE(clouds.IsActive() == true);
    rr::AtmosphereDescription replay = MakeWeatherAtmosphere();
    clouds.Apply(replay);
    CHECK(replay.Clouds.Weather.Map == accepted);
    CHECK(replay.Clouds.Weather.DisplacementXMetres == view.Clouds.Weather.DisplacementXMetres);
}

TEST_CASE("Play restores mixed and frozen precipitation at the eave and thaws on fixed ticks",
          "[player][weather][snow]")
{
    using Status = weather::WeatherSimulationStatus;
    constexpr weather::RainShelter CANOPY{true, -2, -2, 0, 2, 3};
    for (const float64 celsius : {0.0, -4.0})
    {
        const weather::Climate climate = MakeReversingClimate(-1000, false, celsius);
        first_person::PlayerSimulation play;
        play.Weather = Mount(climate);
        REQUIRE(play.Start({}) == true);
        const uint32 snowRate = celsius == 0 ? 12500U : 25000U;
        weather::RainSample sample;
        for (const math::Vector3d point : {math::Vector3d{-2, 0, -2}, math::Vector3d{-1, 2.999, 1.999}})
        {
            REQUIRE(weather::TrySampleRain(play.Weather, CANOPY, point, sample) == Status::Success);
            CHECK(sample.OutdoorSnowRate == snowRate);
            CHECK(sample.Exposed.Snow == 0);
            CHECK(sample.ExposedRate == 0);
        }
        for (const math::Vector3d point : {math::Vector3d{0, 1, 0}, math::Vector3d{-1, 0, 2}, math::Vector3d{-1, 3, 0}})
        {
            REQUIRE(weather::TrySampleRain(play.Weather, CANOPY, point, sample) == Status::Success);
            CHECK(sample.Exposed.Snow == snowRate);
            CHECK(sample.ExposedRate == 25000 - snowRate);
        }
        constexpr uint32 SPLIT = 37;
        for (uint32 i = 0; i < SPLIT; ++i)
        {
            REQUIRE(play.AdvanceScriptedTick() == true);
        }
        CHECK(play.Weather.GetState().Snow == SPLIT * snowRate);
        CHECK(play.Weather.GetState().Wetness ==
              weather::AdvanceWetness(0, sample.ExposedRate, TICKS_PER_SECOND, SPLIT));
        Array<uint8> save;
        REQUIRE(play.Weather.TrySaveState(save) == Status::Success);
        first_person::PlayerSimulation resumed;
        resumed.Weather = Mount(climate);
        REQUIRE(resumed.Weather.TryLoadState(save.AsView()) == Status::Success);
        REQUIRE(resumed.Start({}) == true);
        REQUIRE(resumed.GetTick() == SPLIT);
        constexpr usize SNOW_HIGH_BYTE = 95;
        save[SNOW_HIGH_BYTE] = 255;
        CHECK(resumed.Weather.TryLoadState(save.AsView()) == Status::InvalidState);
        CHECK(resumed.Weather.GetState().Snow == SPLIT * snowRate);
        for (uint32 tick = SPLIT; tick < HOLD_TICKS + 10; ++tick)
        {
            REQUIRE(play.AdvanceScriptedTick() == true);
            REQUIRE(resumed.AdvanceScriptedTick() == true);
            REQUIRE(play.Weather.GetState().Snow == resumed.Weather.GetState().Snow);
            if (tick + 1 == HOLD_TICKS)
            {
                CHECK(play.Weather.GetState().Snow == HOLD_TICKS * snowRate);
                REQUIRE(weather::TrySampleRain(play.Weather, CANOPY, {-1, 1, 0}, sample) == Status::Success);
                CHECK(sample.Exposed.Melt == 190000);
            }
            weather::WeatherSimulation restart;
            REQUIRE(weather::WeatherSimulation::TryMountAt(climate,
                                                           TICKS_PER_SECOND,
                                                           0,
                                                           {
                                                               .Tick = tick + 1,
                                                           },
                                                           restart) == Status::Success);
            Array<uint8> expected;
            Array<uint8> actual;
            REQUIRE(restart.TrySaveState(expected) == Status::Success);
            REQUIRE(resumed.Weather.TrySaveState(actual) == Status::Success);
            REQUIRE(expected == actual);
        }
        CHECK(play.Weather.GetState().Snow == 0);
    }
}
