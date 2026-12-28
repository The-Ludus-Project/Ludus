#include "wildlife_fixture.h"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace wildlife_fixture;

HabitatRecipe ReadRecipe()
{
    HabitatRecipe recipe;
    BiomeSourceReport report;
    const BiomeStatus status = TryReadHabitatRecipeSource(VALLEY, recipe, report);
    INFO(report.Failure.Message.View());
    REQUIRE(status == BiomeStatus::Success);
    return recipe;
}

GenerationDigest Save(const Population& population)
{
    GenerationByteWriter checkpoint;
    REQUIRE(population.TrySave(checkpoint) == true);
    return checkpoint.ComputeDigest();
}

TEST_CASE("Wildlife uses reachable refuges, group and species caps, and bounded fair admission", "[wildlife]")
{
    HabitatPlan plan;
    REQUIRE(TryPlan(ReadRecipe(), plan) == true);
    Population population;
    REQUIRE(population.TryStart(plan, CALENDAR, POLICIES) == true);
    REQUIRE(population.GetMembers().GetSize() == 2);
    CHECK(plan.GetSpecies()[0].IsLimitedByMaximum == true);
    CHECK(plan.GetSpecies()[1].PopulationLimit == 1);
    for (const Individual& animal : population.GetMembers())
    {
        CHECK(animal.PositionMetres.XMetres > 0.5);
        CHECK(plan.GetNodes(animal.Species)[0].State == HabitatNodeState::NoSpawn);
    }
    REQUIRE(population.TryAdvance({ .Tick = 1, .Budget = 0 }, CanPass) == true);
    CHECK(population.GetTrace().Deferred == 2);
    REQUIRE(population.TryAdvance({ .Tick = 2, .Budget = 1 }, CanPass) == true);
    CHECK(population.GetMembers()[0].IsPresent == true);
    CHECK(population.GetMembers()[1].IsPresent == false);
    const GenerationDigest before = Save(population);
    CHECK(population.TryAdvance({ .Tick = 2, .Budget = 1 }, CanPass) == false);
    CHECK(population.TryAdvance({ .Tick = 4, .Budget = 1 }, CanPass) == false);
    CHECK(population.TryAdvance({ .Tick = 3, .Budget = 1 }, nullptr) == false);
    CHECK(Save(population) == before);
    REQUIRE(population.TryAdvance({ .Tick = 3, .Budget = 1 }, CanPass) == true);
    CHECK(population.GetMembers()[1].IsPresent == true);
    CHECK(population.GetTrace().Deferred == 1);
}

TEST_CASE("Wildlife checkpoints preserve an in-flight return, cursor and encounter through retirement", "[wildlife]")
{
    HabitatPlan plan;
    REQUIRE(TryPlan(ReadRecipe(), plan) == true);
    Population original;
    REQUIRE(original.TryStart(plan, CALENDAR, POLICIES) == true);
    const GenerationDigest initial = Save(original);
    const IndividualId deer = original.GetMembers()[0].Id;
    CHECK(original.TryClaimEncounter(deer) == false);
    constexpr uint64 SAVE_TICK = SEASON_TICKS + 2;
    for (uint64 tick = 1; tick <= SAVE_TICK; ++tick)
    {
        REQUIRE(original.TryAdvance({ .Tick = tick, .Budget = 2 }, CanPass) == true);
    }
    const float64 position = original.GetMembers()[0].PositionMetres.XMetres;
    REQUIRE(position > 1);
    REQUIRE(position < 7);
    REQUIRE(original.TryClaimEncounter(deer) == true);
    REQUIRE(original.TrySetRetired(deer, true) == true);
    GenerationByteWriter checkpoint;
    REQUIRE(original.TrySave(checkpoint) == true);
    Population restored;
    REQUIRE(restored.TryStart(plan, CALENDAR, POLICIES) == true);
    REQUIRE(restored.TryRestore(checkpoint.GetBytes()) == true);
    CHECK(restored.GetMembers()[0].IsPresent == false);
    CHECK(restored.GetMembers()[0].PositionMetres.XMetres == position);
    CHECK(Save(restored) == Save(original));
    REQUIRE(restored.TrySetRetired(deer, false) == true);
    REQUIRE(original.TrySetRetired(deer, false) == true);
    for (uint64 tick = SAVE_TICK + 1; tick <= uint64{SEASON_TICKS} * 2; ++tick)
    {
        REQUIRE(original.TryAdvance({ .Tick = tick, .Budget = 1 }, CanPass) == true);
        REQUIRE(restored.TryAdvance({ .Tick = tick, .Budget = 1 }, CanPass) == true);
        CHECK(restored.TryClaimEncounter(deer) == false);
        CHECK(Save(restored) == Save(original));
    }
    CHECK(restored.GetMembers()[0].Id == deer);
    CHECK(restored.GetMembers()[0].IsPresent == true);
    const GenerationDigest before = Save(restored);
    CHECK(restored.TryRestore({checkpoint.GetBytes().GetDataOrNull(), checkpoint.GetBytes().GetSize() - 1}) == false);
    checkpoint.WriteUInt8(1);
    CHECK(restored.TryRestore(checkpoint.GetBytes()) == false);
    CHECK(Save(restored) == before);
    REQUIRE(restored.TryStart(plan, CALENDAR, POLICIES) == true);
    CHECK(Save(restored) == initial);
}

