// Zones from biome weights and water, and what regeneration keeps.
#include <ludus/content/procedural/ambience/ambience_generation.h>

#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <initializer_list>
#include <string_view>

namespace
{
using namespace ludus::content::procedural;
using namespace ludus::content::ambience;
namespace math = ludus::foundation::math;
namespace terrain = ludus::content::terrain;
using Catch::Matchers::WithinAbs;
using ludus::foundation::Array;
using ludus::foundation::StringStatus;

constexpr uint32 COLUMNS = 129;
constexpr uint32 ROWS = 65;
constexpr float64 SPACING = 2;
constexpr float64 ORIGIN_X = -128;
constexpr float64 ORIGIN_Z = -64;
constexpr uint32 WET_COLUMN = 96;

BiomeDefinition
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the ID, then the shown name.
MakeBiome(std::string_view id, std::string_view name, std::initializer_list<BiomeCurvePoint> elevationMetres)
{
    BiomeDefinition definition{};
    REQUIRE(definition.Id.TryAssign(id) == StringStatus::Ok);
    REQUIRE(definition.DisplayName.TryAssign(name) == StringStatus::Ok);
    BiomeSuitabilityCurve curve{};
    curve.Channel = EnvironmentFieldChannel::Elevation;
    curve.Units = BiomeCurveUnits::Metres;
    for (const BiomeCurvePoint& point : elevationMetres)
    {
        REQUIRE(curve.Points.TryAdd(point) == true);
    }
    REQUIRE(definition.Suitability.TryAdd(curve) == true);
    return definition;
}

/// Ground that rises one metre per column: forest in the west, meadow in the east, and a river along one column.
struct Ground final
{
    Array<float32> Elevations;
    Array<BiomeDefinition> Library;
    BiomeClassification Classification;
    Array<uint8> Wet;

    Ground()
    {
        REQUIRE(Wet.TryResize(static_cast<usize>(COLUMNS) * ROWS, 0) == true);
        for (uint32 row = 0; row < ROWS; ++row)
        {
            for (uint32 column = 0; column < COLUMNS; ++column)
            {
                REQUIRE(Elevations.TryAdd(static_cast<float32>(column)) == true);
            }
            Wet[(static_cast<usize>(row) * COLUMNS) + WET_COLUMN] = 1;
        }
        REQUIRE(Library.TryAdd(MakeBiome("meadow", "Meadow", {{60, 0}, {70, 1}, {200, 1}})) == true);
        REQUIRE(Library.TryAdd(MakeBiome("forest", "", {{-10, 1}, {60, 1}, {70, 0}})) == true);
        REQUIRE(Library.TryAdd(MakeBiome("glacier", "Glacier", {{900, 0}, {1000, 1}})) == true);
        Classify();
    }

    void Classify()
    {
        EnvironmentTerrainSource source{};
        source.SourceRevision = 1;
        source.Grid =
        {
            .Columns = COLUMNS,
            .Rows = ROWS,
            .SpacingXMetres = static_cast<float32>(SPACING),
            .SpacingZMetres = static_cast<float32>(SPACING),
        };
        source.WorldOriginXMetres = ORIGIN_X;
        source.WorldOriginZMetres = ORIGIN_Z;
        source.ElevationMetres = Elevations.AsView();
        source.ShouldComputeDrainage = false;
        EnvironmentFieldSet fields;
        REQUIRE(TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source }, fields) == EnvironmentFieldStatus::Success);
        BiomeClassificationRecipe recipe;
        REQUIRE(recipe.Id.TryAssign("recipe") == StringStatus::Ok);
        BiomeClassifier classifier;
        BiomeDiagnostics diagnostics;
        REQUIRE(TryCreateBiomeClassifier(Library.AsView(), recipe, classifier, diagnostics) == BiomeStatus::Success);
        BiomeClassificationFailure failure{};
        const terrain::TerrainSampleRegion region{{0, 0}, {COLUMNS - 1, ROWS - 1}};
        REQUIRE(classifier.TryClassify(fields, region, Classification, failure) == BiomeClassificationStatus::Success);
    }

    [[nodiscard]] AmbienceGenerationInputs MakeInputs(const AmbienceGeneration& settings) const
    {
        return
        {
            .Lattice =
            {
                .OriginXWorld = ORIGIN_X,
                .OriginZWorld = ORIGIN_Z,
                .SpacingXMetres = SPACING,
                .SpacingZMetres = SPACING,
                .Columns = COLUMNS,
                .Rows = ROWS,
            },
            .ClassificationOrNull = &Classification,
            .Definitions = Library.AsView(),
            .WetSamples = Wet.AsView(),
            .SettingsOrNull = &settings,
        };
    }
};

