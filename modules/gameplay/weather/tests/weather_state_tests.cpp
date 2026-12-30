// Saved weather state: exact restore, continuation, incompatible climates and malformed saves.
#include "weather_golden_corpus.h"

#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/rain.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
namespace format = ludus::content::weather_format;
namespace weather_testing = ludus::gameplay::weather::testing;
using namespace ludus::gameplay::weather;
using ludus::foundation::Array;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr uint32 STORM = 4;
constexpr uint32 RAIN = 3;

Climate LoadGolden(uint32 presetRevision = 1)
{
    Array<uint8> bytes;
    REQUIRE(weather_testing::TryCookGoldenClimate(false, presetRevision, bytes) == true);
    Climate climate;
    REQUIRE(TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) == format::WeatherFormatStatus::Success);
    return climate;
}

WeatherSimulation Mount(const Climate& climate)
{
    WeatherSimulation simulation;
    REQUIRE(WeatherSimulation::TryMount(climate, weather_testing::GOLDEN_TICKS_PER_SECOND, 42, simulation) ==
            WeatherSimulationStatus::Success);
    return simulation;
}

Array<WeatherEvent> Advance(WeatherSimulation& inoutSimulation, uint32 ticks)
{
    Array<WeatherEvent> events;
    events.Resize(usize{ticks} * MAX_WEATHER_EVENTS_PER_TICK);
    usize count = 0;
    REQUIRE(inoutSimulation.TryAdvance(ticks, {events.GetData(), events.GetSize()}, count) ==
            WeatherSimulationStatus::Success);
    events.Resize(count);
    return events;
}

/// Mid-blend state with an interrupted local override and a pending release.
WeatherSimulation MakeBusySimulation(const Climate& climate)
{
    WeatherSimulation simulation = Mount(climate);
    WeatherOverrideCommand storm
    {
        .OverrideId = 5,
        .ApplyTick = 3,
        .Priority = 2,
        .PresetId = STORM,
        .IsGlobal = false,
        .FootprintWorld = { .MinimumX = -500000, .MinimumZ = -500000, .MaximumX = 500000, .MaximumZ = 500000 },
        .FootprintFeatherMillimetres = 100000,
        .BlendInTicks = 10,
        .HoldTicks = 0,
        .BlendOutTicks = 6,
    };
    REQUIRE(simulation.TrySubmit(storm) == WeatherSimulationStatus::Success);
    storm.ApplyTick = 8;
    storm.PresetId = RAIN;
    REQUIRE(simulation.TrySubmit(storm) == WeatherSimulationStatus::Success);
    REQUIRE(simulation.TrySubmit(
                { .Action = WeatherOverrideAction::Release, .OverrideId = 5, .ApplyTick = 30, .BlendOutTicks = 4 }) ==
            WeatherSimulationStatus::Success);
    REQUIRE(simulation.TrySubmit(
    {
        .OverrideId = 6,
        .ApplyTick = 12,
        .PresetId = RAIN,
        .BlendInTicks = 2,
        .HoldTicks = 5,
    }) == WeatherSimulationStatus::Success);
    (void)Advance(simulation, 10);
    return simulation;
}

Array<uint8> Save(const WeatherSimulation& simulation)
{
    Array<uint8> bytes;
    REQUIRE(simulation.TrySaveState(bytes) == WeatherSimulationStatus::Success);
    return bytes;
}

