// WB08 habitat plans: two contrasting species on one terrain, limiting factors, no-spawn and authored refuges across a
// repaint, barriers with and without a way around, water, cover and biome inputs, tile orders, and failures that name
// a repair.
#include <ludus/content/procedural/biome/habitat_plan.h>

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <limits>
#include <string_view>

namespace
{
using namespace ludus::content::procedural;
namespace math = ludus::foundation::math;
namespace terrain = ludus::content::terrain;
using Catch::Matchers::WithinAbs;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using terrain::TerrainSampleAddress;
using terrain::TerrainSampleRegion;

// A 640 m by 320 m domain around the World origin, sampled every 10 m, so half of it has negative addresses.
constexpr float32 SPACING_METRES = 10.0F;
constexpr int64 HALF_COLUMNS = 32;
constexpr int64 HALF_ROWS = 16;
constexpr TerrainSampleRegion DOMAIN{{-HALF_COLUMNS, -HALF_ROWS}, {HALF_COLUMNS, HALF_ROWS}};
constexpr usize SAMPLE_COUNT = static_cast<usize>((2 * HALF_COLUMNS + 1) * (2 * HALF_ROWS + 1));
/// The ramp between valley and plateau spans the samples from -RAMP_HALF to RAMP_HALF.
constexpr int64 RAMP_HALF = 8;

/// Deer want gentle ground and shelter in the western valley; goats want the steep ramp.
constexpr std::string_view RECIPE = R"json({
  "schema": 1,
  "id": "habitat.valley",
  "revision": 1,
  "seed": 7,
  "sample_stride": 2,
  "species": [
    {
      "id": "deer",
      "minimum_suitability": 0.5,
      "suitability": [
        {"field": "terrain.slope", "units": "slope_degrees", "points": [[0, 1], [10, 1], [25, 0]]}
      ],
      "maximum_population": 1000,
      "movement": {"maximum_slope_degrees": 30, "can_cross_water": false, "reluctance": 2},
      "sites": [
        {
          "id": "meadow",
          "kind": "feeding",
          "seasons": ["spring", "summer"],
          "minimum_suitability": 0.5,
          "suitability": [
            {"field": "terrain.elevation", "units": "metres", "points": [[140, 0], [170, 1]]}
          ],
          "density_per_hectare": 5,
          "spacing_metres": 160,
          "radius_metres": 60,
          "maximum_sites": 2
        },
        {
          "id": "thicket",
          "kind": "refuge",
          "minimum_suitability": 0.5,
          "suitability": [
            {"field": "terrain.elevation", "units": "metres", "points": [[110, 1], [140, 0]]}
          ],
          "density_per_hectare": 3,
          "spacing_metres": 160,
          "radius_metres": 60,
          "maximum_sites": 2
        }
      ],
      "corridors": [
        {"id": "spring_climb", "season": "spring", "from": "thicket", "to": "meadow", "maximum_length_metres": 2000}
      ]
    },
    {
      "id": "goat",
      "minimum_suitability": 0.5,
      "suitability": [
        {"field": "terrain.slope", "units": "slope_degrees", "points": [[10, 0], [20, 1], [60, 1]]}
      ],
      "maximum_population": 5,
      "movement": {"maximum_slope_degrees": 60, "can_cross_water": false, "reluctance": 0},
      "sites": [
        {
          "id": "crag",
          "kind": "refuge",
          "density_per_hectare": 10,
          "spacing_metres": 100,
          "radius_metres": 60,
          "maximum_sites": 8
        }
      ]
    }
  ]
})json";

constexpr usize DEER = 0;
constexpr usize GOAT = 1;
constexpr usize MEADOW = 0;
constexpr usize THICKET = 1;

BiomeIdentifier MakeId(std::string_view text)
{
    BiomeIdentifier id{};
    REQUIRE(id.TryAssign(text) == ludus::foundation::StringStatus::Ok);
    return id;
}

HabitatRecipe MakeRecipe()
{
    HabitatRecipe recipe;
    BiomeSourceReport report{};
    const BiomeStatus status = TryReadHabitatRecipeSource(RECIPE, recipe, report);
    INFO(report.Failure.Property.GetView());
    INFO(report.Failure.Message.View());
    REQUIRE(status == BiomeStatus::Success);
    return recipe;
}

HabitatPlanner MakePlanner(const HabitatRecipe& recipe)
{
    HabitatPlanner planner;
    BiomeDiagnostics diagnostics;
    const BiomeStatus status = TryCreateHabitatPlanner(recipe, planner, diagnostics);
    INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Property.GetView() : std::string_view{"none"}));
    INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Message.View() : std::string_view{"none"}));
    REQUIRE(status == BiomeStatus::Success);
    return planner;
}

/// A valley at 100 m in the west, a ramp of 26.6 degrees, and a plateau at 180 m in the east.
struct World final
{
    Array<float32> Elevations;

    World()
    {
        for (int64 z = DOMAIN.Minimum.Z; z <= DOMAIN.Maximum.Z; ++z)
        {
            for (int64 x = DOMAIN.Minimum.X; x <= DOMAIN.Maximum.X; ++x)
            {
                const int64 step = math::Clamp(x + RAMP_HALF, int64{0}, 2 * RAMP_HALF);
                REQUIRE(Elevations.TryAdd(100.0F + 5.0F * static_cast<float32>(step)) == true);
            }
        }
    }

    [[nodiscard]] float32& At(TerrainSampleAddress sample)
    {
        const int64 columns = 2 * HALF_COLUMNS + 1;
        return Elevations[static_cast<usize>((sample.Z + HALF_ROWS) * columns + sample.X + HALF_COLUMNS)];
    }

    [[nodiscard]] EnvironmentTerrainSource MakeTerrain(bool hasDrainage) const
    {
        EnvironmentTerrainSource source{};
        source.SourceRevision = 1;
        source.Grid =
        {
            .Columns = static_cast<uint32>(2 * HALF_COLUMNS + 1),
            .Rows = static_cast<uint32>(2 * HALF_ROWS + 1),
            .SpacingXMetres = SPACING_METRES,
            .SpacingZMetres = SPACING_METRES,
        };
        source.DomainOriginSample = DOMAIN.Minimum;
        source.ElevationMetres = Elevations.AsView();
        source.ShouldComputeDrainage = hasDrainage;
        return source;
    }

