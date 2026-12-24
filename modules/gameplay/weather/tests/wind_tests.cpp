// Shared analytic wind: heights, calm, gusts, bounded sources, the speed cap, snapshots, gust travel, schedule
// envelopes and cloud displacement.
#include "weather_golden_corpus.h"
#include "weather_wind_corpus.h"

#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/gameplay/weather/wind.h>

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
namespace cook = ludus::content::weather;
namespace format = ludus::content::weather_format;
namespace weather_testing = ludus::gameplay::weather::testing;
using namespace ludus::gameplay::weather;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::int32;
using ludus::foundation::int64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using ludus::foundation::math::Vector3d;

constexpr uint32 TICKS_PER_SECOND = 60;
constexpr float64 GROUND_HEIGHT = 10;
constexpr float64 CLOUD_HEIGHT = 1010;

/// One climate on a 4 km domain whose default schedule the test supplies.
struct WindFixture final
{
    Array<cook::WeatherPresetSource> Presets;
    Array<cook::WeatherScheduleEntrySource> Entries;
    Array<cook::WindSourceDescription> Sources;
    uint32 LoopStartEntry = 0;
    cook::ClimateWindDescription Wind
    {
        .GroundHeightMetres = GROUND_HEIGHT,
        .CloudHeightMetres = CLOUD_HEIGHT,
        .MaximumSpeedMetresPerSecond = 200,
        .Sources = {},
    };

    void AddPreset(uint32 id, Vector3d ground, Vector3d cloud)
    {
        Presets.Add({ .Id = id, .GroundWindWorld = ground, .CloudWindWorld = cloud });
    }

    void AddEntry(uint32 presetId, uint32 holdTicks, uint32 blendTicks)
    {
        Entries.Add({ .PresetId = presetId, .HoldTicks = holdTicks, .BlendTicks = blendTicks });
    }

    [[nodiscard]] Climate Cook(bool hasWind = true)
    {
        const StaticArray<cook::WeatherScheduleSource, 1> schedules{
            cook::WeatherScheduleSource{ .Id = 1, .Entries = Entries.AsView(), .LoopStartEntry = LoopStartEntry },
        };
        Wind.Sources = Sources.AsView();
        const cook::ClimateSource source
        {
            .Id = 3,
            .TicksPerSecond = TICKS_PER_SECOND,
            .DomainWorld = { .MinimumX = -2000, .MinimumZ = -2000, .MaximumX = 2000, .MaximumZ = 2000 },
            .DefaultScheduleId = 1,
            .Presets = Presets.AsView(),
            .Schedules = schedules.AsView(),
            .Regions = {},
            .WindOrNull = hasWind == true ? &Wind : nullptr,
        };
        Array<uint8> bytes;
        const cook::ClimateCookResult result = cook::TryCookClimate(source, bytes);
        CAPTURE(static_cast<int>(result.Subject), result.SubjectId, result.Detail);
        REQUIRE(result.Status == cook::ClimateCookStatus::Success);
        Climate climate;
        REQUIRE(TryLoadClimate(bytes.AsView(), climate) == format::WeatherFormatStatus::Success);
        return climate;
    }
};

/// One preset held forever.
WindFixture MakeSteady(Vector3d ground, Vector3d cloud)
{
    WindFixture fixture;
    fixture.AddPreset(1, ground, cloud);
    fixture.AddEntry(1, 1, 0);
    return fixture;
}

WeatherSimulation Mount(const Climate& climate)
{
    WeatherSimulation simulation;
    REQUIRE(WeatherSimulation::TryMount(climate, TICKS_PER_SECOND, 1, simulation) == WeatherSimulationStatus::Success);
    return simulation;
}

void Advance(WeatherSimulation& inoutSimulation, uint32 ticks)
{
    Array<WeatherEvent> events;
    events.Resize(usize{ticks} * MAX_WEATHER_EVENTS_PER_TICK);
    usize count = 0;
    REQUIRE(inoutSimulation.TryAdvance(ticks, {events.GetData(), events.GetSize()}, count) ==
            WeatherSimulationStatus::Success);
}