TEST_CASE("A retained but too-long corridor never supplies movement", "[wildlife]")
{
    HabitatRecipe recipe = ReadRecipe();
    recipe.Species[0].Corridors[0].MaximumLengthMetres = 1;
    HabitatPlan plan;
    REQUIRE(TryPlan(recipe, plan) == true);
    REQUIRE(plan.GetCorridors()[0].Reason == HabitatCorridorReason::TooLong);
    REQUIRE(plan.GetCorridors()[0].Route.Nodes.IsEmpty() == false);
    Population population;
    REQUIRE(population.TryStart(plan, CALENDAR, POLICIES) == true);
    REQUIRE(population.TryAdvance({ .Tick = 1, .Budget = 2 }, CanPass) == true);
    REQUIRE(population.TryAdvance({ .Tick = 2, .Budget = 2 }, CanPass) == true);
    CHECK(population.GetMembers()[0].PositionMetres.XMetres == 1);
    CHECK(population.GetMembers()[0].IsBlocked == true);
    CHECK(population.GetTrace().Updated == 0);
}

TEST_CASE("Empty habitat is inert and excessive reservations fail without replacing it", "[wildlife]")
{
    HabitatPlan empty;
    Population population;
    REQUIRE(population.TryStart(empty, CALENDAR, {}) == true);
    REQUIRE(population.TryAdvance({ .Tick = 1, .Budget = 0 }, CanPass) == true);
    CHECK(population.GetTrace().Active == 0);
    const GenerationDigest before = Save(population);
    HabitatRecipe recipe = ReadRecipe();
    recipe.Species[0].MaximumPopulation = EXCESS;
    for (HabitatAuthoredSite& site : recipe.AuthoredSites)
    {
        site.Capacity = MAX_WILDLIFE_MEMBERS;
    }
    HabitatPlan plan;
    REQUIRE(TryPlan(recipe, plan) == true);
    CHECK(population.TryStart(plan, CALENDAR, POLICIES) == false);
    CHECK(Save(population) == before);
}

TEST_CASE("The regional season mapping and placement checks apply before admission", "[wildlife]")
{
    HabitatPlan plan;
    REQUIRE(TryPlan(ReadRecipe(), plan) == true);
    Population population;
    RegionalCalendar calendar = CALENDAR;
    calendar.StartSeason = 1;
    REQUIRE(population.TryStart(plan, calendar, POLICIES) == true);
    CHECK(population.GetTrace().Season == BiomeSeason::Winter);
    REQUIRE(population.TryAdvance({ .Tick = 1, .Budget = 2 },
                                  [](void*, const Individual&, HabitatPoint) noexcept { return false; }) == true);
    CHECK(population.GetMembers()[0].IsPresent == false);
    CHECK(population.GetMembers()[0].IsBlocked == true);
    CHECK(population.GetTrace().Updated == 1);
    GenerationByteWriter checkpoint;
    REQUIRE(population.TrySave(checkpoint) == true);
    REQUIRE(population.TryStart(plan, CALENDAR, POLICIES) == true);
    CHECK(population.TryRestore(checkpoint.GetBytes()) == false);
}

TEST_CASE("An on-grid refuge starts travelling on the first movement update", "[wildlife]")
{
    HabitatPlan plan;
    REQUIRE(TryPlan(ReadRecipe(), plan) == true);
    Population population;
    StaticArray<PopulationPolicy, 2> policies = POLICIES;
    policies[0].StepsPerEdge = 2;
    REQUIRE(population.TryStart(plan, CALENDAR, policies) == true);
    REQUIRE(population.TryAdvance({ .Tick = 1, .Budget = 2 }, CanPass) == true);
    REQUIRE(population.TryAdvance({ .Tick = 2, .Budget = 2 }, CanPass) == true);
    CHECK(population.GetMembers()[0].PositionMetres.XMetres == 1.5);
    REQUIRE(population.TryAdvance({ .Tick = 3, .Budget = 0 }, CanPass) == true);
    CHECK(population.GetMembers()[0].PositionMetres.XMetres == 1.5);
    REQUIRE(population.TryAdvance({ .Tick = 4, .Budget = 2 }, CanPass) == true);
    CHECK(population.GetMembers()[0].PositionMetres.XMetres == 2);
}
} // namespace