    [[nodiscard]] EnvironmentFieldSet BuildFields(bool hasDrainage = false) const
    {
        const EnvironmentTerrainSource source = MakeTerrain(hasDrainage);
        EnvironmentFieldSet fields;
        REQUIRE(TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source }, fields) == EnvironmentFieldStatus::Success);
        return fields;
    }

    [[nodiscard]] EnvironmentFieldSet BuildTile(const TerrainSampleRegion& support) const
    {
        const EnvironmentTerrainSource source = MakeTerrain(false);
        EnvironmentFieldSet fields;
        REQUIRE(TryBuildEnvironmentTileFieldSet(
                    { .TerrainOrNull = &source },
                    {
                        .TileOriginSample = support.Minimum,
                        .TileCellsX = static_cast<uint32>(support.Maximum.X - support.Minimum.X),
                        .TileCellsZ = static_cast<uint32>(support.Maximum.Z - support.Minimum.Z),
                    },
                    fields) == EnvironmentFieldStatus::Success);
        return fields;
    }
};

HabitatSurvey Survey(const HabitatPlanner& planner,
                     const EnvironmentFieldSet& fields,
                     const HabitatSources& sources,
                     const TerrainSampleRegion& region)
{
    HabitatSurvey survey;
    HabitatFailure failure{};
    const HabitatStatus status = planner.TrySurvey(fields, sources, region, survey, failure);
    INFO(failure.Message.View());
    REQUIRE(status == HabitatStatus::Success);
    return survey;
}

HabitatPlan MakePlan(const HabitatPlanner& planner, const EnvironmentFieldSet& fields, const HabitatSources& sources)
{
    const HabitatSurvey survey = Survey(planner, fields, sources, DOMAIN);
    HabitatPlan plan;
    HabitatFailure failure{};
    const HabitatStatus status = planner.TryPlan({&survey, 1}, plan, failure);
    INFO(failure.Message.View());
    REQUIRE(status == HabitatStatus::Success);
    return plan;
}

HabitatPlan MakePlan(const HabitatRecipe& recipe, const World& world)
{
    return MakePlan(MakePlanner(recipe), world.BuildFields(), {});
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the species, then World X and Z.
const HabitatNode& GetNode(const HabitatPlan& plan, usize species, float64 xMetres, float64 zMetres)
{
    const usize node = plan.GetLattice().FindNearestNode(xMetres, zMetres);
    REQUIRE(node != HABITAT_NO_INDEX);
    return plan.GetNodes(species)[node];
}

usize CountSites(const HabitatPlan& plan, usize rule)
{
    usize count = 0;
    for (const HabitatSite& site : plan.GetSites())
    {
        count += site.Rule == rule ? 1 : 0;
    }
    return count;
}

HabitatBarrier MakeBarrier(std::string_view id, std::initializer_list<HabitatPoint> points)
{
    HabitatBarrier barrier{};
    barrier.Id = MakeId(id);
    for (const HabitatPoint& point : points)
    {
        REQUIRE(barrier.Points.TryAdd(point) == true);
    }
    return barrier;
}
} // namespace

TEST_CASE("Contrasting species explain their scores on one terrain", "[content][procedural][biome][habitat]")
{
    const World world;
    const HabitatPlanner planner = MakePlanner(MakeRecipe());
    CHECK(planner.IsChannelUsed(EnvironmentFieldChannel::Slope) == true);
    CHECK(planner.IsChannelUsed(EnvironmentFieldChannel::ClimateTemperatureNormal) == false);
    CHECK(planner.IsClassificationUsed() == false);
    const EnvironmentFieldSet fields = world.BuildFields();
    const HabitatPlan plan = MakePlan(planner, fields, {});

    REQUIRE(plan.GetSpecies().GetSize() == 2);
    CHECK(plan.GetSpecies()[DEER].Id.GetView() == "deer");
    CHECK(plan.GetSpecies()[GOAT].Id.GetView() == "goat");
    // The valley and plateau suit deer and the ramp suits goats; nowhere suits both.
    CHECK(GetNode(plan, DEER, -200, 0).State == HabitatNodeState::Reachable);
    CHECK(GetNode(plan, DEER, 200, 0).State == HabitatNodeState::Reachable);
    CHECK(GetNode(plan, DEER, 0, 0).State == HabitatNodeState::Unsuitable);
    CHECK(GetNode(plan, GOAT, 0, 0).State == HabitatNodeState::Reachable);
    CHECK(GetNode(plan, GOAT, -200, 0).State == HabitatNodeState::Unsuitable);
    const BorrowedView<const HabitatNode> deer = plan.GetNodes(DEER);
    const BorrowedView<const HabitatNode> goats = plan.GetNodes(GOAT);
    for (usize node = 0; node < deer.GetSize(); ++node)
    {
        const bool isShared =
            deer[node].State != HabitatNodeState::Unsuitable && goats[node].State != HabitatNodeState::Unsuitable;
        CHECK(isShared == false);
    }

    // Every unsuitable node is attributed to a factor.
    const HabitatScoreSummary& habitat = plan.GetSpecies()[DEER].Habitat;
    REQUIRE(habitat.Factors.GetSize() == 1);
    CHECK(GetHabitatFactorName(habitat.Factors[0].Factor) == "terrain.slope");
    CHECK(habitat.SuitableNodes + habitat.Factors[0].LimitedNodes == plan.GetLattice().GetNodeCount());
    CHECK(habitat.Factors[0].LimitedNodes > 0);

    // The inspector agrees with the survey and names the limit with its value.
    HabitatInspection inspection;
    HabitatFailure failure{};
    REQUIRE(planner.TryInspect(fields, {}, DEER, { .XMetres = 1, .ZMetres = -1 }, inspection, failure) ==
            HabitatStatus::Success);
    CHECK(inspection.Habitat.Id.GetView() == "deer");
    CHECK((inspection.Habitat.Score == GetNode(plan, DEER, 0, 0).Score) == true);
    REQUIRE(inspection.Habitat.Score.Limit == 0);
    CHECK(inspection.Habitat.Factors[0].Suitability == 0);
    // The slope field is rise per run: 5 m over 10 m.
    CHECK_THAT(inspection.Habitat.Factors[0].Value, WithinAbs(0.5, 1.0e-6));
    REQUIRE(inspection.Sites.GetSize() == 2);
    CHECK(inspection.Sites[MEADOW].Id.GetView() == "meadow");
    REQUIRE(inspection.Sites[MEADOW].Factors.GetSize() == 2);
    CHECK(inspection.Sites[MEADOW].Factors[1].Factor.IsSiteFactor == true);

    // A valley node qualifies as deer habitat, but its elevation rules out a meadow.
    REQUIRE(planner.TryInspect(fields, {}, DEER, { .XMetres = -200, .ZMetres = 0 }, inspection, failure) ==
            HabitatStatus::Success);
    CHECK(inspection.Habitat.Score.Units == HABITAT_SCORE_UNITS);
    CHECK(inspection.Habitat.Score.Limit == HABITAT_NO_FACTOR);
    CHECK(inspection.Sites[MEADOW].Score.Units == 0);
    CHECK(inspection.Sites[MEADOW].Score.Limit == 1);
    CHECK(inspection.Sites[THICKET].Score.Units == HABITAT_SCORE_UNITS);

    CHECK(planner.TryInspect(fields, {}, DEER, { .XMetres = 1000, .ZMetres = 0 }, inspection, failure) ==
          HabitatStatus::OutsideDomain);
    CHECK(planner.TryInspect(fields, {}, 2, { .XMetres = 0, .ZMetres = 0 }, inspection, failure) ==
          HabitatStatus::InvalidArgument);
}

