#pragma once

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/content/procedural/biome/habitat_recipe.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/wildlife/population.h>

#include <string_view>

namespace wildlife_fixture
{
using namespace ludus::foundation;
using namespace ludus::content::procedural;
using namespace ludus::gameplay::wildlife;

constexpr std::string_view VALLEY = R"({
  "schema":1, "id":"valley", "revision":1, "seed":7,
  "species":[
    {"id":"deer", "maximum_population":1,
     "sites":[{"id":"oak","kind":"refuge","maximum_sites":1},
              {"id":"grass","kind":"feeding","maximum_sites":1}],
     "corridors":[{"id":"climb","from":"oak","to":"grass","season":"spring"}]},
    {"id":"fox", "maximum_population":2,
     "sites":[{"id":"den","kind":"refuge","maximum_sites":1},
              {"id":"field","kind":"feeding","maximum_sites":1}],
     "corridors":[{"id":"hunt","from":"den","to":"field","season":"spring"}]}
  ],
  "authored_sites":[
    {"id":"old_oak","species":"deer","site":"oak","position_metres":[1,2],"capacity":2},
    {"id":"meadow","species":"deer","site":"grass","position_metres":[7,2],"capacity":2},
    {"id":"bank","species":"fox","site":"den","position_metres":[1,6],"capacity":1},
    {"id":"farm","species":"fox","site":"field","position_metres":[7,6],"capacity":1}
  ],
  "no_spawn":[{"id":"village","minimum_metres":[0,0],"maximum_metres":[0.5,8]}]
})";
constexpr uint32 SIDE = 9;
constexpr usize AREA = usize{SIDE} * SIDE;
constexpr uint32 DAY_TICKS = 12;
constexpr uint32 LIGHT_TICKS = DAY_TICKS / 2;
constexpr uint32 SEASON_TICKS = DAY_TICKS * 3;
constexpr StaticArray<BiomeSeason, 2> SEASONS{BiomeSeason::Spring, BiomeSeason::Winter};
constexpr RegionalCalendar CALENDAR{SEASONS, 0, SEASON_TICKS, DAY_TICKS, LIGHT_TICKS};
constexpr uint32 EXCESS = MAX_HABITAT_POPULATION;
constexpr StaticArray<PopulationPolicy, 2> POLICIES{
    PopulationPolicy{ .Counts = {EXCESS, 0, 0, 1} },
    PopulationPolicy{ .Counts = {EXCESS, 0, 0, 0}, .IsNocturnal = true },
};

inline bool TryPlan(const HabitatRecipe& recipe, HabitatPlan& outPlan) noexcept
{
    const StaticArray<float32, AREA> elevations{};
    EnvironmentTerrainSource terrain{};
    terrain.SourceRevision = 1;
    terrain.Grid = { .Columns = SIDE, .Rows = SIDE, .SpacingXMetres = 1, .SpacingZMetres = 1 };
    terrain.ElevationMetres = elevations;
    terrain.ShouldComputeDrainage = false;
    EnvironmentFieldSet fields;
    HabitatPlanner planner;
    HabitatSurvey survey;
    HabitatFailure failure;
    BiomeDiagnostics diagnostics;
    return TryBuildEnvironmentFieldSet({ .TerrainOrNull = &terrain }, fields) == EnvironmentFieldStatus::Success &&
           TryCreateHabitatPlanner(recipe, planner, diagnostics) == BiomeStatus::Success &&
           planner.TrySurvey(fields, {}, fields.GetDomainRegion(), survey, failure) == HabitatStatus::Success &&
           planner.TryPlan({&survey, 1}, outPlan, failure) == HabitatStatus::Success;
}

inline bool CanPass(void*, const Individual&, HabitatPoint) noexcept
{
    return true;
}
} // namespace wildlife_fixture
