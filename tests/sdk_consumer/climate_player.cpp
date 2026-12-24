// Headless first-person Play of a generated seasonal climate (environment generation EG5). Without arguments the
// installed Ludus::ProceduralClimate generates a winter and a summer start on one ridge; the Editor passes two prepared
// .luplay files of one World instead. Both paths walk across a region boundary while a season boundary passes, and
// compare one uninterrupted route with paused, restarted and restored sessions. See
// docs/architecture/environment-generation.md#seasonal-climates-eg5-implemented.
#include "player_file.h"
#include "player_simulation.h"

#include <ludus/content/procedural/climate/climate_generation.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/content/procedural/environment/scatter.h>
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
namespace procedural = content::procedural;
namespace format = content::weather_format;

constexpr uint32 TICKS_PER_SECOND = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr float64 MILLIMETRES_PER_METRE = 1000;
/// Season and transition of the generated climates.
constexpr uint32 GENERATED_SEASON_TICKS = 600;
constexpr uint32 GENERATED_BLEND_TICKS = 60;
/// Fixed ticks per presented frame, and the length of that frame.
constexpr uint64 FRAME_TICKS = 3;
constexpr uint64 FRAME_MILLISECONDS = 50;

/// A two-season profile without stated sources, so its values are assumptions.
constexpr std::string_view PROFILE = R"({
  "schema": 1, "name": "SDK ridge", "normalsSource": "", "terrainResponseSource": "", "referenceHeight": 0,
  "temperaturePerKilometre": -6.5, "temperaturePerExposure": 6, "precipitationGainPerKilometre": 0.5,
  "windGainPerKilometre": 0.4,
  "seasons": [
    { "name": "Winter", "windFrom": 0, "states": [
      { "name": "Cold", "share": 1, "temperature": -8, "humidity": 0.8, "groundWind": 4, "cloudWind": 12,
        "cloudCoverage": 0.6, "cloudType": 0.3, "cloudDensity": 1, "fogExtinction": 0.0002, "fogScaleHeight": 120,
        "precipitation": 0.5 } ] },
    { "name": "Summer", "windFrom": 270, "states": [
      { "name": "Warm", "share": 1, "temperature": 24, "humidity": 0.45, "groundWind": 2, "cloudWind": 8,
        "cloudCoverage": 0.2, "cloudType": 0.6, "cloudDensity": 1, "fogExtinction": 0, "fogScaleHeight": 100,
        "precipitation": 0 } ] }
  ]
})";

/// Two starts on one World, and the identities of its static placements.
struct SeasonalStarts final
{
    StaticArray<Climate, 2> Climates;
    Array<uint64> Placements;
    uint32 SeasonTicks = 0;
};

/// Straight walk from outside a region to its centre while the first season ends.
struct Route final
{
    float64 StartXWorld = 0;
    float64 EndXWorld = 0;
    float64 ZWorld = 0;
    uint64 TickCount = 0;

    [[nodiscard]] float64 GetXWorld(uint64 tick) const noexcept
    {
        const float64 progress = static_cast<float64>(tick) / static_cast<float64>(TickCount);
        return StartXWorld + ((EndXWorld - StartXWorld) * progress);
    }
};

/// Weather of one route tick: channel codes and the walked region's weight.
struct RouteSample final
{
    format::WeatherChannelCodes Channels{};
    int32 RegionWeight = 0;

    [[nodiscard]] bool operator==(const RouteSample&) const noexcept = default;
};

bool Report(const char* message) noexcept
{
    std::fputs(message, stderr);
    std::fputs("\n", stderr);
    return false;
}

/// Fields of a ridge along the X axis: high in the middle, sunlit on one side and shaded on the other.
bool TryBuildRidge(procedural::EnvironmentFieldSet& outFields) noexcept
{
    constexpr uint32 SIDE_SAMPLES = 33;
    constexpr float64 SPACING_METRES = 8;
    constexpr float64 HALF_EXTENT_METRES = 128;
    constexpr float64 CREST_METRES = 90;
    constexpr float64 SLOPE = 0.6;
    Array<float32> elevations;
    for (uint32 row = 0; row < SIDE_SAMPLES; ++row)
    {
        const float64 z = (static_cast<float64>(row) * SPACING_METRES) - HALF_EXTENT_METRES;
        for (uint32 column = 0; column < SIDE_SAMPLES; ++column)
        {
            if (elevations.TryAdd(static_cast<float32>(CREST_METRES - (math::Abs(z) * SLOPE))) == false)
            {
                return false;
            }
        }
    }
    procedural::EnvironmentTerrainSource source{};
    source.SourceRevision = 1;
    source.Grid =
    {
        .Columns = SIDE_SAMPLES,
        .Rows = SIDE_SAMPLES,
        .SpacingXMetres = static_cast<float32>(SPACING_METRES),
        .SpacingZMetres = static_cast<float32>(SPACING_METRES),
    };
    source.WorldOriginXMetres = -HALF_EXTENT_METRES;
    source.WorldOriginZMetres = -HALF_EXTENT_METRES;
    source.ElevationMetres = elevations.AsView();
    source.ShouldComputeDrainage = false;
    return procedural::TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source }, outFields) ==
           procedural::EnvironmentFieldStatus::Success;
}