TEST_CASE("Sites keep their spacing and share ground without counting it twice",
          "[content][procedural][biome][habitat]")
{
    const World world;
    const HabitatRecipe recipe = MakeRecipe();
    const HabitatPlan plan = MakePlan(recipe, world);
    REQUIRE(plan.GetRules().GetSize() == 3);
    CHECK(CountSites(plan, MEADOW) == 2);
    CHECK(CountSites(plan, THICKET) == 2);
    CHECK(plan.GetRules()[THICKET].ProposedSites == 2);
    CHECK(plan.GetRules()[THICKET].OverLimitCandidates + plan.GetRules()[THICKET].TooCloseCandidates > 0);
    for (const HabitatSite& site : plan.GetSites())
    {
        const HabitatSiteRule& rule =
            recipe.Species[site.Species].Sites[site.Species == DEER ? site.Rule : site.Rule - 2];
        CHECK(site.IsConnected == true);
        CHECK(site.IsSuitable == true);
        // At most the whole disc, plus the boundary nodes that lie exactly on the radius.
        const float64 radius = rule.RadiusMetres + 20.0;
        CHECK(site.Capacity <= 3.1416 * radius * radius / 10000.0 * rule.DensityPerHectare);
        for (const HabitatSite& other : plan.GetSites())
        {
            const float64 x = site.PositionMetres.XMetres - other.PositionMetres.XMetres;
            const float64 z = site.PositionMetres.ZMetres - other.PositionMetres.ZMetres;
            const bool isApart = site.Key == other.Key || site.Rule != other.Rule ||
                                 x * x + z * z >= rule.SpacingMetres * rule.SpacingMetres;
            CHECK(isApart == true);
        }
    }
    // Deer are limited by refuges or meadows, goats by their authored maximum.
    uint32 thicketCapacity = 0;
    uint32 meadowCapacity = 0;
    for (const HabitatSite& site : plan.GetSites())
    {
        thicketCapacity += site.Rule == THICKET ? site.Capacity : 0;
        meadowCapacity += site.Rule == MEADOW ? site.Capacity : 0;
    }
    CHECK(thicketCapacity > 0);
    CHECK(plan.GetSpecies()[DEER].PopulationLimit == math::Min(thicketCapacity, meadowCapacity));
    CHECK(plan.GetSpecies()[DEER].IsLimitedByMaximum == false);
    CHECK(plan.GetSpecies()[GOAT].PopulationLimit == 5);
    CHECK(plan.GetSpecies()[GOAT].IsLimitedByMaximum == true);

    // Two refuges 40 m apart split the ground between them: together they support what one covers, and no more.
    HabitatRecipe shared = recipe;
    shared.Species[DEER].Sites[THICKET].MaximumSites = 1;
    shared.Species[DEER].Sites[THICKET].SpacingMetres = 10000;
    HabitatAuthoredSite site{};
    site.Id = MakeId("west");
    site.Species = MakeId("deer");
    site.Site = MakeId("thicket");
    site.XMetres = -200;
    REQUIRE(shared.AuthoredSites.TryAdd(site) == true);
    const uint32 alone = MakePlan(shared, world).GetSpecies()[DEER].PopulationLimit;
    site.Id = MakeId("west_twin");
    REQUIRE(shared.AuthoredSites.TryAdd(site) == true);
    const HabitatPlan twins = MakePlan(shared, world);
    CHECK(CountSites(twins, THICKET) == 2);
    CHECK(twins.GetSpecies()[DEER].PopulationLimit == alone);
}

