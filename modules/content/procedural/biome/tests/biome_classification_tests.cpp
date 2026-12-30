// EG2 biome classification: two biomes from one elevation source, borders, ties, uncovered ground and tile corners;
// order independence, constraints, inspection, incremental climate and terrain edits, exclusion of live weather, and
// recipe validation and sources.
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_dressing.h>
#include <ludus/content/procedural/biome/biome_source.h>

#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <limits>
#include <string_view>

namespace
{
using namespace ludus::content::procedural;
namespace math = ludus::foundation::math;
namespace terrain = ludus::content::terrain;
namespace weather_cook = ludus::content::weather;
namespace weather_format = ludus::content::weather_format;
namespace weather_sim = ludus::gameplay::weather;
using Catch::Matchers::WithinAbs;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using terrain::TerrainSampleAddress;
using terrain::TerrainSampleRegion;

// A 640 m by 320 m domain around the World origin, sampled every 10 m, so half of it has negative addresses.
constexpr float32 SPACING_METRES = 10.0F;
constexpr int64 HALF_COLUMNS = 32;
constexpr int64 HALF_ROWS = 16;
constexpr TerrainSampleRegion DOMAIN{{-HALF_COLUMNS, -HALF_ROWS}, {HALF_COLUMNS, HALF_ROWS}};
constexpr float64 UNITS = static_cast<float64>(BIOME_WEIGHT_UNITS);

BiomeIdentifier MakeId(std::string_view text)
{
    BiomeIdentifier id{};
    REQUIRE(id.TryAssign(text) == ludus::foundation::StringStatus::Ok);
    return id;
}

BiomeSuitabilityCurve
MakeCurve(EnvironmentFieldChannel channel, BiomeCurveUnits units, std::initializer_list<BiomeCurvePoint> points)
{
    BiomeSuitabilityCurve curve{};
    curve.Channel = channel;
    curve.Units = units;
    for (const BiomeCurvePoint& point : points)
    {
        REQUIRE(curve.Points.TryAdd(point) == true);
    }
    return curve;
}

/// Suitable from 550 m to 880 m; nothing covers higher ground.
BiomeDefinition MakeDry()
{
    BiomeDefinition definition{};
    definition.Id = MakeId("biome.dry");
    definition.TransitionWidthMetres = 40;
    REQUIRE(definition.Suitability.TryAdd(MakeCurve(EnvironmentFieldChannel::Elevation,
                                                    BiomeCurveUnits::Metres,
                                                    {{550, 0}, {650, 1}, {860, 1}, {880, 0}})));
    return definition;
}

/// Suitable below 650 m where the long-term temperature is mild.
BiomeDefinition MakeTemperate()
{
    BiomeDefinition definition{};
    definition.Id = MakeId("biome.temperate");
    definition.TransitionWidthMetres = 80;
    REQUIRE(definition.Suitability.TryAdd(
        MakeCurve(EnvironmentFieldChannel::Elevation, BiomeCurveUnits::Metres, {{100, 1}, {550, 1}, {650, 0}})));
    REQUIRE(definition.Suitability.TryAdd(MakeCurve(EnvironmentFieldChannel::ClimateTemperatureNormal,
                                                    BiomeCurveUnits::DegreesCelsius,
                                                    {{2, 0}, {8, 1}, {30, 1}})));
    return definition;
}

Array<BiomeDefinition> MakeLibrary()
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(MakeDry()) == true);
    REQUIRE(library.TryAdd(MakeTemperate()) == true);
    return library;
}

BiomeClassificationRecipe MakeRecipe()
{
    BiomeClassificationRecipe recipe;
    recipe.Id = MakeId("recipe.test");
    return recipe;
}

struct Rectangle final
{
    float64 MinimumX = 0;
    float64 MinimumZ = 0;
    float64 MaximumX = 0;
    float64 MaximumZ = 0;
};

BiomeRegionConstraint
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): constraint ID, then its biome.
MakeConstraint(std::string_view id, BiomeConstraintKind kind, std::string_view biome, const Rectangle& bounds)
{
    BiomeRegionConstraint constraint{};
    constraint.Id = MakeId(id);
    constraint.Kind = kind;
    constraint.Biome = MakeId(biome);
    constraint.MinimumXMetres = bounds.MinimumX;
    constraint.MinimumZMetres = bounds.MinimumZ;
    constraint.MaximumXMetres = bounds.MaximumX;
    constraint.MaximumZMetres = bounds.MaximumZ;
    return constraint;
}

BiomeClassifier MakeClassifier(const Array<BiomeDefinition>& library, const BiomeClassificationRecipe& recipe)
{
    BiomeClassifier classifier;
    BiomeDiagnostics diagnostics;
    const BiomeStatus status = TryCreateBiomeClassifier(library.AsView(), recipe, classifier, diagnostics);
    INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Message.View() : std::string_view{"none"}));
    REQUIRE(status == BiomeStatus::Success);
    return classifier;
}

/// Two presets: mild everywhere, and a colder region over part of the border.
Array<uint8> CookClimate(float64 regionTemperatureCelsius)
{
    const StaticArray<weather_cook::WeatherPresetSource, 2> presets = {
        weather_cook::WeatherPresetSource
        {
            .Id = 1,
            .Revision = 1,
            .TemperatureCelsius = 16.0,
            .RelativeHumidity = 0.5,
            .FogScaleHeightMetres = 100.0,
        },
        weather_cook::WeatherPresetSource
        {
            .Id = 2,
            .Revision = 1,
            .TemperatureCelsius = regionTemperatureCelsius,
            .RelativeHumidity = 0.5,
            .FogScaleHeightMetres = 100.0,
        },
    };
    const StaticArray<weather_cook::WeatherScheduleEntrySource, 1> mildEntries = {
        weather_cook::WeatherScheduleEntrySource{ .PresetId = 1, .HoldTicks = 60, .BlendTicks = 0 },
    };
    const StaticArray<weather_cook::WeatherScheduleEntrySource, 1> regionEntries = {
        weather_cook::WeatherScheduleEntrySource{ .PresetId = 2, .HoldTicks = 60, .BlendTicks = 0 },
    };
    const StaticArray<weather_cook::WeatherScheduleSource, 2> schedules = {
        weather_cook::WeatherScheduleSource{ .Id = 10, .Entries = mildEntries, .LoopStartEntry = 0 },
        weather_cook::WeatherScheduleSource{ .Id = 20, .Entries = regionEntries, .LoopStartEntry = 0 },
    };
    const StaticArray<weather_cook::WeatherRegionSource, 1> regions = {
        weather_cook::WeatherRegionSource
        {
            .Id = 100,
            .Priority = 1,
            .ScheduleId = 20,
            .BoundsWorld = { .MinimumX = -140.0, .MinimumZ = -50.0, .MaximumX = 60.0, .MaximumZ = 50.0 },
            .FeatherMetres = 20.0,
        },
    };
    const weather_cook::ClimateSource source
    {
        .Id = 7,
        .Revision = 1,
        .TicksPerSecond = 60,
        .DomainWorld = { .MinimumX = -500.0, .MinimumZ = -500.0, .MaximumX = 500.0, .MaximumZ = 500.0 },
        .DefaultScheduleId = 10,
        .Presets = presets,
        .Schedules = schedules,
        .Regions = regions,
    };
    Array<uint8> blob;
    REQUIRE(weather_cook::TryCookClimate(source, blob).Status == weather_cook::ClimateCookStatus::Success);
    return blob;
}