/// Identities of a scattered layer, which depend on the recipe and seed alone.
bool TryCollectScatter(Array<uint64>& outIdentities) noexcept
{
    constexpr uint64 SCATTER_SEED = 3463;
    constexpr int32 REGION_EXTENT = 32;
    constexpr usize MAX_PLACEMENTS = 256;
    constexpr uint32 TRANSFORM_STREAM = 3;
    const StaticArray<procedural::ScatterVariant, 1> variants = {procedural::ScatterVariant{ .ExclusionRadius = 1 }};
    procedural::ScatterLayer layer{};
    layer.Id = 1;
    layer.CellSize = 2;
    layer.Variants = variants;
    procedural::ScatterRecipe recipe{};
    recipe.Room = 1;
    recipe.Region = { .MinimumX = 0, .MinimumY = 0, .MaximumX = REGION_EXTENT, .MaximumY = REGION_EXTENT };
    recipe.Layers = {&layer, 1};
    procedural::ScatterKeys keys{};
    procedural::ScatterCellRange cells{};
    StaticArray<procedural::ScatterPlacement, MAX_PLACEMENTS> placements{};
    usize count = 0;
    if (procedural::TryMakeScatterKeys(SCATTER_SEED,
                                       { .Placement = 1, .Variant = 2, .Transform = TRANSFORM_STREAM },
                                       keys) != procedural::ScatterStatus::Success ||
        procedural::TryGetScatterCells(recipe, 0, cells) != procedural::ScatterStatus::Success ||
        procedural::TryGenerateScatter(recipe, keys, 0, cells, placements, count) != procedural::ScatterStatus::Success)
    {
        return false;
    }
    Array<uint64> identities;
    for (usize i = 0; i < count; ++i)
    {
        if (identities.TryAdd(procedural::PackScatterScope(placements[i].Identity)) == false)
        {
            return false;
        }
    }
    outIdentities = Move(identities);
    return true;
}

/// Generate both starts with the installed engine.
bool TryGenerateStarts(SeasonalStarts& outStarts) noexcept
{
    constexpr float64 DOMAIN_HALF_EXTENT_METRES = 400;
    procedural::ClimateProfile profile{};
    procedural::ClimateProfileFailure profileFailure{};
    procedural::EnvironmentFieldSet fields;
    if (procedural::TryReadClimateProfile(PROFILE, profile, profileFailure) !=
            procedural::ClimateProfileStatus::Success ||
        TryBuildRidge(fields) == false)
    {
        return Report("Check the installed climate profile reader and environment fields.");
    }
    const content::weather::WeatherBoundsMetres domain
    {
        .MinimumX = -DOMAIN_HALF_EXTENT_METRES,
        .MinimumZ = -DOMAIN_HALF_EXTENT_METRES,
        .MaximumX = DOMAIN_HALF_EXTENT_METRES,
        .MaximumZ = DOMAIN_HALF_EXTENT_METRES,
    };
    for (uint32 start = 0; start < outStarts.Climates.GetSize(); ++start)
    {
        const procedural::ClimateGenerationParameters parameters
        {
            .ClimateId = 1,
            .Revision = 1,
            .TicksPerSecond = TICKS_PER_SECOND,
            .DomainWorld = domain,
            .StartSeason = start,
            .SeasonTicks = GENERATED_SEASON_TICKS,
            .BlendTicks = GENERATED_BLEND_TICKS,
        };
        procedural::ClimateZones zones;
        procedural::GeneratedClimate generated{};
        procedural::ClimateGenerationFailure failure{};
        Array<uint8> bytes;
        if (procedural::TryDeriveClimateZones(fields, profile, { .DomainWorld = domain }, {}, zones, failure) !=
                procedural::ClimateGenerationStatus::Success ||
            procedural::TryGenerateClimate(profile, zones, parameters, generated, failure) !=
                procedural::ClimateGenerationStatus::Success ||
            generated.Assumptions.IsEmpty() == true ||
            procedural::TryCookGeneratedClimate(generated, bytes).Status !=
                content::weather::ClimateCookStatus::Success ||
            TryLoadClimate(bytes.AsView(), outStarts.Climates[start]) != format::WeatherFormatStatus::Success)
        {
            return Report("The installed climate generator refused the ridge climate.");
        }
    }
    outStarts.SeasonTicks = GENERATED_SEASON_TICKS;
    return TryCollectScatter(outStarts.Placements);
}