TEST_CASE("Repainting terrain keeps no-spawn regions, authored refuges and distant sites",
          "[content][procedural][biome][habitat]")
{
    World world;
    HabitatRecipe recipe = MakeRecipe();
    HabitatAuthoredSite refuge{};
    refuge.Id = MakeId("old_oak");
    refuge.Species = MakeId("deer");
    refuge.Site = MakeId("thicket");
    refuge.XMetres = -215;
    refuge.ZMetres = 84;
    refuge.HasCapacity = true;
    refuge.Capacity = 12;
    REQUIRE(recipe.AuthoredSites.TryAdd(refuge) == true);
    HabitatNoSpawnRegion village{};
    village.Id = MakeId("village");
    village.MinimumXMetres = -320;
    village.MinimumZMetres = -160;
    village.MaximumXMetres = -240;
    village.MaximumZMetres = 0;
    REQUIRE(recipe.NoSpawn.TryAdd(village) == true);
    const HabitatPlan before = MakePlan(recipe, world);

    const auto checkConstraints = [&](const HabitatPlan& plan) { // ludus-style: inferred-type: closure
        usize authored = 0;
        for (const HabitatSite& site : plan.GetSites())
        {
            const bool isInVillage = site.PositionMetres.XMetres <= village.MaximumXMetres &&
                                     site.PositionMetres.ZMetres <= village.MaximumZMetres;
            CHECK(isInVillage == false);
            if (site.IsAuthored == true)
            {
                ++authored;
                CHECK(site.AuthoredId.GetView() == "old_oak");
                CHECK(site.PositionMetres.XMetres == refuge.XMetres);
                CHECK(site.PositionMetres.ZMetres == refuge.ZMetres);
                CHECK(site.Capacity == refuge.Capacity);
            }
        }
        CHECK(authored == 1);
        CHECK(GetNode(plan, DEER, -300, -100).State == HabitatNodeState::NoSpawn);
    };
    checkConstraints(before);
    CHECK(before.GetSpecies()[DEER].Habitat.NoSpawnNodes > 0);

    // A cliff field over the authored refuge makes its ground unsuitable; the refuge stays and says so.
    for (int64 z = 4; z <= 12; ++z)
    {
        for (int64 x = -26; x <= -17; ++x)
        {
            world.At({ .X = x, .Z = z }) += static_cast<float32>(((x % 4) + 4) % 4) * 15.0F;
        }
    }
    const HabitatPlan after = MakePlan(recipe, world);
    checkConstraints(after);
    CHECK(before.GetDigest() != after.GetDigest());
    usize sharedPlateauSites = 0;
    for (const HabitatSite& site : before.GetSites())
    {
        for (const HabitatSite& other : after.GetSites())
        {
            if (site.Key != other.Key)
            {
                continue;
            }
            // Meadows lie on the untouched plateau.
            sharedPlateauSites += site.Rule == MEADOW ? 1 : 0;
            if (site.Rule == MEADOW)
            {
                CHECK(site.Capacity == other.Capacity);
                CHECK(site.PositionMetres.XMetres == other.PositionMetres.XMetres);
            }
            if (site.IsAuthored == true)
            {
                CHECK(site.IsSuitable == true);
                CHECK(other.IsSuitable == false);
            }
        }
    }
    CHECK(sharedPlateauSites == CountSites(before, MEADOW));

    // A new seed proposes other keys but keeps the authored one.
    HabitatRecipe reseeded = recipe;
    reseeded.Seed = 8;
    const HabitatPlan other = MakePlan(reseeded, world);
    checkConstraints(other);
    for (const HabitatSite& site : after.GetSites())
    {
        bool isKept = false;
        for (const HabitatSite& candidate : other.GetSites())
        {
            isKept = isKept == true || candidate.Key == site.Key;
        }
        CHECK(isKept == site.IsAuthored);
    }
}

TEST_CASE("Removed proposals stay removed and report when they no longer match",
          "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    const HabitatPlan before = MakePlan(recipe, world);
    const uint64 removed = before.GetSites()[0].Key;
    REQUIRE(recipe.RemovedSites.TryAdd(removed) == true);
    REQUIRE(recipe.RemovedSites.TryAdd(uint64{42}) == true);
    const HabitatPlan after = MakePlan(recipe, world);
    for (const HabitatSite& site : after.GetSites())
    {
        CHECK(site.Key != removed);
    }
    CHECK(after.GetRules()[before.GetSites()[0].Rule].RemovedSites == 1);
    REQUIRE(after.GetUnmatchedRemovals().GetSize() == 1);
    CHECK(after.GetUnmatchedRemovals()[0] == 42);
}