/// Terrain rising 1 m per metre toward +X, 600 m high at the origin, with an optional bump.
struct World final
{
    Array<float32> Elevations;
    EnvironmentClimateNormals Climate{};
    bool HasClimate = true;
    bool HasDrainage = false;

    [[nodiscard]] EnvironmentTerrainSource MakeTerrain() const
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
        source.ShouldComputeDrainage = HasDrainage;
        return source;
    }

    [[nodiscard]] float32& At(TerrainSampleAddress sample)
    {
        const int64 columns = 2 * HALF_COLUMNS + 1;
        return Elevations[static_cast<usize>((sample.Z + HALF_ROWS) * columns + sample.X + HALF_COLUMNS)];
    }

    [[nodiscard]] EnvironmentFieldSet BuildFields() const
    {
        const EnvironmentTerrainSource source = MakeTerrain();
        EnvironmentFieldSet fields;
        REQUIRE(TryBuildEnvironmentFieldSet(
                    { .TerrainOrNull = &source, .ClimateNormalsOrNull = HasClimate == true ? &Climate : nullptr },
                    fields) == EnvironmentFieldStatus::Success);
        return fields;
    }

    [[nodiscard]] EnvironmentFieldSet BuildTile(const TerrainSampleRegion& support) const
    {
        const EnvironmentTerrainSource source = MakeTerrain();
        EnvironmentFieldSet fields;
        REQUIRE(TryBuildEnvironmentTileFieldSet(
                    { .TerrainOrNull = &source, .ClimateNormalsOrNull = HasClimate == true ? &Climate : nullptr },
                    {
                        .TileOriginSample = support.Minimum,
                        .TileCellsX = static_cast<uint32>(support.Maximum.X - support.Minimum.X),
                        .TileCellsZ = static_cast<uint32>(support.Maximum.Z - support.Minimum.Z),
                    },
                    fields) == EnvironmentFieldStatus::Success);
        return fields;
    }
};

EnvironmentClimateNormals MakeNormals(float64 regionTemperatureCelsius)
{
    const Array<uint8> blob = CookClimate(regionTemperatureCelsius);
    EnvironmentClimateNormals normals;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(blob.AsView(), 0, "climate.test", normals) ==
            EnvironmentFieldStatus::Success);
    return normals;
}

World MakeWorld()
{
    World world;
    for (int64 z = DOMAIN.Minimum.Z; z <= DOMAIN.Maximum.Z; ++z)
    {
        for (int64 x = DOMAIN.Minimum.X; x <= DOMAIN.Maximum.X; ++x)
        {
            const float32 height = 600.0F + static_cast<float32>(x) * SPACING_METRES + static_cast<float32>(z) * 1.25F;
            REQUIRE(world.Elevations.TryAdd(height) == true);
        }
    }
    world.Climate = MakeNormals(16.0);
    return world;
}

BiomeClassification
Classify(const BiomeClassifier& classifier, const EnvironmentFieldSet& fields, const TerrainSampleRegion& region)
{
    BiomeClassification result;
    BiomeClassificationFailure failure{};
    const BiomeClassificationStatus status = classifier.TryClassify(fields, region, result, failure);
    INFO(failure.Message.View());
    REQUIRE(status == BiomeClassificationStatus::Success);
    return result;
}

BiomeSampleWeights ReadSample(const BiomeClassification& result, TerrainSampleAddress sample)
{
    BiomeSampleWeights weights{};
    REQUIRE(result.TryGetSample(sample, weights) == true);
    return weights;
}

uint32 SumUnits(const BiomeSampleWeights& sample)
{
    uint32 sum = 0;
    for (usize i = 0; i < sample.WeightCount; ++i)
    {
        CHECK(sample.Weights[i].Units > 0);
        sum += sample.Weights[i].Units;
    }
    return sum;
}

/// Requires equal samples over the smaller result's region.
void RequireSameSamples(const BiomeClassification& part, const BiomeClassification& whole)
{
    const TerrainSampleRegion& region = part.GetRegion();
    for (int64 z = region.Minimum.Z; z <= region.Maximum.Z; ++z)
    {
        for (int64 x = region.Minimum.X; x <= region.Maximum.X; ++x)
        {
            INFO("sample " << x << ", " << z);
            REQUIRE((ReadSample(part, {x, z}) == ReadSample(whole, {x, z})) == true);
        }
    }
}

constexpr usize DRY = 0;
constexpr usize TEMPERATE = 1;

