// Headless first-person Play. The Editor supplies a saved .luplay file. The SDK-only check uses the same
// LUWTH fixture directly and both paths run the player's production session driver.
#include "player_file.h"
#include "player_simulation.h"
#include "weather_golden_corpus.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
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
    constexpr usize REPORT_BYTES = 1024;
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
    report.Raw("}");
    std::span<const uint8> output;
    if (report.Finish(output) != parsing::ParseStatus::Ok)
    {
        return 1;
    }
    return std::fwrite(output.data(), 1, output.size(), stdout) == output.size() ? 0 : 1;
}