TEST_CASE("Barriers offer an alternate or leave the corridor unresolved", "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    const HabitatPlan open = MakePlan(recipe, world);
    REQUIRE(open.GetCorridors().GetSize() == 2);
    for (const HabitatCorridor& corridor : open.GetCorridors())
    {
        CHECK(corridor.Status == HabitatCorridorStatus::Open);
        CHECK(corridor.Reason == HabitatCorridorReason::None);
        CHECK(corridor.Barrier == HABITAT_NO_INDEX);
        CHECK(corridor.BlockedRoute.Nodes.IsEmpty() == true);
        REQUIRE(corridor.Route.Nodes.GetSize() > 1);
        const HabitatSite& from = open.GetSites()[corridor.FromSite];
        const HabitatSite& to = open.GetSites()[corridor.Route.ToSite];
        CHECK(from.Rule == THICKET);
        CHECK(to.Rule == MEADOW);
        CHECK(corridor.Route.Nodes[0].X == from.Sample.X);
        CHECK(corridor.Route.Nodes.GetLast().X == to.Sample.X);
    }

    // A wall with a gap at the southern edge crosses every direct route.
    REQUIRE(recipe.Barriers.TryAdd(MakeBarrier("wall", {{0, -500}, {0, 130}})) == true);
    const HabitatPlan around = MakePlan(recipe, world);
    REQUIRE(around.GetCorridors().GetSize() == open.GetCorridors().GetSize());
    for (usize i = 0; i < around.GetCorridors().GetSize(); ++i)
    {
        const HabitatCorridor& corridor = around.GetCorridors()[i];
        CHECK(corridor.Key == open.GetCorridors()[i].Key);
        CHECK(corridor.Status == HabitatCorridorStatus::Alternate);
        REQUIRE(corridor.Barrier == 0);
        CHECK(around.GetBarriers()[corridor.Barrier].GetView() == "wall");
        CHECK_THAT(corridor.CrossingMetres.XMetres, WithinAbs(0.0, 1.0e-9));
        CHECK(corridor.BlockedRoute.LengthMetres == open.GetCorridors()[i].Route.LengthMetres);
        bool isThroughGap = false;
        for (const TerrainSampleAddress& node : corridor.Route.Nodes)
        {
            isThroughGap = isThroughGap == true || (node.X == 0 && node.Z * 10 > 130);
        }
        CHECK(isThroughGap == true);
    }
    CHECK(around.GetSpecies()[DEER].DisconnectedNodes == 0);

    // Without the gap the plateau remains eligible ground, but no refuge reaches it.
    recipe.Barriers[0] = MakeBarrier("wall", {{0, -500}, {0, 500}});
    const HabitatPlan split = MakePlan(recipe, world);
    CHECK(split.GetSpecies()[DEER].Habitat.SuitableNodes == open.GetSpecies()[DEER].Habitat.SuitableNodes);
    CHECK(GetNode(split, DEER, 200, 0).State == HabitatNodeState::Disconnected);
    CHECK((GetNode(split, DEER, 200, 0).Score == GetNode(open, DEER, 200, 0).Score) == true);
    CHECK(GetNode(split, DEER, -200, 0).State == HabitatNodeState::Reachable);
    CHECK(split.GetSpecies()[DEER].DisconnectedGroupCount == 1);
    // Spring needs meadows, and no meadow can be reached.
    CHECK(split.GetSpecies()[DEER].PopulationLimit == 0);
    bool hasDisconnectedGroup = false;
    for (const HabitatGroup& group : split.GetGroups())
    {
        if (group.Species == DEER && group.HasRefuge == false)
        {
            hasDisconnectedGroup = true;
            CHECK(group.Barrier == 0);
            CHECK(group.EligibleNodes == split.GetSpecies()[DEER].DisconnectedNodes);
        }
        if (group.Species == DEER && group.HasRefuge == true)
        {
            CHECK(group.LimitKind == HabitatSiteKind::Feeding);
            CHECK(group.LimitSeason == BiomeSeason::Spring);
        }
    }
    CHECK(hasDisconnectedGroup == true);
    for (const HabitatSite& site : split.GetSites())
    {
        CHECK(site.IsConnected == (site.Rule != MEADOW));
    }
    for (const HabitatCorridor& corridor : split.GetCorridors())
    {
        CHECK(corridor.Status == HabitatCorridorStatus::Unresolved);
        CHECK(corridor.Reason == HabitatCorridorReason::Barrier);
        CHECK(corridor.Barrier == 0);
        CHECK(corridor.Route.Nodes.IsEmpty() == true);
        CHECK(corridor.BlockedRoute.Nodes.IsEmpty() == false);
    }

    // A barrier for another species does not block deer.
    REQUIRE(recipe.Barriers[0].Species.TryAdd(MakeId("goat")) == true);
    CHECK(MakePlan(recipe, world).GetCorridors()[0].Status == HabitatCorridorStatus::Open);
}

TEST_CASE("Corridors name slopes, length and missing sites as separate reasons",
          "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    recipe.Species[DEER].Corridors[0].MaximumLengthMetres = 50;
    const HabitatPlan tooLong = MakePlan(recipe, world);
    CHECK(tooLong.GetCorridors()[0].Reason == HabitatCorridorReason::TooLong);
    CHECK(tooLong.GetCorridors()[0].Route.LengthMetres > 50);

    // Crossing the ramp diagonally lowers its 26.6 degrees to 19.5, so 20 degrees still connects and 15 does not.
    // The ground, not a barrier, then separates the deer.
    recipe.Species[DEER].Corridors[0].MaximumLengthMetres = 2000;
    recipe.Species[DEER].Movement.MaximumSlopeDegrees = 20;
    CHECK(MakePlan(recipe, world).GetCorridors()[0].Status == HabitatCorridorStatus::Open);
    recipe.Species[DEER].Movement.MaximumSlopeDegrees = 15;
    const HabitatPlan steep = MakePlan(recipe, world);
    CHECK(steep.GetCorridors()[0].Reason == HabitatCorridorReason::Ground);
    CHECK(GetNode(steep, DEER, 200, 0).State == HabitatNodeState::Disconnected);

    // No ground reaches 1000 m, so the rule has no meadow and says why.
    recipe.Species[DEER].Sites[MEADOW].Suitability.Curves[0].Curve.Points[0].Value = 1000;
    recipe.Species[DEER].Sites[MEADOW].Suitability.Curves[0].Curve.Points[1].Value = 1100;
    const HabitatPlan absent = MakePlan(recipe, world);
    CHECK(CountSites(absent, MEADOW) == 0);
    const HabitatScoreSummary& ground = absent.GetRules()[MEADOW].Ground;
    CHECK(ground.SuitableNodes == 0);
    CHECK(GetHabitatFactorName(ground.Factors[1].Factor) == "terrain.elevation");
    CHECK(ground.Factors[1].LimitedNodes > 0);
    CHECK(ground.Factors[0].LimitedNodes + ground.Factors[1].LimitedNodes == absent.GetLattice().GetNodeCount());
    for (const HabitatCorridor& corridor : absent.GetCorridors())
    {
        CHECK(corridor.Status == HabitatCorridorStatus::Unresolved);
        CHECK(corridor.Reason == HabitatCorridorReason::NoSite);
    }
}