WindSample Sample(const WeatherSimulation& simulation, Vector3d positionWorld)
{
    WindSample sample;
    REQUIRE(simulation.TrySampleWind(positionWorld, sample) == WeatherSimulationStatus::Success);
    CHECK(weather_testing::DoSnapshotsMatchTick(simulation, positionWorld) == true);
    return sample;
}

WindVelocityCodes GetVelocity(const WeatherSimulation& simulation, Vector3d positionWorld)
{
    return Sample(simulation, positionWorld).Velocity;
}

float64 GetSpeed(const WindVelocityCodes& velocity)
{
    return ludus::foundation::math::Length(ConvertWindVelocity(velocity));
}

cook::WindSourceDescription
MakeDirectional(uint32 id, Vector3d center, float64 radius, float64 falloff, Vector3d velocity)
{
    return
    {
        .Id = id,
        .Kind = format::WindSourceKind::Directional,
        .CenterWorld = center,
        .RadiusMetres = radius,
        .FalloffMetres = falloff,
        .VelocityWorld = velocity,
    };
}

cook::WindSourceDescription MakeRadial(uint32 id, Vector3d center, float64 radius, float64 falloff, float64 speed)
{
    return
    {
        .Id = id,
        .Kind = format::WindSourceKind::Radial,
        .CenterWorld = center,
        .RadiusMetres = radius,
        .FalloffMetres = falloff,
        .RadialSpeedMetresPerSecond = speed,
    };
}
} // namespace

TEST_CASE("Mean wind interpolates its components between the ground and cloud heights", "[weather][wind]")
{
    const WeatherSimulation simulation = Mount(MakeSteady({4, 0, -2}, {-4, 1, 10}).Cook());
    // The ground wind holds at and below its height, the cloud wind at and above its own.
    CHECK(GetVelocity(simulation, {0, -500, 0}) == WindVelocityCodes{4000, 0, -2000});
    CHECK(GetVelocity(simulation, {0, GROUND_HEIGHT, 0}) == WindVelocityCodes{4000, 0, -2000});
    CHECK(GetVelocity(simulation, {900, 260, -900}) == WindVelocityCodes{2000, 250, 1000});
    // Opposing east-west winds pass through zero without a direction jump.
    CHECK(GetVelocity(simulation, {0, 510, 0}) == WindVelocityCodes{0, 500, 4000});
    CHECK(GetVelocity(simulation, {0, CLOUD_HEIGHT, 0}) == WindVelocityCodes{-4000, 1000, 10000});
    CHECK(GetVelocity(simulation, {0, 9000, 0}) == WindVelocityCodes{-4000, 1000, 10000});
}

TEST_CASE("A climate without authored wind keeps version 1 bytes and the default heights", "[weather][wind]")
{
    const Climate climate = MakeSteady({4, 0, 0}, {8, 0, 0}).Cook(false);
    CHECK(climate.GetHeader().FormatVersion == format::FORMAT_VERSION_1);
    CHECK(climate.GetWindProfile() == format::WindProfileRecord{});
    CHECK(climate.GetWindSources().IsEmpty() == true);
    const WeatherSimulation simulation = Mount(climate);
    CHECK(GetVelocity(simulation, {0, 0, 0}) == WindVelocityCodes{4000, 0, 0});
    CHECK(GetVelocity(simulation, {0, 1000, 0}) == WindVelocityCodes{6000, 0, 0});
    CHECK(GetVelocity(simulation, {0, 2000, 0}) == WindVelocityCodes{8000, 0, 0});
}