TEST_CASE("Dry and temperate regions follow one elevation source", "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    const BiomeClassifier classifier = MakeClassifier(library, MakeRecipe());
    CHECK(classifier.GetTransitionReachMetres() == 40.0);
    CHECK(classifier.IsChannelUsed(EnvironmentFieldChannel::Elevation) == true);
    CHECK(classifier.IsChannelUsed(EnvironmentFieldChannel::Slope) == false);
    const World world = MakeWorld();
    const BiomeClassification result = Classify(classifier, world.BuildFields(), DOMAIN);
    REQUIRE(result.GetBiomes().GetSize() == 2);
    CHECK(result.GetBiomes()[DRY].GetView() == "biome.dry");

    SECTION("Interiors hold one biome")
    {
        const BiomeSampleWeights temperate = ReadSample(result, {-20, -3});
        CHECK(temperate.Region == TEMPERATE);
        CHECK(temperate.GetUnits(TEMPERATE) == BIOME_WEIGHT_UNITS);
        const BiomeSampleWeights dry = ReadSample(result, {15, 5});
        CHECK(dry.Region == DRY);
        CHECK(dry.GetUnits(DRY) == BIOME_WEIGHT_UNITS);
        CHECK(dry.GetUnits(TEMPERATE) == 0);
    }
    SECTION("The border ties to the lowest ID and blends")
    {
        const BiomeSampleWeights border = ReadSample(result, {0, 0});
        CHECK(border.Region == DRY);
        CHECK(border.IsTie == true);
        // Own shares 1/2 : 1/2, plus the nearest temperate sample. The northern (598.75 m) and western (590 m)
        // neighbours are both 10 m away, and the northern one with shares 0.4875 : 0.5125 is taken. The feather is
        // 1 - smoothstep(10 / 40) = 27/32.
        constexpr float64 FEATHER = 0.84375;
        constexpr float64 EXPECTED_DRY = (0.5 + FEATHER * 0.4875) / (1.0 + FEATHER);
        CHECK_THAT(static_cast<float64>(border.GetUnits(DRY)), WithinAbs(EXPECTED_DRY * UNITS, 1.0));
        uint32 previous = BIOME_WEIGHT_UNITS;
        for (int64 x = -20; x <= 20; ++x)
        {
            const BiomeSampleWeights sample = ReadSample(result, {x, 0});
            CHECK(SumUnits(sample) == BIOME_WEIGHT_UNITS);
            CHECK(sample.GetUnits(TEMPERATE) <= previous);
            previous = sample.GetUnits(TEMPERATE);
        }
        CHECK(previous == 0);
    }
    SECTION("Unmatched ground is reported, not guessed")
    {
        const BiomeSampleWeights bare = ReadSample(result, {30, 0});
        CHECK(bare.IsUncovered() == true);
        CHECK(bare.WeightCount == 0);
        const BiomeClassificationSummary& summary = result.GetSummary();
        CHECK(summary.UncoveredSamples > 0);
        CHECK(summary.FirstUncovered.Z == DOMAIN.Minimum.Z);
        CHECK(ReadSample(result, summary.FirstUncovered).IsUncovered() == true);
        const BorrowedView<const BiomeCoverage> coverage = result.GetCoverage();
        CHECK(coverage[DRY].RegionSamples + coverage[TEMPERATE].RegionSamples + summary.UncoveredSamples ==
              result.GetSamples().GetSize());
        CHECK(coverage[DRY].WeightUnits + coverage[TEMPERATE].WeightUnits ==
              (result.GetSamples().GetSize() - summary.UncoveredSamples) * BIOME_WEIGHT_UNITS);
    }
    SECTION("A fallback covers the same ground")
    {
        BiomeClassificationRecipe recipe = MakeRecipe();
        recipe.Fallback = MakeId("biome.temperate");
        const BiomeClassification covered = Classify(MakeClassifier(library, recipe), world.BuildFields(), DOMAIN);
        CHECK(covered.GetSummary().UncoveredSamples == 0);
        CHECK(covered.GetSummary().FallbackSamples == result.GetSummary().UncoveredSamples);
        const BiomeSampleWeights sample = ReadSample(covered, {31, 0});
        CHECK(sample.IsFallback == true);
        CHECK(sample.Region == TEMPERATE);
        CHECK(SumUnits(sample) == BIOME_WEIGHT_UNITS);
    }
    SECTION("Reading outside the region preserves the output")
    {
        BiomeSampleWeights untouched{};
        untouched.Region = 5;
        CHECK(result.TryGetSample({HALF_COLUMNS + 1, 0}, untouched) == false);
        CHECK(untouched.Region == 5);
    }
}

TEST_CASE("Biome dressing uses EG2 shares and keeps the previous masks on invalid inputs",
          "[content][procedural][biome][dressing]")
{
    const World world = MakeWorld();
    EnvironmentTerrainSource source = world.MakeTerrain();
    const EnvironmentFieldSet fields = world.BuildFields();
    const Array<BiomeDefinition> library = MakeLibrary();
    BiomeClassificationRecipe recipe = MakeRecipe();
    const BiomeClassification gaps = Classify(MakeClassifier(library, recipe), fields, DOMAIN);
    REQUIRE(gaps.GetSummary().UncoveredSamples > 0);
    const usize count = gaps.GetSamples().GetSize();
    Array<uint8> reserved;
    REQUIRE(reserved.TryResize(count, 0) == true);
    recipe.Fallback = MakeId("biome.temperate");
    const BiomeClassification weights = Classify(MakeClassifier(library, recipe), fields, DOMAIN);
    REQUIRE(weights.GetSummary().UncoveredSamples == 0);
    const usize middle = count / 2;
    reserved[middle] = 1;
    BiomeDressing dressing;
    REQUIRE(TryComposeBiomeDressing(source, weights, 0, reserved.AsView(), dressing) == BiomeDressingStatus::Success);
    REQUIRE(dressing.Ground.GetSize() == count * BIOME_DRESSING_PLANES);
    CHECK(dressing.Woodland[middle] == 0);
    CHECK(dressing.Rock[middle] == 0);
    CHECK(dressing.Scree[middle] == 0);
    for (usize i = 0; i < count; ++i)
    {
        CHECK(dressing.Ground[i] + dressing.Ground[i + count] + dressing.Ground[i + 2 * count] == 1);
        CHECK(dressing.Ground[i + 2 * count] * BIOME_WEIGHT_UNITS == weights.GetSamples()[i].GetUnits(0));
    }
    const float32* accepted = dressing.Ground.GetData();
    CHECK(TryComposeBiomeDressing(source, gaps, 0, reserved.AsView(), dressing) ==
          BiomeDressingStatus::InvalidClassification);
    CHECK(TryComposeBiomeDressing(source, weights, 0, {}, dressing) == BiomeDressingStatus::MissingMask);
    CHECK(TryComposeBiomeDressing(source, weights, weights.GetBiomes().GetSize(), reserved.AsView(), dressing) ==
          BiomeDressingStatus::InvalidClassification);
    ++source.DomainOriginSample.X;
    CHECK(TryComposeBiomeDressing(source, weights, 0, reserved.AsView(), dressing) ==
          BiomeDressingStatus::InvalidClassification);
    source.ElevationMetres = {};
    CHECK(TryComposeBiomeDressing(source, weights, 0, reserved.AsView(), dressing) ==
          BiomeDressingStatus::InvalidTerrain);
    CHECK(dressing.Ground.GetData() == accepted);
}