bool TryCollectObjects(const first_person::PlayableSnapshot& snapshot, Array<uint64>& outIdentities) noexcept
{
    Array<uint64> identities;
    for (const resources::SceneObject& object : snapshot.Scene.Objects)
    {
        if (identities.TryAdd(object.SourceId) == false)
        {
            return false;
        }
    }
    outIdentities = Move(identities);
    return true;
}

/// Load two prepared snapshots of one World, and require the same placed objects in both.
bool TryLoadStarts(char** paths, uint32 seasonTicks, SeasonalStarts& outStarts) noexcept
{
    for (usize start = 0; start < outStarts.Climates.GetSize(); ++start)
    {
        Array<uint8> bytes;
        first_person::PlayableSnapshot snapshot;
        Array<uint64> identities;
        if (first_person::ReadPlayerFile(paths[start], first_person::MAX_PLAYABLE_SNAPSHOT_BYTES, bytes) == false ||
            first_person::DecodePlayableSnapshot(bytes.AsView(), snapshot) == false ||
            TryCollectObjects(snapshot, identities) == false || identities.IsEmpty() == true)
        {
            return Report("Prepare the saved World again: a .luplay file cannot be read.");
        }
        if (start != 0 && identities != outStarts.Placements)
        {
            return Report("The start season changed the identities of placed objects.");
        }
        outStarts.Placements = Move(identities);
        outStarts.Climates[start] = Move(snapshot.Climate);
    }
    outStarts.SeasonTicks = seasonTicks;
    return true;
}

/// Walk into the first region from the west, starting outside it.
bool TryPlanRoute(const Climate& climate, uint32 seasonTicks, Route& outRoute) noexcept
{
    if (climate.GetRegions().IsEmpty() == true || seasonTicks == 0)
    {
        return Report("Generate a climate with at least one region.");
    }
    const format::WeatherBoundsWorld& bounds = climate.GetRegions()[0].BoundsWorld;
    const float64 west = static_cast<float64>(bounds.MinimumX) / MILLIMETRES_PER_METRE;
    const float64 east = static_cast<float64>(bounds.MaximumX) / MILLIMETRES_PER_METRE;
    outRoute =
    {
        .StartXWorld = west - 1,
        .EndXWorld = (west + east) * 0.5,
        .ZWorld = static_cast<float64>(bounds.MinimumZ + bounds.MaximumZ) * 0.5 / MILLIMETRES_PER_METRE,
        .TickCount = uint64{2} * seasonTicks,
    };
    return true;
}

bool TrySampleRoute(const first_person::PlayerSimulation& session, const Route& route, RouteSample& outSample) noexcept
{
    WeatherSample sample;
    const uint64 tick = session.GetTick();
    if (session.Weather.TrySample(route.GetXWorld(tick), route.ZWorld, sample) != WeatherSimulationStatus::Success ||
        sample.Tick != tick)
    {
        return false;
    }
    outSample = { .Channels = sample.Channels };
    for (const WeatherRegionWeight& weight : sample.RegionWeights)
    {
        if (weight.RegionId == session.Weather.GetClimate().GetRegions()[0].Id)
        {
            outSample.RegionWeight = weight.Weight;
        }
    }
    return true;
}

bool TryStart(const Climate& climate, first_person::PlayerSimulation& outSession) noexcept
{
    return WeatherSimulation::TryMount(climate, TICKS_PER_SECOND, 0, outSession.Weather) ==
               WeatherSimulationStatus::Success &&
           outSession.Start({}) == true;
}

/// Run the route without interruption and keep one sample per tick.
bool TryRecordRoute(const Climate& climate, const Route& route, Array<RouteSample>& outSamples) noexcept
{
    first_person::PlayerSimulation session;
    if (TryStart(climate, session) == false)
    {
        return false;
    }
    while (true)
    {
        RouteSample sample;
        if (TrySampleRoute(session, route, sample) == false || outSamples.TryAdd(sample) == false)
        {
            return false;
        }
        if (session.GetTick() == route.TickCount)
        {
            return true;
        }
        if (session.AdvanceScriptedTick() == false)
        {
            return false;
        }
    }
}

