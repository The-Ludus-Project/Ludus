#include "player_scene.h"
#include "player_sky_clock.h"
#include "player_sky_protocol.h"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace rr = graphics::renderer;
using gameplay::world::EarthCelestialBody;

constexpr float64 SECONDS_PER_DAY = sky_control::MILLISECONDS_PER_DAY / 1000.0;
constexpr float64 DAY_LENGTH = 60;
constexpr float64 UTC_MIDNIGHT_DAYS = 9668.5; // 2026-06-22 00:00:00 UTC, days relative to J2000 noon.

math::Vector3 MakeDirectionWorld(float32 azimuthDegrees, float32 elevationDegrees)
{
    const float32 azimuth = math::DegreesToRadians(azimuthDegrees);
    const float32 elevation = math::DegreesToRadians(elevationDegrees);
    return {math::Sin(azimuth) * math::Cos(elevation),
            math::Sin(elevation),
            -math::Cos(azimuth) * math::Cos(elevation)};
}
} // namespace

TEST_CASE("The Play sky clock crosses UTC midnight and resets at the same gameplay time", "[first-person][sky]")
{
    constexpr float64 PREVIOUS_INSTANT = UTC_MIDNIGHT_DAYS - 10 / SECONDS_PER_DAY;
    constexpr float64 NEXT_INSTANT = UTC_MIDNIGHT_DAYS + 10 / SECONDS_PER_DAY;
    constexpr float64 CROSSING_SIMULATION_SECONDS = 20 * DAY_LENGTH / SECONDS_PER_DAY;
    constexpr float64 STEP_SECONDS = 1.0 / content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
    PlayerSkyClock control;
    control.Start({ .UtcDays = PREVIOUS_INSTANT, .DayLengthSeconds = DAY_LENGTH });
    CHECK(control.GetUtcDays(CROSSING_SIMULATION_SECONDS) == Catch::Approx(NEXT_INSTANT).margin(1e-10).epsilon(0));
    CHECK(control.GetUtcDays(DAY_LENGTH) == PREVIOUS_INSTANT + 1);

    PlayerSkyClock clock = control;
    REQUIRE(clock.TryScrub({ .SimulationSeconds = CROSSING_SIMULATION_SECONDS, .UtcDays = UTC_MIDNIGHT_DAYS + 0.5 }) ==
            true);
    CHECK(clock.GetUtcDays(CROSSING_SIMULATION_SECONDS) == UTC_MIDNIGHT_DAYS + 0.5);
    REQUIRE(clock.TryScrub({ .SimulationSeconds = CROSSING_SIMULATION_SECONDS, .UtcDays = NEXT_INSTANT }) == true);
    CHECK(clock.GetUtcDays(CROSSING_SIMULATION_SECONDS) == NEXT_INSTANT);
    REQUIRE(clock.TrySetSpeed({ .SimulationSeconds = CROSSING_SIMULATION_SECONDS, .Multiplier = 2 }) == true);
    CHECK(clock.GetUtcDays(CROSSING_SIMULATION_SECONDS) == NEXT_INSTANT);
    const float64 stepped = CROSSING_SIMULATION_SECONDS + STEP_SECONDS;
    CHECK(clock.GetUtcDays(stepped) ==
          Catch::Approx(NEXT_INSTANT + 2 * STEP_SECONDS / DAY_LENGTH).epsilon(0).margin(1e-10));
    clock.ResetToWorld();
    CHECK(clock.GetSpeed() == 1);
    CHECK(clock.GetUtcDays(stepped) == control.GetUtcDays(stepped));
}