TEST_CASE("Library, constraint and tile order do not change the weights",
          "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    BiomeClassificationRecipe recipe = MakeRecipe();
    REQUIRE(recipe.Constraints.TryAdd(
                MakeConstraint("a_lock", BiomeConstraintKind::Lock, "biome.dry", {-200, -100, -120, -20})) == true);
    REQUIRE(recipe.Constraints.TryAdd(
                MakeConstraint("b_lock", BiomeConstraintKind::Lock, "biome.temperate", {-150, -60, -60, 40})) == true);
    REQUIRE(recipe.Constraints.TryAdd(
                MakeConstraint("c_exclusion", BiomeConstraintKind::Exclude, "biome.dry", {-30, 20, 90, 120})) == true);
    const BiomeClassifier classifier = MakeClassifier(library, recipe);

    Array<BiomeDefinition> reversedLibrary;
    REQUIRE(reversedLibrary.TryAdd(MakeTemperate()) == true);
    REQUIRE(reversedLibrary.TryAdd(MakeDry()) == true);
    BiomeClassificationRecipe reversedRecipe = MakeRecipe();
    REQUIRE(reversedRecipe.Biomes.TryAdd(MakeId("biome.temperate")) == true);
    REQUIRE(reversedRecipe.Biomes.TryAdd(MakeId("biome.dry")) == true);
    for (usize i = recipe.Constraints.GetSize(); i > 0; --i)
    {
        REQUIRE(reversedRecipe.Constraints.TryAdd(recipe.Constraints[i - 1]) == true);
    }
    const BiomeClassifier reversed = MakeClassifier(reversedLibrary, reversedRecipe);
    CHECK(reversed.GetDigest() == classifier.GetDigest());

    const World world = MakeWorld();
    const EnvironmentFieldSet fields = world.BuildFields();
    const BiomeClassification clean = Classify(classifier, fields, DOMAIN);
    const BiomeClassification reordered = Classify(reversed, fields, DOMAIN);
    CHECK(reordered.GetDigest() == clean.GetDigest());
    CHECK(clean.GetSummary().LockedSamples > 0);
    CHECK(clean.GetSummary().ConstrainedSamples > 0);

    // Four tiles that share the World origin as a corner, each from its own fields, in two job orders.
    const StaticArray<TerrainSampleRegion, 4> tiles = {
        TerrainSampleRegion{DOMAIN.Minimum, {0, 0}},
        TerrainSampleRegion{{0, -HALF_ROWS}, {HALF_COLUMNS, 0}},
        TerrainSampleRegion{{-HALF_COLUMNS, 0}, {0, HALF_ROWS}},
        TerrainSampleRegion{{0, 0}, DOMAIN.Maximum},
    };
    for (const bool isReversed : {false, true})
    {
        for (usize job = 0; job < tiles.GetSize(); ++job)
        {
            const TerrainSampleRegion& tile = tiles[isReversed == true ? tiles.GetSize() - 1 - job : job];
            TerrainSampleRegion support{};
            BiomeClassificationFailure failure{};
            REQUIRE(classifier.TryGetSupportRegion(fields, tile, support, failure) ==
                    BiomeClassificationStatus::Success);
            const BiomeClassification part =
                Classify(isReversed == true ? reversed : classifier, world.BuildTile(support), tile);
            RequireSameSamples(part, clean);
        }
    }
}

TEST_CASE("Manual regions lock, exclude and keep their boundary", "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    const World world = MakeWorld();
    const EnvironmentFieldSet fields = world.BuildFields();
    SECTION("A lock holds inside and blends outside only")
    {
        BiomeClassificationRecipe recipe = MakeRecipe();
        REQUIRE(recipe.Constraints.TryAdd(
                    MakeConstraint("mesa", BiomeConstraintKind::Lock, "biome.dry", {-240, -50, -160, 50})) == true);
        const BiomeClassifier classifier = MakeClassifier(library, recipe);
        CHECK(classifier.GetTransitionReachMetres() == 80.0);
        const BiomeClassification result = Classify(classifier, fields, DOMAIN);
        const BiomeSampleWeights edge = ReadSample(result, {-16, 0});
        CHECK(edge.IsLocked == true);
        CHECK(edge.GetUnits(DRY) == BIOME_WEIGHT_UNITS);
        // 40 m outside an 80 m blend: half the share.
        const BiomeSampleWeights middle = ReadSample(result, {-12, 0});
        CHECK(middle.Region == TEMPERATE);
        CHECK(middle.GetUnits(DRY) == BIOME_WEIGHT_UNITS / 2);
        CHECK(ReadSample(result, {-8, 0}).GetUnits(DRY) == 0);
        CHECK(result.GetSummary().LockedSamples == uint64{9} * 11);
    }
    SECTION("Priority, then ID, orders overlapping locks")
    {
        BiomeClassificationRecipe recipe = MakeRecipe();
        const Rectangle bounds{-240, -50, -160, 50};
        REQUIRE(recipe.Constraints.TryAdd(MakeConstraint("b", BiomeConstraintKind::Lock, "biome.temperate", bounds)) ==
                true);
        REQUIRE(recipe.Constraints.TryAdd(MakeConstraint("a", BiomeConstraintKind::Lock, "biome.dry", bounds)) == true);
        CHECK(ReadSample(Classify(MakeClassifier(library, recipe), fields, DOMAIN), {-20, 0}).Region == DRY);
        recipe.Constraints[0].Priority = 1;
        CHECK(ReadSample(Classify(MakeClassifier(library, recipe), fields, DOMAIN), {-20, 0}).Region == TEMPERATE);
    }
    SECTION("An excluded biome does not leak back through a transition")
    {
        BiomeClassificationRecipe recipe = MakeRecipe();
        REQUIRE(recipe.Constraints.TryAdd(
                    MakeConstraint("meadow", BiomeConstraintKind::Exclude, "biome.dry", {-40, -60, 30, 60})) == true);
        const BiomeClassification result = Classify(MakeClassifier(library, recipe), fields, DOMAIN);
        for (int64 z = -6; z <= 6; ++z)
        {
            for (int64 x = -4; x <= 3; ++x)
            {
                CHECK(ReadSample(result, {x, z}).GetUnits(DRY) == 0);
            }
        }
        CHECK(ReadSample(result, {2, 0}).IsConstrained == true);
        CHECK(ReadSample(result, {2, 0}).Region == TEMPERATE);
        CHECK(ReadSample(result, {5, 0}).GetUnits(TEMPERATE) > 0);
    }
    SECTION("Excluding the only candidate leaves the ground uncovered")
    {
        BiomeClassificationRecipe recipe = MakeRecipe();
        REQUIRE(recipe.Constraints.TryAdd(
                    MakeConstraint("bare", BiomeConstraintKind::Exclude, "biome.dry", {140, -20, 180, 20})) == true);
        const BiomeClassification result = Classify(MakeClassifier(library, recipe), fields, DOMAIN);
        const BiomeSampleWeights sample = ReadSample(result, {16, 0});
        CHECK(sample.IsUncovered() == true);
        CHECK(sample.IsConstrained == true);
    }
}