TEST_CASE("The default cap changes no admitted climate wind", "[weather][wind]")
{
    const WeatherSimulation simulation = Mount(MakeSteady({150, 150, 150}, {-150, -150, -150}).Cook(false));
    const WindSample sample = Sample(simulation, {0, 0, 0});
    CHECK(sample.IsCapped == false);
    CHECK(sample.Velocity == WindVelocityCodes{150000, 150000, 150000});
}

TEST_CASE("Calm stays exactly zero through gusts and beside sources", "[weather][wind]")
{
    WindFixture fixture = MakeSteady({0, 0, 0}, {0, 0, 0});
    fixture.Wind.Gust =
    {
        .Strength = 1,
        .DirectionX = 1,
        .TravelSpeedMetresPerSecond = 10,
        .WavelengthMetres = 100,
    };
    fixture.Sources.Add(MakeDirectional(1, {500, 0, 0}, 100, 50, {20, 0, 0}));
    WeatherSimulation simulation = Mount(fixture.Cook());
    for (uint32 step = 0; step < 20; ++step)
    {
        const WindSample sample = Sample(simulation, {0, 40.0 * step, 7.0 * step});
        CHECK(sample.Velocity == WindVelocityCodes{});
        CHECK(sample.SourceCount == 0);
        Advance(simulation, 37);
    }
}

TEST_CASE("A gust swings about the mean and keeps its average", "[weather][wind]")
{
    WindFixture fixture = MakeSteady({10, 0, -4}, {20, 0, 0});
    fixture.Wind.Gust =
    {
        .Strength = 0.25,
        .DirectionX = -3,
        .DirectionZ = 4,
        .TravelSpeedMetresPerSecond = 25,
        .WavelengthMetres = 100,
    };
    // 100 m at 25 m/s: one gust passes in four seconds.
    constexpr uint32 PERIOD_TICKS = 240;
    WeatherSimulation simulation = Mount(fixture.Cook());
    const Vector3d positionWorld{0, 0, 0};
    CHECK(GetVelocity(simulation, positionWorld) == WindVelocityCodes{7500, 0, -3000});
    int64 sum = 0;
    int32 previous = GetVelocity(simulation, positionWorld).X;
    for (uint32 tick = 0; tick < PERIOD_TICKS; ++tick)
    {
        const WindSample sample = Sample(simulation, positionWorld);
        sum += sample.Velocity.X;
        CHECK(sample.Mean == WindVelocityCodes{10000, 0, -4000});
        // The largest slope of the pulse bounds the change per tick: no jump, also where the phase wraps.
        CHECK(ludus::foundation::math::Abs(static_cast<float64>(sample.Velocity.X - previous)) < 70);
        previous = sample.Velocity.X;
        if (tick == PERIOD_TICKS / 2)
        {
            CHECK(sample.Velocity == WindVelocityCodes{12500, 0, -5000});
        }
        Advance(simulation, 1);
    }
    CHECK(ludus::foundation::math::Abs(static_cast<float64>(sum) / PERIOD_TICKS - 10000) < 1);
    CHECK(GetVelocity(simulation, positionWorld) == WindVelocityCodes{7500, 0, -3000});
}