bool MatchesRoute(const first_person::PlayerSimulation& session,
                  const Route& route,
                  const Array<RouteSample>& expected) noexcept
{
    RouteSample sample;
    return TrySampleRoute(session, route, sample) == true && sample == expected[session.GetTick()];
}

/// Present frames of three ticks, pause with a long gap inside the season transition, single-step and continue.
bool TryReplayPaused(const Climate& climate,
                     const Route& route,
                     uint32 seasonTicks,
                     const Array<RouteSample>& expected) noexcept
{
    constexpr int64 PAUSE_SECONDS = 5;
    constexpr uint64 STEP_COUNT = 3;
    first_person::PlayerSimulation session;
    if (TryStart(climate, session) == false)
    {
        return false;
    }
    uint64 milliseconds = 0;
    if (session.Advance({time::Milliseconds(milliseconds).Nanoseconds}, true) == false)
    {
        return false;
    }
    bool hasPaused = false;
    while (session.GetTick() + FRAME_TICKS <= route.TickCount)
    {
        milliseconds += FRAME_MILLISECONDS;
        if (session.Advance({time::Milliseconds(milliseconds).Nanoseconds}, true) == false ||
            MatchesRoute(session, route, expected) == false)
        {
            return false;
        }
        if (hasPaused == false && session.GetTick() + STEP_COUNT > seasonTicks)
        {
            hasPaused = true;
            const uint64 pausedTick = session.GetTick();
            session.SetPaused(true);
            milliseconds +=
                static_cast<uint64>(time::Seconds(PAUSE_SECONDS).Nanoseconds / time::Milliseconds(1).Nanoseconds);
            if (session.Advance({time::Milliseconds(milliseconds).Nanoseconds}, true) == false ||
                session.GetTick() != pausedTick)
            {
                return false;
            }
            for (uint64 step = 0; step < STEP_COUNT; ++step)
            {
                if (session.Step() == false || MatchesRoute(session, route, expected) == false)
                {
                    return false;
                }
            }
            session.SetPaused(false);
            // The first running frame sets a new time baseline and runs no tick.
            if (session.Advance({time::Milliseconds(milliseconds).Nanoseconds}, true) == false)
            {
                return false;
            }
        }
    }
    return hasPaused == true;
}

/// Save inside the season transition, restore into a fresh session, and restart from the authored baseline.
bool TryReplayRestored(const Climate& climate,
                       const Route& route,
                       uint32 seasonTicks,
                       const Array<RouteSample>& expected) noexcept
{
    first_person::PlayerSimulation session;
    if (TryStart(climate, session) == false)
    {
        return false;
    }
    while (session.GetTick() + 1 < seasonTicks)
    {
        if (session.AdvanceScriptedTick() == false)
        {
            return false;
        }
    }
    Array<uint8> saved;
    first_person::PlayerSimulation restored;
    if (session.Weather.TrySaveState(saved) != WeatherSimulationStatus::Success ||
        WeatherSimulation::TryMount(climate, TICKS_PER_SECOND, 0, restored.Weather) !=
            WeatherSimulationStatus::Success ||
        restored.Weather.TryLoadState(saved.AsView()) != WeatherSimulationStatus::Success ||
        restored.Start({}) == false || restored.GetTick() + 1 != seasonTicks)
    {
        return false;
    }
    while (restored.GetTick() < route.TickCount)
    {
        if (MatchesRoute(restored, route, expected) == false || restored.AdvanceScriptedTick() == false)
        {
            return false;
        }
    }
    if (MatchesRoute(restored, route, expected) == false)
    {
        return false;
    }
    restored.Weather.ResetToAuthoredBaseline();
    return restored.Start({}) == true && restored.GetTick() == 0 && MatchesRoute(restored, route, expected) == true;
}

/// Temperature in degrees Celsius of one route sample.
float64 GetTemperature(const RouteSample& sample) noexcept
{
    return ConvertWeatherChannels(sample.Channels).TemperatureCelsius;
}