TEST_CASE("Inspection explains the stored weights", "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    BiomeClassificationRecipe recipe = MakeRecipe();
    REQUIRE(recipe.Constraints.TryAdd(
                MakeConstraint("meadow", BiomeConstraintKind::Exclude, "biome.dry", {10, -20, 30, 20})) == true);
    REQUIRE(recipe.Constraints.TryAdd(
                MakeConstraint("mesa", BiomeConstraintKind::Lock, "biome.dry", {-240, -50, -160, 50})) == true);
    const BiomeClassifier classifier = MakeClassifier(library, recipe);
    const World world = MakeWorld();
    const EnvironmentFieldSet fields = world.BuildFields();
    const BiomeClassification result = Classify(classifier, fields, DOMAIN);
    BiomeInspection inspection;
    BiomeClassificationFailure failure{};

    // 21 m rounds to the sample at 20 m: 620 m high, so dry scores 0.7 and temperate 0.3.
    REQUIRE(classifier.TryInspect(fields, 21.0, -1.0, inspection, failure) == BiomeClassificationStatus::Success);
    CHECK(inspection.Sample.X == 2);
    CHECK(inspection.Sample.Z == 0);
    CHECK(inspection.WorldXMetres == 20.0);
    CHECK((inspection.Result == ReadSample(result, {2, 0})) == true);
    REQUIRE(inspection.Inputs.GetSize() == 2);
    CHECK(inspection.Inputs[0].Channel == EnvironmentFieldChannel::Elevation);
    CHECK(inspection.Inputs[0].Value == 620.0);
    CHECK(inspection.Inputs[1].Channel == EnvironmentFieldChannel::ClimateTemperatureNormal);
    CHECK_THAT(inspection.Inputs[1].Value, WithinAbs(16.0, 1.0e-4));
    CHECK(inspection.Inputs[1].IsNeutralFallback == false);
    REQUIRE(inspection.Candidates.GetSize() == 2);
    const BiomeInspectedCandidate& dry = inspection.Candidates[DRY];
    CHECK_THAT(dry.Score, WithinAbs(0.7, 1.0e-9));
    CHECK(dry.ExcludedBy.GetView() == "meadow");
    CHECK(dry.ProposedUnits == 0);
    CHECK(dry.FinalUnits == 0);
    const BiomeInspectedCandidate& temperate = inspection.Candidates[TEMPERATE];
    REQUIRE(temperate.Factors.GetSize() == 2);
    CHECK_THAT(temperate.Factors[0].Suitability, WithinAbs(0.3, 1.0e-9));
    CHECK(temperate.Factors[1].Suitability == 1.0);
    CHECK(temperate.FinalUnits == BIOME_WEIGHT_UNITS);

    REQUIRE(classifier.TryInspect(fields, -200.0, 0.0, inspection, failure) == BiomeClassificationStatus::Success);
    CHECK(inspection.LockedBy.GetView() == "mesa");
    CHECK(inspection.Result.Region == DRY);
    CHECK(inspection.Candidates[DRY].Score == 0.0);

    CHECK(classifier.TryInspect(fields, 1.0e6, 0.0, inspection, failure) == BiomeClassificationStatus::InvalidArgument);
    CHECK(failure.Repair.View().empty() == false);
    CHECK(inspection.LockedBy.GetView() == "mesa");
}

TEST_CASE("A climate normal change reclassifies the affected region only",
          "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    const BiomeClassifier classifier = MakeClassifier(library, MakeRecipe());
    World world = MakeWorld();
    const EnvironmentFieldSet before = world.BuildFields();
    const BiomeClassification base = Classify(classifier, before, DOMAIN);
    // Cold enough that nothing suits the lower part of the region.
    world.Climate = MakeNormals(0.0);
    const EnvironmentFieldSet after = world.BuildFields();
    CHECK(classifier.ComputeInputKey(after) != classifier.ComputeInputKey(before));

    BiomeClassification updated;
    BiomeUpdateReport report{};
    BiomeClassificationFailure failure{};
    REQUIRE(classifier.TryUpdate(base, before, after, updated, report, failure) == BiomeClassificationStatus::Success);
    const BiomeClassification clean = Classify(classifier, after, DOMAIN);
    CHECK(updated.GetDigest() == clean.GetDigest());
    CHECK(updated.GetInputKey() == clean.GetInputKey());
    CHECK(updated.GetSummary().UncoveredSamples == clean.GetSummary().UncoveredSamples);
    RequireSameSamples(updated, clean);

    CHECK(report.HasInputChange == true);
    CHECK(report.ChangedInputs[static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal)] == true);
    CHECK(report.ChangedInputs[static_cast<usize>(EnvironmentFieldChannel::Elevation)] == false);
    // The authored bounds are x -140..60 and z -50..50; the feather is zero on them.
    CHECK(report.InputRegion.Minimum.X == -13);
    CHECK(report.InputRegion.Maximum.X == 5);
    CHECK(report.InputRegion.Minimum.Z == -4);
    CHECK(report.InputRegion.Maximum.Z == 4);
    CHECK(report.EvaluatedRegion.Minimum.X == -17);
    CHECK(report.EvaluatedRegion.Maximum.Z == 8);
    CHECK(report.EvaluatedSamples == uint64{27} * 17);
    BiomeClassificationChange change{};
    REQUIRE(TryCompareBiomeClassifications(base, clean, change) == BiomeClassificationStatus::Success);
    CHECK(change.ChangedSamples > 0);
    CHECK(change.ChangedSamples == report.Change.ChangedSamples);
    CHECK(change.ChangedRegion.Minimum.X == report.Change.ChangedRegion.Minimum.X);
    CHECK(change.ChangedRegion.Maximum.Z == report.Change.ChangedRegion.Maximum.Z);
    CHECK(change.ChangedRegion.Minimum.X >= report.EvaluatedRegion.Minimum.X);
    CHECK(ReadSample(updated, {-10, 0}).IsUncovered() == true);

    SECTION("A tile update equals the clean cook")
    {
        const TerrainSampleRegion tile{{-HALF_COLUMNS, -HALF_ROWS}, {0, 0}};
        const BiomeClassification tileBase = Classify(classifier, before, tile);
        BiomeClassification tileUpdated;
        REQUIRE(classifier.TryUpdate(tileBase, before, after, tileUpdated, report, failure) ==
                BiomeClassificationStatus::Success);
        RequireSameSamples(tileUpdated, clean);
    }
    SECTION("Unchanged fields evaluate nothing")
    {
        REQUIRE(classifier.TryUpdate(base, before, before, updated, report, failure) ==
                BiomeClassificationStatus::Success);
        CHECK(report.EvaluatedSamples == 0);
        CHECK(report.Change.ChangedSamples == 0);
        CHECK(updated.GetDigest() == base.GetDigest());
    }
    SECTION("A base from other fields is rejected")
    {
        const GenerationDigest digest = updated.GetDigest();
        CHECK(classifier.TryUpdate(base, after, before, updated, report, failure) ==
              BiomeClassificationStatus::IncompatibleUpdate);
        CHECK(updated.GetDigest() == digest);
        CHECK(failure.Repair.View().empty() == false);
    }
}