TEST_CASE("Directional sources fall off smoothly and add in overlaps", "[weather][wind]")
{
    WindFixture fixture = MakeSteady({1, 0, 0}, {1, 0, 0});
    fixture.Sources.Add(MakeDirectional(7, {60, 0, 0}, 100, 50, {0, 0, 8}));
    fixture.Sources.Add(MakeDirectional(2, {0, 0, 0}, 100, 50, {6, 0, 0}));
    const WeatherSimulation simulation = Mount(fixture.Cook());
    CHECK(simulation.GetClimate().GetWindSources()[0].Id == 2);
    // Full strength inside the falloff, half at its middle, and exactly zero on and beyond the radius.
    CHECK(Sample(simulation, {-50, 0, 0}).Sources == WindVelocityCodes{6000, 0, 0});
    CHECK(Sample(simulation, {-75, 0, 0}).Sources == WindVelocityCodes{3000, 0, 0});
    CHECK(Sample(simulation, {-100, 0, 0}).SourceCount == 0);
    CHECK(Sample(simulation, {-100, 0, 0}).Velocity == WindVelocityCodes{1000, 0, 0});
    // The falloff is spherical, so height bounds a source as well.
    CHECK(Sample(simulation, {0, 75, 0}).Sources.X == 3000);
    CHECK(Sample(simulation, {0, 100, 0}).SourceCount == 0);
    // Both reach full strength at x = 30.
    const WindSample overlap = Sample(simulation, {30, 0, 0});
    CHECK(overlap.SourceCount == 2);
    CHECK(overlap.Sources == WindVelocityCodes{6000, 0, 8000});
    CHECK(overlap.Velocity == WindVelocityCodes{7000, 0, 8000});
    int32 previous = 0;
    for (int32 x = -100; x <= -50; ++x)
    {
        const int32 speed = Sample(simulation, {static_cast<float64>(x), 0, 0}).Sources.X;
        CHECK(speed >= previous);
        CHECK(speed - previous <= 200);
        previous = speed;
    }
}

TEST_CASE("Opposing sources cancel exactly and leave the climate wind", "[weather][wind]")
{
    WindFixture fixture = MakeSteady({2, 0, 1}, {2, 0, 1});
    fixture.Sources.Add(MakeDirectional(1, {0, 0, 0}, 80, 30, {9.37, -1.5, 4.001}));
    fixture.Sources.Add(MakeDirectional(2, {0, 0, 0}, 80, 30, {-9.37, 1.5, -4.001}));
    const WeatherSimulation simulation = Mount(fixture.Cook());
    for (int32 x = -80; x <= 80; x += 7)
    {
        const WindSample sample = Sample(simulation, {static_cast<float64>(x), 3, 0.25 * x});
        CHECK(sample.Sources == WindVelocityCodes{});
        CHECK(sample.Velocity == WindVelocityCodes{2000, 0, 1000});
    }
}

TEST_CASE("Radial sources blow away from the centre, which itself stays calm", "[weather][wind]")
{
    WindFixture fixture = MakeSteady({0, 0, 0}, {0, 0, 0});
    fixture.Sources.Add(MakeRadial(1, {100, 20, -40}, 50, 25, 10));
    fixture.Sources.Add(MakeRadial(2, {-300, 20, 0}, 50, 25, -10));
    const WeatherSimulation simulation = Mount(fixture.Cook());
    CHECK(GetVelocity(simulation, {100, 20, -40}) == WindVelocityCodes{});
    CHECK(GetVelocity(simulation, {110, 20, -40}) == WindVelocityCodes{10000, 0, 0});
    CHECK(GetVelocity(simulation, {90, 20, -40}) == WindVelocityCodes{-10000, 0, 0});
    CHECK(GetVelocity(simulation, {100, 32, -24}) == WindVelocityCodes{0, 6000, 8000});
    // One millimetre from the centre the direction is already exact.
    CHECK(GetVelocity(simulation, {100, 20.001, -40}) == WindVelocityCodes{0, 10000, 0});
    CHECK(GetVelocity(simulation, {137.5, 20, -40}) == WindVelocityCodes{5000, 0, 0});
    CHECK(GetVelocity(simulation, {150, 20, -40}) == WindVelocityCodes{});
    CHECK(GetVelocity(simulation, {-290, 20, 0}) == WindVelocityCodes{-10000, 0, 0});
}

