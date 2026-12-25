// Headless first-person Play. The Editor supplies a saved .luplay file. The SDK-only check uses the same
// LUWTH fixture directly and both paths run the player's production session driver.
#include "player_file.h"
#include "player_simulation.h"
#include "weather_golden_corpus.h"
#include "weather_wind_corpus.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <cstdio>
#include <span>
#include <string_view>

namespace
{
using namespace ludus;
using namespace foundation;
using namespace gameplay::weather;
namespace format = content::weather_format;

constexpr uint64 PROBE_TICK = 40;
constexpr float64 PROBE_X_WORLD = -700;
constexpr float64 PROBE_Z_WORLD = 0;
// The ground receiver stands in the climate wind; the other one stands where both wind sources overlap.
constexpr usize RECEIVER_COUNT = 2;
constexpr StaticArray<math::Vector3d, RECEIVER_COUNT> RECEIVERS_WORLD{
    math::Vector3d{PROBE_X_WORLD, 2, PROBE_Z_WORLD},
    math::Vector3d{-200, 2, 100},
};
constexpr WeatherOverrideCommand RAIN
{
    .OverrideId = 5,
    .ApplyTick = 32,
    .PresetId = 3,
    .ChannelGroups = static_cast<uint32>(format::WeatherChannelGroup::Precipitation),
    .BlendInTicks = 4,
    .HoldTicks = 10,
    .BlendOutTicks = 4,
};

/// Weather the SDK-only check starts Play in: the storm preset held over the whole World.
constexpr WeatherStart FIXTURE_START{ .Tick = 90, .HeldPresetId = 4 };

bool LoadFixture(std::string_view path, first_person::PlayableSnapshot& outSnapshot) noexcept
{
    Array<uint8> bytes;
    Climate golden;
    if (testing::TryCookGoldenClimate(false, 1, bytes) == false ||
        TryLoadClimate(bytes.AsView(), golden) != format::WeatherFormatStatus::Success)
    {
        return false;
    }
    if (path.empty() == true)
    {
        WeatherSimulation start;
        if (WeatherSimulation::TryMountAt(golden,
                                          content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND,
                                          0,
                                          FIXTURE_START,
                                          start) != WeatherSimulationStatus::Success ||
            start.TrySaveState(outSnapshot.WeatherStart) != WeatherSimulationStatus::Success)
        {
            return false;
        }
        outSnapshot.Climate = Move(golden);
        return true;
    }
    return first_person::ReadPlayerFile(path, first_person::MAX_PLAYABLE_SNAPSHOT_BYTES, bytes) == true &&
           first_person::DecodePlayableSnapshot(bytes.AsView(), outSnapshot) == true &&
           outSnapshot.Climate.GetFingerprint() == golden.GetFingerprint();
}

int32 GetRate(const WeatherSample& sample) noexcept
{
    return sample.Channels.Get(format::WeatherChannel::Precipitation);
}

void WriteVector(const math::Vector3d& value, parsing::JsonWriter& inoutReport) noexcept
{
    inoutReport.Raw("[");
    inoutReport.Number(value.X);
    inoutReport.Raw(",");
    inoutReport.Number(value.Y);
    inoutReport.Raw(",");
    inoutReport.Number(value.Z);
    inoutReport.Raw("]");
}

/// Report the gameplay wind at each receiver, checked against what Play presents there, and the cloud tracer.
bool WriteWind(const first_person::PlayerSimulation& session, parsing::JsonWriter& inoutReport) noexcept
{
    constexpr float64 PRESENTATION_TOLERANCE = 0.02;
    inoutReport.Raw(R"(,"receivers":[)");
    for (usize i = 0; i < RECEIVER_COUNT; ++i)
    {
        WindSample sample;
        if (session.Weather.TrySampleWind(RECEIVERS_WORLD[i], sample) != WeatherSimulationStatus::Success)
        {
            return false;
        }
        const math::Vector3d windWorld = ConvertWindVelocity(sample.Velocity);
        if (math::Length(session.SamplePresentedWind(RECEIVERS_WORLD[i]) - windWorld) > PRESENTATION_TOLERANCE)
        {
            return false;
        }
        inoutReport.Raw(i == 0 ? "" : ",");
        WriteVector(windWorld, inoutReport);
    }
    inoutReport.Raw(R"(],"cloudTracer":)");
    WriteVector(session.Weather.GetCloudDisplacementWorld(), inoutReport);
    return true;
}

/// Report how long the reference gust takes to reach a downwind and an across-wind point.
bool WriteGustDelay(parsing::JsonWriter& inoutReport) noexcept
{
    Array<uint8> bytes;
    Climate climate;
    if (testing::TryCookGustClimate(bytes) == false ||
        TryLoadClimate(bytes.AsView(), climate) != format::WeatherFormatStatus::Success)
    {
        return false;
    }
    struct NamedMode final
    {
        std::string_view Name;
        testing::GustProbeMode Mode;
    };
    constexpr usize MODE_COUNT = 3;
    constexpr StaticArray<NamedMode, MODE_COUNT> MODES{
        NamedMode{R"("tick":)", testing::GustProbeMode::Tick},
        NamedMode{R"(,"rebased":)", testing::GustProbeMode::RebasedSnapshot},
        NamedMode{R"(,"farClock":)", testing::GustProbeMode::FarClock},
    };
    inoutReport.Raw(R"(,"gust":{)");
    for (const NamedMode& mode : MODES)
    {
        testing::GustDelayReport gust;
        if (testing::TryMeasureGustDelay(climate, mode.Mode, gust) == false ||
            testing::IsGustDelayAsAuthored(gust) == false)
        {
            return false;
        }
        inoutReport.Raw(mode.Name);
        inoutReport.Raw(R"({"authoredSeconds":)");
        inoutReport.Number(gust.AuthoredDelaySeconds);
        inoutReport.Raw(R"(,"peakSeconds":)");
        inoutReport.Number(gust.PeakDelaySeconds);
        inoutReport.Raw(R"(,"lagSeconds":)");
        inoutReport.Number(gust.CorrelationDelaySeconds);
        inoutReport.Raw(R"(,"correlation":)");
        inoutReport.Number(gust.Correlation);
        inoutReport.Raw(R"(,"acrossLagSeconds":)");
        inoutReport.Number(gust.AcrossWindDelaySeconds);
        inoutReport.Raw(R"(,"acrossCorrelation":)");
        inoutReport.Number(gust.AcrossWindCorrelation);
        inoutReport.Raw(R"(,"upwindPeak":)");
        inoutReport.Number(gust.UpwindPeakMetresPerSecond);
        inoutReport.Raw(R"(,"downwindPeak":)");
        inoutReport.Number(gust.DownwindPeakMetresPerSecond);
        inoutReport.Raw("}");
    }
    inoutReport.Raw("}");
    return true;
}

bool Play(const first_person::PlayableSnapshot& snapshot, bool shouldRain, parsing::JsonWriter& inoutReport) noexcept
{
    first_person::PlayerSimulation session;
    WeatherSimulation& weather = session.Weather;
    constexpr uint32 RATE = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
    if (WeatherSimulation::TryMount(snapshot.Climate, RATE, 0, weather) != WeatherSimulationStatus::Success ||
        session.Start(snapshot.Atmosphere) == false ||
        (shouldRain == true && weather.TrySubmit(RAIN) != WeatherSimulationStatus::Success))
    {
        return false;
    }

    Array<uint8> before;
    Array<uint8> after;
    WeatherSample authored;
    WeatherSample projected;
    if (weather.TrySaveState(before) != WeatherSimulationStatus::Success ||
        weather.TryPreview(WeatherPreviewMode::Authored, PROBE_TICK, PROBE_X_WORLD, PROBE_Z_WORLD, authored) !=
            WeatherSimulationStatus::Success ||
        weather.TryPreview(WeatherPreviewMode::Projected, PROBE_TICK, PROBE_X_WORLD, PROBE_Z_WORLD, projected) !=
            WeatherSimulationStatus::Success ||
        weather.TrySaveState(after) != WeatherSimulationStatus::Success || before != after || weather.GetTick() != 0 ||
        weather.GetState().NextEventOrdinal != 0 || session.GetWeatherEvents().GetSize() != 0)
    {
        return false;
    }

    // Three fixed ticks per presentation, then a paused step to the marked tick.
    constexpr uint64 FRAME_MILLISECONDS = 50;
    constexpr uint64 FRAME_COUNT = 13;
    WeatherEvent started;
    bool hasStarted = false;
    for (uint64 frame = 0; frame <= FRAME_COUNT; ++frame)
    {
        if (session.Advance({time::Milliseconds(frame * FRAME_MILLISECONDS).Nanoseconds}, true) == false)
        {
            return false;
        }
        for (const WeatherEvent& event : session.GetWeatherEvents())
        {
            if (event.Kind == WeatherEventKind::OverrideStarted)
            {
                started = event;
                hasStarted = true;
            }
        }
    }
    session.SetPaused(true);
    if (session.Advance({time::Seconds(2).Nanoseconds}, true) == false || session.GetTick() != PROBE_TICK - 1 ||
        session.Step() == false || session.GetTick() != PROBE_TICK || hasStarted != shouldRain)
    {
        return false;
    }
    WeatherSample observed;
    constexpr int32 SCHEDULE_RATE = 3 * format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    constexpr int32 RAIN_RATE = 6 * format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    if (weather.TrySample(PROBE_X_WORLD, PROBE_Z_WORLD, observed) != WeatherSimulationStatus::Success ||
        observed.Tick != PROBE_TICK || observed.Channels != projected.Channels || GetRate(authored) != SCHEDULE_RATE ||
        GetRate(observed) != (shouldRain == true ? RAIN_RATE : SCHEDULE_RATE) ||
        observed.Overrides.GetSize() != (shouldRain == true ? 1U : 0U))
    {
        return false;
    }
    inoutReport.Raw(R"({"projectedUmPerHour":)");
    inoutReport.Integer(static_cast<uint64>(GetRate(projected)));
    inoutReport.Raw(R"(,"observedUmPerHour":)");
    inoutReport.Integer(static_cast<uint64>(GetRate(observed)));
    if (WriteWind(session, inoutReport) == false)
    {
        return false;
    }
    inoutReport.Raw(R"(,"override":)");
    if (shouldRain == true)
    {
        const WeatherOverrideState& active = weather.GetState().ActiveOverrides[0];
        if (started.Tick != RAIN.ApplyTick || started.SourceId != RAIN.OverrideId || active.PresetId != RAIN.PresetId ||
            active.Phase != WeatherOverridePhase::Hold || active.HoldTicks != RAIN.HoldTicks ||
            observed.Overrides[0].OverrideId != started.SourceId)
        {
            return false;
        }
        inoutReport.Raw(R"({"id":)");
        inoutReport.Integer(started.SourceId);
        inoutReport.Raw(R"(,"preset":)");
        inoutReport.Integer(active.PresetId);
        inoutReport.Raw(R"(,"applyTick":)");
        inoutReport.Integer(started.Tick);
        inoutReport.Raw(R"(,"ordinal":)");
        inoutReport.Integer(started.Ordinal);
        inoutReport.Raw(R"(,"holdTicks":)");
        inoutReport.Integer(active.HoldTicks);
        inoutReport.Raw("}");
    }
    else
    {
        inoutReport.Raw("null");
    }
    inoutReport.Raw("}");
    return true;
}
/// Start Play as the first-person player does and report the weather it starts in; null at the climate's baseline.
bool PlayStart(const first_person::PlayableSnapshot& snapshot, parsing::JsonWriter& inoutReport) noexcept
{
    if (snapshot.WeatherStart.IsEmpty() == true)
    {
        inoutReport.Raw("null");
        return true;
    }
    first_person::PlayerSimulation session;
    WeatherSample sample;
    if (first_person::TryMountPlayableWeather(snapshot, session.Weather) != WeatherSimulationStatus::Success ||
        session.Start(snapshot.Atmosphere) == false || session.GetElapsedTicks() != 0 ||
        session.Weather.TrySample(PROBE_X_WORLD, PROBE_Z_WORLD, sample) != WeatherSimulationStatus::Success)
    {
        return false;
    }
    const uint64 startTick = session.GetTick();
    const FixedArray<WeatherOverrideState, MAX_ACTIVE_WEATHER_OVERRIDES>& overrides =
        session.Weather.GetState().ActiveOverrides;
    inoutReport.Raw(R"({"tick":)");
    inoutReport.Integer(startTick);
    inoutReport.Raw(R"(,"preset":)");
    inoutReport.Integer(overrides.IsEmpty() == true ? 0U : overrides[0].PresetId);
    inoutReport.Raw(R"(,"precipitationUmPerHour":)");
    inoutReport.Integer(static_cast<uint64>(GetRate(sample)));
    inoutReport.Raw(R"(,"cloudTracer":)");
    WriteVector(session.Weather.GetCloudDisplacementWorld(), inoutReport);
    inoutReport.Raw("}");
    // Play time begins at the start, and weather continues from it.
    session.SetPaused(true);
    return session.Step() == true && session.GetTick() == startTick + 1 && session.GetElapsedTicks() == 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    first_person::PlayableSnapshot snapshot;
    if (argumentCount > 2 || LoadFixture(argumentCount == 2 ? arguments[1] : "", snapshot) == false)
    {
        std::fputs("Prepare the saved two-region golden World and pass its .luplay file.\n", stderr);
        return 1;
    }
    Fingerprint128 handoff;
    if (testing::TryComputeHandoffDigest(snapshot.Climate, handoff) == false ||
        handoff != testing::EXPECTED_HANDOFF_DIGEST)
    {
        std::fputs("Check the valley storm handoff against the golden route in the weather guide.\n", stderr);
        return 1;
    }
    constexpr usize REPORT_BYTES = 4096;
    StaticArray<uint8, REPORT_BYTES> storage;
    parsing::JsonWriter report({storage.GetData(), storage.GetSize()});
    report.Raw(R"({"climate":)");
    report.Integer(snapshot.Climate.GetHeader().ClimateId);
    report.Raw(R"(,"revision":)");
    report.Integer(snapshot.Climate.GetHeader().ClimateRevision);
    report.Raw(R"(,"tick":)");
    report.Integer(PROBE_TICK);
    report.Raw(R"(,"xWorld":)");
    report.Number(PROBE_X_WORLD);
    report.Raw(R"(,"zWorld":)");
    report.Number(PROBE_Z_WORLD);
    report.Raw(R"(,"control":)");
    if (Play(snapshot, false, report) == false)
    {
        return 1;
    }
    report.Raw(R"(,"rain":)");
    if (Play(snapshot, true, report) == false)
    {
        return 1;
    }
    report.Raw(R"(,"start":)");
    if (PlayStart(snapshot, report) == false)
    {
        std::fputs("Play did not start in the saved weather. Choose it again in the World editor's Compare tab.\n",
                   stderr);
        return 1;
    }
    if (WriteGustDelay(report) == false)
    {
        std::fputs("The travelling gust missed its authored delay. Compare it with the weather guide.\n", stderr);
        return 1;
    }
    report.Raw("}");
    std::span<const uint8> output;
    if (report.Finish(output) != parsing::ParseStatus::Ok)
    {
        return 1;
    }
    return std::fwrite(output.data(), 1, output.size(), stdout) == output.size() ? 0 : 1;
}