TEST_CASE("A terrain edit near a tile corner matches a clean cook", "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    const BiomeClassifier classifier = MakeClassifier(library, MakeRecipe());
    World world = MakeWorld();
    const EnvironmentFieldSet before = world.BuildFields();
    const BiomeClassification base = Classify(classifier, before, DOMAIN);
    world.At({-10, -8}) = 800.0F;
    world.At({-9, -8}) = 800.0F;
    const EnvironmentFieldSet after = world.BuildFields();
    BiomeClassification updated;
    BiomeUpdateReport report{};
    BiomeClassificationFailure failure{};
    REQUIRE(classifier.TryUpdate(base, before, after, updated, report, failure) == BiomeClassificationStatus::Success);
    CHECK(updated.GetDigest() == Classify(classifier, after, DOMAIN).GetDigest());
    CHECK(report.InputRegion.Minimum.X == -10);
    CHECK(report.InputRegion.Maximum.X == -9);
    CHECK(ReadSample(updated, {-10, -8}).Region == DRY);
    CHECK(report.Change.ChangedSamples > 2);
}

TEST_CASE("Advancing runtime weather leaves classification intact", "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    const BiomeClassifier classifier = MakeClassifier(library, MakeRecipe());
    World world = MakeWorld();
    const Array<uint8> blob = CookClimate(4.0);
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(blob.AsView(), 0, "climate.test", world.Climate) ==
            EnvironmentFieldStatus::Success);
    const EnvironmentFieldSet before = world.BuildFields();
    const BiomeClassification base = Classify(classifier, before, DOMAIN);

    weather_sim::Climate climate;
    REQUIRE(weather_sim::TryLoadClimate(blob.AsView(), climate) == weather_format::WeatherFormatStatus::Success);
    weather_sim::WeatherSimulation simulation;
    REQUIRE(weather_sim::WeatherSimulation::TryMount(climate, 60, 12345, simulation) ==
            weather_sim::WeatherSimulationStatus::Success);
    weather_sim::WeatherSample weatherBefore;
    REQUIRE(simulation.TrySample(200.0, 100.0, weatherBefore) == weather_sim::WeatherSimulationStatus::Success);
    // An override brings the cold preset to the whole World.
    REQUIRE(simulation.TrySubmit(
    {
        .Action = weather_sim::WeatherOverrideAction::Begin,
        .OverrideId = 1,
        .ApplyTick = 1,
        .Priority = 10,
        .PresetId = 2,
        .ChannelGroups = weather_format::ALL_WEATHER_CHANNEL_GROUPS,
        .IsGlobal = true,
        .BlendInTicks = 1,
        .HoldTicks = 500,
        .BlendOutTicks = 10,
    }) == weather_sim::WeatherSimulationStatus::Success);
    StaticArray<weather_sim::WeatherEvent, weather_sim::MAX_WEATHER_EVENTS_PER_TICK> events{};
    usize eventCount = 0;
    for (uint32 tick = 0; tick < 120; ++tick)
    {
        REQUIRE(simulation.TryAdvance(1, events, eventCount) == weather_sim::WeatherSimulationStatus::Success);
    }
    weather_sim::WeatherSample weatherAfter;
    REQUIRE(simulation.TrySample(200.0, 100.0, weatherAfter) == weather_sim::WeatherSimulationStatus::Success);
    REQUIRE(weatherAfter.Channels.Get(weather_format::WeatherChannel::Temperature) !=
            weatherBefore.Channels.Get(weather_format::WeatherChannel::Temperature));

    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(blob.AsView(), 0, "climate.test", world.Climate) ==
            EnvironmentFieldStatus::Success);
    const EnvironmentFieldSet after = world.BuildFields();
    CHECK(classifier.ComputeInputKey(after) == classifier.ComputeInputKey(before));
    CHECK(Classify(classifier, after, DOMAIN).GetDigest() == base.GetDigest());
}