AmbienceZones Generate(const Ground& ground,
                       const AmbienceZones& previous,
                       const AmbienceGeneration& settings,
                       AmbienceGenerationReport& outReport)
{
    AmbienceZones zones;
    const AmbienceGenerationStatus status =
        TryGenerateAmbienceZones(ground.MakeInputs(settings), previous, zones, outReport);
    INFO(outReport.Message.View());
    REQUIRE(status == AmbienceGenerationStatus::Success);
    AmbienceDiagnostic diagnostic{};
    CHECK(ValidateAmbienceZones(zones, diagnostic) == AmbienceStatus::Success);
    return zones;
}

AmbienceZone& GetZone(AmbienceZones& inoutZones, std::string_view zoneId)
{
    for (AmbienceZone& zone : inoutZones.Zones)
    {
        if (zone.Id.GetView() == zoneId)
        {
            return zone;
        }
    }
    FAIL("missing zone " << zoneId);
    return inoutZones.Zones[0];
}

bool HasZone(const AmbienceZones& zones, std::string_view zoneId)
{
    for (const AmbienceZone& zone : zones.Zones)
    {
        if (zone.Id.GetView() == zoneId)
        {
            return true;
        }
    }
    return false;
}

AmbienceGenerationAction GetAction(const AmbienceGenerationReport& report, std::string_view zoneId)
{
    for (const AmbienceGenerationEntry& entry : report.Entries)
    {
        if (entry.Zone.GetView() == zoneId)
        {
            return entry.Action;
        }
    }
    FAIL("missing report line " << zoneId);
    return AmbienceGenerationAction::Created;
}
} // namespace

TEST_CASE("Distances match a direct search", "[content][ambience]")
{
    const AmbienceTerrainLattice lattice{ .SpacingXMetres = 1.5, .SpacingZMetres = 4, .Columns = 23, .Rows = 17 };
    Array<uint8> marked;
    REQUIRE(marked.TryResize(static_cast<usize>(lattice.Columns) * lattice.Rows, 0) == true);
    Array<float64> distances;
    REQUIRE(TryComputeAmbienceDistances(lattice, marked.AsView(), distances) == true);
    CHECK(distances[0] == AMBIENCE_UNREACHABLE_METRES);
    for (const usize index : {usize{5}, usize{60}, usize{61}, usize{200}, usize{388}})
    {
        marked[index] = 1;
    }
    REQUIRE(TryComputeAmbienceDistances(lattice, marked.AsView(), distances) == true);
    for (usize i = 0; i < marked.GetSize(); ++i)
    {
        float64 nearest = AMBIENCE_UNREACHABLE_METRES;
        for (usize other = 0; other < marked.GetSize(); ++other)
        {
            if (marked[other] != 0)
            {
                const usize row = i / 23;
                const usize otherRow = other / 23;
                const float64 x = (static_cast<float64>(i % 23) - static_cast<float64>(other % 23)) * 1.5;
                const float64 z = (static_cast<float64>(row) - static_cast<float64>(otherRow)) * 4;
                nearest = math::Min(nearest, math::Sqrt((x * x) + (z * z)));
            }
        }
        CHECK_THAT(distances[i], WithinAbs(nearest, 1.0e-9));
    }
    CHECK(TryComputeAmbienceDistances(lattice, {marked.GetData(), 3}, distances) == false);
}