TEST_CASE("Water limits habitat, blocks movement and stays optional", "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    HabitatCurve curve{};
    curve.Source = HabitatFactorSource::WaterDistance;
    curve.Curve.Units = BiomeCurveUnits::Metres;
    REQUIRE(curve.Curve.Points.TryAdd({ .Value = 100, .Suitability = 1 }) == true);
    REQUIRE(curve.Curve.Points.TryAdd({ .Value = 200, .Suitability = 0 }) == true);
    REQUIRE(recipe.Species[DEER].Suitability.Curves.TryAdd(curve) == true);
    CHECK(IsHabitatWaterUsed(recipe) == true);
    const HabitatPlanner planner = MakePlanner(recipe);
    const EnvironmentFieldSet fields = world.BuildFields();

    // Unbound water leaves the scores alone, but the plan shows the factor as unbound.
    const HabitatPlan dry = MakePlan(planner, fields, {});
    const HabitatPlan baseline = MakePlan(MakeRecipe(), world);
    CHECK(dry.GetSpecies()[DEER].Habitat.SuitableNodes == baseline.GetSpecies()[DEER].Habitat.SuitableNodes);
    REQUIRE(dry.GetSpecies()[DEER].Habitat.Factors.GetSize() == 2);
    CHECK(dry.GetSpecies()[DEER].Habitat.Factors[1].Factor.IsBound == false);
    CHECK(dry.GetSpecies()[DEER].Habitat.Factors[1].LimitedNodes == 0);

    // One wet column, between two columns of planning nodes, splits the terrain; no bridge crosses it.
    Array<uint8> mask;
    REQUIRE(mask.TryResize(SAMPLE_COUNT) == true);
    const usize columns = static_cast<usize>(2 * HALF_COLUMNS + 1);
    const usize streamColumn = static_cast<usize>(HALF_COLUMNS - 13);
    for (usize i = streamColumn; i < SAMPLE_COUNT; i += columns)
    {
        mask[i] = 1;
    }
    HabitatWater water;
    HabitatFailure failure{};
    REQUIRE(TryBuildHabitatWater(fields, mask.AsView(), water, failure) == HabitatStatus::Success);
    CHECK(water.GetWetSampleCount() == static_cast<uint64>(2 * HALF_ROWS + 1));
    CHECK(water.GetDistancesMetres()[streamColumn] == 0.0F);
    CHECK_THAT(water.GetDistancesMetres()[streamColumn + 7], WithinAbs(70.0, 1.0e-4));
    const HabitatPlan wet = MakePlan(planner, fields, { .WaterOrNull = &water });
    CHECK(GetNode(wet, DEER, 200, 0).State == HabitatNodeState::Unsuitable);
    CHECK(GetNode(wet, DEER, 200, 0).Score.Limit == 1);
    CHECK(GetNode(wet, DEER, -180, 0).State == HabitatNodeState::Reachable);
    const usize west = wet.GetLattice().FindNearestNode(-160, 0);
    const usize east = wet.GetLattice().FindNearestNode(-100, 0);
    CHECK(wet.GetNodes(DEER)[west].State != HabitatNodeState::Unsuitable);
    CHECK(wet.GetNodes(DEER)[east].State != HabitatNodeState::Unsuitable);
    usize deerGroups = 0;
    for (const HabitatGroup& group : wet.GetGroups())
    {
        deerGroups += group.Species == DEER ? 1 : 0;
    }
    CHECK(deerGroups == 2);

    HabitatRecipe swimmers = recipe;
    swimmers.Species[DEER].Movement.CanCrossWater = true;
    const HabitatPlan crossed = MakePlan(MakePlanner(swimmers), fields, { .WaterOrNull = &water });
    CHECK(crossed.GetSpecies()[DEER].DisconnectedNodes == 0);

    REQUIRE(mask.TryResize(1) == true);
    CHECK(TryBuildHabitatWater(fields, mask.AsView(), water, failure) == HabitatStatus::InvalidArgument);
    CHECK(failure.Repair.View().empty() == false);
}

TEST_CASE("The distance to water is exact in every direction", "[content][procedural][biome][habitat]")
{
    const World world;
    const EnvironmentFieldSet fields = world.BuildFields();
    const usize columns = static_cast<usize>(2 * HALF_COLUMNS + 1);
    Array<uint8> mask;
    REQUIRE(mask.TryResize(SAMPLE_COUNT) == true);
    HabitatWater water;
    HabitatFailure failure{};
    REQUIRE(TryBuildHabitatWater(fields, mask.AsView(), water, failure) == HabitatStatus::Success);
    CHECK(water.GetDistancesMetres()[0] == HABITAT_NO_WATER_DISTANCE_METRES);
    const Array<usize> wet = {3, 700, 701, 1200, 2100};
    for (const usize index : wet)
    {
        mask[index] = 1;
    }
    REQUIRE(TryBuildHabitatWater(fields, mask.AsView(), water, failure) == HabitatStatus::Success);
    for (usize i = 0; i < SAMPLE_COUNT; ++i)
    {
        float64 nearest = std::numeric_limits<float64>::max();
        const usize row = i / columns;
        for (const usize index : wet)
        {
            const usize wetRow = index / columns;
            const float64 x = static_cast<float64>(i % columns) - static_cast<float64>(index % columns);
            const float64 z = static_cast<float64>(row) - static_cast<float64>(wetRow);
            nearest = math::Min(nearest, math::Sqrt(x * x + z * z) * static_cast<float64>(SPACING_METRES));
        }
        INFO("sample " << i);
        REQUIRE_THAT(static_cast<float64>(water.GetDistancesMetres()[i]), WithinAbs(nearest, 1.0e-3));
    }
}

TEST_CASE("Drainage supplies water once the recipe asks for it", "[content][procedural][biome][habitat]")
{
    World world;
    // A closed basin in the valley holds a lake.
    for (int64 z = -2; z <= 2; ++z)
    {
        for (int64 x = -22; x <= -18; ++x)
        {
            world.At({ .X = x, .Z = z }) = 90.0F;
        }
    }
    HabitatRecipe recipe = MakeRecipe();
    recipe.HasDrainageWater = true;
    recipe.DrainageWater.MinimumDepthMetres = 5;
    const HabitatPlanner planner = MakePlanner(recipe);
    const EnvironmentFieldSet terrainOnly = world.BuildFields();
    HabitatWater water;
    HabitatFailure failure{};
    CHECK(TryBuildHabitatDrainageWater(terrainOnly, recipe.DrainageWater, water, failure) ==
          HabitatStatus::MissingRequiredSource);
    HabitatSurvey survey;
    CHECK(planner.TrySurvey(terrainOnly, {}, DOMAIN, survey, failure) == HabitatStatus::MissingRequiredSource);
    CHECK(failure.Repair.View().empty() == false);

    const EnvironmentFieldSet fields = world.BuildFields(true);
    REQUIRE(TryBuildHabitatDrainageWater(fields, recipe.DrainageWater, water, failure) == HabitatStatus::Success);
    CHECK(water.GetWetSampleCount() == 25);
    const HabitatPlan plan = MakePlan(planner, fields, { .WaterOrNull = &water });
    CHECK(plan.GetSpecies()[DEER].Habitat.SuitableNodes > 0);
}