/// Replay one start and write its receipt.
bool TryPlay(const Climate& climate, uint32 seasonTicks, parsing::JsonWriter& inoutReport) noexcept
{
    Route route;
    Array<RouteSample> samples;
    if (TryPlanRoute(climate, seasonTicks, route) == false || TryRecordRoute(climate, route, samples) == false)
    {
        return Report("The seasonal route cannot be sampled.");
    }
    if (samples[0].RegionWeight != 0 || samples[route.TickCount].RegionWeight != format::FRACTION_ONE)
    {
        return Report("The route must start outside the region and end fully inside it.");
    }
    // The largest temperature step between ticks shows that neither boundary jumps.
    float64 largestStep = 0;
    bool hasFeather = false;
    for (usize tick = 1; tick < samples.GetSize(); ++tick)
    {
        largestStep =
            math::Max(largestStep, math::Abs(GetTemperature(samples[tick]) - GetTemperature(samples[tick - 1])));
        hasFeather =
            hasFeather == true || (samples[tick].RegionWeight > 0 && samples[tick].RegionWeight < format::FRACTION_ONE);
    }
    if (hasFeather == false)
    {
        return Report("The route never entered the region's feather.");
    }
    if (TryReplayPaused(climate, route, seasonTicks, samples) == false)
    {
        return Report("Pause, single step or presentation timing changed the weather.");
    }
    if (TryReplayRestored(climate, route, seasonTicks, samples) == false)
    {
        return Report("Save and load, or restart, changed the weather.");
    }
    inoutReport.Raw(R"({"revision":)");
    inoutReport.Integer(climate.GetHeader().ClimateRevision);
    inoutReport.Raw(R"(,"region":)");
    inoutReport.Integer(climate.GetRegions()[0].Id);
    inoutReport.Raw(R"(,"startCelsius":)");
    inoutReport.Number(GetTemperature(samples[0]));
    inoutReport.Raw(R"(,"seasonCelsius":)");
    inoutReport.Number(GetTemperature(samples[seasonTicks]));
    inoutReport.Raw(R"(,"largestStepCelsius":)");
    inoutReport.Number(largestStep);
    inoutReport.Raw("}");
    return true;
}

/// Whole positive decimal number; false for anything else.
bool TryReadTicks(std::string_view text, uint32& outTicks) noexcept
{
    constexpr uint32 DECIMAL_BASE = 10;
    constexpr uint32 MAX_SEASON_TICKS = 1000000;
    uint32 ticks = 0;
    for (const char digit : text)
    {
        if (digit < '0' || digit > '9' || ticks > MAX_SEASON_TICKS)
        {
            return false;
        }
        ticks = (ticks * DECIMAL_BASE) + static_cast<uint32>(digit - '0');
    }
    outTicks = ticks;
    return ticks > 0 && ticks <= MAX_SEASON_TICKS;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int SNAPSHOT_ARGUMENT_COUNT = 4;
    SeasonalStarts starts;
    uint32 seasonTicks = 0;
    const bool isGenerated = argumentCount == 1;
    if (isGenerated == false &&
        (argumentCount != SNAPSHOT_ARGUMENT_COUNT || TryReadTicks(arguments[argumentCount - 1], seasonTicks) == false))
    {
        std::fputs("Usage: ludus_climate_player [winter.luplay summer.luplay season-ticks]\n", stderr);
        return 1;
    }
    if ((isGenerated == true ? TryGenerateStarts(starts) : TryLoadStarts(arguments + 1, seasonTicks, starts)) == false)
    {
        return 1;
    }
    constexpr usize REPORT_BYTES = 1024;
    StaticArray<uint8, REPORT_BYTES> storage;
    parsing::JsonWriter report({storage.GetData(), storage.GetSize()});
    report.Raw(R"({"seasonTicks":)");
    report.Integer(starts.SeasonTicks);
    report.Raw(R"(,"placements":)");
    report.Integer(starts.Placements.GetSize());
    report.Raw(R"(,"starts":[)");
    for (usize start = 0; start < starts.Climates.GetSize(); ++start)
    {
        report.Raw(start == 0 ? "" : ",");
        if (TryPlay(starts.Climates[start], starts.SeasonTicks, report) == false)
        {
            return 1;
        }
    }
    report.Raw("]}");
    Array<uint64> after;
    if (isGenerated == true && (TryCollectScatter(after) == false || after != starts.Placements))
    {
        std::fputs("Play changed the identities of static placements.\n", stderr);
        return 1;
    }
    std::span<const uint8> output;
    if (report.Finish(output) != parsing::ParseStatus::Ok)
    {
        return 1;
    }
    return std::fwrite(output.data(), 1, output.size(), stdout) == output.size() ? 0 : 1;
}