TEST_CASE("Flat ground, missing sources and limits are explicit", "[content][procedural][biome][classification]")
{
    World world = MakeWorld();
    BiomeClassificationFailure failure{};
    BiomeClassification result;

    SECTION("The recipe decides aspect on flat ground")
    {
        Array<BiomeDefinition> library;
        BiomeDefinition definition{};
        definition.Id = MakeId("biome.north");
        REQUIRE(definition.Suitability.TryAdd(MakeCurve(EnvironmentFieldChannel::Aspect,
                                                        BiomeCurveUnits::DegreesClockwiseFromNorth,
                                                        {{0, 1}, {359, 1}})) == true);
        REQUIRE(library.TryAdd(definition) == true);
        for (float32& height : world.Elevations)
        {
            height = 5.0F;
        }
        const EnvironmentFieldSet fields = world.BuildFields();
        BiomeClassificationRecipe recipe = MakeRecipe();
        BiomeClassifier classifier;
        BiomeDiagnostics diagnostics;
        CHECK(TryCreateBiomeClassifier(library.AsView(), recipe, classifier, diagnostics) ==
              BiomeStatus::InvalidSource);
        REQUIRE(diagnostics.Items.GetSize() == 1);
        CHECK(diagnostics.Items[0].Target == BiomePropertyKind::Recipe);
        CHECK(diagnostics.Items[0].Property.GetView() == "flat_aspect_suitability");
        CHECK(diagnostics.Items[0].Repair.Description.View().empty() == false);

        recipe.HasFlatAspectSuitability = true;
        recipe.FlatAspectSuitability = 0;
        const usize sampleCount = world.Elevations.GetSize();
        CHECK(Classify(MakeClassifier(library, recipe), fields, DOMAIN).GetSummary().UncoveredSamples == sampleCount);
        recipe.FlatAspectSuitability = 1;
        CHECK(Classify(MakeClassifier(library, recipe), fields, DOMAIN).GetSummary().UncoveredSamples == 0);
    }
    SECTION("A required channel without a source names the biome and channel")
    {
        Array<BiomeDefinition> library = MakeLibrary();
        REQUIRE(library[TEMPERATE].Suitability.TryAdd(
                    MakeCurve(EnvironmentFieldChannel::Wetness, BiomeCurveUnits::Percent, {{0, 1}, {100, 1}})) == true);
        const BiomeClassifier classifier = MakeClassifier(library, MakeRecipe());
        CHECK(classifier.TryClassify(world.BuildFields(), DOMAIN, result, failure) ==
              BiomeClassificationStatus::MissingRequiredSource);
        CHECK(failure.HasChannel == true);
        CHECK(failure.Channel == EnvironmentFieldChannel::Wetness);
        CHECK(failure.Biome.GetView() == "biome.temperate");
        CHECK(failure.Repair.View().empty() == false);
        CHECK(result.IsEmpty() == true);
        world.HasDrainage = true;
        CHECK(classifier.TryClassify(world.BuildFields(), DOMAIN, result, failure) ==
              BiomeClassificationStatus::Success);
        CHECK(failure.Message.View().empty() == true);
    }
    SECTION("An optional channel uses its neutral value and says so")
    {
        world.HasClimate = false;
        const BiomeClassifier classifier = MakeClassifier(MakeLibrary(), MakeRecipe());
        BiomeInspection inspection;
        REQUIRE(classifier.TryInspect(world.BuildFields(), 0.0, 0.0, inspection, failure) ==
                BiomeClassificationStatus::Success);
        CHECK(inspection.Inputs[1].IsNeutralFallback == true);
    }
    SECTION("A climate that does not reach the terrain is reported")
    {
        world.Climate.DomainWorld.MaximumX = 200000;
        REQUIRE(TryFinalizeEnvironmentClimateNormals(world.Climate) == EnvironmentFieldStatus::Success);
        const BiomeClassifier classifier = MakeClassifier(MakeLibrary(), MakeRecipe());
        CHECK(classifier.TryClassify(world.BuildFields(), DOMAIN, result, failure) ==
              BiomeClassificationStatus::OutsideDomain);
        CHECK(failure.Channel == EnvironmentFieldChannel::ClimateTemperatureNormal);
    }
    SECTION("A tile without its halo is rejected")
    {
        const TerrainSampleRegion tile{{0, 0}, {8, 8}};
        const BiomeClassifier classifier = MakeClassifier(MakeLibrary(), MakeRecipe());
        CHECK(classifier.TryClassify(world.BuildTile(tile), tile, result, failure) ==
              BiomeClassificationStatus::InsufficientSupport);
    }
    SECTION("Regions outside the terrain and empty classifiers are rejected")
    {
        const EnvironmentFieldSet fields = world.BuildFields();
        const BiomeClassifier classifier = MakeClassifier(MakeLibrary(), MakeRecipe());
        CHECK(classifier.TryClassify(fields, {{0, 0}, {HALF_COLUMNS + 1, 0}}, result, failure) ==
              BiomeClassificationStatus::InvalidArgument);
        CHECK(classifier.TryClassify(fields, {{1, 0}, {0, 0}}, result, failure) ==
              BiomeClassificationStatus::InvalidArgument);
        CHECK(classifier.TryClassify({}, DOMAIN, result, failure) == BiomeClassificationStatus::MissingRequiredSource);
        CHECK(BiomeClassifier{}.TryClassify(fields, DOMAIN, result, failure) ==
              BiomeClassificationStatus::InvalidArgument);
    }
    SECTION("A transition wider than the halo limit names the limit")
    {
        Array<BiomeDefinition> library = MakeLibrary();
        library[DRY].TransitionWidthMetres =
            2.0 * static_cast<float64>(SPACING_METRES) * static_cast<float64>(MAX_BIOME_TRANSITION_SAMPLES) + 1.0;
        const BiomeClassifier classifier = MakeClassifier(library, MakeRecipe());
        CHECK(classifier.TryClassify(world.BuildFields(), DOMAIN, result, failure) ==
              BiomeClassificationStatus::LimitExceeded);
        INFO(failure.Repair.View());
        CHECK(failure.Repair.View().find("at most 2560") != std::string_view::npos);
    }
}

TEST_CASE("Samples keep the largest shares and sum exactly", "[content][procedural][biome][classification]")
{
    // Ten always-suitable biomes whose weights rise with their ID.
    Array<BiomeDefinition> library;
    constexpr usize BIOME_COUNT = 10;
    for (usize i = 0; i < BIOME_COUNT; ++i)
    {
        BiomeDefinition definition{};
        const char digit = static_cast<char>('a' + i);
        definition.Id = MakeId(std::string_view{&digit, 1});
        definition.Weight = static_cast<float64>(i + 1);
        REQUIRE(definition.Suitability.TryAdd(
                    MakeCurve(EnvironmentFieldChannel::Elevation, BiomeCurveUnits::Metres, {{0, 1}, {1000, 1}})) ==
                true);
        REQUIRE(library.TryAdd(definition) == true);
    }
    const World world = MakeWorld();
    const BiomeClassification result =
        Classify(MakeClassifier(library, MakeRecipe()), world.BuildFields(), {{-2, -2}, {2, 2}});
    const BiomeSampleWeights sample = ReadSample(result, {0, 0});
    CHECK(sample.IsTruncated == true);
    CHECK(sample.WeightCount == MAX_BIOME_SAMPLE_WEIGHTS);
    CHECK(sample.GetUnits(0) == 0);
    CHECK(sample.GetUnits(1) == 0);
    CHECK(sample.Region == BIOME_COUNT - 1);
    CHECK(SumUnits(sample) == BIOME_WEIGHT_UNITS);
    // Weights 3 to 10 sum to 52.
    CHECK_THAT(static_cast<float64>(sample.GetUnits(BIOME_COUNT - 1)), WithinAbs(UNITS * 10.0 / 52.0, 1.0));
    CHECK(result.GetSummary().TruncatedSamples == result.GetSamples().GetSize());
}