TEST_CASE("Cover and biomes refine habitat when they are bound", "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    HabitatCurve curve{};
    curve.Source = HabitatFactorSource::CoverFraction;
    curve.Curve.Units = BiomeCurveUnits::UnitFraction;
    REQUIRE(curve.Curve.Points.TryAdd({ .Value = 0, .Suitability = 0 }) == true);
    REQUIRE(curve.Curve.Points.TryAdd({ .Value = 0.5, .Suitability = 1 }) == true);
    REQUIRE(recipe.Species[DEER].Sites[THICKET].Suitability.Curves.TryAdd(curve) == true);
    const EnvironmentFieldSet fields = world.BuildFields();
    Array<float32> fractions;
    REQUIRE(fractions.TryResize(SAMPLE_COUNT, 0.8F) == true);
    HabitatCover cover{ .Region = DOMAIN, .Fraction = fractions.AsView() };
    const HabitatPlanner covered = MakePlanner(recipe);
    CHECK(CountSites(MakePlan(covered, fields, { .CoverOrNull = &cover }), THICKET) == 2);
    CHECK(CountSites(MakePlan(covered, fields, {}), THICKET) == 2);
    fractions.Clear();
    REQUIRE(fractions.TryResize(SAMPLE_COUNT, 0.1F) == true);
    cover.Fraction = fractions.AsView();
    const HabitatPlan bare = MakePlan(covered, fields, { .CoverOrNull = &cover });
    CHECK(CountSites(bare, THICKET) == 0);
    // Meadows remain, but no refuge exists, so nothing is reachable.
    CHECK(CountSites(bare, MEADOW) == 2);
    CHECK(bare.GetSpecies()[DEER].ReachableNodes == 0);
    CHECK(bare.GetSpecies()[DEER].PopulationLimit == 0);
    fractions[0] = 2.0F;
    HabitatSurvey survey;
    HabitatFailure failure{};
    CHECK(covered.TrySurvey(fields, { .CoverOrNull = &cover }, DOMAIN, survey, failure) ==
          HabitatStatus::InvalidArgument);

    // Grass covers low ground and rock the rest; deer that like only grass leave the plateau.
    Array<BiomeDefinition> library;
    BiomeDefinition biome{};
    biome.Id = MakeId("biome.grass");
    BiomeSuitabilityCurve elevation{};
    elevation.Channel = EnvironmentFieldChannel::Elevation;
    elevation.Units = BiomeCurveUnits::Metres;
    REQUIRE(elevation.Points.TryAdd({ .Value = 120, .Suitability = 1 }) == true);
    REQUIRE(elevation.Points.TryAdd({ .Value = 121, .Suitability = 0 }) == true);
    REQUIRE(biome.Suitability.TryAdd(elevation) == true);
    REQUIRE(library.TryAdd(biome) == true);
    biome.Id = MakeId("biome.rock");
    biome.Suitability[0].Points[0].Suitability = 0;
    biome.Suitability[0].Points[1].Suitability = 1;
    REQUIRE(library.TryAdd(biome) == true);
    BiomeClassificationRecipe biomeRecipe;
    biomeRecipe.Id = MakeId("recipe.test");
    BiomeClassifier classifier;
    BiomeDiagnostics diagnostics;
    REQUIRE(TryCreateBiomeClassifier(library.AsView(), biomeRecipe, classifier, diagnostics) == BiomeStatus::Success);
    BiomeClassification classification;
    BiomeClassificationFailure classificationFailure{};
    REQUIRE(classifier.TryClassify(fields, DOMAIN, classification, classificationFailure) ==
            BiomeClassificationStatus::Success);
    HabitatRecipe grazing = MakeRecipe();
    REQUIRE(grazing.Species[DEER].Suitability.Biomes.TryAdd({ .Biome = MakeId("biome.grass"), .Suitability = 1 }) ==
            true);
    const HabitatPlanner grazer = MakePlanner(grazing);
    CHECK(grazer.IsClassificationUsed() == true);
    const HabitatPlan plan = MakePlan(grazer, fields, { .ClassificationOrNull = &classification });
    CHECK(GetNode(plan, DEER, -200, 0).State == HabitatNodeState::Reachable);
    CHECK(GetNode(plan, DEER, 200, 0).State == HabitatNodeState::Unsuitable);
    const HabitatScoreSummary& habitat = plan.GetSpecies()[DEER].Habitat;
    CHECK(GetHabitatFactorName(habitat.Factors[GetNode(plan, DEER, 200, 0).Score.Limit].Factor) == "biome");
    CHECK(grazer.TrySurvey(fields, {}, DOMAIN, survey, failure) == HabitatStatus::MissingRequiredSource);
    grazing.Species[DEER].Suitability.Biomes[0].Biome = MakeId("biome.swamp");
    CHECK(MakePlanner(grazing).TrySurvey(fields,
                                         {
                                             .ClassificationOrNull = &classification,
                                         },
                                         DOMAIN,
                                         survey,
                                         failure) == HabitatStatus::InvalidArgument);
}