TEST_CASE("Player Earth directions agree with a Dubrovnik ephemeris across midnight", "[first-person][sky]")
{
    PlayerScene scene;
    REQUIRE(scene.Lights.TryAdd(rr::DirectLight{}) == true);
    REQUIRE(scene.Lights.TryAdd(rr::DirectLight{}) == true);
    scene.Lights[0].SourceId = 1;
    scene.Lights[1].SourceId = 2;
    REQUIRE(scene.EarthLights.TryAdd({0, true}) == true);
    REQUIRE(scene.EarthLights.TryAdd({1, true}) == true);
    PlayerEarthSettings earth;
    earth.LatitudeDegrees = 42.64;
    earth.LongitudeDegrees = 18.11;
    earth.MoonSourceId = 2;
    REQUIRE(earth.Lights.TryAdd({ .SourceId = 1, .Body = EarthCelestialBody::Sun }) == true);
    REQUIRE(earth.Lights.TryAdd({ .SourceId = 2, .Body = EarthCelestialBody::Moon }) == true);
    rr::AtmosphereDescription sky;
    sky.IsEnabled = true;
    sky.SunSourceId = 1;
    sky.Celestial.MilkyWayRadiance = 0.00036F;

    // Thank you to NASA/JPL Horizons for Observer Table quantity 4, airless, geodetic coordinates
    // 18.11 E, 42.64 N, 0 km. The held values are azimuth east of north and elevation in degrees.
    // https://ssd.jpl.nasa.gov/horizons/manual.html#obsquan
    struct Observation final
    {
        float64 UtcDays;
        float32 SunAzimuth;
        float32 SunElevation;
        float32 MoonAzimuth;
        float32 MoonElevation;
    };
    constexpr usize OBSERVATION_COUNT = 3;
    constexpr StaticArray<Observation, OBSERVATION_COUNT> OBSERVATIONS{{
        {UTC_MIDNIGHT_DAYS - 10 / SECONDS_PER_DAY, 17.392471F, -21.962910F, 280.034766F, -15.926810F},
        {UTC_MIDNIGHT_DAYS + 10 / SECONDS_PER_DAY, 17.472481F, -21.944549F, 280.091352F, -15.986119F},
        {UTC_MIDNIGHT_DAYS + 0.5, 222.775393F, 65.885727F, 102.966396F, 4.256697F},
    }};
    // The runtime's compact orbit models approximate the full reference ephemeris.
    constexpr float32 SUN_TOLERANCE_DEGREES = 0.3F;
    constexpr float32 MOON_TOLERANCE_DEGREES = 1.0F;
    for (const Observation& observation : OBSERVATIONS)
    {
        REQUIRE(scene.SampleEarthSky(earth, observation.UtcDays, sky) == true);
        CHECK(sky.DirectionToSunWorld == -scene.Lights[0].Direction);
        CHECK(sky.Celestial.DirectionToMoonWorld == -scene.Lights[1].Direction);
        CHECK(math::Dot(sky.DirectionToSunWorld, MakeDirectionWorld(observation.SunAzimuth, observation.SunElevation)) >
              math::Cos(math::DegreesToRadians(SUN_TOLERANCE_DEGREES)));
        CHECK(math::Dot(sky.Celestial.DirectionToMoonWorld,
                        MakeDirectionWorld(observation.MoonAzimuth, observation.MoonElevation)) >
              math::Cos(math::DegreesToRadians(MOON_TOLERANCE_DEGREES)));
        CHECK((scene.Lights[0].Intensity > 0) == (observation.SunElevation > 0));
        CHECK((scene.Lights[1].Intensity > 0) == (observation.MoonElevation > 0));
        CHECK(sky.SolarIlluminance.X > 0);
        CHECK(sky.Celestial.LunarAngularRadiusRadians > 0);
        // The Moon lights surfaces from above the air, so its renderer illuminance is not the light's ground value.
        CHECK(sky.MoonSourceId == 2);
        CHECK(sky.LunarIlluminance.X > 0);
        if (observation.MoonElevation > 0)
        {
            CHECK(sky.LunarIlluminance.X > scene.Lights[1].Color.X * scene.Lights[1].Intensity);
        }
        gameplay::world::EarthNightSkySample background;
        REQUIRE(gameplay::world::TrySampleEarthNightSky(observation.UtcDays,
                                                        earth.LatitudeDegrees,
                                                        earth.LongitudeDegrees,
                                                        background) == true);
        CHECK(sky.Celestial.GalacticNorthWorld == background.GalacticNorthWorld);
    }
}
} // namespace ludus::first_person