TEST_CASE("The cap limits the summed speed and keeps its direction", "[weather][wind]")
{
    WindFixture fixture = MakeSteady({30, 0, 0}, {30, 0, 0});
    fixture.Wind.MaximumSpeedMetresPerSecond = 25;
    fixture.Sources.Add(MakeDirectional(1, {0, 0, 0}, 100, 50, {0, 0, 40}));
    const WeatherSimulation simulation = Mount(fixture.Cook());
    const WindSample sample = Sample(simulation, {0, 0, 0});
    CHECK(sample.IsCapped == true);
    CHECK(sample.Velocity == WindVelocityCodes{15000, 0, 20000});
    CHECK(sample.Mean.X == 30000);
    CHECK(sample.Sources.Z == 40000);
    for (int32 x = -110; x <= 110; ++x)
    {
        CHECK(GetSpeed(GetVelocity(simulation, {static_cast<float64>(x), 0, 0.3 * x})) <= 25.0);
    }
}

TEST_CASE("Snapshots follow regions and overrides, and a rebase changes no wind", "[weather][wind]")
{
    Array<uint8> bytes;
    Climate climate;
    REQUIRE(weather_testing::TryCookGoldenClimate(false, 1, bytes) == true);
    REQUIRE(TryLoadClimate(bytes.AsView(), climate) == format::WeatherFormatStatus::Success);
    WeatherSimulation simulation = Mount(climate);
    // One override of both winds in a footprint, below one that replaces only the cloud wind everywhere.
    REQUIRE(simulation.TrySubmit(
    {
        .OverrideId = 1,
        .ApplyTick = 5,
        .Priority = 1,
        .PresetId = 4,
        .IsGlobal = false,
        .FootprintWorld = { .MinimumX = -900000, .MinimumZ = -300000, .MaximumX = 300000, .MaximumZ = 500000 },
        .FootprintFeatherMillimetres = 150000,
        .BlendInTicks = 40,
    }) == WeatherSimulationStatus::Success);
    REQUIRE(simulation.TrySubmit(
    {
        .OverrideId = 2,
        .ApplyTick = 9,
        .Priority = 3,
        .PresetId = 3,
        .ChannelGroups = static_cast<uint32>(format::WeatherChannelGroup::CloudWind),
        .BlendInTicks = 60,
    }) == WeatherSimulationStatus::Success);
    constexpr float64 STEP_METRES = 145;
    for (uint32 round = 0; round < 8; ++round)
    {
        for (int32 i = -13; i <= 13; ++i)
        {
            const float64 step = i;
            const Vector3d positionWorld = Vector3d{0, 650, 90} + Vector3d{STEP_METRES, 50, -31} * step;
            CHECK(weather_testing::DoSnapshotsMatchTick(simulation, positionWorld) == true);
        }
        Advance(simulation, 11);
    }
    WindSnapshot snapshot;
    REQUIRE(simulation.TryCaptureWind({1.0004, 2, -3}, snapshot) == WeatherSimulationStatus::Success);
    CHECK(snapshot.OriginWorld == Vector3d{1, 2, -3});
    CHECK(snapshot.Tick == simulation.GetTick());
    CHECK(snapshot.OverrideLayers.GetSize() == 2);
    CHECK(snapshot.OverrideLayers[0].HasGroundWind == false);
    CHECK(snapshot.CloudDisplacementWorld == simulation.GetCloudDisplacementWorld());
}

TEST_CASE("A gust reaches a downwind point after the authored delay", "[weather][wind]")
{
    Array<uint8> bytes;
    Climate climate;
    REQUIRE(weather_testing::TryCookGustClimate(bytes) == true);
    REQUIRE(TryLoadClimate(bytes.AsView(), climate) == format::WeatherFormatStatus::Success);
    const StaticArray<weather_testing::GustProbeMode, 3> modes{
        weather_testing::GustProbeMode::Tick,
        weather_testing::GustProbeMode::RebasedSnapshot,
        weather_testing::GustProbeMode::FarClock,
    };
    for (const weather_testing::GustProbeMode mode : modes)
    {
        weather_testing::GustDelayReport report;
        REQUIRE(weather_testing::TryMeasureGustDelay(climate, mode, report) == true);
        INFO("Mode " << static_cast<int>(mode) << ": authored " << report.AuthoredDelaySeconds << " s, peak "
                     << report.PeakDelaySeconds << " s, correlation lag " << report.CorrelationDelaySeconds << " s ("
                     << report.Correlation << "), across wind " << report.AcrossWindDelaySeconds << " s ("
                     << report.AcrossWindCorrelation << "), peaks " << report.UpwindPeakMetresPerSecond << " and "
                     << report.DownwindPeakMetresPerSecond << " m/s");
        CHECK(weather_testing::IsGustDelayAsAuthored(report) == true);
    }
}