TEST_CASE("Tile order and size do not change keys, capacities or corridors", "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    REQUIRE(recipe.Barriers.TryAdd(MakeBarrier("wall", {{0, -500}, {0, 130}})) == true);
    const HabitatPlanner planner = MakePlanner(recipe);
    const EnvironmentFieldSet whole = world.BuildFields();
    const HabitatPlan clean = MakePlan(planner, whole, {});
    for (const int64 size : {7, 16, 23})
    {
        Array<TerrainSampleRegion> tiles;
        for (int64 z = DOMAIN.Minimum.Z; z < DOMAIN.Maximum.Z; z += size)
        {
            for (int64 x = DOMAIN.Minimum.X; x < DOMAIN.Maximum.X; x += size)
            {
                REQUIRE(tiles.TryAdd(
                {
                    .Minimum = { .X = x, .Z = z },
                    .Maximum =
                    {
                        .X = math::Min(x + size, DOMAIN.Maximum.X),
                        .Z = math::Min(z + size, DOMAIN.Maximum.Z),
                    },
                }) == true);
            }
        }
        // Visit the tiles in a scattered order; the step shares no factor with any of the tile counts.
        Array<HabitatSurvey> surveys;
        const usize count = tiles.GetSize();
        constexpr usize STEP = 7;
        REQUIRE(count % STEP != 0);
        for (usize i = 0; i < count; ++i)
        {
            const TerrainSampleRegion& region = tiles[(i * STEP + 3) % count];
            TerrainSampleRegion support{};
            HabitatFailure failure{};
            REQUIRE(planner.TryGetSupportRegion(whole, region, support, failure) == HabitatStatus::Success);
            REQUIRE(surveys.TryAdd(Survey(planner, world.BuildTile(support), {}, region)) == true);
        }
        HabitatPlan tiled;
        HabitatFailure failure{};
        INFO("tile size " << size);
        REQUIRE(planner.TryPlan(surveys.AsView(), tiled, failure) == HabitatStatus::Success);
        CHECK(tiled.GetDigest() == clean.GetDigest());
        REQUIRE(tiled.GetSites().GetSize() == clean.GetSites().GetSize());
        for (usize i = 0; i < clean.GetSites().GetSize(); ++i)
        {
            CHECK(tiled.GetSites()[i].Key == clean.GetSites()[i].Key);
            CHECK(tiled.GetSites()[i].Capacity == clean.GetSites()[i].Capacity);
        }

        surveys.RemoveLast();
        CHECK(planner.TryPlan(surveys.AsView(), tiled, failure) == HabitatStatus::IncompleteCoverage);
        CHECK(tiled.GetDigest() == clean.GetDigest());
    }

    // The order species and rules are written in is not an input either.
    HabitatRecipe reordered = recipe;
    const HabitatSpecies first = reordered.Species[0];
    reordered.Species[0] = reordered.Species[1];
    reordered.Species[1] = first;
    reordered.Revision = 9;
    CHECK(MakePlan(reordered, world).GetDigest() == clean.GetDigest());
}

TEST_CASE("Habitat failures name the cause and a next step", "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe recipe = MakeRecipe();
    const HabitatPlanner planner = MakePlanner(recipe);
    const EnvironmentFieldSet fields = world.BuildFields();
    HabitatSurvey survey;
    HabitatPlan plan;
    HabitatFailure failure{};
    const auto checkFailure = [&](HabitatStatus actual, HabitatStatus expected) { // ludus-style: inferred-type: closure
        INFO(failure.Message.View());
        CHECK(actual == expected);
        CHECK(failure.Message.View().empty() == false);
        CHECK(failure.Repair.View().empty() == false);
    };
    checkFailure(planner.TryPlan({}, plan, failure), HabitatStatus::InvalidArgument);
    checkFailure(HabitatPlanner{}.TrySurvey(fields, {}, DOMAIN, survey, failure), HabitatStatus::InvalidArgument);
    checkFailure(planner.TrySurvey(fields, {}, {{0, 0}, {-1, 0}}, survey, failure), HabitatStatus::InvalidArgument);
    constexpr TerrainSampleRegion TILE{{0, 0}, {8, 8}};
    checkFailure(planner.TrySurvey(world.BuildTile(TILE), {}, TILE, survey, failure),
                 HabitatStatus::InsufficientSupport);

    // A curve over an unbound required field is named with the species that reads it.
    HabitatRecipe climate = recipe;
    HabitatCurve curve{};
    curve.Curve.Channel = EnvironmentFieldChannel::DrainageAccumulation;
    REQUIRE(TryGetBiomeCanonicalCurveUnits(GetEnvironmentFieldChannelUnits(curve.Curve.Channel), curve.Curve.Units));
    REQUIRE(curve.Curve.Points.TryAdd({ .Value = 1, .Suitability = 1 }) == true);
    REQUIRE(curve.Curve.Points.TryAdd({ .Value = 10, .Suitability = 1 }) == true);
    REQUIRE(climate.Species[GOAT].Suitability.Curves.TryAdd(curve) == true);
    checkFailure(MakePlanner(climate).TrySurvey(fields, {}, DOMAIN, survey, failure),
                 HabitatStatus::MissingRequiredSource);
    CHECK(failure.Message.View().find("goat") != std::string_view::npos);
    CHECK(failure.Message.View().find("terrain.drainage_accumulation") != std::string_view::npos);

    HabitatRecipe outside = recipe;
    HabitatAuthoredSite site{};
    site.Id = MakeId("lost");
    site.Species = MakeId("deer");
    site.Site = MakeId("thicket");
    site.XMetres = 5000;
    REQUIRE(outside.AuthoredSites.TryAdd(site) == true);
    const HabitatPlanner lost = MakePlanner(outside);
    const HabitatSurvey lostSurvey = Survey(lost, fields, {}, DOMAIN);
    checkFailure(lost.TryPlan({&lostSurvey, 1}, plan, failure), HabitatStatus::OutsideDomain);
    CHECK(failure.Message.View().find("lost") != std::string_view::npos);
    checkFailure(planner.TryPlan({&lostSurvey, 1}, plan, failure), HabitatStatus::InconsistentSurveys);
}

TEST_CASE("A terrain without habitat needs no input", "[content][procedural][biome][habitat]")
{
    const World world;
    HabitatRecipe empty;
    empty.Id = MakeId("habitat.none");
    const HabitatPlan plan = MakePlan(empty, world);
    CHECK(plan.GetSpecies().IsEmpty() == true);
    CHECK(plan.GetSites().IsEmpty() == true);
    CHECK(plan.GetCorridors().IsEmpty() == true);
    CHECK(plan.GetNodes(0).IsEmpty() == true);
}