TEST_CASE("Recipe findings name the property and the next step", "[content][procedural][biome][classification]")
{
    const Array<BiomeDefinition> library = MakeLibrary();
    BiomeClassificationRecipe recipe = MakeRecipe();
    recipe.Revision = 0;
    recipe.Fallback = MakeId("biome.missing");
    REQUIRE(recipe.Biomes.TryAdd(MakeId("biome.dry")) == true);
    REQUIRE(recipe.Constraints.TryAdd(
                MakeConstraint("ridge", BiomeConstraintKind::Lock, "biome.temperate", {10, 0, 0, 10})) == true);
    REQUIRE(recipe.Constraints.TryAdd(MakeConstraint("ridge", BiomeConstraintKind::Lock, "biome.dry", {0, 0, 1, 1})) ==
            true);
    recipe.Constraints[1].MaximumXMetres = std::numeric_limits<float64>::infinity();
    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateBiomeClassificationRecipe(library.AsView(), recipe, diagnostics) == BiomeStatus::Success);
    const StaticArray<std::string_view, 6> expected = {
        "constraints[ridge].biome",
        "constraints[ridge].id",
        "constraints[ridge].maximum_metres",
        "constraints[ridge].maximum_metres",
        "fallback",
        "revision",
    };
    REQUIRE(diagnostics.Items.GetSize() == expected.GetSize());
    for (usize i = 0; i < expected.GetSize(); ++i)
    {
        CHECK(diagnostics.Items[i].Property.GetView() == expected[i]);
        CHECK(diagnostics.Items[i].Target == BiomePropertyKind::Recipe);
        CHECK(diagnostics.Items[i].Repair.Kind == BiomeRepairKind::None);
        CHECK(diagnostics.Items[i].Repair.Description.View().empty() == false);
    }
}

TEST_CASE("Digests ignore names and follow rules", "[content][procedural][biome][classification]")
{
    Array<BiomeDefinition> library = MakeLibrary();
    const GenerationDigest digest = MakeClassifier(library, MakeRecipe()).GetDigest();
    library[DRY].Revision = 9;
    BiomeClassificationRecipe recipe = MakeRecipe();
    recipe.Revision = 4;
    CHECK(MakeClassifier(library, recipe).GetDigest() == digest);
    library[DRY].Weight = 3;
    CHECK(MakeClassifier(library, recipe).GetDigest() != digest);
}

TEST_CASE("Recipe sources round trip in canonical order", "[content][procedural][biome][classification]")
{
    constexpr std::string_view SOURCE = R"({"schema": 1, "id": "recipe.valley", "revision": 3,
        "biomes": ["biome.temperate", "biome.dry"], "fallback": "biome.dry", "flat_aspect_suitability": 0.5,
        "constraints": [
            {"id": "z", "kind": "exclude", "biome": "biome.dry", "priority": 0,
             "minimum_metres": [-10, -20.5], "maximum_metres": [30, 40]},
            {"id": "a", "kind": "lock", "biome": "biome.temperate", "priority": -2,
             "minimum_metres": [0, 0], "maximum_metres": [1, 1]}]})";
    BiomeClassificationRecipe recipe;
    BiomeSourceReport report{};
    REQUIRE(TryReadBiomeRecipeSource(SOURCE, recipe, report) == BiomeStatus::Success);
    CHECK(recipe.Revision == 3);
    CHECK(recipe.Fallback.GetView() == "biome.dry");
    CHECK(recipe.HasFlatAspectSuitability == true);
    CHECK(recipe.Constraints[0].MinimumZMetres == -20.5);
    CHECK(recipe.Constraints[1].Priority == -2);
    Array<uint8> first;
    REQUIRE(TryWriteBiomeRecipeSource(recipe, first) == BiomeStatus::Success);
    const std::string_view text{reinterpret_cast<const char*>(first.GetData()), first.GetSize()};
    CHECK(text.find("biome.dry") < text.find("biome.temperate"));
    CHECK(text.find("\"a\"") < text.find("\"z\""));
    BiomeClassificationRecipe reread;
    REQUIRE(TryReadBiomeRecipeSource(text, reread, report) == BiomeStatus::Success);
    Array<uint8> second;
    REQUIRE(TryWriteBiomeRecipeSource(reread, second) == BiomeStatus::Success);
    CHECK((text == std::string_view{reinterpret_cast<const char*>(second.GetData()), second.GetSize()}) == true);

    struct Case final
    {
        std::string_view Source;
        std::string_view Property;
    };
    const StaticArray<Case, 5> failures = {
        Case{R"({"schema": 9, "id": "r", "revision": 1})", "schema"},
        Case{R"({"schema": 1, "id": "r", "revision": 1, "blend": 2})", "blend"},
        Case{R"({"schema": 1, "id": "r", "revision": -1})", "revision"},
        Case{R"({"schema": 1, "id": "r", "revision": 1, "constraints": [{"id": "a", "kind": "paint"}]})",
             "constraints[0].kind"},
        Case{R"({"schema": 1, "id": "r", "revision": 1, "constraints": [{"id": "a", "kind": "lock",
                  "biome": "b", "minimum_metres": [1], "maximum_metres": [1, 2]}]})",
             "constraints[0].minimum_metres"},
    };
    for (const Case& entry : failures)
    {
        CHECK(TryReadBiomeRecipeSource(entry.Source, reread, report) != BiomeStatus::Success);
        CHECK(report.Failure.Property.GetView() == entry.Property);
        CHECK(reread.Revision == 3);
    }
}

TEST_CASE("Comparison matches biomes by ID", "[content][procedural][biome][classification]")
{
    Array<BiomeDefinition> library = MakeLibrary();
    const World world = MakeWorld();
    const EnvironmentFieldSet fields = world.BuildFields();
    const BiomeClassification before = Classify(MakeClassifier(library, MakeRecipe()), fields, DOMAIN);
    // A biome sorted first shifts every index; it suits no ground here, so no sample changes.
    BiomeDefinition alpine = MakeDry();
    alpine.Id = MakeId("biome.alpine");
    alpine.Suitability[0].Points[0].Value = 3000;
    alpine.Suitability[0].Points[1].Value = 3100;
    alpine.Suitability[0].Points[2].Value = 3200;
    alpine.Suitability[0].Points[3].Value = 3300;
    REQUIRE(library.TryAdd(alpine) == true);
    const BiomeClassification after = Classify(MakeClassifier(library, MakeRecipe()), fields, DOMAIN);
    BiomeClassificationChange change{};
    REQUIRE(TryCompareBiomeClassifications(before, after, change) == BiomeClassificationStatus::Success);
    CHECK(change.ChangedSamples == 0);
    const BiomeClassification part = Classify(MakeClassifier(library, MakeRecipe()), fields, {{0, 0}, {1, 1}});
    CHECK(TryCompareBiomeClassifications(before, part, change) == BiomeClassificationStatus::InvalidArgument);
}
} // namespace
