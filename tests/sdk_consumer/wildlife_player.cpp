// One trace from first-person Play, another from an independent installed engine consumer with no player sources.
#include "wildlife_fixture.h"

#if defined(LUDUS_WILDLIFE_PLAY)
#    include "player_simulation.h"
#    include <ludus/content/scene_format/playable_world.h>
#    include <ludus/gameplay/weather/weather_simulation.h>
#endif

#include <ludus/content/procedural/climate/climate_generation.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/strings/status.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/collision/triangle_mesh.h>

#include <bit>
#include <cstdio>
#include <string_view>

namespace
{
using namespace wildlife_fixture;
namespace collision = ludus::physics::collision;

constexpr uint64 LAST_TICK = uint64{SEASON_TICKS} * 2;
constexpr uint64 RELEASE_TICK = DAY_TICKS + 1;
constexpr float64 WALL_X = 3.5;
constexpr float64 DESTINATION_X = 7;
constexpr float64 BODY_RADIUS = 0.2;

struct Crossing final
{
    collision::TriangleMesh Wall;
    bool IsClosed = true;

    bool TryBuild() noexcept
    {
        constexpr usize CORNERS = 3;
        const StaticArray<math::Vector3, CORNERS> vertices{
            math::Vector3{WALL_X, -2, 0},
            math::Vector3{WALL_X, 2, 0},
            math::Vector3{WALL_X, 0, 4},
        };
        const StaticArray<uint32, CORNERS> indices{0, 1, 2};
        return collision::TriangleMesh::TryCook({vertices, indices}, {}, Wall).Result == collision::Status::Success;
    }