TEST_CASE("A schedule authors a lull, a peak and a return to calm as a piecewise linear wind", "[weather][wind]")
{
    // Rungjiratananon, "Physics Simulation R&D at Square Enix", 2015
    // (https://www.jp.square-enix.com/tech/library/pdf/SA2015_slides.pdf), authors gusts as velocity curves over time.
    // Presets and schedule entries already hold and blend the wind, so they serve as that curve's points.
    WindFixture fixture;
    fixture.AddPreset(1, {0, 0, 0}, {0, 0, 0});
    fixture.AddPreset(2, {2, 0, 0}, {0, 0, 0});
    fixture.AddPreset(3, {14, 0, -3}, {0, 0, 0});
    fixture.AddEntry(1, 30, 60);  // Calm, then rise.
    fixture.AddEntry(2, 0, 20);   // Lull speed, then the front.
    fixture.AddEntry(3, 15, 120); // Peak, then return to calm.
    const WeatherSimulation simulation = Mount(fixture.Cook());
    struct EnvelopePoint final
    {
        uint32 Tick;
        float64 X;
        float64 Z;
    };
    constexpr usize POINT_COUNT = 6;
    const StaticArray<EnvelopePoint, POINT_COUNT> points{
        EnvelopePoint{0, 0, 0},
        EnvelopePoint{30, 0, 0},
        EnvelopePoint{90, 2, 0},
        EnvelopePoint{110, 14, -3},
        EnvelopePoint{125, 14, -3},
        EnvelopePoint{245, 0, 0},
    };
    usize segment = 0;
    for (uint32 tick = 0; tick <= points[POINT_COUNT - 1].Tick; ++tick)
    {
        while (tick > points[segment + 1].Tick)
        {
            ++segment;
        }
        const EnvelopePoint& start = points[segment];
        const EnvelopePoint& end = points[segment + 1];
        const float64 t = static_cast<float64>(tick - start.Tick) / static_cast<float64>(end.Tick - start.Tick);
        WindSample sample;
        REQUIRE(simulation.TryPreviewWind(WeatherPreviewMode::Authored, tick, {0, 0, 0}, sample) ==
                WeatherSimulationStatus::Success);
        const Vector3d velocity = ConvertWindVelocity(sample.Velocity);
        CHECK(ludus::foundation::math::Abs(velocity.X - (start.X + (end.X - start.X) * t)) < 0.0006);
        CHECK(ludus::foundation::math::Abs(velocity.Z - (start.Z + (end.Z - start.Z) * t)) < 0.0006);
    }
}