TEST_CASE("Biomes and water become zones over their ground", "[content][ambience]")
{
    const Ground ground;
    AmbienceGenerationReport report;
    AmbienceZones zones = Generate(ground, {}, { .WaterReachMetres = 10 }, report);
    REQUIRE(zones.Zones.GetSize() == 3);
    CHECK(zones.Zones[0].Id.GetView() == "biome.forest");
    CHECK(zones.Zones[0].Name.GetView() == "forest");
    CHECK(zones.Zones[1].Name.GetView() == "Meadow");
    CHECK(zones.Zones[2].Id.GetView() == "water");
    CHECK(GetAction(report, "biome.glacier") == AmbienceGenerationAction::Empty);
    CHECK(GetAction(report, "biome.forest") == AmbienceGenerationAction::Created);
    CHECK(zones.Zones[0].Grid.Columns == MAX_AMBIENCE_GRID_SAMPLES);
    CHECK(zones.Zones[0].Grid.Rows == ROWS);
    CHECK(SampleAmbienceCoverage(zones.Zones[0], {-100, 0, 0}) == 1);
    CHECK(SampleAmbienceCoverage(zones.Zones[0], {60, 0, 0}) == 0);
    CHECK(SampleAmbienceCoverage(zones.Zones[1], {60, 0, 0}) == 1);
    for (int32 step = -40; step < 40; ++step)
    {
        const float64 x = step * 3.0;
        INFO("x " << x);
        CHECK_THAT(SampleAmbienceCoverage(zones.Zones[0], {x, 0, 0}) +
                       SampleAmbienceCoverage(zones.Zones[1], {x, 0, 0}),
                   WithinAbs(1, 0.01));
    }
    const float64 riverX = ORIGIN_X + (WET_COLUMN * SPACING);
    CHECK(SampleAmbienceCoverage(zones.Zones[2], {riverX, 0, 0}) > 0.9);
    CHECK(SampleAmbienceCoverage(zones.Zones[2], {riverX + 14, 0, 0}) == 0);
    CHECK(zones.Zones[2].Priority > zones.Zones[0].Priority);
    CHECK(zones.Generation.IsPresent == true);
}

TEST_CASE("Regeneration follows the ground and keeps author changes", "[content][ambience]")
{
    Ground ground;
    AmbienceGenerationReport report;
    const AmbienceGeneration settings{ .WaterReachMetres = 10 };
    AmbienceZones zones = Generate(ground, {}, settings, report);
    AmbienceZone& forest = GetZone(zones, "biome.forest");
    REQUIRE(forest.Cue.Set("music/forest") == true);
    forest.SetOverridden(AmbienceZoneProperty::Cue, true);
    forest.Gain = 0.4;
    forest.SetOverridden(AmbienceZoneProperty::Gain, true);
    // Not marked as changed, so the generated value returns.
    forest.FadeMilliseconds = 5000;
    AmbienceZone shelter = MakeAmbienceShelter({0, 0, 0}, {4, 3, 4}, zones);
    CHECK(shelter.Id.GetView() == "author.1");
    REQUIRE(zones.Zones.TryAdd(ludus::foundation::Move(shelter)) == true);
    const AmbienceZone second = MakeAmbienceShelter({0, 0, 0}, {4, 3, 4}, zones);
    CHECK(second.Id.GetView() == "author.2");

    // The forest retreats: lower the tree line.
    ground.Library[1] = MakeBiome("forest", "", {{-10, 1}, {30, 1}, {40, 0}});
    ground.Library[0] = MakeBiome("meadow", "Meadow", {{30, 0}, {40, 1}, {200, 1}});
    ground.Classify();
    AmbienceZones regenerated = Generate(ground, zones, settings, report);
    AmbienceZone& updated = GetZone(regenerated, "biome.forest");
    CHECK(updated.Cue.View() == "music/forest");
    CHECK(updated.Gain == 0.4);
    CHECK(updated.FadeMilliseconds == DEFAULT_AMBIENCE_ZONE_FADE_MILLISECONDS);
    CHECK(SampleAmbienceCoverage(updated, {-20, 0, 0}) == 0);
    CHECK(GetAction(report, "biome.forest") == AmbienceGenerationAction::KeptOverrides);
    CHECK(GetAction(report, "biome.meadow") == AmbienceGenerationAction::Updated);
    CHECK(regenerated.Zones.GetLast().Id.GetView() == "author.1");

    // Repeating it changes nothing.
    AmbienceZones repeated = Generate(ground, regenerated, settings, report);
    Array<uint8> firstBytes;
    Array<uint8> secondBytes;
    REQUIRE(TryWriteAmbienceZones(regenerated, AmbienceDocumentKind::Authored, firstBytes) == AmbienceStatus::Success);
    REQUIRE(TryWriteAmbienceZones(repeated, AmbienceDocumentKind::Authored, secondBytes) == AmbienceStatus::Success);
    CHECK(firstBytes == secondBytes);
}