    static bool CanCross(void* contextOrNull, const Individual& animal, HabitatPoint target) noexcept
    {
        if (contextOrNull == nullptr)
        {
            return false;
        }
        const Crossing& crossing = *static_cast<Crossing*>(contextOrNull);
        const HabitatPoint start = animal.PositionMetres;
        const collision::BoxCastInput sweep
        {
            .CenterMesh = {start.XMetres, 0, start.ZMetres},
            .HalfExtentsMesh = {BODY_RADIUS, BODY_RADIUS, BODY_RADIUS},
            .TranslationMesh = {target.XMetres - start.XMetres, 0, target.ZMetres - start.ZMetres},
        };
        collision::BoxCastResult result;
        return crossing.IsClosed == false ||
               (crossing.Wall.CastBoxClosest(sweep, result) == collision::Status::Success && result.HasHit == false);
    }
};

bool Report(const char* message) noexcept
{
    std::fputs(message, stderr);
    std::fputs("\n", stderr);
    return false;
}

void WriteValue(uint64 value, std::FILE* stream) noexcept
{
    const HabitatSiteKeyText text = GetHabitatSiteKeyText(value);
    std::fputs(text.GetData(), stream);
}

bool TryGenerateCalendar(GeneratedClimate& outClimate) noexcept
{
    ClimateProfile profile{};
    ClimateSeason spring{};
    ClimateSeason winter{};
    ClimateSeasonState clear{};
    if (profile.Name.TryAssign("Valley") != StringStatus::Ok || spring.Name.TryAssign("Spring") != StringStatus::Ok ||
        winter.Name.TryAssign("Winter") != StringStatus::Ok || clear.Name.TryAssign("Clear") != StringStatus::Ok ||
        spring.States.TryAdd(clear) == false || winter.States.TryAdd(clear) == false ||
        profile.Seasons.TryAdd(spring) == false || profile.Seasons.TryAdd(winter) == false)
    {
        return false;
    }
    constexpr uint32 TICKS_PER_SECOND = 60;
    const ClimateGenerationParameters parameters
    {
        .ClimateId = 1,
        .Revision = 1,
        .TicksPerSecond = TICKS_PER_SECOND,
        .DomainWorld = { .MaximumX = SIDE, .MaximumZ = SIDE },
        .StartSeason = CALENDAR.StartSeason,
        .SeasonTicks = CALENDAR.SeasonTicks,
        .BlendTicks = 1,
    };
    ClimateZones zones;
    ClimateGenerationFailure failure{};
    return TryDeriveClimateZones({}, profile, { .DomainWorld = parameters.DomainWorld }, {}, zones, failure) ==
               ClimateGenerationStatus::Success &&
           TryGenerateClimate(profile, zones, parameters, outClimate, failure) == ClimateGenerationStatus::Success;
}

bool TryRun(bool shouldReportMetrics) noexcept
{
    HabitatRecipe recipe;
    BiomeSourceReport report;
    HabitatPlan plan;
    Crossing crossing;
    Population population;
    GeneratedClimate generated;
    if (TryGenerateCalendar(generated) == false)
    {
        return Report("Generate the valley spring and winter calendar before mounting habitats.");
    }
    const RegionalCalendar calendar{SEASONS,
                                    generated.Parameters.StartSeason,
                                    generated.Parameters.SeasonTicks,
                                    DAY_TICKS,
                                    LIGHT_TICKS};
    if (TryReadHabitatRecipeSource(VALLEY, recipe, report) != BiomeStatus::Success || TryPlan(recipe, plan) == false ||
        crossing.TryBuild() == false || population.TryStart(plan, calendar, POLICIES) == false ||
        population.GetMembers().GetSize() != 2)
    {
        return Report("Check the two valley populations, authored sites and wall geometry.");
    }
#if defined(LUDUS_WILDLIFE_PLAY)
    ludus::first_person::PlayerSimulation player;
    namespace weather = ludus::gameplay::weather;
    Array<uint8> bytes;
    weather::Climate climate;
    if (TryCookGeneratedClimate(generated, bytes).Status != ludus::content::weather::ClimateCookStatus::Success ||
        weather::TryLoadClimate(bytes.AsView(), climate) !=
            ludus::content::weather_format::WeatherFormatStatus::Success ||
        weather::WeatherSimulation::TryMount(climate,
                                             ludus::content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND,
                                             0,
                                             player.Weather) != weather::WeatherSimulationStatus::Success)
    {
        return Report("Mount the generated regional climate with Play's tick rate.");
    }
    player.WildlifeOrNull = &population;
    player.CanTraverseOrNull = Crossing::CanCross;
    player.WildlifeContextOrNull = &crossing;
    if (player.Start({}) == false)
    {
        return Report("Start the player and the regional calendar at the same tick.");
    }
    player.SetPaused(true);
    if (player.AdvanceScriptedTick() == true || player.Advance(time::Now(), false) == false ||
        player.Advance(time::Now(), true) == false || population.GetTrace().Tick != 0)
    {
        return Report("Pause and visibility changes must preserve the completed wildlife tick.");
    }
    player.SetPaused(false);
#endif
    uint64 elapsed = 0;
    usize peakActive = 0;
    for (uint64 tick = 1; tick <= LAST_TICK; ++tick)
    {
        crossing.IsClosed = tick < RELEASE_TICK;
        const usize budget = tick == 1 ? 0 : (tick == LAST_TICK ? 2 : 1);
        const time::Timestamp start = time::Now();
#if defined(LUDUS_WILDLIFE_PLAY)
        player.WildlifeBudget = budget;
        const bool hasAdvanced = player.AdvanceScriptedTick() == true && player.Weather.GetTick() == tick;
        static_cast<void>(player.SamplePresentedWind({static_cast<float64>(tick), 1, 2}));
#else
        const bool hasAdvanced = population.TryAdvance(
            {
                .Tick = tick,
                .Budget = budget,
            },
            Crossing::CanCross,
            &crossing);
#endif
        elapsed += time::Now().Nanoseconds - start.Nanoseconds;
        const PopulationTrace trace = population.GetTrace();
        const Individual& deer = population.GetMembers()[0];
        const Individual& fox = population.GetMembers()[1];
        if (trace.Active > peakActive)
        {
            peakActive = trace.Active;
        }
        if (hasAdvanced == false || trace.Tick != tick || trace.Updated > budget ||
            (tick == 1 && trace.Deferred != 2) || (tick == 2 && trace.Deferred != 1) ||
            (tick < RELEASE_TICK && deer.PositionMetres.XMetres >= WALL_X) ||
            (tick == DAY_TICKS && deer.IsBlocked == false) ||
            (tick == LIGHT_TICKS && (fox.IsActive == false || deer.IsActive == true)) ||
            (tick == SEASON_TICKS - 1 &&
             (deer.PositionMetres.XMetres != DESTINATION_X || fox.PositionMetres.XMetres != DESTINATION_X)) ||
            (tick == SEASON_TICKS && (trace.Season != BiomeSeason::Winter || fox.IsPresent == true)) ||
            (tick == LAST_TICK - 1 && deer.PositionMetres.XMetres != 1) ||
            (tick == LAST_TICK && fox.IsPresent == false))
        {
            WriteValue(tick, stderr);
            return Report(" Check activity, cap, deferral and the swept crossing at this hexadecimal tick.");
        }
        GenerationByteWriter checkpoint;
        if (population.TrySave(checkpoint) == false)
        {
            return Report("Save the population after its completed tick.");
        }
        checkpoint.WriteUInt8(static_cast<uint8>(trace.Season));
        checkpoint.WriteUInt8(trace.IsDay == true ? 1 : 0);
        for (const Individual& animal : population.GetMembers())
        {
            checkpoint.WriteUInt8(animal.IsActive == true ? 1 : 0);
            checkpoint.WriteUInt64(std::bit_cast<uint64>(animal.PositionMetres.XMetres));
            checkpoint.WriteUInt64(std::bit_cast<uint64>(animal.PositionMetres.ZMetres));
        }
        if (checkpoint.HasFailed() == true)
        {
            return Report("Reserve space for the tick observations.");
        }
        const GenerationDigest digest = checkpoint.ComputeDigest();
        WriteValue(tick, stdout);
        std::fputs(" ", stdout);
        for (const uint8 byte : digest.Data)
        {
            constexpr std::string_view HEX = "0123456789abcdef";
            std::fputc(HEX[byte / HEX.size()], stdout);
            std::fputc(HEX[byte % HEX.size()], stdout);
        }
        std::fputs("\n", stdout);
    }
    if (shouldReportMetrics == false)
    {
        return true;
    }
    std::fputs("Wildlife peak active, average ns/tick and reserved bytes (hex) ", stderr);
    WriteValue(peakActive, stderr);
    std::fputs(" ", stderr);
    WriteValue(elapsed / LAST_TICK, stderr);
    std::fputs(" ", stderr);
    WriteValue(population.GetReservedBytes(), stderr);
    std::fputs("\n", stderr);
    return true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    const bool shouldReportMetrics = argumentCount == 1 || std::string_view{arguments[1]} != "--trace";
    return TryRun(shouldReportMetrics) == true ? 0 : 1;
}