bool AreStatesEqual(const WeatherSimulation& left, const WeatherSimulation& right)
{
    const Array<uint8> leftBytes = Save(left);
    const Array<uint8> rightBytes = Save(right);
    if (leftBytes.GetSize() != rightBytes.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < leftBytes.GetSize(); ++i)
    {
        if (leftBytes[i] != rightBytes[i])
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("Saved state restores the same next tick, ordinal and continuation", "[weather][state]")
{
    const Climate climate = LoadGolden();
    WeatherSimulation original = MakeBusySimulation(climate);
    REQUIRE(original.GetState().ActiveOverrides.GetSize() == 1);
    REQUIRE(original.GetState().PendingCommands.GetSize() == 2);
    const Array<uint8> saved = Save(original);

    WeatherSimulation restored = Mount(climate);
    REQUIRE(restored.TryLoadState({saved.GetData(), saved.GetSize()}) == WeatherSimulationStatus::Success);
    CHECK(restored.GetTick() == original.GetTick());
    CHECK(restored.GetSeed() == original.GetSeed());
    CHECK(restored.GetState().NextEventOrdinal == original.GetState().NextEventOrdinal);
    CHECK(AreStatesEqual(original, restored) == true);

    for (uint32 step = 0; step < 40; ++step)
    {
        const Array<WeatherEvent> expected = Advance(original, 1);
        const Array<WeatherEvent> actual = Advance(restored, 1);
        REQUIRE(expected.GetSize() == actual.GetSize());
        for (usize i = 0; i < expected.GetSize(); ++i)
        {
            CHECK(expected[i] == actual[i]);
        }
        WeatherSample expectedSample;
        WeatherSample actualSample;
        REQUIRE(original.TrySample(-120.5, 64.0, expectedSample) == WeatherSimulationStatus::Success);
        REQUIRE(restored.TrySample(-120.5, 64.0, actualSample) == WeatherSimulationStatus::Success);
        CHECK(expectedSample.Channels == actualSample.Channels);
    }
}

TEST_CASE("A save for another preset revision is rejected with a reset repair", "[weather][state]")
{
    const WeatherSimulation original = MakeBusySimulation(LoadGolden(1));
    const Array<uint8> saved = Save(original);

    WeatherSimulation edited = Mount(LoadGolden(2));
    (void)Advance(edited, 3);
    const Array<uint8> before = Save(edited);
    CHECK(edited.TryLoadState({saved.GetData(), saved.GetSize()}) == WeatherSimulationStatus::IncompatibleClimate);
    CHECK(edited.GetTick() == 3);
    const Array<uint8> after = Save(edited);
    REQUIRE(before.GetSize() == after.GetSize());

    edited.ResetToAuthoredBaseline();
    CHECK(edited.GetTick() == 0);
    CHECK(edited.GetState().NextEventOrdinal == 0);
    CHECK(edited.GetState().ActiveOverrides.IsEmpty() == true);
    CHECK(edited.GetState().PendingCommands.IsEmpty() == true);
}

TEST_CASE("Malformed or unsupported saves leave the state unchanged", "[weather][state]")
{
    const Climate climate = LoadGolden();
    const WeatherSimulation original = MakeBusySimulation(climate);
    const Array<uint8> saved = Save(original);
    WeatherSimulation target = Mount(climate);

    // Every truncation fails.
    for (usize size = 0; size < saved.GetSize(); ++size)
    {
        CHECK(target.TryLoadState({saved.GetData(), size}) != WeatherSimulationStatus::Success);
    }
    Array<uint8> trailing = saved;
    trailing.Add(0);
    CHECK(target.TryLoadState({trailing.GetData(), trailing.GetSize()}) == WeatherSimulationStatus::InvalidState);

    constexpr usize VERSION_OFFSET = 8;
    Array<uint8> future = saved;
    future[VERSION_OFFSET] = 5;
    CHECK(target.TryLoadState({future.GetData(), future.GetSize()}) ==
          WeatherSimulationStatus::UnsupportedStateVersion);

    Array<uint8> wrongMagic = saved;
    wrongMagic[0] = 'X';
    CHECK(target.TryLoadState({wrongMagic.GetData(), wrongMagic.GetSize()}) == WeatherSimulationStatus::InvalidState);

    // Magic, four uint32 fields and three uint64 fields precede the tick; moving it past the blend is impossible.
    constexpr usize TICK_OFFSET = 48;
    Array<uint8> impossible = saved;
    impossible[TICK_OFFSET + 1] = 1;
    CHECK(target.TryLoadState({impossible.GetData(), impossible.GetSize()}) == WeatherSimulationStatus::InvalidState);

    // Seventy ticks of the fastest wind cannot carry the clouds this far.
    constexpr usize DISPLACEMENT_OFFSET = 64;
    Array<uint8> unreachable = saved;
    unreachable[DISPLACEMENT_OFFSET + 6] = 1;
    CHECK(target.TryLoadState({unreachable.GetData(), unreachable.GetSize()}) == WeatherSimulationStatus::InvalidState);

    CHECK(target.GetTick() == 0);
    CHECK(target.GetState().ActiveOverrides.IsEmpty() == true);
    CHECK(target.GetState().PendingCommands.IsEmpty() == true);

    WeatherSimulation unmounted;
    CHECK(unmounted.TryLoadState({saved.GetData(), saved.GetSize()}) == WeatherSimulationStatus::InvalidArgument);
    Array<uint8> ignored;
    CHECK(unmounted.TrySaveState(ignored) == WeatherSimulationStatus::InvalidArgument);
}

TEST_CASE("A save from before the cloud displacement restores with a zero displacement", "[weather][state]")
{
    const Climate climate = LoadGolden();
    const WeatherSimulation original = MakeBusySimulation(climate);
    REQUIRE(original.GetCloudDisplacementWorld() != ludus::foundation::math::Vector3d{});
    const Array<uint8> saved = Save(original);
    constexpr usize VERSION_OFFSET = 8;
    constexpr usize FILM_OFFSET = 88;
    constexpr usize SNOW_OFFSET = FILM_OFFSET + sizeof(uint32);
    // Version 3 retains the film and has no snow field.
    Array<uint8> versionThree;
    Array<uint8> versionTwo;
    for (usize i = 0; i < saved.GetSize(); ++i)
    {
        if (i < SNOW_OFFSET || i >= SNOW_OFFSET + sizeof(uint32))
        {
            versionThree.Add(saved[i]);
            if (i < FILM_OFFSET || i >= SNOW_OFFSET)
            {
                versionTwo.Add(saved[i]);
            }
        }
    }
    versionThree[VERSION_OFFSET] = 3;
    WeatherSimulation legacy = Mount(climate);
    REQUIRE(legacy.TryLoadState(versionThree.AsView()) == WeatherSimulationStatus::Success);
    CHECK(legacy.GetState().Snow == 0);
    CHECK(Save(legacy) == saved);
    // Version 1 is version 2 without the three int64 displacement fields after the event ordinal.
    constexpr usize DISPLACEMENT_OFFSET = 64;
    constexpr usize DISPLACEMENT_BYTES = 24;
    versionTwo[VERSION_OFFSET] = 2;
    WeatherSimulation previous = Mount(climate);
    REQUIRE(previous.TryLoadState(versionTwo.AsView()) == WeatherSimulationStatus::Success);
    CHECK(previous.GetState().Wetness == 0);
    CHECK(previous.GetCloudDisplacementWorld() == original.GetCloudDisplacementWorld());
    Array<uint8> versionOne;
    for (usize i = 0; i < versionTwo.GetSize(); ++i)
    {
        if (i < DISPLACEMENT_OFFSET || i >= DISPLACEMENT_OFFSET + DISPLACEMENT_BYTES)
        {
            versionOne.Add(versionTwo[i]);
        }
    }
    versionOne[VERSION_OFFSET] = 1;
    WeatherSimulation restored = Mount(climate);
    (void)Advance(restored, 5);
    REQUIRE(restored.TryLoadState(versionOne.AsView()) == WeatherSimulationStatus::Success);
    CHECK(restored.GetTick() == original.GetTick());
    CHECK(restored.GetState().PendingCommands.GetSize() == original.GetState().PendingCommands.GetSize());
    CHECK(restored.GetCloudDisplacementWorld() == ludus::foundation::math::Vector3d{});
}

TEST_CASE("A start replays accumulated weather to the state a session reaches by advancing", "[weather][state][start]")
{
    const Climate climate = LoadGolden();
    for (const uint32 tick : {0U, 1U, 7U, 40U, 333U, 2000U})
    {
        CAPTURE(tick);
        WeatherSimulation session = Mount(climate);
        (void)Advance(session, tick);
        WeatherSimulation started;
        REQUIRE(WeatherSimulation::TryMountAt(climate,
                                              weather_testing::GOLDEN_TICKS_PER_SECOND,
                                              42,
                                              { .Tick = tick },
                                              started) == WeatherSimulationStatus::Success);
        CHECK(Save(started) == Save(session));
    }
}

TEST_CASE("A start holds its preset from the baseline until its override is released", "[weather][state][start]")
{
    const Climate climate = LoadGolden();
    WeatherSimulation schedule;
    WeatherSimulation storm;
    constexpr uint32 START_TICK = 50;
    REQUIRE(WeatherSimulation::TryMountAt(climate,
                                          weather_testing::GOLDEN_TICKS_PER_SECOND,
                                          42,
                                          { .Tick = START_TICK },
                                          schedule) == WeatherSimulationStatus::Success);
    REQUIRE(WeatherSimulation::TryMountAt(climate,
                                          weather_testing::GOLDEN_TICKS_PER_SECOND,
                                          42,
                                          { .Tick = START_TICK, .HeldPresetId = STORM },
                                          storm) == WeatherSimulationStatus::Success);
    uint32 stormIndex = 0;
    REQUIRE(climate.TryFindPresetIndex(STORM, stormIndex) == true);
    WeatherSample sample;
    REQUIRE(storm.TrySample(0, 0, sample) == WeatherSimulationStatus::Success);
    CHECK(sample.Channels == climate.GetPresets()[stormIndex].Channels);
    CHECK(storm.GetState().CloudDisplacement != schedule.GetState().CloudDisplacement);

    // The saved start restores, also at the baseline tick, and continues like the simulation it came from.
    WeatherSimulation baseline;
    REQUIRE(WeatherSimulation::TryMountAt(climate,
                                          weather_testing::GOLDEN_TICKS_PER_SECOND,
                                          42,
                                          { .HeldPresetId = STORM },
                                          baseline) == WeatherSimulationStatus::Success);
    for (WeatherSimulation* source : {&baseline, &storm})
    {
        const Array<uint8> bytes = Save(*source);
        CHECK(bytes.GetSize() <= MAX_WEATHER_STATE_BYTES);
        WeatherSimulation restored = Mount(climate);
        REQUIRE(restored.TryLoadState({bytes.GetData(), bytes.GetSize()}) == WeatherSimulationStatus::Success);
        (void)Advance(restored, 25);
        (void)Advance(*source, 25);
        CHECK(Save(restored) == Save(*source));
    }

    // Releasing the start's override returns the session to the schedules.
    REQUIRE(storm.TrySubmit(
    {
        .Action = WeatherOverrideAction::Release,
        .OverrideId = WEATHER_START_OVERRIDE_ID,
        .ApplyTick = storm.GetTick() + 1,
    }) == WeatherSimulationStatus::Success);
    (void)Advance(storm, 1);
    WeatherSample scheduled;
    REQUIRE(storm.TryPreview(WeatherPreviewMode::Authored, storm.GetTick(), 0, 0, scheduled) ==
            WeatherSimulationStatus::Success);
    REQUIRE(storm.TrySample(0, 0, sample) == WeatherSimulationStatus::Success);
    CHECK(sample.Channels == scheduled.Channels);
}

TEST_CASE("A start holds its preset inside one region", "[weather][state][start]")
{
    const Climate climate = LoadGolden();
    REQUIRE(climate.GetRegions().GetSize() != 0);
    const format::WeatherRegionRecord& region = climate.GetRegions()[0];
    WeatherSimulation started;
    REQUIRE(WeatherSimulation::TryMountAt(climate,
                                          weather_testing::GOLDEN_TICKS_PER_SECOND,
                                          42,
                                          { .Tick = 5, .HeldPresetId = STORM, .RegionId = region.Id },
                                          started) == WeatherSimulationStatus::Success);
    REQUIRE(started.GetState().ActiveOverrides.GetSize() == 1);
    CHECK(started.GetState().ActiveOverrides[0].IsGlobal == false);
    CHECK(started.GetState().ActiveOverrides[0].FootprintWorld == region.BoundsWorld);
}

TEST_CASE("A start the climate cannot honour leaves the simulation unchanged", "[weather][state][start]")
{
    const Climate climate = LoadGolden();
    WeatherSimulation simulation = MakeBusySimulation(climate);
    const Array<uint8> before = Save(simulation);
    const auto mount = [&climate, &simulation](const WeatherStart& start) {
        return WeatherSimulation::TryMountAt(climate, weather_testing::GOLDEN_TICKS_PER_SECOND, 42, start, simulation);
    };
    constexpr uint32 MISSING_ID = 9999;
    CHECK(mount({ .Tick = MAX_WEATHER_START_TICK + 1 }) == WeatherSimulationStatus::InvalidArgument);
    CHECK(mount({ .HeldPresetId = MISSING_ID }) == WeatherSimulationStatus::UnknownPreset);
    CHECK(mount({ .HeldPresetId = STORM, .RegionId = MISSING_ID }) == WeatherSimulationStatus::InvalidArgument);
    CHECK(Save(simulation) == before);
}

TEST_CASE("Rain exposure follows the receiver and a wet object dries across the eave", "[weather][rain]")
{
    constexpr RainShelter ROOF{true, -2, -2, 0, 2, 3};
    constexpr uint32 TICKS = weather_testing::GOLDEN_TICKS_PER_SECOND;
    WeatherSimulation session;
    REQUIRE(WeatherSimulation::TryMountAt(LoadGolden(), TICKS, 0, { .HeldPresetId = STORM }, session) ==
            WeatherSimulationStatus::Success);
    RainSample exposed;
    RainSample inside;
    RainSample top;
    REQUIRE(TrySampleRain(session, ROOF, {0, 1, 0}, exposed) == WeatherSimulationStatus::Success);
    REQUIRE(TrySampleRain(session, ROOF, {-1, 1, 0}, inside) == WeatherSimulationStatus::Success);
    REQUIRE(TrySampleRain(session, ROOF, {-1, 3, 0}, top) == WeatherSimulationStatus::Success);
    REQUIRE(exposed.ExposedRate > 0);
    CHECK(inside.OutdoorRate == exposed.OutdoorRate);
    CHECK(inside.ExposedRate == 0);
    CHECK(top.ExposedRate == exposed.ExposedRate);
    RainSample open;
    REQUIRE(TrySampleRain(session, {}, {-1, 1, 0}, open) == WeatherSimulationStatus::Success);
    CHECK(inside.WindWorld == open.WindWorld);
    CHECK(open.ExposedRate == inside.OutdoorRate);
    CHECK(session.GetState().Wetness == 0);
    const uint32 carried = AdvanceWetness(0, exposed.ExposedRate, TICKS, TICKS);
    (void)Advance(session, TICKS);
    REQUIRE(session.GetState().Wetness == carried);
    const uint32 retained = AdvanceWetness(carried, inside.ExposedRate, TICKS, TICKS);
    CHECK(retained > 0);
    CHECK(retained < carried);
    CHECK(AdvanceWetness(retained, exposed.ExposedRate, TICKS) > retained);
    CHECK(AdvanceWetness(retained, 0, TICKS, uint64{8} * TICKS) == 0);
    CHECK(AdvanceWetness(0, 0, TICKS) == 0);
    CHECK(AdvanceWetness(0, format::MAX_PRECIPITATION_CODE, TICKS, MAX_WEATHER_START_TICK) == SATURATED_WETNESS);

    RainShelter invalid = ROOF;
    invalid.MaximumXWorld = invalid.MinimumXWorld;
    CHECK(TrySampleRain(session, invalid, {}, exposed) == WeatherSimulationStatus::InvalidArgument);
    CHECK(TrySampleRain(session, ROOF, {0, 1e9, 0}, exposed) == WeatherSimulationStatus::OutsideDomain);
    CHECK(exposed.ExposedRate == top.ExposedRate);
    Array<uint8> saved = Save(session);
    WeatherSimulation restored = Mount(LoadGolden());
    REQUIRE(restored.TryLoadState(saved.AsView()) == WeatherSimulationStatus::Success);
    CHECK(restored.GetState().Wetness == carried);
    constexpr usize FILM_HIGH_BYTE = 91;
    saved[FILM_HIGH_BYTE] = 255;
    CHECK(restored.TryLoadState(saved.AsView()) == WeatherSimulationStatus::InvalidState);
    CHECK(restored.GetState().Wetness == carried);
}

TEST_CASE("Winter phase conserves water and bounded snow accounts for every loss", "[weather][snow]")
{
    format::WeatherChannelCodes channels;
    channels.Set(format::WeatherChannel::Precipitation, 40001);
    for (int32 temperature = -1500; temperature <= 1500; ++temperature)
    {
        channels.Set(format::WeatherChannel::Temperature, temperature);
        const PrecipitationRates rates = ResolvePrecipitation(channels);
        REQUIRE(rates.Rain + rates.Snow == 40001);
        CHECK(rates.Snow == (temperature <= -1000 ? 40001U
                             : temperature >= 1000
                                 ? 0U
                                 : static_cast<uint32>((40001 * (1000 - temperature) + 1000) / 2000)));
        CHECK(rates.Melt == (temperature > 1000 ? static_cast<uint32>(temperature - 1000) * 10 : 0U));
    }
    for (const uint32 frequency : {format::MIN_TICKS_PER_SECOND, 60U, format::MAX_TICKS_PER_SECOND})
    {
        const uint32 full = GetSnowCapacity(frequency);
        CHECK(full == frequency * 3600000U);
        const PrecipitationRates light{ .Snow = 1 };
        CHECK(AdvanceSnow(0, light, { .TicksPerSecond = frequency }).Retained == 1);
        CHECK(AdvanceSnow(0, light, { .TicksPerSecond = frequency, .TickCount = uint64{3600} * frequency }).Retained ==
              full / 1000);
        const PrecipitationRates heavy{ .Snow = format::MAX_PRECIPITATION_CODE };
        const WeatherTickInterval longest{ .TicksPerSecond = frequency, .TickCount = MAX_WEATHER_START_TICK };
        const SnowBalance storm = AdvanceSnow(1, heavy, longest);
        CHECK(storm.Retained == full);
        CHECK(storm.Overflow + storm.Retained == 1 + MAX_WEATHER_START_TICK * heavy.Snow);
        CHECK(storm.Melted == 0);
        const SnowBalance thaw = AdvanceSnow(full, { .Melt = 10000 }, longest);
        CHECK(thaw.Melted == full);
        CHECK(thaw.Retained == 0);
        CHECK(thaw.Overflow == 0);
    }
}