TEST_CASE("A changed shape, a removed zone and a missing biome survive regeneration", "[content][ambience]")
{
    Ground ground;
    AmbienceGenerationReport report;
    AmbienceGeneration settings{ .WaterReachMetres = 10 };
    AmbienceZones zones = Generate(ground, {}, settings, report);
    AmbienceZone& water = GetZone(zones, "water");
    water.Shape = AmbienceShapeKind::Box;
    water.Box = { .MinimumWorld = {0, 0, 0}, .MaximumWorld = {1, 1, 1}, .FadeMetres = 1 };
    water.SetOverridden(AmbienceZoneProperty::Shape, true);
    AmbienceZone& forest = GetZone(zones, "biome.forest");
    forest.Gain = 0.2;
    forest.SetOverridden(AmbienceZoneProperty::Gain, true);
    zones.Zones.RemoveAt(1);
    AmbienceZoneId removed;
    REQUIRE(removed.TryAssign("biome.meadow") == StringStatus::Ok);
    REQUIRE(settings.Removed.TryAdd(removed) == true);
    ground.Library.RemoveAt(1);
    ground.Classify();

    AmbienceZones regenerated = Generate(ground, zones, settings, report);
    CHECK(HasZone(regenerated, "biome.meadow") == false);
    CHECK(GetAction(report, "biome.meadow") == AmbienceGenerationAction::SkippedRemoved);
    CHECK(GetAction(report, "biome.forest") == AmbienceGenerationAction::SourceMissing);
    CHECK(GetZone(regenerated, "biome.forest").Gain == 0.2);
    CHECK(SampleAmbienceCoverage(GetZone(regenerated, "biome.forest"), {-100, 0, 0}) == 0);
    CHECK(GetZone(regenerated, "water").Shape == AmbienceShapeKind::Box);

    // Without a change of its own, a zone goes with its biome.
    GetZone(zones, "biome.forest").Overrides = 0;
    regenerated = Generate(ground, zones, settings, report);
    CHECK(HasZone(regenerated, "biome.forest") == false);
    CHECK(GetAction(report, "biome.forest") == AmbienceGenerationAction::Dropped);
}

TEST_CASE("Failed generations keep the output and name a repair", "[content][ambience]")
{
    const Ground ground;
    AmbienceGenerationReport report;
    AmbienceZones zones;
    REQUIRE(zones.Zones.TryAdd(MakeAmbienceShelter({0, 0, 0}, {1, 1, 1}, zones)) == true);
    const AmbienceGeneration settings{};
    AmbienceGenerationInputs inputs = ground.MakeInputs(settings);
    inputs.ClassificationOrNull = nullptr;
    inputs.WetSamples = {};
    CHECK(TryGenerateAmbienceZones(inputs, {}, zones, report) == AmbienceGenerationStatus::NoSource);
    CHECK(report.Repair.Length > 0);
    inputs = ground.MakeInputs(settings);
    inputs.Lattice.Rows = 4;
    CHECK(TryGenerateAmbienceZones(inputs, {}, zones, report) == AmbienceGenerationStatus::InvalidArgument);
    AmbienceZones full;
    while (full.Zones.GetSize() < MAX_AMBIENCE_ZONES)
    {
        REQUIRE(full.Zones.TryAdd(MakeAmbienceShelter({0, 0, 0}, {1, 1, 1}, full)) == true);
    }
    CHECK(TryGenerateAmbienceZones(ground.MakeInputs(settings), full, zones, report) ==
          AmbienceGenerationStatus::LimitExceeded);
    CHECK(report.Repair.Length > 0);
    CHECK(zones.Zones.GetSize() == 1);
}