TEST_CASE("Cloud displacement integrates every speed change, reversal and loop without a jump", "[weather][wind]")
{
    WindFixture fixture;
    fixture.AddPreset(1, {0, 0, 0}, {6, 0, 0});
    fixture.AddPreset(2, {0, 0, 0}, {-6, 0.5, 3});
    fixture.AddEntry(1, 40, 20);
    fixture.AddEntry(2, 40, 20);
    fixture.Wind.Gust =
    {
        .Strength = 1,
        .DirectionX = 1,
        .TravelSpeedMetresPerSecond = 10,
        .WavelengthMetres = 100,
    };
    fixture.Sources.Add(MakeDirectional(1, {0, 1000, 0}, 500, 100, {90, 0, 0}));
    const Climate climate = fixture.Cook();
    WeatherSimulation simulation = Mount(climate);
    CHECK(simulation.GetCloudDisplacementWorld() == Vector3d{});
    constexpr uint32 LOOP_TICKS = 120;
    constexpr uint32 RUN_TICKS = 3 * LOOP_TICKS + 17;
    int64 x = 0;
    int64 y = 0;
    int64 z = 0;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        // The layer moves with the cloud wind at its anchor, without the gust or the source that crosses it.
        WeatherSample sample;
        REQUIRE(simulation.TrySample(0, 0, sample) == WeatherSimulationStatus::Success);
        x += sample.Channels.Get(format::WeatherChannel::CloudWindX);
        y += sample.Channels.Get(format::WeatherChannel::CloudWindY);
        z += sample.Channels.Get(format::WeatherChannel::CloudWindZ);
        const Vector3d before = simulation.GetCloudDisplacementWorld();
        Advance(simulation, 1);
        CHECK(simulation.GetState().CloudDisplacement == CloudDisplacementState{x, y, z});
        CHECK(ludus::foundation::math::Length(simulation.GetCloudDisplacementWorld() - before) <=
              7.0 / TICKS_PER_SECOND);
    }
    // Each loop holds and blends +6 and -6 m/s equally, so east-west returns while the south drift adds up.
    CHECK(simulation.GetCloudDisplacementWorld().Z > 3.0 * 2.9);

    WeatherSimulation chunked = Mount(climate);
    Advance(chunked, 100);
    Array<uint8> saved;
    REQUIRE(chunked.TrySaveState(saved) == WeatherSimulationStatus::Success);
    WeatherSimulation restored = Mount(climate);
    REQUIRE(restored.TryLoadState(saved.AsView()) == WeatherSimulationStatus::Success);
    CHECK(restored.GetCloudDisplacementWorld() == chunked.GetCloudDisplacementWorld());
    Advance(restored, RUN_TICKS - 100);
    CHECK(restored.GetState().CloudDisplacement == simulation.GetState().CloudDisplacement);

    restored.ResetToAuthoredBaseline();
    CHECK(restored.GetCloudDisplacementWorld() == Vector3d{});
}

TEST_CASE("Wind queries reject positions, ticks and simulations they cannot answer", "[weather][wind]")
{
    const WeatherSimulation simulation = Mount(MakeSteady({1, 0, 0}, {1, 0, 0}).Cook());
    WindSample sample{ .Tick = 99 };
    WindSnapshot snapshot;
    snapshot.Tick = 99;
    constexpr float64 NOT_A_NUMBER = std::numeric_limits<float64>::quiet_NaN();
    CHECK(simulation.TrySampleWind({2001, 0, 0}, sample) == WeatherSimulationStatus::OutsideDomain);
    CHECK(simulation.TrySampleWind({0, NOT_A_NUMBER, 0}, sample) == WeatherSimulationStatus::OutsideDomain);
    CHECK(simulation.TryPreviewWind(static_cast<WeatherPreviewMode>(9), 0, {}, sample) ==
          WeatherSimulationStatus::InvalidArgument);
    CHECK(simulation.TryCaptureWind({0, 0, NOT_A_NUMBER}, snapshot) == WeatherSimulationStatus::OutsideDomain);
    CHECK(simulation.TryCaptureWind({5000, 0, 0}, snapshot) == WeatherSimulationStatus::Success);
    CHECK(snapshot.Tick == 0);
    const WeatherSimulation empty;
    CHECK(empty.TrySampleWind({}, sample) == WeatherSimulationStatus::InvalidArgument);
    CHECK(empty.TryPreviewWind(WeatherPreviewMode::Authored, 0, {}, sample) ==
          WeatherSimulationStatus::InvalidArgument);
    CHECK(empty.TryCaptureWind({}, snapshot) == WeatherSimulationStatus::InvalidArgument);
    CHECK(empty.GetCloudDisplacementWorld() == Vector3d{});
    CHECK(sample.Tick == 99);
}
